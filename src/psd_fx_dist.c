/* Sharp edges, the chamfer transform and the chiselled bevel's distance fields (psd_fx_dist.h).
 * Port of photocraft-compose's effects/distance.rs: the chamfer keeps Photoshop's octagonal level
 * sets, the sharp edge pixels place the edge by their coverage so a ramp across an oblique edge
 * stays planar, and the normals are straightened from the line through the neighbouring edge
 * points because the 3x3 gradient tilts them by a degree or two. */
#define PC_MEM_TAG MEM_IO
#include "psd_fx_dist.h"
#include <math.h>

#define FX_EPS (0.5f / 255.0f)
#define FX_INF 1.0e20f
#define EDGE_REACH 0.75f /* half the spacing of edge pixels along an edge */

/* ---- chamfer ---- */

static void chamfer_sweep(float *d, int w, int h) {
	static const struct { int dx, dy; float wt; } F[8] = {
		{ -1, 0, 1.0f }, { -1, -1, 1.41421356f }, { 0, -1, 1.0f }, { 1, -1, 1.41421356f },
		{ -1, -2, 2.23606800f }, { 1, -2, 2.23606800f }, { -2, -1, 2.23606800f }, { 2, -1, 2.23606800f },
	};
	for (int pass = 0; pass < 2; pass++) {
		int sign = pass == 0 ? 1 : -1;
		for (int k = 0; k < h; k++) {
			int y = pass == 0 ? k : h - 1 - k;
			for (int j = 0; j < w; j++) {
				int x = pass == 0 ? j : w - 1 - j;
				size_t i = (size_t)y * w + x;
				float best = d[i];
				for (int f = 0; f < 8; f++) {
					int nx = x + F[f].dx * sign, ny = y + F[f].dy * sign;
					if (nx < 0 || ny < 0 || nx >= w || ny >= h) continue;
					float c = d[(size_t)ny * w + nx] + F[f].wt;
					if (c < best) best = c;
				}
				d[i] = best;
			}
		}
	}
}

typedef struct { const FxMap *s; FxMap *o; const FxMap *cov; bool to_inside; int halo; } BandJob;

static void local_coverage_rows(void *vp, int y0, int y1) {
	const BandJob *j = vp;
	const FxMap *s = j->s;
	float *out = j->o->v;
	for (int y = y0; y < y1; y++)
		for (int x = 0; x < s->w; x++) {
			float a = s->v[(size_t)y * s->w + x];
			if (a <= FX_EPS) { out[(size_t)y * s->w + x] = a; continue; }
			float mx = a;
			for (int dy = -1; dy <= 1; dy++)
				for (int dx = -1; dx <= 1; dx++) { float v = fxmap_at(s, x + dx, y + dy); if (v > mx) mx = v; }
			out[(size_t)y * s->w + x] = mx > 0.0f ? fminf(a / mx, 1.0f) : a;
		}
}

FxMap fxmap_local_coverage(const FxMap *s) {
	FxMap o = fxmap_new(s->w, s->h, 0.0f);
	if (!o.v) return o;
	BandJob j = { s, &o, NULL, false, 0 };
	fx_rows(s->w, s->h, local_coverage_rows, &j);
	return o;
}

/* A distance no longer than halo - 1 comes from a seed at most that many rows away, along a path
 * that stays between the two: the sweep over the band and its halo finds the same one. */
static void chamfer_rows(void *vp, int y0, int y1) {
	const BandJob *j = vp;
	const FxMap *s = j->s;
	int w = s->w, b0 = imax(0, y0 - j->halo), b1 = imin(s->h, y1 + j->halo);
	size_t n = (size_t)w * (size_t)(b1 - b0), off = (size_t)b0 * w;
	float *d = xmalloc(n * sizeof(float)), *o = j->o->v;
	bool any = false;
	for (size_t i = 0; i < n; i++) {
		float a = s->v[off + i];
		if (j->to_inside) d[i] = a <= FX_EPS ? 0.0f : (j->cov->v[off + i] < 1.0f - FX_EPS ? j->cov->v[off + i] : FX_INF);
		else d[i] = a > FX_EPS ? 1.0f - fminf(a, 1.0f) : FX_INF;
		if (d[i] < FX_INF) any = true;
	}
	if (any) chamfer_sweep(d, w, b1 - b0);
	for (size_t i = (size_t)y0 * w; i < (size_t)y1 * w; i++) {
		bool near = j->to_inside ? s->v[i] <= FX_EPS : s->v[i] > FX_EPS;
		o[i] = near ? -0.5f : d[i - off] - 0.5f;
	}
	xfree(d);
}

FxMap fxmap_chamfer(const FxMap *s, bool to_inside, float reach) {
	FxMap cov = { 0 }, o = fxmap_new(s->w, s->h, 0.0f);
	if (!o.v) return o;
	if (to_inside) { cov = fxmap_local_coverage(s); if (!cov.v) { fxmap_free(&o); return o; } }
	BandJob j = { s, &o, &cov, to_inside, reach < (float)s->h ? (int)ceilf(reach) + 3 : s->h };
	if (j.halo > s->h / 16) chamfer_rows(&j, 0, s->h); /* the bands would mostly sweep each other's rows */
	else fx_rows(s->w, s->h, chamfer_rows, &j);
	fxmap_free(&cov);
	return o;
}

/* ---- the exact transform, with the nearest seed pixel (bevel_dist_* needs it) ---- */

static void edt1(const float *f, int n, int *idx, float *out, int *v, float *z) {
	int k = 0;
	v[0] = 0;
	z[0] = -1.0e20f;
	z[1] = 1.0e20f;
	for (int q = 1; q < n; q++) {
		for (;;) {
			int p = v[k];
			float s = ((f[q] + (float)q * (float)q) - (f[p] + (float)p * (float)p)) / (2.0f * (float)q - 2.0f * (float)p);
			if (s <= z[k] && k > 0) { k--; continue; }
			if (s <= z[k]) { v[0] = q; z[0] = -1.0e20f; z[1] = 1.0e20f; }
			else { k++; v[k] = q; z[k] = s; z[k + 1] = 1.0e20f; }
			break;
		}
	}
	k = 0;
	for (int q = 0; q < n; q++) {
		while (z[k + 1] < (float)q) k++;
		float d = (float)(q - v[k]);
		out[q] = d * d + f[v[k]];
		idx[q] = v[k];
	}
}

typedef struct {
	float *line, *out, *z;
	int *v, *idx, *sy;
	int n_cap;
	size_t wh_cap;
} EdtScratch;
static EdtScratch g_edt_scratch[PAR_MAX_THREADS];

/* Squared distance to the nearest seed pixel, and that pixel's index. */
static void edt_nearest(const bool *seed, int w, int h, float *d2, int *near) {
	int n = imax(w, h);
	size_t wh = (size_t)w * (size_t)h;
	int wi = par_worker_index();
	EdtScratch *sc = &g_edt_scratch[wi >= 0 && wi < PAR_MAX_THREADS ? wi : 0];
	if (sc->n_cap < n) {
		xfree(sc->line); xfree(sc->out); xfree(sc->v); xfree(sc->idx); xfree(sc->z);
		sc->line = xmalloc(sizeof(float) * (size_t)n);
		sc->out = xmalloc(sizeof(float) * (size_t)n);
		sc->v = xmalloc(sizeof(int) * (size_t)(n + 2));
		sc->idx = xmalloc(sizeof(int) * (size_t)n);
		sc->z = xmalloc(sizeof(float) * (size_t)(n + 2));
		sc->n_cap = n;
	}
	if (sc->wh_cap < wh) {
		xfree(sc->sy);
		sc->sy = xmalloc(sizeof(int) * wh);
		sc->wh_cap = wh;
	}
	float *line = sc->line, *out = sc->out, *z = sc->z;
	int *v = sc->v, *idx = sc->idx, *sy = sc->sy;
	for (int x = 0; x < w; x++) {
		for (int y = 0; y < h; y++) line[y] = seed[(size_t)y * w + x] ? 0.0f : FX_INF;
		edt1(line, h, idx, out, v, z);
		for (int y = 0; y < h; y++) {
			d2[(size_t)y * w + x] = out[y];
			sy[(size_t)x * h + y] = idx[y];
		}
	}
	for (int y = 0; y < h; y++) {
		memcpy(line, d2 + (size_t)y * w, sizeof(float) * (size_t)w);
		edt1(line, w, idx, out, v, z);
		for (int x = 0; x < w; x++) {
			d2[(size_t)y * w + x] = out[x];
			int nc = idx[x];
			near[(size_t)y * w + x] = sy[(size_t)nc * h + y] * w + nc;
		}
	}
}

/* ---- sharp edges ---- */

/* Signed distance from a pixel centre of coverage `a` to the straight edge crossing it. A unit
 * pixel cut by an edge at distance r is covered `1/2 - r/u` while the edge crosses two opposite
 * sides and `((u + v)/2 - r)^2 / (2uv)` once it only cuts a corner, u >= v being the normal's
 * components; inverting that places the edge at any angle. */
static float edge_offset(float nx, float ny, float a) {
	if (!isfinite(a)) return 0.0f;
	float u = fmaxf(fabsf(nx), fabsf(ny)), v = fminf(fabsf(nx), fabsf(ny));
	bool inside = a > 0.5f;
	float c = fclamp(inside ? 1.0f - a : a, 0.0f, 0.5f);
	float corner = u > 0.0f ? v / (2.0f * u) : 0.0f;
	float r = c >= corner ? (0.5f - c) * u : 0.5f * (u + v) - sqrtf(2.0f * u * v * c);
	return inside ? r : -r;
}

static int sharp_k(const FxSharp *e, int x, int y) {
	if (x < 0 || y < 0 || x >= e->w || y >= e->h) return -1;
	uint32_t s = e->slot[(size_t)y * e->w + x];
	return s ? (int)s - 1 : -1;
}

/* Distance to one edge from the pixel `(dx, dy)` away, positive on the side asked for: the
 * perpendicular's distance where it lands within EDGE_REACH, the end of that stretch beyond. */
static bool edge_dist(float nx, float ny, float off, float dx, float dy, bool inside, float *out) {
	if (nx == 0.0f && ny == 0.0f) return false;
	float signed_d = off + dx * nx + dy * ny;
	float across = inside ? signed_d : -signed_d;
	if (!(across > 0.0f)) return false;
	float along = fmaxf(fabsf(dx * -ny + dy * nx) - EDGE_REACH, 0.0f);
	*out = sqrtf(across * across + along * along);
	return true;
}

/* The smallest distance of the edge pixels around the foot of the perpendicular: the nearest pixel
 * by its centre can sit a few pixels along the edge, and its distance then ripples along it. */
static bool edge_distance(const FxSharp *e, int k, float px, float py, bool inside, float *out) {
	float qx = (float)e->px[k], qy = (float)e->py[k];
	if (!edge_dist(e->nx[k], e->ny[k], e->off[k], px - qx, py - qy, inside, out)) return false;
	float best = *out;
	float sd = e->off[k] + (px - qx) * e->nx[k] + (py - qy) * e->ny[k];
	int fx = (int)roundf(px - sd * e->nx[k]), fy = (int)roundf(py - sd * e->ny[k]);
	for (int sy = fy - 2; sy <= fy + 2; sy++)
		for (int sx = fx - 2; sx <= fx + 2; sx++) {
			int kk = sharp_k(e, sx, sy);
			float d;
			if (kk < 0) continue;
			if (edge_dist(e->nx[kk], e->ny[kk], e->off[kk], px - (float)sx, py - (float)sy, inside, &d) && d < best) best = d;
		}
	*out = best;
	return true;
}

/* The 3x3 gradient gives an edge's direction to a degree or two, systematically, which tilts every
 * distance the same way and shows as a ripple; the line through the neighbouring edge points gives
 * it to a fraction of one, where they lie on a line (not at corners or tight curves). */
static void refine_normals(FxSharp *e, const float *cov) {
	int n = e->n;
	if (n <= 0) return;
	float *off0 = xmalloc(sizeof(float) * (size_t)n), *nx0 = xmalloc(sizeof(float) * (size_t)n);
	float *ny0 = xmalloc(sizeof(float) * (size_t)n), *pt = xmalloc(sizeof(float) * 2 * (size_t)n);
	memcpy(off0, e->off, sizeof(float) * (size_t)n);
	memcpy(nx0, e->nx, sizeof(float) * (size_t)n);
	memcpy(ny0, e->ny, sizeof(float) * (size_t)n);
	for (int k = 0; k < n; k++) {
		pt[k * 2] = (float)e->px[k] - off0[k] * nx0[k];
		pt[k * 2 + 1] = (float)e->py[k] - off0[k] * ny0[k];
	}
	int *nb = xmalloc(sizeof(int) * (size_t)n);
	for (int k = 0; k < n; k++) {
		int x = (int)e->px[k], y = (int)e->py[k], m = 0;
		float sum[2] = { 0.0f, 0.0f };
		for (int dy = -3; dy <= 3; dy++)
			for (int dx = -3; dx <= 3; dx++) {
				int kk;
				if (dx * dx + dy * dy > 9) continue;
				kk = sharp_k(e, x + dx, y + dy);
				if (kk < 0) continue;
				if (nx0[kk] * nx0[k] + ny0[kk] * ny0[k] <= 0.9f) continue;
				nb[m++] = kk;
				sum[0] += pt[kk * 2];
				sum[1] += pt[kk * 2 + 1];
			}
		if (m < 3) continue;
		float mean[2] = { sum[0] / (float)m, sum[1] / (float)m }, sxx = 0.0f, sxy = 0.0f, syy = 0.0f;
		for (int j = 0; j < m; j++) {
			float dx = pt[nb[j] * 2] - mean[0], dy = pt[nb[j] * 2 + 1] - mean[1];
			sxx += dx * dx;
			sxy += dx * dy;
			syy += dy * dy;
		}
		float half = 0.5f * (sxx + syy), root = sqrtf(0.25f * (sxx - syy) * (sxx - syy) + sxy * sxy);
		float along = sqrtf(fmaxf((half + root) / (float)m, 0.0f)), across = sqrtf(fmaxf((half - root) / (float)m, 0.0f));
		if (!(along > 0.7f && across < 0.1f)) continue;
		float ang = 0.5f * atan2f(2.0f * sxy, sxx - syy), nx = -sinf(ang), ny = cosf(ang);
		if (nx * nx0[k] + ny * ny0[k] < 0.0f) { nx = -nx; ny = -ny; }
		e->nx[k] = nx;
		e->ny[k] = ny;
		e->off[k] = edge_offset(nx, ny, cov[k]);
	}
	xfree(nb);
	xfree(off0);
	xfree(nx0);
	xfree(ny0);
	xfree(pt);
}

FxSharp fxsharp_find(const FxMap *s) {
	FxSharp e;
	memset(&e, 0, sizeof e);
	e.w = s->w;
	e.h = s->h;
	if (s->w <= 0 || s->h <= 0) return e;
	size_t n = (size_t)s->w * (size_t)s->h;
	e.slot = pc_calloc(n, sizeof(uint32_t), MEM_IO);
	e.px = pc_calloc(n, sizeof(uint32_t), MEM_IO);
	e.py = pc_calloc(n, sizeof(uint32_t), MEM_IO);
	e.cov = pc_calloc(n, sizeof(float), MEM_IO);
	e.off = pc_calloc(n, sizeof(float), MEM_IO);
	e.nx = pc_calloc(n, sizeof(float), MEM_IO);
	e.ny = pc_calloc(n, sizeof(float), MEM_IO);
	if (!e.slot || !e.px || !e.py || !e.cov || !e.off || !e.nx || !e.ny) { fxsharp_free(&e); return e; }
	FxMap cov = fxmap_local_coverage(s);
	for (int y = 0; y < s->h; y++)
		for (int x = 0; x < s->w; x++) {
			size_t i = (size_t)y * s->w + x;
			float a = s->v[i];
			if (a <= FX_EPS) continue;
			bool open = false;
			for (int dy = -1; dy <= 1 && !open; dy++)
				for (int dx = -1; dx <= 1; dx++) {
					int nx = x + dx, ny = y + dy;
					if (dx == 0 && dy == 0) continue;
					if (nx < 0 || ny < 0 || nx >= s->w || ny >= s->h) continue;
					if (s->v[(size_t)ny * s->w + nx] <= FX_EPS) { open = true; break; }
				}
			if (!open) continue;
			float c = cov.v ? cov.v[i] : 1.0f;
			if (c >= 1.0f - FX_EPS) continue;
			bool empty = false, full = false;
			for (int dy = -1; dy <= 1; dy++)
				for (int dx = -1; dx <= 1; dx++) {
					int nx = x + dx, ny = y + dy;
					if ((dx == 0 && dy == 0) || nx < 0 || ny < 0 || nx >= s->w || ny >= s->h) continue;
					empty |= s->v[(size_t)ny * s->w + nx] <= FX_EPS;
					full |= fxmap_at(&cov, nx, ny) >= 1.0f - FX_EPS;
				}
			if (!(empty && full)) continue;
			float at[3][3];
			for (int dy = -1; dy <= 1; dy++)
				for (int dx = -1; dx <= 1; dx++)
					at[dy + 1][dx + 1] = fxmap_at(&cov, imin(imax(x + dx, 0), s->w - 1), imin(imax(y + dy, 0), s->h - 1));
			float gx = (at[0][2] + 2.0f * at[1][2] + at[2][2]) - (at[0][0] + 2.0f * at[1][0] + at[2][0]);
			float gy = (at[2][0] + 2.0f * at[2][1] + at[2][2]) - (at[0][0] + 2.0f * at[0][1] + at[0][2]);
			float len = sqrtf(gx * gx + gy * gy), nx = 0.0f, ny = 0.0f;
			if (isfinite(len) && len > 1e-6f) { nx = gx / len; ny = gy / len; }
			int k = e.n++;
			e.px[k] = (uint32_t)x;
			e.py[k] = (uint32_t)y;
			e.cov[k] = c;
			e.nx[k] = nx;
			e.ny[k] = ny;
			e.off[k] = edge_offset(nx == 0.0f && ny == 0.0f ? 1.0f : nx, ny, c);
			e.slot[i] = (uint32_t)k + 1;
		}
	refine_normals(&e, e.cov);
	fxmap_free(&cov);
	return e;
}

void fxsharp_free(FxSharp *e) {
	if (!e) return;
	xfree(e->slot);
	xfree(e->px);
	xfree(e->py);
	xfree(e->cov);
	xfree(e->off);
	xfree(e->nx);
	xfree(e->ny);
	memset(e, 0, sizeof *e);
}

FxMap fxmap_dist_exact(const FxMap *s, bool to_inside) {
	int w = s->w, h = s->h;
	size_t n = (size_t)w * (size_t)h;
	FxMap o = fxmap_new(w, h, 0.0f);
	bool *seed = xmalloc(n * sizeof(bool));
	float *d2 = xmalloc(n * sizeof(float));
	int *near = xmalloc(n * sizeof(int));
	if (!o.v) { xfree(seed); xfree(d2); xfree(near); return o; }
	for (size_t i = 0; i < n; i++) seed[i] = to_inside ? s->v[i] > FX_EPS : s->v[i] <= FX_EPS;
	edt_nearest(seed, w, h, d2, near);
	for (int y = 0; y < h; y++)
		for (int x = 0; x < w; x++) {
			size_t i = (size_t)y * w + x;
			if (seed[i]) { o.v[i] = -0.5f; continue; }
			if (!to_inside) { o.v[i] = sqrtf(d2[i]) - 0.5f; continue; }
			int qx = near[i] % w, qy = near[i] / w;
			float best = sqrtf(d2[i]) + (1.0f - fminf(s->v[near[i]], 1.0f));
			for (int dy = -1; dy <= 1; dy++)
				for (int dx = -1; dx <= 1; dx++) {
					int nx = qx + dx, ny = qy + dy;
					if (nx < 0 || ny < 0 || nx >= w || ny >= h) continue;
					size_t ni = (size_t)ny * w + nx;
					if (!seed[ni]) continue;
					float dd = hypotf((float)(x - nx), (float)(y - ny)) + (1.0f - fminf(s->v[ni], 1.0f));
					if (dd < best) best = dd;
				}
			o.v[i] = best - 0.5f;
		}
	xfree(seed);
	xfree(d2);
	xfree(near);
	return o;
}

FxMap fxmap_bevel_dist(const FxMap *s, const FxSharp *e, bool to_inside, float reach) {
	int w = s->w, h = s->h;
	size_t n = (size_t)w * (size_t)h;
	FxMap o = fxmap_new(w, h, 0.0f);
	bool *seed = xmalloc(n * sizeof(bool));
	float *d2 = xmalloc(n * sizeof(float));
	int *near = xmalloc(n * sizeof(int));
	if (!o.v) { xfree(seed); xfree(d2); xfree(near); return o; }
	for (size_t i = 0; i < n; i++) seed[i] = to_inside ? s->v[i] <= FX_EPS : s->v[i] > FX_EPS;
	edt_nearest(seed, w, h, d2, near);
	bool refine = e && e->n > 0;
	for (int y = 0; y < h; y++)
		for (int x = 0; x < w; x++) {
			size_t i = (size_t)y * w + x;
			float dist = sqrtf(d2[i]);
			int k = refine ? sharp_k(e, x, y) : -1;
			if (to_inside) {
				if (seed[i]) { o.v[i] = -0.5f; continue; }
				if (k >= 0) { o.v[i] = e->off[k]; continue; }
				float plain = dist - 0.5f, best;
				if (!refine || dist > reach + 2.0f) { o.v[i] = plain; continue; }
				/* The sharp pixel next to the nearest empty one that is nearest to this pixel. */
				int qx = near[i] % w, qy = near[i] / w, pick = -1;
				float pickd = 1.0e30f;
				for (int dy = -1; dy <= 1; dy++)
					for (int dx = -1; dx <= 1; dx++) {
						int kk = sharp_k(e, qx + dx, qy + dy);
						float dd;
						if (kk < 0) continue;
						dd = (float)((qx + dx - x) * (qx + dx - x) + (qy + dy - y) * (qy + dy - y));
						if (dd < pickd) { pickd = dd; pick = kk; }
					}
				o.v[i] = (pick >= 0 && edge_distance(e, pick, (float)x, (float)y, true, &best)) ? fminf(best, plain) : plain;
			} else {
				if (k >= 0) { o.v[i] = -e->off[k]; continue; }
				if (seed[i]) { o.v[i] = -0.5f; continue; }
				int q = near[i], qx = q % w, qy = q / w, kq = refine ? sharp_k(e, qx, qy) : -1;
				if (kq < 0) { o.v[i] = dist - (fminf(s->v[q], 1.0f) - 0.5f); continue; }
				float m, dd = (float)x - (float)qx, ee = (float)y - (float)qy;
				bool has = dist <= reach + 2.0f ? edge_distance(e, kq, (float)x, (float)y, false, &m)
																				 : edge_dist(e->nx[kq], e->ny[kq], e->off[kq], dd, ee, false, &m);
				o.v[i] = has ? m : dist - e->off[kq];
			}
		}
	xfree(seed);
	xfree(d2);
	xfree(near);
	return o;
}
