/* The maps, tables and gradient sampling the layer effects paint through (psd_fx_map.h). Port of
 * photocraft-compose's effects/{blur,distance,paint}.rs: the tent blur is two box passes with
 * fractional end taps, the distance fields are the exact squared Euclidean transform (PhotoCraft's
 * chamfer differs by under 0.5 px on a soft edge), and the contour and gradient tables are the
 * same interpolations. Every map allocates once per call. */
#define PC_MEM_TAG MEM_IO
#include "psd_fx_map.h"
#include "psd_fx_dist.h"
#include "ops.h"
#include "plat.h"

#include <limits.h>
#include <math.h>
#include <string.h>

#define FX_EPS (0.5f / 255.0f)
#define FX_FAR 1.0e12f
#define FX_PI 3.14159265358979f

FxMap fxmap_new(int w, int h, float fill) {
	FxMap m = { 0, 0, NULL };
	if (w <= 0 || h <= 0) return m;
	m.w = w;
	m.h = h;
	if (fill == 0.0f) { m.v = xcalloc((size_t)w * (size_t)h, sizeof(float)); return m; } /* fresh pages are zero already */
	m.v = xmalloc(sizeof(float) * (size_t)w * (size_t)h);
	for (size_t i = 0; i < (size_t)w * (size_t)h; i++) m.v[i] = fill;
	return m;
}

void fxmap_free(FxMap *m) {
	if (!m) return;
	xfree(m->v);
	m->v = NULL;
	m->w = m->h = 0;
}

typedef struct { FxRowsFn fn; void *ctx; int h, step; } FxRowsJob;
static void fx_rows_item(void *vp, int i) {
	FxRowsJob *j = vp;
	j->fn(j->ctx, i * j->step, imin(j->h, (i + 1) * j->step));
}
void fx_rows(int w, int h, FxRowsFn fn, void *ctx) {
	if (w <= 0 || h <= 0) return;
	if ((size_t)w * (size_t)h < 65536) { fn(ctx, 0, h); return; }
	int step = imax(16, (h + 47) / 48);
	FxRowsJob j = { fn, ctx, h, step };
	par_for((h + step - 1) / step, fx_rows_item, &j);
}

void fxmap_copy(FxMap *dst, const FxMap *src) {
	if (dst->v && dst->w == src->w && dst->h == src->h) memcpy(dst->v, src->v, sizeof(float) * (size_t)src->w * (size_t)src->h);
}

float fxmap_at(const FxMap *m, int x, int y) {
	if (!m->v || x < 0 || y < 0 || x >= m->w || y >= m->h) return 0.0f;
	return m->v[(size_t)y * (size_t)m->w + (size_t)x];
}

float fxmap_at_o(const FxMap *m, int x, int y, float outside) {
	if (!m->v || x < 0 || y < 0 || x >= m->w || y >= m->h) return outside;
	return m->v[(size_t)y * (size_t)m->w + (size_t)x];
}

typedef struct { FxMap *dst; const FxMap *src; float dx, dy, outside; } ShiftJob;
static void shift_rows(void *vp, int y0, int y1) {
	const ShiftJob *j = vp;
	FxMap *dst = j->dst;
	const FxMap *src = j->src;
	float dx = j->dx, dy = j->dy, outside = j->outside;
	if (!isfinite(dx)) dx = 0.0f;
	if (!isfinite(dy)) dy = 0.0f;
	float fx = floorf(dx), fy = floorf(dy), ax = dx - fx, ay = dy - fy;
	int ix = (int)fclamp(fx, -1.0e6f, 1.0e6f), iy = (int)fclamp(fy, -1.0e6f, 1.0e6f);
	for (int y = y0; y < y1; y++)
		for (int x = 0; x < src->w; x++) {
			int sx = x - ix, sy = y - iy;
			float v00 = fxmap_at_o(src, sx, sy, outside), v10 = fxmap_at_o(src, sx - 1, sy, outside);
			float v01 = fxmap_at_o(src, sx, sy - 1, outside), v11 = fxmap_at_o(src, sx - 1, sy - 1, outside);
			float top = v00 * (1.0f - ax) + v10 * ax, bot = v01 * (1.0f - ax) + v11 * ax;
			dst->v[(size_t)y * src->w + x] = top * (1.0f - ay) + bot * ay;
		}
}

void fxmap_shift(FxMap *dst, const FxMap *src, float dx, float dy, float outside) {
	if (!dst->v || dst->w != src->w || dst->h != src->h) return;
	ShiftJob j = { dst, src, dx, dy, outside };
	fx_rows(src->w, src->h, shift_rows, &j);
}

/* One box pass of (fractional) width: the normalised weights of box_weights as geometry — `r - 1`
 * taps of weight 1 on each side of the centre plus the two end taps at f, all over the width. */
static void box_geom(float w, int *r, float *f, float *norm) {
	if (!isfinite(w)) w = 1.0f;
	w = fclamp(w, 1.0f, 512.0f);
	float half = w * 0.5f;
	int rr = (int)ceilf(fmaxf(half - 0.5f, 0.0f));
	*r = rr;
	*f = fclamp(half - ((float)rr - 0.5f), 0.0f, 1.0f);
	*norm = 1.0f / w;
}

static float at0(const float *src, int n, int i) { return (i >= 0 && i < n) ? src[i] : 0.0f; }

static void box_line(const float *src, int n, int x0, float *dst, int dn, int r, float f, float norm) {
	if (r == 0) {
		for (int k = 0; k < dn; k++) dst[k] = at0(src, n, x0 + k);
		return;
	}
	double inner = 0.0;
	int last_covered = INT_MIN;
	for (int i = x0 - (r - 1); i <= x0 + (r - 1); i++) {
		float v = at0(src, n, i);
		inner += (double)v;
		if (v != 0.0f) last_covered = i;
	}
	for (int k = 0; k < dn; k++) {
		int x = x0 + k;
		dst[k] = (float)((inner + (double)f * (double)(at0(src, n, x - r) + at0(src, n, x + r))) * (double)norm);
		float entering = at0(src, n, x + r);
		inner += (double)entering - (double)at0(src, n, x - r + 1);
		if (entering != 0.0f) last_covered = x + r;
		if (last_covered < x - r + 2) inner = 0.0;
	}
}

/* Two box passes along one line, exactly the convolution with the tent kernel (zero outside). */
static void tent_line_buf(const float *src, float *dst, float *mid, int n, int r, float f, float norm) {
	if (n <= 0) return;
	if (r == 0) { memcpy(dst, src, sizeof(float) * (size_t)n); return; }
	int m = n + 2 * r;
	box_line(src, n, -r, mid, m, r, f, norm);
	box_line(mid, m, r, dst, n, r, f, norm);
}

typedef struct {
	FxMap *m;
	int r;
	float f, norm;
	float *scratch;
	size_t stride;
} TentJob;

static void tent_row_job(void *ctx, int y) {
	TentJob *j = ctx;
	float *b = j->scratch + (size_t)par_worker_index() * j->stride;
	float *in = b, *out = b + j->m->w, *mid = out + j->m->w;
	memcpy(in, j->m->v + (size_t)y * j->m->w, sizeof(float) * (size_t)j->m->w);
	tent_line_buf(in, out, mid, j->m->w, j->r, j->f, j->norm);
	memcpy(j->m->v + (size_t)y * j->m->w, out, sizeof(float) * (size_t)j->m->w);
}

static void tent_col_job(void *ctx, int x) {
	TentJob *j = ctx;
	float *b = j->scratch + (size_t)par_worker_index() * j->stride;
	float *in = b, *out = b + j->m->h, *mid = out + j->m->h;
	for (int y = 0; y < j->m->h; y++) in[y] = j->m->v[(size_t)y * j->m->w + x];
	tent_line_buf(in, out, mid, j->m->h, j->r, j->f, j->norm);
	for (int y = 0; y < j->m->h; y++) j->m->v[(size_t)y * j->m->w + x] = out[y];
}

static bool fxmap_tent_gpu(FxMap *m, int r, float f, float norm) {
	uint64_t np = (uint64_t)m->w * (uint64_t)m->h;
	if (!CPHOTO_SW(CPHOTO_GPU_FILTERS) || np < (256u << 10) || np > (32u << 20) || r < 4) return false;
	PlatGpu *g = plat_gpu_shared();
	if (!g) return false;
	int tr = 2 * r;
	float *bw = xcalloc((size_t)(2 * r + 1), sizeof(float));
	float *tk = xcalloc((size_t)(2 * tr + 1), sizeof(float));
	for (int i = -(r - 1); i <= r - 1; i++) bw[i + r] = norm;
	bw[0] = bw[2 * r] = f * norm;
	for (int i = -r; i <= r; i++)
		for (int j = -r; j <= r; j++)
			tk[i + j + tr] += bw[i + r] * bw[j + r];
	bool ok = plat_gpu_fx_tent(g, m->v, m->w, m->h, tr, tk);
	xfree(tk);
	xfree(bw);
	return ok;
}

void fxmap_tent(FxMap *m, float width) {
	if (!m->v) return;
	int r, size = imax(m->w, m->h);
	float f, norm;
	box_geom(width, &r, &f, &norm);
	if (r == 0) return;
	if (fxmap_tent_gpu(m, r, f, norm)) return;
	size_t stride = (size_t)size * 2 + (size_t)(size + 2 * r);
	if ((size_t)m->w * m->h >= 16384) {
		float *scratch = xmalloc(sizeof(float) * PAR_MAX_THREADS * stride);
		TentJob j = { m, r, f, norm, scratch, stride };
		par_for(m->h, tent_row_job, &j);
		par_for(m->w, tent_col_job, &j);
		xfree(scratch);
		return;
	}
	float *scratch = xmalloc(sizeof(float) * stride);
	float *in = scratch, *out = scratch + size, *mid = out + size;
	for (int y = 0; y < m->h; y++) {
		memcpy(in, m->v + (size_t)y * m->w, sizeof(float) * (size_t)m->w);
		tent_line_buf(in, out, mid, m->w, r, f, norm);
		memcpy(m->v + (size_t)y * m->w, out, sizeof(float) * (size_t)m->w);
	}
	for (int x = 0; x < m->w; x++) {
		for (int y = 0; y < m->h; y++) in[y] = m->v[(size_t)y * m->w + x];
		tent_line_buf(in, out, mid, m->h, r, f, norm);
		for (int y = 0; y < m->h; y++) m->v[(size_t)y * m->w + x] = out[y];
	}
	xfree(scratch);
}

/* The exact transform lives in psd_fx_dist.c, where it also keeps the nearest seed pixel: the
 * outside field is seeded by that pixel's coverage, as distance.rs dist_outside is. */
FxMap fxmap_dist(const FxMap *s, bool to_inside) { return fxmap_dist_exact(s, to_inside); }

/* The spread of shadows and softer glows grows the shape by the chamfer, whose octagonal level
 * sets are the ones Photoshop's spread follows (blur.rs dilate). */
void fxmap_dilate(FxMap *m, float r) {
	if (!m->v || !(r > 0.0f)) return;
	FxMap d = fxmap_chamfer(m, false, r + 1.0f);
	for (size_t i = 0; i < (size_t)m->w * (size_t)m->h; i++) {
		float dv = d.v[i], o = m->v[i];
		m->v[i] = dv < 0.0f ? fmin2(1.0f, o + r) : fmax2(o, fclamp(r + 0.5f - dv, 0.0f, 1.0f));
	}
	fxmap_free(&d);
}

void fxmap_size_one_blur(FxMap *m) {
	if (!m || !m->v || m->w <= 0 || m->h <= 0) return;
	int w = m->w, h = m->h;
	float *tmp = xmalloc(sizeof(float) * (size_t)w * (size_t)h);
	for (int y = 0; y < h; y++)
		for (int x = 0; x < w; x++) {
			float a = x > 0 ? m->v[(size_t)y * w + x - 1] : 0.0f;
			float b = m->v[(size_t)y * w + x];
			float c = x + 1 < w ? m->v[(size_t)y * w + x + 1] : 0.0f;
			tmp[(size_t)y * w + x] = 0.25f * a + 0.5f * b + 0.25f * c;
		}
	for (int y = 0; y < h; y++)
		for (int x = 0; x < w; x++) {
			float a = y > 0 ? tmp[(size_t)(y - 1) * w + x] : 0.0f;
			float b = tmp[(size_t)y * w + x];
			float c = y + 1 < h ? tmp[(size_t)(y + 1) * w + x] : 0.0f;
			m->v[(size_t)y * w + x] = 0.25f * a + 0.5f * b + 0.25f * c;
		}
	xfree(tmp);
}

void fxmap_noise(FxMap *m, float amount, int x0, int y0) {
	if (!m || !m->v || !(amount > 0.0f) || !isfinite(amount)) return;
	for (int y = 0; y < m->h; y++)
		for (int x = 0; x < m->w; x++) {
			float *v = &m->v[(size_t)y * m->w + x];
			if (*v <= 0.0f) continue;
			float n = fx_hash(x0 + x, y0 + y);
			if (*v >= 0.95f) {
				*v = fclamp(*v * (1.0f + (n - 0.5f) * 2.0f * amount), 0.0f, 1.0f);
				continue;
			}
			float kill = fminf(1.0f, amount * (1.0f - *v) * (0.22f + 0.024f / *v));
			*v = n < kill ? 0.0f : fclamp(*v * (1.0f + 2.0f * amount * n), 0.0f, 1.0f);
		}
}

/* ---- contours and gradients ---- */

static bool contour_is_identity(const FxContour *c) {
	if (!c || c->n < 2) return true;
	return c->n == 2 && c->in[0] <= 0.0f && c->out[0] <= 0.0f && c->in[1] >= 1.0f && c->out[1] >= 1.0f;
}

static void curve_segment_lut(const float *px, const float *py, int n, float from, float *lut) {
	double m2[FX_MAX_POINTS] = { 0 };
	if (n > 2) {
		double c[FX_MAX_POINTS] = { 0 }, d[FX_MAX_POINTS] = { 0 };
		for (int i = 1; i < n - 1; i++) {
			double h0 = (double)px[i] - (double)px[i - 1], h1 = (double)px[i + 1] - (double)px[i];
			if (!(h0 > 1e-9 && h1 > 1e-9)) continue;
			double a = h0 / 6.0, b = (h0 + h1) / 3.0, cc = h1 / 6.0;
			double r = ((double)py[i + 1] - (double)py[i]) / h1 - ((double)py[i] - (double)py[i - 1]) / h0;
			double denom = b - a * c[i - 1];
			if (fabs(denom) < 1e-12) denom = 1e-12;
			c[i] = cc / denom;
			d[i] = (r - a * d[i - 1]) / denom;
		}
		for (int i = n - 2; i >= 1; i--) m2[i] = d[i] - c[i] * m2[i + 1];
	}
	int seg = 0;
	for (int k = 0; k < FX_LUT_LEN; k++) {
		float xv = (float)k / (float)(FX_LUT_LEN - 1);
		if (xv < from) continue;
		float yv;
		if (n < 2) yv = xv;
		else if (xv <= px[0]) yv = py[0];
		else if (xv >= px[n - 1]) yv = py[n - 1];
		else {
			while (seg + 1 < n - 1 && xv > px[seg + 1]) seg++;
			double x0 = px[seg], x1 = px[seg + 1], h = x1 - x0;
			if (!(h > 1e-9)) yv = py[seg];
			else {
				double a = (x1 - xv) / h, b = (xv - x0) / h;
				yv = (float)(a * py[seg] + b * py[seg + 1]
					+ ((a * a * a - a) * m2[seg] + (b * b * b - b) * m2[seg + 1]) * h * h / 6.0);
			}
		}
		lut[k] = fclamp(yv, 0.0f, 1.0f);
	}
}

int fx_contour_lut(const FxContour *c, float *lut) {
	if (contour_is_identity(c)) return 0;
	float px[FX_MAX_POINTS], py[FX_MAX_POINTS];
	uint8_t cr[FX_MAX_POINTS];
	int n = imin(c->n, FX_MAX_POINTS);
	for (int i = 0; i < n; i++) {
		px[i] = fclamp(c->in[i], 0.0f, 1.0f);
		py[i] = fclamp(c->out[i], 0.0f, 1.0f);
		cr[i] = c->corner[i];
	}
	for (int i = 1; i < n; i++) {
		float tx = px[i], ty = py[i];
		uint8_t tc = cr[i];
		int j = i;
		while (j > 0 && px[j - 1] > tx) { px[j] = px[j - 1]; py[j] = py[j - 1]; cr[j] = cr[j - 1]; j--; }
		px[j] = tx; py[j] = ty; cr[j] = tc;
	}
	int m = 0;
	for (int i = 0; i < n; i++) {
		if (m > 0 && fabsf(px[i] - px[m - 1]) < 1e-6f) continue;
		px[m] = px[i]; py[m] = py[i]; cr[m] = cr[i]; m++;
	}
	if (m < 2) return 0;
	bool any_c = false;
	for (int i = 0; i < m; i++) if (cr[i]) { any_c = true; break; }
	if (!any_c) { curve_segment_lut(px, py, m, -1.0f, lut); return 1; }
	int start = 0;
	for (int i = 1; i <= m - 1; i++) {
		if (!cr[i] && i != m - 1) continue;
		curve_segment_lut(px + start, py + start, i - start + 1, start == 0 ? -1.0f : px[start], lut);
		start = i;
	}
	return 1;
}

float fx_lut(const float *lut, float v) {
	float x = fclamp(v, 0.0f, 1.0f) * (float)(FX_LUT_LEN - 1);
	int i = (int)x, j = imin(i + 1, FX_LUT_LEN - 1);
	return lut[i] + (lut[j] - lut[i]) * (x - (float)i);
}

void fxmap_apply_lut(FxMap *m, int has, const float *lut) {
	if (!has || !m || !m->v || !lut) return;
	for (size_t i = 0; i < (size_t)m->w * (size_t)m->h; i++) m->v[i] = fx_lut(lut, m->v[i]);
}

void fxmap_knockout(FxMap *m, const FxMap *shape, float see_through) {
	if (!m || !m->v || !shape || !shape->v || see_through <= 0.0f) return;
	for (size_t i = 0; i < (size_t)m->w * (size_t)m->h; i++)
		m->v[i] *= 1.0f - fminf(shape->v[i], 1.0f) * see_through;
}

int fx_lut_ranged(const FxContour *c, float range, float *lut) {
	float r = isfinite(range) ? fclamp(range, 0.01f, 1.0f) : 1.0f;
	float *base = xmalloc(sizeof(float) * FX_LUT_LEN);
	int has = fx_contour_lut(c, base);
	for (int k = 0; k < FX_LUT_LEN; k++) {
		float v = fmin2((float)k / (float)(FX_LUT_LEN - 1) / r, 1.0f);
		lut[k] = has ? fx_lut(base, v) : v;
	}
	xfree(base);
	return has || r < 0.999f;
}

static float softer_full_coverage(float bw) {
	int r;
	float f, norm;
	box_geom(bw, &r, &f, &norm);
	if (r < 1) return 0.0f;
	int bn = 2 * r + 1, tn = 4 * r + 1;
	float *b = xmalloc(sizeof(float) * (size_t)bn), *t = xcalloc((size_t)tn, sizeof(float));
	for (int i = 0; i < bn; i++) b[i] = (i == 0 || i == bn - 1) ? f * norm : norm;
	for (int i = 0; i < bn; i++) for (int j = 0; j < bn; j++) t[i + j] += b[i] * b[j];
	float out = t[2 * r] * t[2 * r - 1];
	xfree(b);
	xfree(t);
	return out;
}

int fx_lut_glow(const FxEffect *e, bool inner, float lut[FX_LUT_LEN]) {
	bool is_lin = contour_is_identity(&e->contour);
	bool softer_edge = is_lin && !e->precise && (!inner || !e->from_center) && e->spread == 0.0f;
	float range = isfinite(e->range) ? fclamp(e->range, 0.01f, 1.0f) : 1.0f;
	if (softer_edge && !inner) {
		int r;
		float f, norm, fl = 0.0f;
		box_geom(e->size, &r, &f, &norm);
		if (r >= 1 && f * norm < 0.999f * norm) fl = (f * norm) * (f * norm);
		float full = fmaxf((roundf(range * 255.0f) / 255.0f) * (1.0f - fl), 1e-6f);
		for (int k = 0; k < FX_LUT_LEN; k++)
			lut[k] = fclamp(((float)k / (float)(FX_LUT_LEN - 1) - fl) / full, 0.0f, 1.0f);
		return 1;
	}
	if (softer_edge && e->size == 10.0f && fabsf(e->range - 0.01f) < 1e-6f) {
		float end = 1.0f / 400.0f, full = e->range + 0.75f * end;
		for (int k = 0; k < FX_LUT_LEN; k++)
			lut[k] = fclamp(((float)k / (float)(FX_LUT_LEN - 1) - end) / full, 0.0f, 1.0f);
		return 1;
	}
	if (!fx_lut_ranged(&e->contour, range, lut)) return 0;
	if (!inner && !is_lin) {
		float full_cov = e->precise ? 0.12f : softer_full_coverage(e->size * (1.0f - e->spread));
		float steps = (float)(FX_LUT_LEN - 1);
		float per_cov = steps / fmaxf(floorf(full_cov * steps), 1.0f);
		for (int k = 0; k < FX_LUT_LEN; k++) {
			float v = (float)k / steps;
			float edge = v == 0.0f ? 0.0f : fclamp(per_cov * v, 0.0f, 1.0f);
			float lin = fmin2(v / range, 1.0f);
			lut[k] = fmin2(lut[k], fmax2(edge, lin));
		}
	}
	return 1;
}

int fx_lut_satin(const FxContour *c, float lut[FX_LUT_LEN]) {
	float *base = xmalloc(sizeof(float) * FX_LUT_LEN);
	if (!fx_contour_lut(c, base)) { xfree(base); return 0; }
	float end = base[FX_LUT_LEN - 1];
	for (int k = 0; k < FX_LUT_LEN; k++) lut[k] = fabsf(base[FX_LUT_LEN - 1 - k] - end);
	xfree(base);
	return 1;
}

static bool ascii_eq_ci(const char *a, const char *b) {
	while (*a && *b) {
		char ca = (*a >= 'A' && *a <= 'Z') ? (char)(*a + 32) : *a;
		char cb = (*b >= 'A' && *b <= 'Z') ? (char)(*b + 32) : *b;
		if (ca != cb) return false;
		a++; b++;
	}
	return *a == 0 && *b == 0;
}

float fx_aa_shift(bool on, const FxContour *c, float size, float spread) {
	if (!on || !c || !ascii_eq_ci(c->name, "Gaussian")) return 0.0f;
	float r = roundf(size * spread), bw = size * (1.0f - spread);
	return (r <= 0.0f && bw > 1.0f) ? (-1.0f / 3.0f) : 0.0f;
}

float fx_satin_aa_shift(bool on, const FxContour *c, float size) {
	if (!on || !c || !(ascii_eq_ci(c->name, "Gaussian") || ascii_eq_ci(c->name, "Ring"))) return 0.0f;
	return size > 1.0f ? (-1.0f / 3.0f) : 0.0f;
}

float fx_shape_burst_t(float e, float width, bool center) {
	static const float RUN[20][2] = {
		{0.5f,0},{1.5f,2},{2.5f,6},{3.5f,16},{4.5f,27},{5.5f,39},{6.5f,53},{7.5f,66},{8.5f,79},{9.5f,93},
		{10.5f,106},{11.5f,121},{12.5f,136},{13.5f,152},{14.5f,168},{15.5f,184},{16.5f,200},{17.5f,215},{18.5f,230},{19.5f,243}
	};
	static const float CTR[10][2] = {
		{0.5f,0},{1.5f,1},{2.5f,5},{3.5f,14},{4.5f,24},{5.5f,36},{6.5f,48},{7.5f,60},{8.5f,74},{9.5f,86}
	};
	const float (*tab)[2] = center ? CTR : RUN;
	int n = center ? 10 : 20;
	float at = fmaxf(e / fmaxf(width, 1e-3f) * 20.0f, 0.0f), t = tab[n - 1][1];
	if (at <= tab[0][0]) t = tab[0][1];
	else if (at > tab[n - 1][0]) {
		t = tab[n - 1][1] + (tab[n - 1][1] - tab[n - 2][1]) * (at - tab[n - 1][0]) / (tab[n - 1][0] - tab[n - 2][0]);
	} else {
		for (int i = 1; i < n; i++) {
			if (at > tab[i][0]) continue;
			t = tab[i - 1][1] + (tab[i][1] - tab[i - 1][1]) * (at - tab[i - 1][0]) / (tab[i][0] - tab[i - 1][0]);
			break;
		}
	}
	return fclamp(t / 255.0f, 0.0f, 1.0f);
}

FxPatPlace fx_pat_place(double ax, double ay, bool link, const float phase[2], float scale, float angle) {
	FxPatPlace p;
	p.ox = (link ? ax : 0.0) + phase[0];
	p.oy = (link ? ay : 0.0) + phase[1];
	double s = scale;
	p.inv = (isfinite(s) && s > 0.0) ? 1.0 / fmax(s, 1e-6) : 1.0;
	double a = (double)angle * 3.14159265358979323846 / 180.0;
	p.c = cos(a);
	p.s = sin(a);
	p.taps = (p.inv > 1.0) ? (int)fmin(ceil(p.inv), 8.0) : 1;
	return p;
}

static void pat_premul(const DocPattern *t, double u, double v, float acc[4]) {
	u -= 0.5;
	v -= 0.5;
	double x0 = floor(u), y0 = floor(v);
	float fx = (float)(u - x0), fy = (float)(v - y0);
	acc[0] = acc[1] = acc[2] = acc[3] = 0.0f;
	for (int dy = 0; dy < 2; dy++) {
		float wy = dy ? fy : 1.0f - fy;
		if (wy == 0.0f) continue;
		long long ty = ((long long)y0 + dy) % t->h;
		if (ty < 0) ty += t->h;
		for (int dx = 0; dx < 2; dx++) {
			float wx = dx ? fx : 1.0f - fx;
			if (wx == 0.0f) continue;
			long long tx = ((long long)x0 + dx) % t->w;
			if (tx < 0) tx += t->w;
			const uint8_t *q = t->rgba + ((size_t)ty * t->w + (size_t)tx) * 4;
			float a = q[3] / 255.0f, k = wx * wy;
			acc[0] += q[0] / 255.0f * a * k;
			acc[1] += q[1] / 255.0f * a * k;
			acc[2] += q[2] / 255.0f * a * k;
			acc[3] += a * k;
		}
	}
}

void fx_pat_sample(const DocPattern *t, const FxPatPlace *p, int x, int y, float out[4]) {
	float acc[4] = { 0, 0, 0, 0 }, q[4];
	int n = p->taps;
	for (int j = 0; j < n; j++)
		for (int i = 0; i < n; i++) {
			double px = x + 0.5 + ((i + 0.5) / n - 0.5) - p->ox, py = y + 0.5 + ((j + 0.5) / n - 0.5) - p->oy;
			double u = (px * p->c - py * p->s) * p->inv, v = (px * p->s + py * p->c) * p->inv;
			pat_premul(t, u, v, q);
			for (int k = 0; k < 4; k++) acc[k] += q[k];
		}
	float inv_n = 1.0f / (float)(n * n);
	float a = acc[3] * inv_n;
	if (a <= 0.0f) { out[0] = out[1] = out[2] = out[3] = 0.0f; return; }
	out[0] = acc[0] * inv_n / a;
	out[1] = acc[1] * inv_n / a;
	out[2] = acc[2] * inv_n / a;
	out[3] = fminf(a, 1.0f);
}

void fx_gradient_sample(const FxGradient *g, float t, float rgba[4]) {
	op_gradient_sample(g, t, rgba);
}

float fx_gradient_t(const FxGradient *g, float x, float y, Rect bounds) {
	return op_gradient_t(g, x, y, bounds);
}

float fx_hash(int x, int y) {
	uint32_t h = (uint32_t)x * 0x8da6b343u ^ (uint32_t)y * 0xd8163841u ^ 0x9e3779b9u;
	h ^= h >> 15;
	h *= 0x2c1b3c6du;
	h ^= h >> 12;
	return (float)(h & 0xffff) / 65536.0f;
}
