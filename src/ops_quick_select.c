/* Quick Selection tool: PhotoCraft's Boykov-Jolly grid min-cut over a local ROI. */
#define PC_MEM_TAG MEM_SCRATCH
#include "ops.h"
#include "trace/trace.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
	int x0, y0, w, h; /* buf covers the ROI at (x0, y0) */
	float *buf;
} QsMaskCtx;

static void qs_mask_fn(void *ctx, Rect r, float *out) {
	const QsMaskCtx *c = (const QsMaskCtx *)ctx;
	int rw = rect_w(r), rh = rect_h(r);
	for (int y = 0; y < rh; y++)
		memcpy(out + (size_t)y * rw, c->buf + (size_t)(r.y0 - c->y0 + y) * c->w + (r.x0 - c->x0), (size_t)rw * sizeof(float));
}

static float point_seg_dist_sq(float px, float py, float ax, float ay, float bx, float by) {
	float dx = bx - ax, dy = by - ay;
	float len2 = dx * dx + dy * dy;
	if (len2 <= 1e-6f) {
		float ex = px - ax, ey = py - ay;
		return ex * ex + ey * ey;
	}
	float t = ((px - ax) * dx + (py - ay) * dy) / len2;
	if (t < 0.0f) t = 0.0f;
	else if (t > 1.0f) t = 1.0f;
	float cx = ax + t * dx - px, cy = ay + t * dy - py;
	return cx * cx + cy * cy;
}

static void qs_build_footprint(const float *pts, int npts, Rect roi, int step, float r_grow,
	int gw, int gh, uint8_t *fg, int *dist_out, int *q) {
	float r2 = r_grow * r_grow;
	int qh = 0, qt = 0;
	for (int y = 0; y < gh; y++) {
		float dy_doc = (float)(roi.y0 + y * step) + 0.5f;
		for (int x = 0; x < gw; x++) {
			float dx_doc = (float)(roi.x0 + x * step) + 0.5f;
			int idx = y * gw + x;
			bool hit = false;
			if (npts == 1) {
				float ex = dx_doc - pts[0], ey = dy_doc - pts[1];
				hit = (ex * ex + ey * ey) <= r2;
			} else {
				for (int i = 0; i + 1 < npts; i++) {
					if (point_seg_dist_sq(dx_doc, dy_doc, pts[i * 2], pts[i * 2 + 1],
						pts[(i + 1) * 2], pts[(i + 1) * 2 + 1]) <= r2) {
						hit = true;
						break;
					}
				}
			}
			if (hit) {
				fg[idx] = 1;
				dist_out[idx] = 0;
				q[qt++] = idx;
			} else {
				dist_out[idx] = -1;
			}
		}
	}
	static const int dx4[4] = { 1, -1, 0, 0 };
	static const int dy4[4] = { 0, 0, 1, -1 };
	while (qh < qt) {
		int cur = q[qh++];
		int cx = cur % gw, cy = cur / gw, cd = dist_out[cur] + 1;
		for (int k = 0; k < 4; k++) {
			int nx = cx + dx4[k], ny = cy + dy4[k];
			if ((unsigned)nx >= (unsigned)gw || (unsigned)ny >= (unsigned)gh) continue;
			int ni = ny * gw + nx;
			if (dist_out[ni] < 0) {
				dist_out[ni] = cd;
				q[qt++] = ni;
			}
		}
	}
}

/* Grid max-flow (Dinic): cap arrays are [N] for R/L/D/U/T (source flow pushes through T_FG into grid). */
typedef struct {
	int n, gw, gh;
	double *cap_r, *cap_l, *cap_d, *cap_u, *t_fg, *t_bg;
	int *level, *iter, *q;
} GridFlow;

#define GF_EPS 1e-6

static bool gf_bfs(GridFlow *g) {
	memset(g->level, -1, (size_t)g->n * sizeof(int));
	int qh = 0, qt = 0;
	for (int i = 0; i < g->n; i++) {
		if (g->t_fg[i] > GF_EPS) {
			g->level[i] = 0;
			g->q[qt++] = i;
		}
	}
	while (qh < qt) {
		int u = g->q[qh++];
		int x = u % g->gw, y = u / g->gw, nl = g->level[u] + 1;
		if (x + 1 < g->gw && g->cap_r[u] > GF_EPS && g->level[u + 1] < 0) { g->level[u + 1] = nl; g->q[qt++] = u + 1; }
		if (x > 0 && g->cap_l[u] > GF_EPS && g->level[u - 1] < 0) { g->level[u - 1] = nl; g->q[qt++] = u - 1; }
		if (y + 1 < g->gh && g->cap_d[u] > GF_EPS && g->level[u + g->gw] < 0) { g->level[u + g->gw] = nl; g->q[qt++] = u + g->gw; }
		if (y > 0 && g->cap_u[u] > GF_EPS && g->level[u - g->gw] < 0) { g->level[u - g->gw] = nl; g->q[qt++] = u - g->gw; }
	}
	for (int i = 0; i < g->n; i++)
		if (g->level[i] >= 0 && g->t_bg[i] > GF_EPS) return true;
	return false;
}

static double gf_dfs(GridFlow *g, int u0, double p0, int *stk_u, double *stk_p, double **stk_fwd, double **stk_rev,
	int64_t *steps, int64_t step_limit, bool prune_dead) {
	if (p0 <= GF_EPS) return 0.0;
	int sp = 0;
	stk_u[sp] = u0; stk_p[sp] = p0; stk_fwd[sp] = NULL; stk_rev[sp] = NULL;
	sp++;
	while (sp > 0) {
		if (step_limit > 0 && ++(*steps) >= step_limit) return 0.0;
		int u = stk_u[sp - 1];
		double pushed = stk_p[sp - 1];
		if (g->t_bg[u] > GF_EPS) {
			double f = pushed < g->t_bg[u] ? pushed : g->t_bg[u];
			g->t_bg[u] -= f;
			for (int k = sp - 1; k >= 1; k--) {
				*stk_fwd[k] -= f;
				*stk_rev[k] += f;
			}
			return f;
		}
		int x = u % g->gw, y = u / g->gw, lu = g->level[u];
		bool advanced = false;
		for (; g->iter[u] < 4; g->iter[u]++) {
			int dir = g->iter[u], v = -1;
			double *fwd = NULL, *rev = NULL;
			if (dir == 0 && x + 1 < g->gw) { v = u + 1; fwd = &g->cap_r[u]; rev = &g->cap_l[v]; }
			else if (dir == 1 && x > 0) { v = u - 1; fwd = &g->cap_l[u]; rev = &g->cap_r[v]; }
			else if (dir == 2 && y + 1 < g->gh) { v = u + g->gw; fwd = &g->cap_d[u]; rev = &g->cap_u[v]; }
			else if (dir == 3 && y > 0) { v = u - g->gw; fwd = &g->cap_u[u]; rev = &g->cap_d[v]; }
			if (v < 0 || g->level[v] != lu + 1 || *fwd <= GF_EPS) continue;
			stk_u[sp] = v;
			stk_p[sp] = pushed < *fwd ? pushed : *fwd;
			stk_fwd[sp] = fwd;
			stk_rev[sp] = rev;
			sp++;
			advanced = true;
			break;
		}
		if (!advanced) {
			if (prune_dead) g->level[u] = -1;
			sp--;
		}
	}
	return 0.0;
}

static void gf_solve(GridFlow *g, uint8_t *out_fg, bool finite_flow) {
	int *stk_u = xmalloc((size_t)g->n * sizeof(int));
	double *stk_p = xmalloc((size_t)g->n * sizeof(double));
	double **stk_fwd = xmalloc((size_t)g->n * sizeof(double *));
	double **stk_rev = xmalloc((size_t)g->n * sizeof(double *));
	int64_t steps = 0;
	int64_t step_limit = finite_flow ? (int64_t)g->n * 64 : 0;
	int guard = 0;
	while (guard++ < 256 && gf_bfs(g)) {
		memset(g->iter, 0, (size_t)g->n * sizeof(int));
		for (int i = 0; i < g->n; i++) {
			while (g->t_fg[i] > GF_EPS) {
				double tr = gf_dfs(g, i, g->t_fg[i], stk_u, stk_p, stk_fwd, stk_rev, &steps, step_limit, finite_flow);
				if (tr <= GF_EPS) break;
				g->t_fg[i] -= tr;
			}
			if (step_limit > 0 && steps >= step_limit) break;
		}
		if (step_limit > 0 && steps >= step_limit) break;
	}
	xfree(stk_u); xfree(stk_p); xfree(stk_fwd); xfree(stk_rev);
	memset(g->level, -1, (size_t)g->n * sizeof(int));
	int qh = 0, qt = 0;
	for (int i = 0; i < g->n; i++) {
		if (g->t_fg[i] > GF_EPS) {
			g->level[i] = 0;
			g->q[qt++] = i;
		}
	}
	while (qh < qt) {
		int u = g->q[qh++];
		int x = u % g->gw, y = u / g->gw;
		if (x + 1 < g->gw && g->cap_r[u] > GF_EPS && g->level[u + 1] < 0) { g->level[u + 1] = 0; g->q[qt++] = u + 1; }
		if (x > 0 && g->cap_l[u] > GF_EPS && g->level[u - 1] < 0) { g->level[u - 1] = 0; g->q[qt++] = u - 1; }
		if (y + 1 < g->gh && g->cap_d[u] > GF_EPS && g->level[u + g->gw] < 0) { g->level[u + g->gw] = 0; g->q[qt++] = u + g->gw; }
		if (y > 0 && g->cap_u[u] > GF_EPS && g->level[u - g->gw] < 0) { g->level[u - g->gw] = 0; g->q[qt++] = u - g->gw; }
	}
	for (int i = 0; i < g->n; i++) out_fg[i] = (g->level[i] >= 0) ? 1 : 0;
}

static float edge_weight(const uint8_t *a, const uint8_t *b) {
	float dr = ((int)a[0] - (int)b[0]) * (1.0f / 255.0f);
	float dg = ((int)a[1] - (int)b[1]) * (1.0f / 255.0f);
	float db = ((int)a[2] - (int)b[2]) * (1.0f / 255.0f);
	float d = sqrtf(dr * dr + dg * dg + db * db);
	float r = d / 0.048450f;
	return 0.018847f + 1.0f / (1.0f + r * r);
}

Rect op_quick_select(Document *d, const Layer *l, const float *pts, int npts, float size, bool all_layers, SelOp op) {
	PC_ZONE_BEGIN("ops.quick_select", CAT_CPU);
	if (!d || !pts || npts <= 0) { PC_ZONE_END(); return rect_make(0, 0, 0, 0); }
	float rad = fclamp(size * 0.5f, 1.0f, 500.0f);
	float minx = pts[0], maxx = pts[0], miny = pts[1], maxy = pts[1];
	for (int i = 1; i < npts; i++) {
		if (pts[i * 2] < minx) minx = pts[i * 2];
		if (pts[i * 2] > maxx) maxx = pts[i * 2];
		if (pts[i * 2 + 1] < miny) miny = pts[i * 2 + 1];
		if (pts[i * 2 + 1] > maxy) maxy = pts[i * 2 + 1];
	}
	int pad = iclamp((int)ceilf(rad * 6.0f), 128, 360);
	Rect roi = rect_isect(rect_make((int)floorf(minx) - pad, (int)floorf(miny) - pad,
		(int)ceilf(maxx) + pad, (int)ceilf(maxy) + pad), doc_bounds(d));
	if (rect_is_empty(roi)) { PC_ZONE_END(); return rect_make(0, 0, 0, 0); }
	int rw = rect_w(roi), rh = rect_h(roi);
	int step = ((size_t)d->w * d->h <= 512u * 512u && rw <= 384 && rh <= 384) ? 1 : 2;
	while ((rw + step - 1) / step > 384 || (rh + step - 1) / step > 384) step++;
	int gw = (rw + step - 1) / step, gh = (rh + step - 1) / step, gn = gw * gh;
	uint8_t *src = xmalloc((size_t)rw * rh * 4);
	op_read_source_region_u8(d, l, roi, all_layers, src);

	uint8_t *fg = xcalloc((size_t)gn, 1);
	int *dist = xmalloc((size_t)gn * sizeof(int));
	int *q = xmalloc((size_t)gn * sizeof(int));
	float r_grow = rad + (1.69371f + 0.103003f * (rad / (float)step)) * (float)step;
	qs_build_footprint(pts, npts, roi, step, r_grow, gw, gh, fg, dist, q);

	bool finite_flow = cphoto_env_on("CPHOTO_QS_FINITE_FLOW");
	GridFlow g = {
		.n = gn, .gw = gw, .gh = gh,
		.cap_r = xcalloc((size_t)gn, sizeof(double)),
		.cap_l = xcalloc((size_t)gn, sizeof(double)),
		.cap_d = xcalloc((size_t)gn, sizeof(double)),
		.cap_u = xcalloc((size_t)gn, sizeof(double)),
		.t_fg  = xcalloc((size_t)gn, sizeof(double)),
		.t_bg  = xcalloc((size_t)gn, sizeof(double)),
		.level = xmalloc((size_t)gn * sizeof(int)),
		.iter  = xmalloc((size_t)gn * sizeof(int)),
		.q     = q,
	};
	for (int y = 0; y < gh; y++) {
		int sy = imin(y * step, rh - 1);
		for (int x = 0; x < gw; x++) {
			int sx = imin(x * step, rw - 1), i = y * gw + x;
			const uint8_t *p = src + ((size_t)sy * rw + sx) * 4;
			if (x + 1 < gw) {
				double w = (double)edge_weight(p, src + ((size_t)sy * rw + imin((x + 1) * step, rw - 1)) * 4);
				g.cap_r[i] = g.cap_l[i + 1] = w;
			}
			if (y + 1 < gh) {
				double w = (double)edge_weight(p, src + ((size_t)imin((y + 1) * step, rh - 1) * rw + sx) * 4);
				g.cap_d[i] = g.cap_u[i + gw] = w;
			}
			double sum = g.cap_r[i] + g.cap_l[i] + g.cap_d[i] + g.cap_u[i];
			if (fg[i]) g.t_fg[i] = finite_flow ? (sum + 1.0) : 1e6;
			else if (x == 0 || y == 0 || x == gw - 1 || y == gh - 1) g.t_bg[i] = finite_flow ? (sum + 1.0) : 1e4;
			else g.t_bg[i] = 0.004079 * (1.0 + 0.002651 * pow((double)dist[i], 0.98885));
		}
	}
	gf_solve(&g, fg, finite_flow);
	xfree(g.cap_r); xfree(g.cap_l); xfree(g.cap_d); xfree(g.cap_u);
	xfree(g.t_fg); xfree(g.t_bg); xfree(g.level); xfree(g.iter);
	xfree(dist); xfree(q); xfree(src);

	float *full = xmalloc((size_t)rw * rh * sizeof(float));
	for (int y = 0; y < rh; y++) {
		float gy = (float)y / (float)step;
		int y0 = imin((int)gy, gh - 1), y1 = imin(y0 + 1, gh - 1);
		float fy = gy - (float)y0;
		for (int x = 0; x < rw; x++) {
			float gx = (float)x / (float)step;
			int x0 = imin((int)gx, gw - 1), x1 = imin(x0 + 1, gw - 1);
			float fx = gx - (float)x0;
			float v00 = (float)fg[y0 * gw + x0], v10 = (float)fg[y0 * gw + x1];
			float v01 = (float)fg[y1 * gw + x0], v11 = (float)fg[y1 * gw + x1];
			float v = (v00 * (1.0f - fx) + v10 * fx) * (1.0f - fy) + (v01 * (1.0f - fx) + v11 * fx) * fy;
			full[(size_t)y * rw + x] = v >= 0.5f ? (step > 1 ? v : 1.0f) : (step > 1 && v > 0.25f ? v : 0.0f);
		}
	}
	xfree(fg);
	QsMaskCtx ctx = { roi.x0, roi.y0, rw, rh, full };
	Rect changed = sel_apply_shape(d, roi, qs_mask_fn, &ctx, op);
	xfree(full);
	PC_ZONE_END();
	return changed;
}
