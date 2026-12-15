/* Free Transform projective warps (port of photocraft-algo transform.rs, EN9). */
#define PC_MEM_TAG MEM_SCRATCH
#include "ops.h"
#include "job.h"
#include "plat.h"
#include "trace/trace.h"
#if defined(__SSE2__) || defined(_M_X64) || defined(_M_AMD64)
#include <emmintrin.h>
#define OPS_TF_SSE2 1
#endif

#define WARP_REACH (1 << 20)
#define MIN_FORESHORTENING 0.005
#define MAX_ESTIMATE_RATIO 4.0
#define MAX_ASPECT_SWING 0.1

Homography homography_identity(void) {
	Homography h = {{ 1, 0, 0, 0, 1, 0, 0, 0, 1 }};
	return h;
}

bool homography_is_identity(const Homography *h) {
	const double *m = h->m;
	if (fabs(m[8]) < 1e-12) return false;
	double w = m[8];
	return fabs(m[0] / w - 1.0) < 1e-9 && fabs(m[4] / w - 1.0) < 1e-9
	    && fabs(m[1] / w) < 1e-9 && fabs(m[2] / w) < 1e-9
	    && fabs(m[3] / w) < 1e-9 && fabs(m[5] / w) < 1e-9
	    && fabs(m[6] / w) < 1e-9 && fabs(m[7] / w) < 1e-9;
}

void homography_apply(const Homography *h, double x, double y, double *ox, double *oy) {
	const double *m = h->m;
	double w = m[6] * x + m[7] * y + m[8];
	*ox = (m[0] * x + m[1] * y + m[2]) / w;
	*oy = (m[3] * x + m[4] * y + m[5]) / w;
}

double homography_w(const Homography *h, double x, double y) {
	return h->m[6] * x + h->m[7] * y + h->m[8];
}

static double front_side(const Homography *h, double x0, double y0, double x1, double y1) {
	double cx[4] = { x0, x1, x1, x0 }, cy[4] = { y0, y0, y1, y1 };
	int ahead = 0;
	for (int i = 0; i < 4; i++) if (homography_w(h, cx[i], cy[i]) > 0.0) ahead++;
	if (ahead >= 3) return 1.0;
	if (ahead <= 1) return -1.0;
	return homography_w(h, (x0 + x1) * 0.5, (y0 + y1) * 0.5) >= 0.0 ? 1.0 : -1.0;
}

Homography homography_mul(const Homography *a, const Homography *b) {
	Homography r = { 0 };
	for (int i = 0; i < 3; i++)
		for (int j = 0; j < 3; j++)
			for (int k = 0; k < 3; k++)
				r.m[i * 3 + j] += a->m[i * 3 + k] * b->m[k * 3 + j];
	return r;
}

bool homography_inverse(const Homography *h, Homography *out) {
	const double *m = h->m;
	double c[9] = {
		m[4] * m[8] - m[5] * m[7], m[2] * m[7] - m[1] * m[8], m[1] * m[5] - m[2] * m[4],
		m[5] * m[6] - m[3] * m[8], m[0] * m[8] - m[2] * m[6], m[2] * m[3] - m[0] * m[5],
		m[3] * m[7] - m[4] * m[6], m[1] * m[6] - m[0] * m[7], m[0] * m[4] - m[1] * m[3],
	};
	double det = m[0] * c[0] + m[1] * c[3] + m[2] * c[6];
	if (fabs(det) < 1e-12) return false;
	for (int i = 0; i < 9; i++) out->m[i] = c[i] / det;
	return true;
}

static bool square_to_quad(const double q[4][2], Homography *out) {
	double x0 = q[0][0], y0 = q[0][1], x1 = q[1][0], y1 = q[1][1];
	double x2 = q[2][0], y2 = q[2][1], x3 = q[3][0], y3 = q[3][1];
	double sx = x0 - x1 + x2 - x3, sy = y0 - y1 + y2 - y3;
	if (fabs(sx) < 1e-12 && fabs(sy) < 1e-12) {
		*out = (Homography){{ x1 - x0, x3 - x0, x0, y1 - y0, y3 - y0, y0, 0.0, 0.0, 1.0 }};
		return true;
	}
	double dx1 = x1 - x2, dx2 = x3 - x2, dy1 = y1 - y2, dy2 = y3 - y2;
	double den = dx1 * dy2 - dx2 * dy1;
	if (fabs(den) < 1e-12) return false;
	double g = (sx * dy2 - dx2 * sy) / den, h = (dx1 * sy - sx * dy1) / den;
	*out = (Homography){{
		x1 - x0 + g * x1, x3 - x0 + h * x3, x0,
		y1 - y0 + g * y1, y3 - y0 + h * y3, y0,
		g, h, 1.0
	}};
	return true;
}

bool homography_rect_to_quad(const double r[4], const double quad[4][2], Homography *out) {
	double w = r[2] - r[0], h = r[3] - r[1];
	if (w <= 0.0 || h <= 0.0) return false;
	Homography sq;
	if (!square_to_quad(quad, &sq)) return false;
	Homography to_unit = {{ 1.0 / w, 0.0, -r[0] / w, 0.0, 1.0 / h, -r[1] / h, 0.0, 0.0, 1.0 }};
	*out = homography_mul(&sq, &to_unit);
	return true;
}

bool homography_quad_to_rect(const double quad[4][2], double w, double h, Homography *out) {
	if (!warp_convex_quad_any_winding(quad) || !isfinite(w) || !isfinite(h) || w <= 0.0 || h <= 0.0) return false;
	double r[4] = { 0.0, 0.0, w, h };
	Homography fw;
	if (!homography_rect_to_quad(r, quad, &fw)) return false;
	return homography_inverse(&fw, out);
}

double homography_local_scale(const Homography *h, double x, double y) {
	double ax, ay, bx, by, cx, cy, dx, dy;
	homography_apply(h, x - 0.5, y, &ax, &ay);
	homography_apply(h, x + 0.5, y, &bx, &by);
	homography_apply(h, x, y - 0.5, &cx, &cy);
	homography_apply(h, x, y + 0.5, &dx, &dy);
	return sqrt(fabs((bx - ax) * (dy - cy) - (by - ay) * (dx - cx)));
}

bool warp_convex_quad(const double q[4][2]) {
	for (int i = 0; i < 4; i++)
		if (!isfinite(q[i][0]) || !isfinite(q[i][1])) return false;
	double area2 = 0.0;
	for (int i = 0; i < 4; i++) {
		const double *a = q[i], *b = q[(i + 1) % 4], *c = q[(i + 2) % 4];
		double e1x = b[0] - a[0], e1y = b[1] - a[1];
		double e2x = c[0] - b[0], e2y = c[1] - b[1];
		double cross = e1x * e2y - e1y * e2x;
		if (isnan(cross) || cross <= 1e-3 * hypot(e1x, e1y) * hypot(e2x, e2y)) return false;
		area2 += a[0] * b[1] - b[0] * a[1];
	}
	return isfinite(area2) && area2 >= 2.0;
}

bool warp_convex_quad_any_winding(const double q[4][2]) {
	double flipped[4][2] = { { q[0][0], q[0][1] }, { q[3][0], q[3][1] }, { q[2][0], q[2][1] }, { q[1][0], q[1][1] } };
	return warp_convex_quad(q) || warp_convex_quad(flipped);
}

void warp_quad_size(const double q[4][2], double *ow, double *oh) {
	double top = hypot(q[1][0] - q[0][0], q[1][1] - q[0][1]);
	double bot = hypot(q[2][0] - q[3][0], q[2][1] - q[3][1]);
	double lft = hypot(q[3][0] - q[0][0], q[3][1] - q[0][1]);
	double rgt = hypot(q[2][0] - q[1][0], q[2][1] - q[1][1]);
	*ow = (top + bot) * 0.5;
	*oh = (lft + rgt) * 0.5;
}

static bool perspective_estimate(const double q[4][2], double cx, double cy, double *ow, double *oa) {
	double r[4] = { 0.0, 0.0, 1.0, 1.0 };
	Homography hm;
	if (!homography_rect_to_quad(r, q, &hm)) return false;
	double a = hm.m[0], b = hm.m[1], d = hm.m[3], e = hm.m[4], g = hm.m[6], h = hm.m[7];
	if (fmin(fabs(g), fabs(h)) < MIN_FORESHORTENING) return false;
	double ux = a - g * cx, uy = d - g * cy, vx = b - h * cx, vy = e - h * cy;
	double focal2 = -(ux * vx + uy * vy) / (g * h);
	if (!isfinite(focal2) || focal2 <= 0.0) return false;
	double focal = sqrt(focal2);
	double aspect = hypot(hypot(ux, uy), g * focal) / hypot(hypot(vx, vy), h * focal);
	static const double st[4][2] = { {0, 0}, {1, 0}, {1, 1}, {0, 1} };
	double w = 0.0;
	for (int i = 0; i < 4; i++) {
		double sc = hypot(a - q[i][0] * g, d - q[i][1] * g) / (1.0 + g * st[i][0] + h * st[i][1]);
		if (sc > w) w = sc;
	}
	*ow = w; *oa = aspect;
	return true;
}

void warp_quad_free_size(const double q[4][2], double cx, double cy, double *ow, double *oh) {
	double ew = fmax(hypot(q[1][0] - q[0][0], q[1][1] - q[0][1]), hypot(q[2][0] - q[3][0], q[2][1] - q[3][1]));
	double eh = fmax(hypot(q[3][0] - q[0][0], q[3][1] - q[0][1]), hypot(q[2][0] - q[1][0], q[2][1] - q[1][1]));
	double width = 0.0, aspect = 1.0;
	bool ok = perspective_estimate(q, cx, cy, &width, &aspect);
	for (int c = 0; ok && c < 4; c++) {
		for (int ax = 0; ok && ax < 2; ax++) {
			for (int step = -1; ok && step <= 1; step += 2) {
				double nudged[4][2];
				memcpy(nudged, q, sizeof nudged);
				nudged[c][ax] += (double)step;
				double w2, a2;
				if (!perspective_estimate(nudged, cx, cy, &w2, &a2) || fabs(a2 / aspect - 1.0) > MAX_ASPECT_SWING) ok = false;
			}
		}
	}
	double h = ok ? width / aspect : 0.0;
	if (ok && isfinite(width) && isfinite(h)
	    && width >= ew / MAX_ESTIMATE_RATIO && width <= ew * MAX_ESTIMATE_RATIO
	    && h >= eh / MAX_ESTIMATE_RATIO && h <= eh * MAX_ESTIMATE_RATIO) {
		*ow = width; *oh = h;
	} else {
		*ow = ew; *oh = eh;
	}
}

static bool corner_bounds(const double corners[4][2], Rect *out) {
	double lim = (double)WARP_REACH;
	double x0 = 1e30, y0 = 1e30, x1 = -1e30, y1 = -1e30;
	for (int i = 0; i < 4; i++) {
		if (!isfinite(corners[i][0]) || !isfinite(corners[i][1])) return false;
		if (corners[i][0] < x0) x0 = corners[i][0];
		if (corners[i][1] < y0) y0 = corners[i][1];
		if (corners[i][0] > x1) x1 = corners[i][0];
		if (corners[i][1] > y1) y1 = corners[i][1];
	}
	int bx0 = (int)fmax(floor(x0), -lim) - 1, by0 = (int)fmax(floor(y0), -lim) - 1;
	int bx1 = (int)fmin(ceil(x1), lim) + 1, by1 = (int)fmin(ceil(y1), lim) + 1;
	*out = rect_make(bx0, by0, bx1, by1);
	return true;
}

static bool compute_warp_corners(Rect r, const Homography *h, double corners[4][2]) {
	Homography inv;
	if (rect_is_empty(r) || !homography_inverse(h, &inv)) return false;
	int xs[4] = { r.x0, r.x1, r.x1, r.x0 }, ys[4] = { r.y0, r.y0, r.y1, r.y1 };
	for (int i = 0; i < 4; i++) homography_apply(h, (double)xs[i], (double)ys[i], &corners[i][0], &corners[i][1]);
	return true;
}

bool warp_output_bounds(Rect src_rect, const Homography *h, Rect *out) {
	double corners[4][2];
	return compute_warp_corners(src_rect, h, corners) && corner_bounds(corners, out);
}

bool warp_output_clipped(Rect src_rect, const Homography *h) {
	double corners[4][2];
	if (!compute_warp_corners(src_rect, h, corners)) return false;
	double lim = (double)WARP_REACH;
	for (int i = 0; i < 4; i++) {
		double x = corners[i][0], y = corners[i][1];
		if (!isfinite(x) || !isfinite(y) || floor(x) < -lim || ceil(x) > lim || floor(y) < -lim || ceil(y) > lim)
			return true;
	}
	return false;
}

static void bicubic_weights(double t, double w[4]) {
	const double A = -0.75;
	double x0 = 1.0 + t, x1 = t, x2 = 1.0 - t, x3 = 2.0 - t;
	w[0] = A * (x0 * x0 * x0 - 5.0 * x0 * x0 + 8.0 * x0 - 4.0);
	w[1] = (A + 2.0) * x1 * x1 * x1 - (A + 3.0) * x1 * x1 + 1.0;
	w[2] = (A + 2.0) * x2 * x2 * x2 - (A + 3.0) * x2 * x2 + 1.0;
	w[3] = A * (x3 * x3 * x3 - 5.0 * x3 * x3 + 8.0 * x3 - 4.0);
}

static __declspec(thread) Interrupt t_ops_intr;
void ops_set_interrupt(Interrupt it) { t_ops_intr = it; }
Interrupt ops_get_interrupt(void) { return t_ops_intr; }

typedef struct { Rect r, cb; float *buf; Tile *tile; } WarpTileOut;

typedef struct {
	const Surface *src;
	Rect src_rect;
	Homography inv;
	InterpMode interp;
	bool has_side, has_front, crop_bilinear;
	double side, w_lo, front;
	int n, a, b0;
	const Rect *tiles;
	WarpTileOut *out;
	Interrupt intr;
} WarpJob;

static int clip_tile_poly(const Homography *inv, Rect t, double s, double w_lo, double fp[6][2]) {
	double tc[4][2] = { {t.x0, t.y0}, {t.x1, t.y0}, {t.x1, t.y1}, {t.x0, t.y1} };
	double d[4];
	for (int i = 0; i < 4; i++) d[i] = s * homography_w(inv, tc[i][0], tc[i][1]) - w_lo;
	int np = 0;
	for (int i = 0; i < 4; i++) {
		int j = (i + 1) & 3;
		if (d[i] >= 0.0) { fp[np][0] = tc[i][0]; fp[np][1] = tc[i][1]; np++; }
		if ((d[i] >= 0.0) != (d[j] >= 0.0)) {
			double k = d[i] / (d[i] - d[j]);
			fp[np][0] = tc[i][0] + (tc[j][0] - tc[i][0]) * k;
			fp[np][1] = tc[i][1] + (tc[j][1] - tc[i][1]) * k;
			np++;
		}
	}
	return np;
}

static Rect warp_tile_footprint(const WarpJob *j, Rect t) {
	Rect foot = j->src_rect;
	if (j->has_side) {
		double poly[6][2];
		int np = clip_tile_poly(&j->inv, t, j->side, j->w_lo, poly);
		if (np == 0) return rect_make(0, 0, 0, 0);
		double x0 = 1e30, y0 = 1e30, x1 = -1e30, y1 = -1e30;
		for (int i = 0; i < np; i++) {
			double u, v;
			homography_apply(&j->inv, poly[i][0], poly[i][1], &u, &v);
			if (u < x0) x0 = u; if (v < y0) y0 = v;
			if (u > x1) x1 = u; if (v > y1) y1 = v;
		}
		return rect_isect(rect_make((int)floor(x0) - 3, (int)floor(y0) - 3, (int)ceil(x1) + 3, (int)ceil(y1) + 3), j->src_rect);
	}
	double wc[4] = {
		homography_w(&j->inv, t.x0, t.y0), homography_w(&j->inv, t.x1, t.y0),
		homography_w(&j->inv, t.x1, t.y1), homography_w(&j->inv, t.x0, t.y1)
	};
	bool any_le = false, any_ge = false;
	for (int i = 0; i < 4; i++) { if (wc[i] <= 0.0) any_le = true; if (wc[i] >= 0.0) any_ge = true; }
	if (!(any_le && any_ge)) {
		double x0 = 1e30, y0 = 1e30, x1 = -1e30, y1 = -1e30;
		int xs[4] = { t.x0, t.x1, t.x1, t.x0 }, ys[4] = { t.y0, t.y0, t.y1, t.y1 };
		for (int i = 0; i < 4; i++) {
			double u, v;
			homography_apply(&j->inv, (double)xs[i], (double)ys[i], &u, &v);
			if (u < x0) x0 = u; if (v < y0) y0 = v;
			if (u > x1) x1 = u; if (v > y1) y1 = v;
		}
		foot = rect_isect(rect_make((int)floor(x0) - 3, (int)floor(y0) - 3, (int)ceil(x1) + 3, (int)ceil(y1) + 3), j->src_rect);
	}
	return foot;
}

static void warp_sample_direct(const WarpJob *j, Rect foot, const float *px, int fw, double u, double v,
	double foot_u, double foot_v, double acc[MAX_CHANNELS]) {
	int n = j->n;
	if (j->interp == INTERP_NEAREST) {
		int ix = (int)floor(u + 0.5), iy = (int)floor(v + 0.5);
		if (ix >= foot.x0 && iy >= foot.y0 && ix < foot.x1 && iy < foot.y1) {
			const float *sp = px + ((size_t)(iy - foot.y0) * fw + (ix - foot.x0)) * n;
			for (int c = 0; c < n; c++) acc[c] = sp[c];
		}
		return;
	}
	if (j->interp == INTERP_BILINEAR) {
		int ix = (int)floor(u), iy = (int)floor(v);
		double fx = u - ix, fy = v - iy;
		for (int dy = 0; dy <= 1; dy++) {
			double wy = dy == 0 ? 1.0 - fy : fy;
			int cy = iclamp(iy + dy, j->src_rect.y0, j->src_rect.y1 - 1);
			if (cy < foot.y0 || cy >= foot.y1) continue;
			for (int dx = 0; dx <= 1; dx++) {
				int cx = iclamp(ix + dx, j->src_rect.x0, j->src_rect.x1 - 1);
				if (cx < foot.x0 || cx >= foot.x1) continue;
				double k = (dx == 0 ? 1.0 - fx : fx) * wy;
				const float *sp = px + ((size_t)(cy - foot.y0) * fw + (cx - foot.x0)) * n;
				for (int c = 0; c < n; c++) acc[c] += sp[c] * k;
			}
		}
	} else {
		int ix = (int)floor(u), iy = (int)floor(v);
		double wx[4], wy[4];
		bicubic_weights(u - ix, wx); bicubic_weights(v - iy, wy);
		for (int jj = 0; jj < 4; jj++) {
			int cy = iclamp(iy - 1 + jj, j->src_rect.y0, j->src_rect.y1 - 1);
			if (cy < foot.y0 || cy >= foot.y1) continue;
			for (int ii = 0; ii < 4; ii++) {
				int cx = iclamp(ix - 1 + ii, j->src_rect.x0, j->src_rect.x1 - 1);
				if (cx < foot.x0 || cx >= foot.x1) continue;
				double k = wx[ii] * wy[jj];
				const float *sp = px + ((size_t)(cy - foot.y0) * fw + (cx - foot.x0)) * n;
				for (int c = 0; c < n; c++) acc[c] += sp[c] * k;
			}
		}
	}
	double uc = u + 0.5, vc = v + 0.5;
	double cu = fmin(uc - j->src_rect.x0, j->src_rect.x1 - uc) / foot_u + 0.5;
	double cv = fmin(vc - j->src_rect.y0, j->src_rect.y1 - vc) / foot_v + 0.5;
	cu = cu < 0.0 ? 0.0 : cu > 1.0 ? 1.0 : cu;
	cv = cv < 0.0 ? 0.0 : cv > 1.0 ? 1.0 : cv;
	for (int c = 0; c < n; c++) acc[c] *= cu * cv;
}

#ifdef OPS_TF_SSE2
static inline int fast_floor_d(double x) { int i = (int)x; return i - (x < (double)i); }

/* Keys bicubic (A=-0.75) weights for t in [0,1] computed simultaneously in SSE2 Horner form:
 * w0=-0.75t^3+1.5t^2-0.75t, w1=1.25t^3-2.25t^2+1, w2=-1.25t^3+1.5t^2+0.75t, w3=0.75t^3-0.75t^2. */
static inline __m128 bicubic_weights_sse2(float t) {
	__m128 vt = _mm_set1_ps(t);
	__m128 w = _mm_add_ps(_mm_mul_ps(_mm_setr_ps(-0.75f, 1.25f, -1.25f, 0.75f), vt), _mm_setr_ps(1.5f, -2.25f, 1.5f, -0.75f));
	w = _mm_add_ps(_mm_mul_ps(w, vt), _mm_setr_ps(-0.75f, 0.0f, 0.75f, 0.0f));
	return _mm_add_ps(_mm_mul_ps(w, vt), _mm_setr_ps(0.0f, 1.0f, 0.0f, 0.0f));
}
static inline void bicubic_weights_f(float t, float w[4]) { _mm_storeu_ps(w, bicubic_weights_sse2(t)); }

static inline bool warp_sample_rgba_fast_sse2(const float *px, int fw, int ox, int oy,
	double u, double v, InterpMode interp, float out_px[4]) {
	int ix = fast_floor_d(u), iy = fast_floor_d(v);
	float fx = (float)(u - ix), fy = (float)(v - iy);
	__m128 acc;
	if (interp == INTERP_BILINEAR) {
		const float *r0 = px + ((size_t)(iy - oy) * fw + (ix - ox)) * 4;
		const float *r1 = r0 + (size_t)fw * 4;
		__m128 vx0 = _mm_set1_ps(1.0f - fx), vx1 = _mm_set1_ps(fx);
		__m128 s0 = _mm_add_ps(_mm_mul_ps(_mm_loadu_ps(r0), vx0), _mm_mul_ps(_mm_loadu_ps(r0 + 4), vx1));
		__m128 s1 = _mm_add_ps(_mm_mul_ps(_mm_loadu_ps(r1), vx0), _mm_mul_ps(_mm_loadu_ps(r1 + 4), vx1));
		acc = _mm_add_ps(_mm_mul_ps(s0, _mm_set1_ps(1.0f - fy)), _mm_mul_ps(s1, _mm_set1_ps(fy)));
	} else {
		__m128 vwx = bicubic_weights_sse2(fx), vwy = bicubic_weights_sse2(fy);
		__m128 vw0 = _mm_shuffle_ps(vwx, vwx, _MM_SHUFFLE(0, 0, 0, 0)), vw1 = _mm_shuffle_ps(vwx, vwx, _MM_SHUFFLE(1, 1, 1, 1));
		__m128 vw2 = _mm_shuffle_ps(vwx, vwx, _MM_SHUFFLE(2, 2, 2, 2)), vw3 = _mm_shuffle_ps(vwx, vwx, _MM_SHUFFLE(3, 3, 3, 3));
		const float *r0 = px + ((size_t)(iy - 1 - oy) * fw + (ix - 1 - ox)) * 4;
		size_t s = (size_t)fw * 4;
		const float *r1 = r0 + s, *r2 = r1 + s, *r3 = r2 + s;
		__m128 s0 = _mm_add_ps(_mm_add_ps(_mm_mul_ps(_mm_loadu_ps(r0), vw0), _mm_mul_ps(_mm_loadu_ps(r0 + 4), vw1)), _mm_add_ps(_mm_mul_ps(_mm_loadu_ps(r0 + 8), vw2), _mm_mul_ps(_mm_loadu_ps(r0 + 12), vw3)));
		__m128 s1 = _mm_add_ps(_mm_add_ps(_mm_mul_ps(_mm_loadu_ps(r1), vw0), _mm_mul_ps(_mm_loadu_ps(r1 + 4), vw1)), _mm_add_ps(_mm_mul_ps(_mm_loadu_ps(r1 + 8), vw2), _mm_mul_ps(_mm_loadu_ps(r1 + 12), vw3)));
		__m128 s2 = _mm_add_ps(_mm_add_ps(_mm_mul_ps(_mm_loadu_ps(r2), vw0), _mm_mul_ps(_mm_loadu_ps(r2 + 4), vw1)), _mm_add_ps(_mm_mul_ps(_mm_loadu_ps(r2 + 8), vw2), _mm_mul_ps(_mm_loadu_ps(r2 + 12), vw3)));
		__m128 s3 = _mm_add_ps(_mm_add_ps(_mm_mul_ps(_mm_loadu_ps(r3), vw0), _mm_mul_ps(_mm_loadu_ps(r3 + 4), vw1)), _mm_add_ps(_mm_mul_ps(_mm_loadu_ps(r3 + 8), vw2), _mm_mul_ps(_mm_loadu_ps(r3 + 12), vw3)));
		acc = _mm_add_ps(_mm_add_ps(_mm_mul_ps(s0, _mm_shuffle_ps(vwy, vwy, _MM_SHUFFLE(0, 0, 0, 0))), _mm_mul_ps(s1, _mm_shuffle_ps(vwy, vwy, _MM_SHUFFLE(1, 1, 1, 1)))),
		                 _mm_add_ps(_mm_mul_ps(s2, _mm_shuffle_ps(vwy, vwy, _MM_SHUFFLE(2, 2, 2, 2))), _mm_mul_ps(s3, _mm_shuffle_ps(vwy, vwy, _MM_SHUFFLE(3, 3, 3, 3)))));
	}
	float a_raw = _mm_cvtss_f32(_mm_shuffle_ps(acc, acc, _MM_SHUFFLE(3, 3, 3, 3)));
	float al = a_raw < 0.0f ? 0.0f : a_raw > 1.0f ? 1.0f : a_raw;
	if (al <= 1e-6f) return false;
	__m128 outv = _mm_mul_ps(acc, _mm_set1_ps(1.0f / a_raw));
	outv = _mm_min_ps(_mm_max_ps(outv, _mm_setzero_ps()), _mm_set1_ps(1.0f));
	_mm_storeu_ps(out_px, outv);
	out_px[3] = al;
	return true;
}
static inline bool warp_sample_ga_fast(const float *px, int fw, int ox, int oy,
	double u, double v, InterpMode interp, float out_px[2]) {
	int ix = fast_floor_d(u), iy = fast_floor_d(v);
	float fx = (float)(u - ix), fy = (float)(v - iy), a0 = 0.0f, a1 = 0.0f;
	if (interp == INTERP_BILINEAR) {
		const float *r0 = px + ((size_t)(iy - oy) * fw + (ix - ox)) * 2, *r1 = r0 + (size_t)fw * 2;
		float x0 = 1.0f - fx, y0 = 1.0f - fy;
		a0 = (r0[0] * x0 + r0[2] * fx) * y0 + (r1[0] * x0 + r1[2] * fx) * fy;
		a1 = (r0[1] * x0 + r0[3] * fx) * y0 + (r1[1] * x0 + r1[3] * fx) * fy;
	} else {
		float wx[4], wy[4];
		bicubic_weights_f(fx, wx); bicubic_weights_f(fy, wy);
		const float *row = px + ((size_t)(iy - 1 - oy) * fw + (ix - 1 - ox)) * 2;
		size_t stride = (size_t)fw * 2;
		for (int jj = 0; jj < 4; jj++, row += stride) {
			float r0 = row[0] * wx[0] + row[2] * wx[1] + row[4] * wx[2] + row[6] * wx[3];
			float r1 = row[1] * wx[0] + row[3] * wx[1] + row[5] * wx[2] + row[7] * wx[3];
			a0 += r0 * wy[jj]; a1 += r1 * wy[jj];
		}
	}
	float al = a1 < 0.0f ? 0.0f : a1 > 1.0f ? 1.0f : a1;
	if (al <= 1e-6f) return false;
	float g = a0 / a1;
	out_px[0] = g < 0.0f ? 0.0f : g > 1.0f ? 1.0f : g;
	out_px[1] = al;
	return true;
}
#endif

static _Thread_local float *t_warp_px;
static _Thread_local size_t t_warp_cap;

static float *warp_px_acquire(size_t need, bool *own) {
	if (need > (1u << 20)) { *own = true; return xmalloc_try(need * sizeof(float)); }
	*own = false;
	if (need > t_warp_cap) {
		float *nb = xmalloc_try(need * sizeof(float));
		if (!nb) return NULL;
		xfree(t_warp_px); t_warp_px = nb; t_warp_cap = need;
	}
	return t_warp_px;
}

static void warp_tile_worker(void *ctx, int idx) {
	WarpJob *j = ctx;
	Rect t = j->tiles[j->b0 + idx];
	j->out[idx] = (WarpTileOut){ t, { 0, 0, 0, 0 }, NULL, NULL };
	if (interrupt_cancelled(j->intr)) return;
	Rect foot = warp_tile_footprint(j, t);
	if (rect_is_empty(foot) || !surface_has_tiles_in(j->src, foot)) return;
	int n = j->n, a = j->a, fw = rect_w(foot), fh = rect_h(foot);
	bool use_crop_bi = j->crop_bilinear && j->interp == INTERP_BILINEAR;
	bool dense = !use_crop_bi || ((uint64_t)fw * (uint64_t)fh * (uint64_t)n <= (1ULL << 24));
	bool px_own = false;
	float *px = dense ? warp_px_acquire((size_t)fw * fh * n, &px_own) : NULL;
	if (dense) {
		if (!px) return;
		surface_read_region(j->src, foot, px);
		size_t np = (size_t)fw * fh;
#ifdef OPS_TF_SSE2
		if (n == 4 && a == 3) {
			for (size_t i = 0; i < np; i++) {
				float *p = px + i * 4, al = p[3];
				_mm_storeu_ps(p, _mm_mul_ps(_mm_loadu_ps(p), _mm_set1_ps(al)));
				p[3] = al;
			}
		} else
#endif
		for (size_t i = 0; i < np; i++) {
			float al = px[i * n + a];
			for (int c = 0; c < a; c++) px[i * n + c] *= al;
		}
	}
	double mx = (t.x0 + t.x1) * 0.5, my = (t.y0 + t.y1) * 0.5, ox, oy, dx0, dx1, dy0, dy1;
	homography_apply(&j->inv, mx, my, &ox, &oy);
	homography_apply(&j->inv, mx + 1.0, my, &dx0, &dx1);
	homography_apply(&j->inv, mx, my + 1.0, &dy0, &dy1);
	double fu = fabs(dx0 - ox) + fabs(dy0 - ox), fv = fabs(dx1 - oy) + fabs(dy1 - oy);
	double foot_u = (isfinite(fu) && fu > 1e-12) ? fu : 1.0;
	double foot_v = (isfinite(fv) && fv > 1e-12) ? fv : 1.0;
	int tw = rect_w(t), th = rect_h(t); size_t out_bytes = (size_t)tw * (size_t)th * (size_t)n * sizeof(float), amark = job_arena_mark();
	bool out_heap = false, pack_u8 = (n == 4 && j->src->fmt.mode == MODE_RGB && j->src->fmt.sample == SAMPLE_U8 && j->src->fmt.alpha);
	bool pack_ga8 = (n == 2 && j->src->fmt.mode == MODE_GRAYSCALE && j->src->fmt.sample == SAMPLE_U8 && j->src->fmt.alpha);
	float *outp = (pack_u8 || pack_ga8) ? (float *)job_arena_alloc(out_bytes) : NULL; if (outp) memset(outp, 0, out_bytes); else { outp = xcalloc((size_t)tw * th * n, sizeof(float)); out_heap = true; }
	bool any = false; int bx0 = t.x1, by0 = t.y1, bx1 = t.x0, by1 = t.y0;
	size_t crop_samples = 0;
	bool affine = !j->has_front && fabs(j->inv.m[6]) < 1e-12 && fabs(j->inv.m[7]) < 1e-12 && fabs(j->inv.m[8] - 1.0) < 1e-12;
	double m0 = j->inv.m[0], m1 = j->inv.m[1], m2 = j->inv.m[2];
	double m3 = j->inv.m[3], m4 = j->inv.m[4], m5 = j->inv.m[5];
#ifdef OPS_TF_SSE2
	bool fast_rgba = dense && !use_crop_bi && n == 4 && a == 3 && j->interp != INTERP_NEAREST;
	bool fast_ga = dense && !use_crop_bi && n == 2 && a == 1 && j->interp != INTERP_NEAREST;
	double pad = j->interp == INTERP_BILINEAR ? 0.0 : 1.0;
	double safe_u0 = fmax(fmax(foot.x0 + pad, j->src_rect.x0 + pad), j->src_rect.x0 + 0.5 * foot_u - 0.5);
	double safe_u1 = fmin(fmin(foot.x1 - 1.0 - pad, j->src_rect.x1 - 1.0 - pad), j->src_rect.x1 - 0.5 * foot_u - 0.5);
	double safe_v0 = fmax(fmax(foot.y0 + pad, j->src_rect.y0 + pad), j->src_rect.y0 + 0.5 * foot_v - 0.5);
	double safe_v1 = fmin(fmin(foot.y1 - 1.0 - pad, j->src_rect.y1 - 1.0 - pad), j->src_rect.y1 - 0.5 * foot_v - 0.5);
#endif
	for (int y = t.y0; y < t.y1; y++) {
		double row_u = m0 * (t.x0 + 0.5) + m1 * (y + 0.5) + m2 - 0.5;
		double row_v = m3 * (t.x0 + 0.5) + m4 * (y + 0.5) + m5 - 0.5;
		for (int x = t.x0; x < t.x1; x++, row_u += m0, row_v += m3) {
			double u, v;
			if (affine) {
				u = row_u; v = row_v;
			} else {
				if (j->has_front && j->front * homography_w(&j->inv, x + 0.5, y + 0.5) <= 0.0) continue;
				homography_apply(&j->inv, x + 0.5, y + 0.5, &u, &v);
				u -= 0.5; v -= 0.5;
			}
#ifdef OPS_TF_SSE2
			if ((fast_rgba || fast_ga) && u >= safe_u0 && u < safe_u1 && v >= safe_v0 && v < safe_v1) {
				float *op = outp + ((size_t)(y - t.y0) * tw + (x - t.x0)) * n;
				if (fast_rgba ? warp_sample_rgba_fast_sse2(px, fw, foot.x0, foot.y0, u, v, j->interp, op)
				              : warp_sample_ga_fast(px, fw, foot.x0, foot.y0, u, v, j->interp, op)) {
					any = true;
					if (x < bx0) bx0 = x; if (x + 1 > bx1) bx1 = x + 1;
					if (y < by0) by0 = y; if (y + 1 > by1) by1 = y + 1;
				}
				continue;
			}
#endif
			CropBilinearPlan plan;
			int plan_res = use_crop_bi ? op_crop_bilinear_plan(&j->inv, x, y, j->src_rect, &plan) : 0;
			if (plan_res < 0) continue;
			if (plan_res == 0 && (u < j->src_rect.x0 - 1.0 || v < j->src_rect.y0 - 1.0 || u > j->src_rect.x1 || v > j->src_rect.y1)) continue;
			double acc[MAX_CHANNELS] = { 0 };
			if (plan_res > 0) {
				crop_samples += plan.samples;
				if (crop_samples > (1u << 26)) { if (px_own) xfree(px); xfree(outp); return; }
				op_crop_bilinear_sample(&plan, j->src, foot, px, dense, n, a, acc);
			} else if (dense) {
				warp_sample_direct(j, foot, px, fw, u, v, foot_u, foot_v, acc);
			} else {
				/* no dense copy of a huge footprint (bilinear only): read the 2x2 the sample needs */
				int ix = (int)floor(u), iy = (int)floor(v);
				Rect nb = rect_isect(rect_make(ix, iy, ix + 2, iy + 2), foot);
				float nbpx[4 * MAX_CHANNELS];
				if (!rect_is_empty(nb)) {
					surface_read_region(j->src, nb, nbpx);
					for (int i = 0; i < rect_w(nb) * rect_h(nb); i++)
						for (int c = 0; c < a; c++) nbpx[i * n + c] *= nbpx[i * n + a];
					warp_sample_direct(j, nb, nbpx, rect_w(nb), u, v, foot_u, foot_v, acc);
				}
			}
			double al = acc[a] < 0.0 ? 0.0 : acc[a] > 1.0 ? 1.0 : acc[a];
			if (al <= 1e-6) continue;
			any = true;
			if (x < bx0) bx0 = x; if (x + 1 > bx1) bx1 = x + 1;
			if (y < by0) by0 = y; if (y + 1 > by1) by1 = y + 1;
			size_t o = ((size_t)(y - t.y0) * tw + (x - t.x0)) * n;
			double inv_a = 1.0 / acc[a];
			for (int c = 0; c < a; c++) { double val = acc[c] * inv_a; outp[o + c] = (float)(val < 0.0 ? 0.0 : val > 1.0 ? 1.0 : val); }
			outp[o + a] = (float)al;
		}
	}
	if (px_own) xfree(px);
	if (!any) { if (out_heap) xfree(outp); else job_arena_reset(amark); return; }
	j->out[idx].cb = rect_make(bx0, by0, bx1, by1);
	if (pack_u8 || pack_ga8) { j->out[idx].tile = pack_u8 ? raster_pack_rgba8_tile(outp, t) : raster_pack_ga8_tile(outp, t); if (out_heap) xfree(outp); else job_arena_reset(amark); }
	else j->out[idx].buf = outp;
}

static bool crop_surface_for_resize(const Surface *cur, Rect src_rect, Surface *cropped) {
	Rect sb = surface_tile_bounds(cur);
	Rect crop_r = rect_isect(rect_make(src_rect.x0 - 4, src_rect.y0 - 4, src_rect.x1 + 4, src_rect.y1 + 4), sb);
	if (rect_is_empty(crop_r) ||
	    (crop_r.x0 == sb.x0 && crop_r.y0 == sb.y0 && crop_r.x1 == sb.x1 && crop_r.y1 == sb.y1))
		return false;
	surface_init(cropped, cur->fmt, cur->def);
	int nc = pf_channels(cur->fmt);
	size_t mark = job_arena_mark(), tb_bytes = (size_t)TILE_SIZE * TILE_SIZE * nc * sizeof(float);
	float *tbuf = (float *)job_arena_alloc(tb_bytes); bool tb_heap = false;
	if (!tbuf) { tbuf = xmalloc(tb_bytes); tb_heap = true; }
	for (int ty = tile_of(crop_r.y0); ty <= tile_of(crop_r.y1 - 1); ty++) {
		for (int tx = tile_of(crop_r.x0); tx <= tile_of(crop_r.x1 - 1); tx++) {
			Tile *t = surface_tile_get(cur, tx, ty);
			if (!t) continue;
			Rect tr = tile_rect(tx, ty), ir = rect_isect(tr, crop_r);
			if (ir.x0 == tr.x0 && ir.y0 == tr.y0 && ir.x1 == tr.x1 && ir.y1 == tr.y1) {
				tile_retain(t);
				surface_put_tile(cropped, tx, ty, t);
			} else {
				surface_read_region(cur, ir, tbuf);
				surface_write_region(cropped, ir, tbuf);
			}
		}
	}
	if (tb_heap) xfree(tbuf); else job_arena_reset(mark);
	return true;
}

static bool warp_prereduce(const Surface **cur, Rect *src_rect, Homography *h, InterpMode interp,
	const Rect *clip, const Rect *canvas, Surface *reduced) {
	double cx = clip ? 0.0 : (src_rect->x0 + src_rect->x1) * 0.5;
	double cy = clip ? 0.0 : (src_rect->y0 + src_rect->y1) * 0.5;
	Homography inv0;
	if (clip && homography_inverse(h, &inv0))
		homography_apply(&inv0, (clip->x0 + clip->x1) * 0.5, (clip->y0 + clip->y1) * 0.5, &cx, &cy);
	double scale = homography_local_scale(h, cx, cy);
	/* 4-tap Keys bicubic (A=-0.75) handles scales >= 0.5 cleanly in one pass; pre-reducing above 0.5
	 * caused a double bicubic resample + U8 quantization that softened mild downscales and rotations. */
	if (interp != INTERP_BICUBIC || !isfinite(scale) || scale >= 0.5 || scale <= 0.0) return false;
	double f = fmax(scale, 1.0 / 64.0);
	TraceCaller ptc = trace_caller_push("transform.prereduce", trace_caller_get().id);
	if (canvas) {
		op_resize_surface_in_canvas(reduced, *cur, f, f, RESAMPLE_BICUBIC, *canvas);
	} else {
		Surface cropped;
		bool has_crop = crop_surface_for_resize(*cur, *src_rect, &cropped);
		op_resize_surface(reduced, has_crop ? &cropped : *cur, f, f, RESAMPLE_BICUBIC);
		if (has_crop) surface_free(&cropped);
	}
	trace_caller_pop(ptc);
	*cur = reduced;
	Homography hs = {{ 1.0 / f, 0, 0, 0, 1.0 / f, 0, 0, 0, 1.0 }};
	*h = homography_mul(h, &hs);
	*src_rect = op_scaled_rect(*src_rect, f, f);
	return true;
}

static bool warp_try_gpu(Surface *dst, const Surface *cur, Rect src_rect, Rect target,
	const Homography *inv, InterpMode interp, bool has_front, double front) {
	if (!cphoto_env_on("CPHOTO_GPU_FILTERS") || cur->fmt.mode != MODE_RGB || !cur->fmt.alpha) return false;
	uint64_t sn = (uint64_t)rect_w(src_rect) * (uint64_t)rect_h(src_rect);
	uint64_t dn = (uint64_t)rect_w(target) * (uint64_t)rect_h(target);
	if (dn < (256u << 10) || sn > (32u << 20) || dn > (32u << 20)) return false;
	if (!surface_has_tiles_in(cur, src_rect)) return true;
	PlatGpu *g = plat_gpu_shared();
	if (!g) return false;
	float *in_rgba = xmalloc_try((size_t)sn * 4 * sizeof(float));
	float *out_rgba = xmalloc_try((size_t)dn * 4 * sizeof(float));
	if (!in_rgba || !out_rgba) { xfree(in_rgba); xfree(out_rgba); return false; }
	surface_read_rgba_region(cur, src_rect, in_rgba);
	double mx = (target.x0 + target.x1) * 0.5, my = (target.y0 + target.y1) * 0.5, ox, oy, dx0, dx1, dy0, dy1;
	homography_apply(inv, mx, my, &ox, &oy);
	homography_apply(inv, mx + 1.0, my, &dx0, &dx1);
	homography_apply(inv, mx, my + 1.0, &dy0, &dy1);
	double fu = fabs(dx0 - ox) + fabs(dy0 - ox), fv = fabs(dx1 - oy) + fabs(dy1 - oy);
	PlatGpuWarpParams wp = {
		src_rect.x0, src_rect.y0, rect_w(src_rect), rect_h(src_rect),
		target.x0, target.y0, rect_w(target), rect_h(target),
		{ (float)inv->m[0], (float)inv->m[1], (float)inv->m[2], (float)inv->m[3], (float)inv->m[4],
		  (float)inv->m[5], (float)inv->m[6], (float)inv->m[7], (float)inv->m[8] },
		(float)((isfinite(fu) && fu > 1e-12) ? fu : 1.0),
		(float)((isfinite(fv) && fv > 1e-12) ? fv : 1.0),
		has_front ? (float)front : 0.0f, (int)interp
	};
	PC_ZONE_BEGIN("ops.transform.gpu", CAT_CPU);
	bool ok = plat_gpu_warp(g, &wp, in_rgba, out_rgba);
	PC_ZONE_END();
	if (ok) {
		surface_write_rgba_region(dst, target, out_rgba);
		surface_prune(dst);
	}
	xfree(out_rgba);
	xfree(in_rgba);
	return ok;
}

static void warp_impl(Surface *dst, const Surface *src, Rect src_rect, const Homography *h_in, InterpMode interp,
	const Rect *clip, bool crop_bilinear, const Rect *canvas) {
	PC_ZONE_BEGIN("ops.transform", CAT_CPU);
	{ TraceCaller tc = trace_caller_get(); PC_ZONE_NOTE("caller=%s layer=%lld", tc.caller ? tc.caller : "unknown", (long long)tc.id); }
	PixelFormat fmt = src->fmt;
	Surface converted = { 0 }, reduced = { 0 };
	bool has_conv = false, has_red = false;
	const Surface *cur = src;
	if (!fmt.alpha) {
		fmt = pf_make(fmt.mode, fmt.sample, true);
		surface_convert_format(&converted, src, fmt);
		cur = &converted;
		has_conv = true;
	}
	float def[MAX_CHANNELS] = { 0 };
	surface_init(dst, fmt, def);
	Rect warp_cb = { 0, 0, 0, 0 };
	if (rect_is_empty(src_rect) || (clip && rect_is_empty(*clip))) {
		if (has_conv) surface_free(&converted);
		PC_ZONE_END();
		return;
	}
	Homography h = *h_in;
	has_red = warp_prereduce(&cur, &src_rect, &h, interp, clip, canvas, &reduced);
	Homography inv;
	if (!homography_inverse(&h, &inv)) goto done;
	double corners[4][2];
	int sxs[4] = { src_rect.x0, src_rect.x1, src_rect.x1, src_rect.x0 };
	int sys[4] = { src_rect.y0, src_rect.y0, src_rect.y1, src_rect.y1 };
	for (int i = 0; i < 4; i++) homography_apply(&h, (double)sxs[i], (double)sys[i], &corners[i][0], &corners[i][1]);
	double pxs[4] = { src_rect.x0 - 1.0, src_rect.x1 + 1.0, src_rect.x1 + 1.0, src_rect.x0 - 1.0 };
	double pys[4] = { src_rect.y0 - 1.0, src_rect.y0 - 1.0, src_rect.y1 + 1.0, src_rect.y1 + 1.0 };
	double max_fw = 0.0;
	bool all_pos = true, all_neg = true;
	for (int i = 0; i < 4; i++) {
		double fw = homography_w(&h, pxs[i], pys[i]);
		if (fw <= 0.0) all_pos = false;
		if (fw >= 0.0) all_neg = false;
		if (fabs(fw) > max_fw) max_fw = fabs(fw);
	}
	bool has_side = all_pos || all_neg;
	double side = all_pos ? 1.0 : -1.0, w_lo = max_fw > 0.0 ? 1.0 / max_fw : 0.0;
	bool has_front = !has_side;
	double front = 1.0;
	if (has_front) {
		if (clip) {
			bool cp = true, cn = true;
			int cxs[4] = { clip->x0, clip->x1, clip->x1, clip->x0 }, cys[4] = { clip->y0, clip->y0, clip->y1, clip->y1 };
			for (int i = 0; i < 4; i++) {
				double w = homography_w(&inv, cxs[i], cys[i]);
				if (w <= 0.0) cp = false; if (w >= 0.0) cn = false;
			}
			front = cp ? 1.0 : cn ? -1.0 : front_side(&h, src_rect.x0, src_rect.y0, src_rect.x1, src_rect.y1);
		} else {
			front = front_side(&h, src_rect.x0, src_rect.y0, src_rect.x1, src_rect.y1);
		}
	}
	Rect bounds, target;
	bool has_b = corner_bounds(corners, &bounds);
	if (clip && has_b && has_side) target = rect_isect(bounds, *clip);
	else if (clip) target = *clip;
	else if (has_b) target = bounds;
	else goto done;
	if (rect_is_empty(target)) goto done;
	if (!crop_bilinear && !interrupt_cancelled(t_ops_intr) &&
		warp_try_gpu(dst, cur, src_rect, target, &inv, interp, has_front, front))
		goto done;
	int tx0 = tile_of(target.x0), tx1 = tile_of(target.x1 - 1);
	int ty0 = tile_of(target.y0), ty1 = tile_of(target.y1 - 1);
	int ntiles = (tx1 - tx0 + 1) * (ty1 - ty0 + 1), nt = 0;
	Rect *tiles = xmalloc((size_t)ntiles * sizeof(Rect));
	for (int ty = ty0; ty <= ty1; ty++)
		for (int tx = tx0; tx <= tx1; tx++) {
			Rect tr = rect_isect(tile_rect(tx, ty), target);
			if (!rect_is_empty(tr)) tiles[nt++] = tr;
		}
	int n = pf_channels(fmt), a = n - 1;
	int group = imax(par_threads() * 2, 1);
	WarpTileOut *chunk = xmalloc((size_t)group * sizeof(WarpTileOut));
	Interrupt intr = t_ops_intr;
	for (int b0 = 0; b0 < nt; b0 += group) {
		if (interrupt_cancelled(intr)) break;
		int cnt = imin(group, nt - b0);
		WarpJob job = { cur, src_rect, inv, interp, has_side, has_front, crop_bilinear, side, w_lo, front, n, a, b0, tiles, chunk, intr };
		{ PC_ZONE_BEGIN("ops.transform_warp", CAT_WORKER); par_for(cnt, warp_tile_worker, &job); PC_ZONE_END(); }
		{ PC_ZONE_BEGIN("ops.transform_write", CAT_WORKER);
		for (int i = 0; i < cnt; i++) {
			if (chunk[i].tile) {
				if (!interrupt_cancelled(intr)) { surface_put_tile(dst, tile_of(chunk[i].r.x0), tile_of(chunk[i].r.y0), chunk[i].tile); warp_cb = rect_union(warp_cb, chunk[i].cb); }
				else tile_release(chunk[i].tile);
			} else if (chunk[i].buf) {
				if (!interrupt_cancelled(intr)) { surface_write_region(dst, chunk[i].r, chunk[i].buf); warp_cb = rect_union(warp_cb, chunk[i].cb); }
				xfree(chunk[i].buf);
			}
		}
		PC_ZONE_END(); }
		interrupt_progress(intr, (float)(b0 + cnt) / (float)nt);
	}
	xfree(chunk);
	xfree(tiles);
done:
	if (has_red) surface_free(&reduced);
	if (has_conv) surface_free(&converted);
	if (!(fmt.sample == SAMPLE_U8 && fmt.alpha && (fmt.mode == MODE_RGB || fmt.mode == MODE_GRAYSCALE) && dst->def[0] == 0.0f && dst->def[pf_channels(fmt) - 1] == 0.0f)) surface_prune(dst);
	if (!rect_is_empty(warp_cb) && !interrupt_cancelled(t_ops_intr)) surface_bounds_set(dst, warp_cb);
	PC_ZONE_END();
}

void op_warp_surface(Surface *dst, const Surface *src, Rect src_rect, const Homography *h, InterpMode interp) {
	warp_impl(dst, src, src_rect, h, interp, NULL, false, NULL);
}

void op_warp_surface_clipped(Surface *dst, const Surface *src, Rect src_rect, const Homography *h, InterpMode interp, Rect clip) {
	warp_impl(dst, src, src_rect, h, interp, &clip, false, NULL);
}

void op_warp_surface_clipped_for_crop(Surface *dst, const Surface *src, Rect src_rect, const Homography *h, InterpMode interp, Rect clip) {
	warp_impl(dst, src, src_rect, h, interp, &clip, true, NULL);
}

void op_warp_surface_clipped_for_crop_in_canvas(Surface *dst, const Surface *src, Rect src_rect, const Homography *h, InterpMode interp, Rect clip, Rect canvas) {
	warp_impl(dst, src, src_rect, h, interp, &clip, true, &canvas);
}
