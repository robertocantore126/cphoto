/* PhotoCraft Puppet Warp mesh builder (puppet.rs:131-746): block-grid SDF via Felzenszwalb EDT,
 * marching-squares outline, Douglas-Peucker simplify, Bowyer-Watson Delaunay + edge recovery,
 * even-odd inside filter, and reverse Cuthill-McKee band ordering. */
#define PC_MEM_TAG MEM_SCRATCH
#include "ops_puppet_int.h"
#include "job.h"
#include "trace/trace.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define ALPHA_MIN 0.05f
#define FIELD_BLOCKS 1024.0
#define MAX_OUTLINE_POINTS 20000
#define D_NONE (-1)

static double dist2(const double a[2], const double b[2]) {
	double dx = a[0] - b[0], dy = a[1] - b[1];
	return dx * dx + dy * dy;
}

double puppet_orient(const double a[2], const double b[2], const double c[2]) {
	return (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]);
}

double puppet_in_circle(const double a[2], const double b[2], const double c[2], const double d[2]) {
	double ax = a[0] - d[0], ay = a[1] - d[1];
	double bx = b[0] - d[0], by = b[1] - d[1];
	double cx = c[0] - d[0], cy = c[1] - d[1];
	return (ax * ax + ay * ay) * (bx * cy - cx * by)
		- (bx * bx + by * by) * (ax * cy - cx * ay)
		+ (cx * cx + cy * cy) * (ax * by - bx * ay);
}

void puppet_mesh_free(PuppetMesh *m) {
	if (!m) return;
	xfree(m->verts);
	xfree(m->tris);
	memset(m, 0, sizeof *m);
}

/* ---------------- EDT & Signed Distance Field ---------------- */

static void edt_1d_f64(const double *f, double *out, int n, int *v, double *z) {
	if (n <= 0) return;
	int k = 0;
	v[0] = 0; z[0] = -1e300; z[1] = 1e300;
	for (int q = 1; q < n; q++) {
		double qf = (double)q, s;
		for (;;) {
			double pf = (double)v[k];
			s = ((f[q] + qf * qf) - (f[v[k]] + pf * pf)) / (2.0 * (qf - pf));
			if (k > 0 && s <= z[k]) k--;
			else break;
		}
		k++;
		v[k] = q; z[k] = s; z[k + 1] = 1e300;
	}
	k = 0;
	for (int q = 0; q < n; q++) {
		double qf = (double)q;
		while (z[k + 1] < qf) k++;
		double dp = qf - (double)v[k];
		out[q] = dp * dp + f[v[k]];
	}
}

static double *edt_2d_bool(const uint8_t *mask, uint8_t site, int w, int h) {
	size_t n = (size_t)w * h;
	double *d = xmalloc(n * sizeof(double));
	for (size_t i = 0; i < n; i++) d[i] = (mask[i] == site) ? 0.0 : 1e20;
	int m = imax(w, h);
	double *f = xmalloc((size_t)m * sizeof(double));
	double *out = xmalloc((size_t)m * sizeof(double));
	int *v = xmalloc((size_t)m * sizeof(int));
	double *z = xmalloc((size_t)(m + 1) * sizeof(double));
	for (int x = 0; x < w; x++) {
		for (int y = 0; y < h; y++) f[y] = d[(size_t)y * w + x];
		edt_1d_f64(f, out, h, v, z);
		for (int y = 0; y < h; y++) d[(size_t)y * w + x] = out[y];
	}
	for (int y = 0; y < h; y++) {
		double *row = d + (size_t)y * w;
		memcpy(f, row, (size_t)w * sizeof(double));
		edt_1d_f64(f, row, w, v, z);
	}
	xfree(f); xfree(out); xfree(v); xfree(z);
	return d;
}

typedef struct {
	double x0, y0, g, expansion;
	int bw, bh;
	float *sd;
} Field;

typedef struct {
	const Surface *src;
	Rect area, bounds;
	int g, bw;
	uint8_t *cov;
} FieldScanJob;

static void field_scan_row(void *ctx, int by) {
	const FieldScanJob *j = ctx;
	Rect r = rect_isect(rect_make(j->area.x0, j->area.y0 + by * j->g,
		j->area.x0 + j->bw * j->g, j->area.y0 + (by + 1) * j->g), j->bounds);
	if (rect_is_empty(r)) return;
	int rw = rect_w(r), rh = rect_h(r);
	float *buf = xmalloc((size_t)rw * rh * 4 * sizeof(float));
	surface_read_rgba_region(j->src, r, buf);
	uint8_t *out = j->cov + (size_t)by * j->bw;
	for (int y = 0; y < rh; y++) {
		for (int x = 0; x < rw; x++) {
			if (buf[((size_t)y * rw + x) * 4 + 3] > ALPHA_MIN) {
				int bx = (r.x0 + x - j->area.x0) / j->g;
				if (bx >= 0 && bx < j->bw) out[bx] = 1;
			}
		}
	}
	xfree(buf);
}

static Field field_new(const Surface *src, Rect bounds, double expansion) {
	double lng = (double)imax(rect_w(bounds), rect_h(bounds));
	double grow = ceil(fmax(expansion, 0.0));
	int g = (int)fmax(ceil((lng + 2.0 * grow + 8.0) / FIELD_BLOCKS), 1.0);
	int pad = (int)grow + 2 * g;
	Rect area = rect_make(bounds.x0 - pad, bounds.y0 - pad, bounds.x1 + pad, bounds.y1 + pad);
	int bw = imax(1, (rect_w(area) + g - 1) / g);
	int bh = imax(1, (rect_h(area) + g - 1) / g);
	uint8_t *cov = xcalloc((size_t)bw * bh, 1);
	FieldScanJob job = { src, area, bounds, g, bw, cov };
	par_for(bh, field_scan_row, &job);
	double *outside = edt_2d_bool(cov, 1, bw, bh);
	double *inside = edt_2d_bool(cov, 0, bw, bh);
	float *sd = xmalloc((size_t)bw * bh * sizeof(float));
	double gf = (double)g;
	for (size_t i = 0; i < (size_t)bw * bh; i++)
		sd[i] = cov[i] ? (float)(-(sqrt(inside[i]) - 0.5) * gf) : (float)((sqrt(outside[i]) - 0.5) * gf);
	xfree(cov); xfree(outside); xfree(inside);
	return (Field){ (double)area.x0, (double)area.y0, gf, expansion, bw, bh, sd };
}

static double field_at(const Field *f, int bx, int by) {
	if (bx < 0 || by < 0 || bx >= f->bw || by >= f->bh) return 1e300;
	return (double)f->sd[(size_t)by * f->bw + bx] - f->expansion;
}

static double field_value(const Field *f, const double p[2]) {
	double fx = fmin(fmax((p[0] - f->x0) / f->g - 0.5, 0.0), (double)(f->bw - 1));
	double fy = fmin(fmax((p[1] - f->y0) / f->g - 0.5, 0.0), (double)(f->bh - 1));
	int ix = (int)floor(fx), iy = (int)floor(fy);
	int ix1 = imin(ix + 1, f->bw - 1), iy1 = imin(iy + 1, f->bh - 1);
	double tx = fx - ix, ty = fy - iy;
	double top = field_at(f, ix, iy) * (1.0 - tx) + field_at(f, ix1, iy) * tx;
	double bot = field_at(f, ix, iy1) * (1.0 - tx) + field_at(f, ix1, iy1) * tx;
	return top * (1.0 - ty) + bot * ty;
}

/* ---------------- Marching Squares Outline ---------------- */

typedef struct { double (*pts)[2]; int n; } Loop;

static void ms_link(int (*links)[2], int a, int b) {
	if (links[a][0] < 0) links[a][0] = b; else links[a][1] = b;
	if (links[b][0] < 0) links[b][0] = a; else links[b][1] = a;
}

static void ms_point(const Field *f, int id, double out[2]) {
	int b = id >> 1, x = b % f->bw, y = b / f->bw;
	int x2 = (id & 1) ? x : x + 1, y2 = (id & 1) ? y + 1 : y;
	double fa = field_at(f, x, y), fb = field_at(f, x2, y2);
	double t = fabs(fa - fb) > 1e-12 ? fmin(fmax(fa / (fa - fb), 0.0), 1.0) : 0.5;
	out[0] = f->x0 + ((double)x + 0.5 + (double)(x2 - x) * t) * f->g;
	out[1] = f->y0 + ((double)y + 0.5 + (double)(y2 - y) * t) * f->g;
}

static Loop *field_outline(const Field *f, int *out_nloops) {
	*out_nloops = 0;
	if (f->bw < 2 || f->bh < 2) return NULL;
	int nedges = 2 * f->bw * f->bh;
	int (*links)[2] = xmalloc((size_t)nedges * sizeof *links);
	for (int i = 0; i < nedges; i++) { links[i][0] = links[i][1] = -1; }
	for (int y = 0; y < f->bh - 1; y++) {
		for (int x = 0; x < f->bw - 1; x++) {
			bool c[4] = { field_at(f, x, y) < 0, field_at(f, x + 1, y) < 0,
				field_at(f, x + 1, y + 1) < 0, field_at(f, x, y + 1) < 0 };
			if (c[0] == c[1] && c[1] == c[2] && c[2] == c[3]) continue;
			int e[4] = { 2 * (y * f->bw + x), 2 * (y * f->bw + x + 1) + 1,
				2 * ((y + 1) * f->bw + x), 2 * (y * f->bw + x) + 1 };
			bool cr[4] = { c[0] != c[1], c[1] != c[2], c[3] != c[2], c[0] != c[3] };
			int ks[4], nk = 0;
			for (int k = 0; k < 4; k++) if (cr[k]) ks[nk++] = k;
			if (nk == 2) ms_link(links, e[ks[0]], e[ks[1]]);
			else if (nk == 4) {
				bool cen = (field_at(f, x, y) + field_at(f, x + 1, y) +
					field_at(f, x + 1, y + 1) + field_at(f, x, y + 1)) < 0.0;
				if (c[0] == cen) { ms_link(links, e[0], e[1]); ms_link(links, e[2], e[3]); }
				else { ms_link(links, e[3], e[0]); ms_link(links, e[1], e[2]); }
			}
		}
	}
	uint8_t *seen = xcalloc((size_t)nedges, 1);
	Loop *loops = NULL;
	int nloops = 0, caploops = 0;
	for (int start = 0; start < nedges; start++) {
		if (seen[start] || links[start][0] < 0) continue;
		int cap = 64, n = 0;
		double (*pts)[2] = xmalloc((size_t)cap * sizeof *pts);
		int prev = -1, cur = start;
		for (;;) {
			seen[cur] = 1;
			if (n == cap) { cap *= 2; pts = xrealloc(pts, (size_t)cap * sizeof *pts); }
			ms_point(f, cur, pts[n++]);
			int next = (links[cur][0] != prev) ? links[cur][0] : links[cur][1];
			if (next < 0 || seen[next]) break;
			prev = cur; cur = next;
		}
		if (n >= 3) {
			if (nloops == caploops) { caploops = caploops ? caploops * 2 : 16; loops = xrealloc(loops, (size_t)caploops * sizeof(Loop)); }
			loops[nloops++] = (Loop){ pts, n };
		} else xfree(pts);
	}
	xfree(links); xfree(seen);
	*out_nloops = nloops;
	return loops;
}

/* ---------------- Simplify & Densify ---------------- */

static double seg_dist(const double p[2], const double a[2], const double b[2]) {
	double dx = b[0] - a[0], dy = b[1] - a[1], l2 = dx * dx + dy * dy;
	double t = l2 > 0.0 ? fmin(fmax(((p[0] - a[0]) * dx + (p[1] - a[1]) * dy) / l2, 0.0), 1.0) : 0.0;
	double q[2] = { a[0] + dx * t, a[1] + dy * t };
	return sqrt(dist2(p, q));
}

static Loop simplify_loop(const Loop *lp, double tol) {
	int n = lp->n;
	if (n < 4) {
		double (*cp)[2] = xmalloc((size_t)n * sizeof *cp);
		memcpy(cp, lp->pts, (size_t)n * sizeof *cp);
		return (Loop){ cp, n };
	}
	int far = 1;
	double far_d = dist2(lp->pts[0], lp->pts[1]);
	for (int i = 2; i < n; i++) {
		double d = dist2(lp->pts[0], lp->pts[i]);
		if (d > far_d) { far_d = d; far = i; }
	}
	uint8_t *keep = xcalloc((size_t)n, 1);
	keep[0] = keep[far] = 1;
	int (*stk)[2] = xmalloc((size_t)(n * 2 + 4) * sizeof *stk);
	int top = 0;
	stk[top][0] = 0; stk[top][1] = far; top++;
	stk[top][0] = far; stk[top][1] = n; top++;
	while (top > 0) {
		int a = stk[--top][0], b = stk[top][1];
		const double *pa = lp->pts[a], *pb = lp->pts[b % n];
		double bd = 0.0; int bi = 0;
		for (int i = a + 1; i < b; i++) {
			double d = seg_dist(lp->pts[i], pa, pb);
			if (d > bd) { bd = d; bi = i; }
		}
		if (bd > tol) {
			keep[bi] = 1;
			stk[top][0] = a; stk[top][1] = bi; top++;
			stk[top][0] = bi; stk[top][1] = b; top++;
		}
	}
	xfree(stk);
	int cnt = 0;
	for (int i = 0; i < n; i++) cnt += keep[i];
	if (cnt >= 3) {
		double (*out)[2] = xmalloc((size_t)cnt * sizeof *out);
		int k = 0;
		for (int i = 0; i < n; i++) if (keep[i]) { out[k][0] = lp->pts[i][0]; out[k][1] = lp->pts[i][1]; k++; }
		xfree(keep);
		return (Loop){ out, cnt };
	}
	xfree(keep);
	int st = imax(n / 4, 1), k = 0;
	double (*out)[2] = xmalloc((size_t)((n + st - 1) / st) * sizeof *out);
	for (int i = 0; i < n; i += st) { out[k][0] = lp->pts[i][0]; out[k][1] = lp->pts[i][1]; k++; }
	return (Loop){ out, k };
}

static Loop densify_loop(const Loop *lp, double step) {
	int cap = imax(lp->n * 2, 16), n = 0;
	double (*out)[2] = xmalloc((size_t)cap * sizeof *out);
	for (int k = 0; k < lp->n; k++) {
		const double *a = lp->pts[k], *b = lp->pts[(k + 1) % lp->n];
		int parts = (int)fmin(fmax(ceil(sqrt(dist2(a, b)) / step), 1.0), 10000.0);
		if (n + parts > cap) { cap = imax(cap * 2, n + parts); out = xrealloc(out, (size_t)cap * sizeof *out); }
		for (int i = 0; i < parts; i++) {
			double t = (double)i / (double)parts;
			out[n][0] = a[0] + (b[0] - a[0]) * t;
			out[n][1] = a[1] + (b[1] - a[1]) * t;
			n++;
		}
	}
	return (Loop){ out, n };
}

/* ---------------- Bowyer-Watson Delaunay ---------------- */

typedef struct { int v[3], n[3]; bool alive; } DTri;
typedef struct {
	double (*pts)[2]; int npts, cappts;
	DTri *tris; uint32_t *stamp; int ntris, captris;
	uint32_t pass;
	int last;
} Delaunay;

static void dl_init(Delaunay *dl, const double lo[2], const double hi[2]) {
	memset(dl, 0, sizeof *dl);
	double cx = 0.5 * (lo[0] + hi[0]), cy = 0.5 * (lo[1] + hi[1]);
	double d = fmax(fmax(hi[0] - lo[0], hi[1] - lo[1]), 1.0) * 4.0;
	dl->cappts = 256; dl->pts = xmalloc((size_t)dl->cappts * sizeof *dl->pts);
	dl->pts[0][0] = cx - 2.0 * d; dl->pts[0][1] = cy - d;
	dl->pts[1][0] = cx + 2.0 * d; dl->pts[1][1] = cy - d;
	dl->pts[2][0] = cx;           dl->pts[2][1] = cy + 2.0 * d;
	if (puppet_orient(dl->pts[0], dl->pts[1], dl->pts[2]) < 0.0) {
		double t0 = dl->pts[1][0], t1 = dl->pts[1][1];
		dl->pts[1][0] = dl->pts[2][0]; dl->pts[1][1] = dl->pts[2][1];
		dl->pts[2][0] = t0; dl->pts[2][1] = t1;
	}
	dl->npts = 3;
	dl->captris = 512;
	dl->tris = xmalloc((size_t)dl->captris * sizeof(DTri));
	dl->stamp = xcalloc((size_t)dl->captris, sizeof(uint32_t));
	dl->tris[0] = (DTri){ { 0, 1, 2 }, { D_NONE, D_NONE, D_NONE }, true };
	dl->ntris = 1;
}

static void dl_free(Delaunay *dl) {
	xfree(dl->pts); xfree(dl->tris); xfree(dl->stamp);
}

static int dl_locate(const Delaunay *dl, const double p[2]) {
	int t = (dl->last >= 0 && dl->last < dl->ntris && dl->tris[dl->last].alive) ? dl->last : -1;
	if (t < 0) { for (int i = 0; i < dl->ntris; i++) if (dl->tris[i].alive) { t = i; break; } }
	if (t < 0) return -1;
	for (int step = 0; step < dl->ntris + 3; step++) {
		const DTri *tr = &dl->tris[t];
		int dir = -1;
		for (int k = 0; k < 3; k++) {
			if (puppet_orient(dl->pts[tr->v[(k + 1) % 3]], dl->pts[tr->v[(k + 2) % 3]], p) < 0.0) { dir = k; break; }
		}
		if (dir < 0) return t;
		if (tr->n[dir] == D_NONE) return -1;
		t = tr->n[dir];
	}
	for (int i = 0; i < dl->ntris; i++) {
		const DTri *tr = &dl->tris[i];
		if (!tr->alive) continue;
		if (puppet_orient(dl->pts[tr->v[1]], dl->pts[tr->v[2]], p) >= 0.0 &&
			puppet_orient(dl->pts[tr->v[2]], dl->pts[tr->v[0]], p) >= 0.0 &&
			puppet_orient(dl->pts[tr->v[0]], dl->pts[tr->v[1]], p) >= 0.0) return i;
	}
	return -1;
}

static int dl_insert(Delaunay *dl, const double p[2]) {
	int t0 = dl_locate(dl, p);
	if (t0 < 0) return -1;
	for (int k = 0; k < 3; k++)
		if (dist2(dl->pts[dl->tris[t0].v[k]], p) < 1e-12) return dl->tris[t0].v[k];
	uint32_t pass = ++dl->pass;
	int bcap = 64, nbad = 0;
	int *bad = xmalloc((size_t)bcap * sizeof(int));
	bad[nbad++] = t0;
	dl->stamp[t0] = pass;
	for (int i = 0; i < nbad; i++) {
		int t = bad[i];
		for (int k = 0; k < 3; k++) {
			int nb = dl->tris[t].n[k];
			if (nb == D_NONE || dl->stamp[nb] == pass) continue;
			const DTri *nt = &dl->tris[nb];
			if (puppet_in_circle(dl->pts[nt->v[0]], dl->pts[nt->v[1]], dl->pts[nt->v[2]], p) > 0.0) {
				dl->stamp[nb] = pass;
				if (nbad == bcap) { bcap *= 2; bad = xrealloc(bad, (size_t)bcap * sizeof(int)); }
				bad[nbad++] = nb;
			}
		}
	}
	int (*rim)[3] = xmalloc((size_t)(nbad * 3 + 4) * sizeof *rim);
	int nrim = 0;
	for (int i = 0; i < nbad; i++) {
		DTri tr = dl->tris[bad[i]];
		for (int k = 0; k < 3; k++) {
			int nb = tr.n[k];
			if (nb == D_NONE || dl->stamp[nb] != pass) {
				rim[nrim][0] = tr.v[(k + 1) % 3];
				rim[nrim][1] = tr.v[(k + 2) % 3];
				rim[nrim][2] = nb;
				nrim++;
			}
		}
		dl->tris[bad[i]].alive = false;
	}
	xfree(bad);
	if (dl->npts == dl->cappts) { dl->cappts *= 2; dl->pts = xrealloc(dl->pts, (size_t)dl->cappts * sizeof *dl->pts); }
	int pi = dl->npts++;
	dl->pts[pi][0] = p[0]; dl->pts[pi][1] = p[1];
	int base = dl->ntris;
	if (dl->ntris + nrim > dl->captris) {
		while (dl->ntris + nrim > dl->captris) dl->captris *= 2;
		dl->tris = xrealloc(dl->tris, (size_t)dl->captris * sizeof(DTri));
		dl->stamp = xrealloc(dl->stamp, (size_t)dl->captris * sizeof(uint32_t));
	}
	for (int i = 0; i < nrim; i++) {
		int a = rim[i][0], b = rim[i][1], o = rim[i][2];
		dl->tris[base + i] = (DTri){ { a, b, pi }, { D_NONE, D_NONE, o }, true };
		dl->stamp[base + i] = 0;
		if (o != D_NONE) {
			DTri *ot = &dl->tris[o];
			for (int k = 0; k < 3; k++) {
				int x = ot->v[(k + 1) % 3], y = ot->v[(k + 2) % 3];
				if ((x == b && y == a) || (x == a && y == b)) ot->n[k] = base + i;
			}
		}
	}
	dl->ntris += nrim;
	for (int i = 0; i < nrim; i++) {
		int a = rim[i][0], b = rim[i][1], ab = D_NONE, aa = D_NONE;
		for (int j = 0; j < nrim; j++) {
			if (rim[j][0] == b) ab = base + j;
			if (rim[j][1] == a) aa = base + j;
		}
		dl->tris[base + i].n[0] = ab;
		dl->tris[base + i].n[1] = aa;
	}
	xfree(rim);
	dl->last = base;
	return pi;
}

static uint64_t edge_key(int a, int b) {
	uint32_t lo = (uint32_t)(a < b ? a : b), hi = (uint32_t)(a < b ? b : a);
	return ((uint64_t)lo << 32) | hi;
}

static int cmp_u64(const void *pa, const void *pb) {
	uint64_t a = *(const uint64_t *)pa, b = *(const uint64_t *)pb;
	return a < b ? -1 : (a > b ? 1 : 0);
}

static bool has_edge(const uint64_t *edges, int n, int a, int b) {
	uint64_t k = edge_key(a, b);
	int lo = 0, hi = n - 1;
	while (lo <= hi) {
		int mid = (lo + hi) >> 1;
		if (edges[mid] == k) return true;
		if (edges[mid] < k) lo = mid + 1; else hi = mid - 1;
	}
	return false;
}

/* ---------------- Even-Odd Inside & Band Order ---------------- */

static bool inside_segs(const double (*pts)[2], const int (*segs)[2], int nsegs,
	double y0, double row_h, const int *row_off, const int *row_idx, int nrows, const double p[2]) {
	if (p[1] < y0 || nrows <= 0) return false;
	int r = (int)floor((p[1] - y0) / row_h);
	if (r < 0 || r >= nrows) return false;
	bool odd = false;
	for (int k = row_off[r]; k < row_off[r + 1]; k++) {
		int si = row_idx[k];
		const double *a = pts[segs[si][0]], *b = pts[segs[si][1]];
		if ((a[1] > p[1]) != (b[1] > p[1]) &&
			p[0] < a[0] + (p[1] - a[1]) / (b[1] - a[1]) * (b[0] - a[0])) odd = !odd;
	}
	return odd;
}

static const double (*g_sort_pos)[2];
static const int *g_sort_deg;
static int cmp_start_v(const void *pa, const void *pb) {
	int a = *(const int *)pa, b = *(const int *)pb;
	if (g_sort_pos[a][1] != g_sort_pos[b][1]) return g_sort_pos[a][1] < g_sort_pos[b][1] ? -1 : 1;
	return g_sort_pos[a][0] < g_sort_pos[b][0] ? -1 : (g_sort_pos[a][0] > g_sort_pos[b][0] ? 1 : 0);
}
static int cmp_deg_v(const void *pa, const void *pb) {
	int a = *(const int *)pa, b = *(const int *)pb;
	return g_sort_deg[a] < g_sort_deg[b] ? -1 : (g_sort_deg[a] > g_sort_deg[b] ? 1 : 0);
}

static int *band_order_rcm(const double (*pos)[2], int npts, const int (*tris)[3], int ntris, int *out_n) {
	int *deg = xcalloc((size_t)npts, sizeof(int));
	for (int t = 0; t < ntris; t++)
		for (int k = 0; k < 3; k++) { deg[tris[t][k]] += 2; }
	int *off = xmalloc((size_t)(npts + 1) * sizeof(int));
	off[0] = 0;
	for (int i = 0; i < npts; i++) off[i + 1] = off[i] + deg[i];
	int *adj = xmalloc((size_t)imax(off[npts], 1) * sizeof(int));
	int *cur = xmalloc((size_t)npts * sizeof(int));
	memcpy(cur, off, (size_t)npts * sizeof(int));
	for (int t = 0; t < ntris; t++) {
		for (int k = 0; k < 3; k++) {
			int a = tris[t][k], b = tris[t][(k + 1) % 3];
			adj[cur[a]++] = b; adj[cur[b]++] = a;
		}
	}
	xfree(cur);
	/* Deduplicate adjacency lists */
	for (int i = 0; i < npts; i++) {
		int s = off[i], e = off[i + 1], u = s;
		for (int j = s; j < e; j++) {
			bool dup = false;
			for (int m = s; m < u; m++) if (adj[m] == adj[j]) { dup = true; break; }
			if (!dup) adj[u++] = adj[j];
		}
		deg[i] = u - s;
	}
	int *starts = xmalloc((size_t)npts * sizeof(int));
	int nstarts = 0;
	for (int i = 0; i < npts; i++) if (deg[i] > 0) starts[nstarts++] = i;
	g_sort_pos = pos; g_sort_deg = deg;
	qsort(starts, (size_t)nstarts, sizeof(int), cmp_start_v);
	uint8_t *seen = xcalloc((size_t)npts, 1);
	int *order = xmalloc((size_t)imax(nstarts, 1) * sizeof(int));
	int *nbuf = xmalloc((size_t)imax(npts, 1) * sizeof(int));
	int norder = 0;
	for (int si = 0; si < nstarts; si++) {
		int s = starts[si];
		if (seen[s]) continue;
		seen[s] = 1;
		int qh = norder;
		order[norder++] = s;
		while (qh < norder) {
			int v = order[qh++], nn = 0;
			for (int k = 0; k < deg[v]; k++) {
				int w = adj[off[v] + k];
				if (!seen[w]) nbuf[nn++] = w;
			}
			if (nn > 1) qsort(nbuf, (size_t)nn, sizeof(int), cmp_deg_v);
			for (int k = 0; k < nn; k++) { seen[nbuf[k]] = 1; order[norder++] = nbuf[k]; }
		}
	}
	for (int i = 0; i < norder / 2; i++) {
		int tmp = order[i]; order[i] = order[norder - 1 - i]; order[norder - 1 - i] = tmp;
	}
	xfree(deg); xfree(off); xfree(adj); xfree(starts); xfree(seen); xfree(nbuf);
	*out_n = norder;
	return order;
}

static void recover_outline_edges(Delaunay *dl, int (**segs_p)[2], int *nsegs_p) {
	int (*segs)[2] = *segs_p, nsegs = *nsegs_p;
	int budget = nsegs * 2;
	for (int pass = 0; pass < 8; pass++) {
		int ecnt = 0;
		uint64_t *edges = xmalloc((size_t)(dl->ntris * 3 + 1) * sizeof(uint64_t));
		for (int t = 0; t < dl->ntris; t++) {
			if (!dl->tris[t].alive) continue;
			for (int k = 0; k < 3; k++)
				edges[ecnt++] = edge_key(dl->tris[t].v[k], dl->tris[t].v[(k + 1) % 3]);
		}
		qsort(edges, (size_t)ecnt, sizeof(uint64_t), cmp_u64);
		int (*next)[2] = xmalloc((size_t)(nsegs * 2 + 4) * sizeof *next);
		int nnext = 0;
		bool split = false;
		for (int i = 0; i < nsegs; i++) {
			int a = segs[i][0], b = segs[i][1];
			if (budget == 0 || has_edge(edges, ecnt, a, b)) {
				next[nnext][0] = a; next[nnext][1] = b; nnext++;
				continue;
			}
			double mid[2] = { 0.5 * (dl->pts[a][0] + dl->pts[b][0]), 0.5 * (dl->pts[a][1] + dl->pts[b][1]) };
			int c = dl_insert(dl, mid);
			if (c >= 0 && c != a && c != b) {
				next[nnext][0] = a; next[nnext][1] = c; nnext++;
				next[nnext][0] = c; next[nnext][1] = b; nnext++;
				budget--; split = true;
			} else {
				next[nnext][0] = a; next[nnext][1] = b; nnext++;
			}
		}
		xfree(edges); xfree(segs);
		segs = next; nsegs = nnext;
		if (!split) break;
	}
	*segs_p = segs; *nsegs_p = nsegs;
}

static int (*filter_inside_tris(const Delaunay *dl, const int (*segs)[2], int nsegs, double spacing, int *out_nt))[3] {
	double y0 = 1e300, y1 = -1e300;
	for (int i = 0; i < nsegs; i++) {
		double ya = dl->pts[segs[i][0]][1], yb = dl->pts[segs[i][1]][1];
		if (ya < y0) y0 = ya; if (yb < y0) y0 = yb;
		if (ya > y1) y1 = ya; if (yb > y1) y1 = yb;
	}
	int nrows = (y1 >= y0) ? (int)fmin(fmax(floor((y1 - y0) / spacing), 0.0), 1e5) + 1 : 0;
	int *rcnt = xcalloc((size_t)imax(nrows, 1), sizeof(int));
	for (int i = 0; i < nsegs; i++) {
		double lo = fmin(dl->pts[segs[i][0]][1], dl->pts[segs[i][1]][1]);
		double hi = fmax(dl->pts[segs[i][0]][1], dl->pts[segs[i][1]][1]);
		int r0 = iclamp((int)floor((lo - y0) / spacing), 0, nrows - 1);
		int r1 = iclamp((int)floor((hi - y0) / spacing), 0, nrows - 1);
		for (int r = r0; r <= r1; r++) rcnt[r]++;
	}
	int *roff = xmalloc((size_t)(nrows + 1) * sizeof(int));
	roff[0] = 0;
	for (int r = 0; r < nrows; r++) roff[r + 1] = roff[r] + rcnt[r];
	int *ridx = xmalloc((size_t)imax(roff[nrows], 1) * sizeof(int));
	memset(rcnt, 0, (size_t)imax(nrows, 1) * sizeof(int));
	for (int i = 0; i < nsegs; i++) {
		double lo = fmin(dl->pts[segs[i][0]][1], dl->pts[segs[i][1]][1]);
		double hi = fmax(dl->pts[segs[i][0]][1], dl->pts[segs[i][1]][1]);
		int r0 = iclamp((int)floor((lo - y0) / spacing), 0, nrows - 1);
		int r1 = iclamp((int)floor((hi - y0) / spacing), 0, nrows - 1);
		for (int r = r0; r <= r1; r++) ridx[roff[r] + rcnt[r]++] = i;
	}
	xfree(rcnt);
	int (*tris)[3] = xmalloc((size_t)imax(dl->ntris, 1) * sizeof *tris);
	int nt = 0;
	for (int t = 0; t < dl->ntris; t++) {
		const DTri *tr = &dl->tris[t];
		if (!tr->alive || tr->v[0] < 3 || tr->v[1] < 3 || tr->v[2] < 3) continue;
		const double *a = dl->pts[tr->v[0]], *b = dl->pts[tr->v[1]], *c = dl->pts[tr->v[2]];
		double cen[2] = { (a[0] + b[0] + c[0]) / 3.0, (a[1] + b[1] + c[1]) / 3.0 };
		if (puppet_orient(a, b, c) > 1e-9 && inside_segs(dl->pts, segs, nsegs, y0, spacing, roff, ridx, nrows, cen)) {
			tris[nt][0] = tr->v[0]; tris[nt][1] = tr->v[1]; tris[nt][2] = tr->v[2];
			nt++;
		}
	}
	xfree(roff); xfree(ridx);
	*out_nt = nt;
	return tris;
}

PuppetMesh puppet_build_mesh(const Surface *src, Rect bounds, PuppetDensity density, double expansion) {
	PuppetMesh out = { 0 };
	if (!src || rect_is_empty(bounds)) return out;
	PC_ZONE_BEGIN("puppet.build_mesh", CAT_CPU);
	double e = isfinite(expansion) ? fmin(fmax(expansion, -200.0), 200.0) : 0.0;
	double cells = density == PUPPET_DENSITY_FEWER ? 12.0 : (density == PUPPET_DENSITY_MORE ? 32.0 : 20.0);
	double lng = (double)imax(rect_w(bounds), rect_h(bounds)) + 2.0 * fmax(e, 0.0);
	double spacing = fmax(lng / cells, 2.0);
	out.spacing = spacing;
	Field field = field_new(src, bounds, e);
	int nloops = 0;
	Loop *loops = field_outline(&field, &nloops);
	if (nloops == 0) { xfree(field.sd); xfree(loops); PC_ZONE_END(); return out; }
	double tol = fmax(0.5 * field.g, 0.5);
	Loop *rings = xcalloc((size_t)nloops, sizeof(Loop));
	for (;;) {
		int total = 0;
		for (int i = 0; i < nloops; i++) {
			xfree(rings[i].pts);
			Loop s = simplify_loop(&loops[i], tol);
			rings[i] = densify_loop(&s, spacing);
			xfree(s.pts);
			total += rings[i].n;
		}
		if (total <= MAX_OUTLINE_POINTS || tol > spacing) break;
		tol *= 2.0;
	}
	for (int i = 0; i < nloops; i++) xfree(loops[i].pts);
	xfree(loops);
	double lo[2] = { field.x0, field.y0 };
	double hi[2] = { field.x0 + field.bw * field.g, field.y0 + field.bh * field.g };
	Delaunay dl;
	dl_init(&dl, lo, hi);
	int scap = 256, nsegs = 0;
	int (*segs)[2] = xmalloc((size_t)scap * sizeof *segs);
	for (int r = 0; r < nloops; r++) {
		int *idx = xmalloc((size_t)rings[r].n * sizeof(int)), ni = 0;
		for (int k = 0; k < rings[r].n; k++) {
			int vi = dl_insert(&dl, rings[r].pts[k]);
			if (vi >= 0) idx[ni++] = vi;
		}
		for (int k = 0; k < ni; k++) {
			int a = idx[k], b = idx[(k + 1) % ni];
			if (a != b) {
				if (nsegs == scap) { scap *= 2; segs = xrealloc(segs, (size_t)scap * sizeof *segs); }
				segs[nsegs][0] = a; segs[nsegs][1] = b; nsegs++;
			}
		}
		xfree(idx); xfree(rings[r].pts);
	}
	xfree(rings);
	double rise = spacing * sqrt(3.0) * 0.5;
	int rows = (int)ceil((hi[1] - lo[1]) / rise), cols = (int)ceil((hi[0] - lo[0]) / spacing);
	for (int j = 0; j <= rows; j++) {
		for (int i = 0; i <= cols; i++) {
			double p[2] = { lo[0] + (i + 0.5 * (j & 1)) * spacing, lo[1] + j * rise };
			if (field_value(&field, p) < -0.5 * spacing) dl_insert(&dl, p);
		}
	}
	xfree(field.sd);
	recover_outline_edges(&dl, &segs, &nsegs);
	int nt = 0;
	int (*tris)[3] = filter_inside_tris(&dl, segs, nsegs, spacing, &nt);
	xfree(segs);
	if (nt > 0) {
		int norder = 0;
		int *order = band_order_rcm(dl.pts, dl.npts, tris, nt, &norder);
		int *remap = xmalloc((size_t)dl.npts * sizeof(int));
		for (int i = 0; i < dl.npts; i++) remap[i] = -1;
		out.nverts = norder;
		out.verts = xmalloc((size_t)norder * sizeof *out.verts);
		for (int i = 0; i < norder; i++) {
			remap[order[i]] = i;
			out.verts[i][0] = dl.pts[order[i]][0];
			out.verts[i][1] = dl.pts[order[i]][1];
		}
		out.ntris = nt;
		out.tris = xmalloc((size_t)nt * sizeof *out.tris);
		for (int t = 0; t < nt; t++)
			for (int k = 0; k < 3; k++) out.tris[t][k] = remap[tris[t][k]];
		xfree(order); xfree(remap);
	}
	xfree(tris);
	dl_free(&dl);
	PC_ZONE_END();
	return out;
}
