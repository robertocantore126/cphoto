/* The maps, tables and gradient sampling the layer effects paint through (psd_fx_map.h). Port of
 * photocraft-compose's effects/{blur,distance,paint}.rs: the tent blur is two box passes with
 * fractional end taps, the distance fields are the exact squared Euclidean transform (PhotoCraft's
 * chamfer differs by under 0.5 px on a soft edge), and the contour and gradient tables are the
 * same interpolations. Everything here is single-threaded and allocates once per call. */
#define PC_MEM_TAG MEM_IO
#include "psd_fx_map.h"
#include "psd_fx_dist.h"
#include "plat.h"

#define FX_EPS (0.5f / 255.0f)
#define FX_FAR 1.0e12f
#define FX_PI 3.14159265358979f

FxMap fxmap_new(int w, int h, float fill) {
	FxMap m = { 0, 0, NULL };
	if (w <= 0 || h <= 0) return m;
	m.w = w;
	m.h = h;
	m.v = xmalloc(sizeof(float) * (size_t)w * (size_t)h);
	if (fill == 0.0f) memset(m.v, 0, sizeof(float) * (size_t)w * (size_t)h);
	else for (size_t i = 0; i < (size_t)w * (size_t)h; i++) m.v[i] = fill;
	return m;
}

void fxmap_free(FxMap *m) {
	if (!m) return;
	xfree(m->v);
	m->v = NULL;
	m->w = m->h = 0;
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

void fxmap_shift(FxMap *dst, const FxMap *src, float dx, float dy, float outside) {
	if (!dst->v || dst->w != src->w || dst->h != src->h) return;
	if (!isfinite(dx)) dx = 0.0f;
	if (!isfinite(dy)) dy = 0.0f;
	float fx = floorf(dx), fy = floorf(dy), ax = dx - fx, ay = dy - fy;
	int ix = (int)fclamp(fx, -1.0e6f, 1.0e6f), iy = (int)fclamp(fy, -1.0e6f, 1.0e6f);
	for (int y = 0; y < src->h; y++)
		for (int x = 0; x < src->w; x++) {
			int sx = x - ix, sy = y - iy;
			float v00 = fxmap_at_o(src, sx, sy, outside), v10 = fxmap_at_o(src, sx - 1, sy, outside);
			float v01 = fxmap_at_o(src, sx, sy - 1, outside), v11 = fxmap_at_o(src, sx - 1, sy - 1, outside);
			float top = v00 * (1.0f - ax) + v10 * ax, bot = v01 * (1.0f - ax) + v11 * ax;
			dst->v[(size_t)y * src->w + x] = top * (1.0f - ay) + bot * ay;
		}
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
	for (int i = x0 - (r - 1); i <= x0 + (r - 1); i++) inner += (double)at0(src, n, i);
	for (int k = 0; k < dn; k++) {
		int x = x0 + k;
		dst[k] = (float)((inner + (double)f * (double)(at0(src, n, x - r) + at0(src, n, x + r))) * (double)norm);
		inner += (double)at0(src, n, x + r) - (double)at0(src, n, x - r + 1);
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

void fxmap_tent(FxMap *m, float width) {
	if (!m->v) return;
	int r, size = imax(m->w, m->h);
	float f, norm;
	box_geom(width, &r, &f, &norm);
	if (r == 0) return;
	size_t stride = (size_t)size * 2 + (size_t)(size + 2 * r);
	if ((size_t)m->w * m->h >= 16384 && cphoto_env_on("CPHOTO_FX_CACHE")) {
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
	FxMap d = fxmap_chamfer(m, false);
	for (size_t i = 0; i < (size_t)m->w * (size_t)m->h; i++) {
		float dv = d.v[i], o = m->v[i];
		m->v[i] = dv < 0.0f ? fmin2(1.0f, o + r) : fmax2(o, fclamp(r + 0.5f - dv, 0.0f, 1.0f));
	}
	fxmap_free(&d);
}

/* ---- contours and gradients ---- */

int fx_contour_lut(const FxContour *c, float *lut) {
	if (!c || c->n < 2) return 0;
	if (c->n == 2 && c->in[0] <= 0.0f && c->out[0] <= 0.0f && c->in[1] >= 1.0f && c->out[1] >= 1.0f) return 0;
	for (int k = 0; k < 256; k++) {
		float v = (float)k / 255.0f, y;
		if (v <= c->in[0]) y = c->out[0];
		else if (v >= c->in[c->n - 1]) y = c->out[c->n - 1];
		else {
			y = c->out[c->n - 1];
			for (int i = 1; i < c->n; i++) {
				if (v > c->in[i]) continue;
				float span = c->in[i] - c->in[i - 1];
				float t = span > 1e-6f ? (v - c->in[i - 1]) / span : 0.0f;
				y = c->out[i - 1] + (c->out[i] - c->out[i - 1]) * t;
				break;
			}
		}
		lut[k] = fclamp(y, 0.0f, 1.0f);
	}
	return 1;
}

float fx_lut(const float *lut, float v) {
	float x = fclamp(v, 0.0f, 1.0f) * 255.0f;
	int i = (int)x, j = imin(i + 1, 255);
	return lut[i] + (lut[j] - lut[i]) * (x - (float)i);
}

int fx_lut_ranged(const FxContour *c, float range, float lut[256]) {
	float base[256];
	int has = fx_contour_lut(c, base);
	float r = isfinite(range) ? fclamp(range, 0.01f, 1.0f) : 1.0f;
	for (int k = 0; k < 256; k++) {
		float v = fmin2((float)k / 255.0f / r, 1.0f);
		lut[k] = has ? fx_lut(base, v) : v;
	}
	return has || r < 0.999f;
}

int fx_lut_satin(const FxContour *c, float lut[256]) {
	float base[256];
	if (!fx_contour_lut(c, base)) return 0;
	float end = base[255];
	for (int k = 0; k < 256; k++) lut[k] = fabsf(base[255 - k] - end);
	return 1;
}

void fx_gradient_sample(const FxGradient *g, float t, float rgba[4]) {
	float v = fclamp(t, 0.0f, 1.0f);
	if (g->nc <= 0) { rgba[0] = rgba[1] = rgba[2] = v; }
	else if (g->nc == 1 || v <= g->cat[0]) memcpy(rgba, g->crgb[0], sizeof(float) * 3);
	else if (v >= g->cat[g->nc - 1]) memcpy(rgba, g->crgb[g->nc - 1], sizeof(float) * 3);
	else {
		memcpy(rgba, g->crgb[g->nc - 1], sizeof(float) * 3);
		for (int i = 1; i < g->nc; i++) {
			if (v > g->cat[i]) continue;
			float span = g->cat[i] - g->cat[i - 1];
			float k = span > 1e-6f ? (v - g->cat[i - 1]) / span : 0.0f;
			for (int c = 0; c < 3; c++) rgba[c] = g->crgb[i - 1][c] + (g->crgb[i][c] - g->crgb[i - 1][c]) * k;
			break;
		}
	}
	rgba[3] = 1.0f;
	if (g->na <= 0) return;
	if (g->na == 1 || v <= g->aat[0]) { rgba[3] = g->aalpha[0]; return; }
	if (v >= g->aat[g->na - 1]) { rgba[3] = g->aalpha[g->na - 1]; return; }
	for (int i = 1; i < g->na; i++) {
		if (v > g->aat[i]) continue;
		float span = g->aat[i] - g->aat[i - 1];
		float k = span > 1e-6f ? (v - g->aat[i - 1]) / span : 0.0f;
		rgba[3] = g->aalpha[i - 1] + (g->aalpha[i] - g->aalpha[i - 1]) * k;
		return;
	}
}

static void grad_units(float angle, float w, float h, float *chord, float *len) {
	float rad = angle * FX_PI / 180.0f, s = sinf(rad), c = cosf(rad);
	*len = fmaxf(sqrtf(c * w * c * w + s * h * s * h), 1.0f);
	*chord = fmaxf(fmin2(w / fmaxf(fabsf(c), 1e-6f), h / fmaxf(fabsf(s), 1e-6f)), 1.0f);
}

float fx_gradient_t(const FxGradient *g, float x, float y, Rect bounds) {
	float w = (float)imax(rect_w(bounds), 1), h = (float)imax(rect_h(bounds), 1);
	float cx = (float)bounds.x0 + w * 0.5f, cy = (float)bounds.y0 + h * 0.5f;
	float rad = g->angle * FX_PI / 180.0f, s = sinf(rad), c = cosf(rad);
	float dx = x - cx, dy = y - cy, along = dx * c - dy * s, across = dx * s + dy * c;
	float chord, len, sc = fmaxf(g->scale, 1e-3f), t;
	grad_units(g->angle, w, h, &chord, &len);
	chord *= sc;
	len *= sc;
	switch (g->style) {
	case FX_GRAD_RADIAL: t = sqrtf(dx * dx + dy * dy) / (len * 0.5f); break;
	case FX_GRAD_DIAMOND: t = (fabsf(along) + fabsf(across)) / (len * 0.5f); break;
	case FX_GRAD_ANGLE:
		t = (rad - atan2f(-dy, dx)) / (2.0f * FX_PI);
		t -= floorf(t);
		break;
	case FX_GRAD_REFLECTED: t = fabsf((along - 0.5f * (c - s)) / (chord * 0.5f)); break;
	default: t = (along - 0.5f * (c - s)) / chord + 0.5f; break;
	}
	t = fclamp(t, 0.0f, 1.0f);
	return g->reverse ? 1.0f - t : t;
}

float fx_hash(int x, int y) {
	uint32_t h = (uint32_t)x * 0x8da6b343u ^ (uint32_t)y * 0xd8163841u ^ 0x9e3779b9u;
	h ^= h >> 15;
	h *= 0x2c1b3c6du;
	h ^= h >> 12;
	return (float)(h & 0xffff) / 65536.0f;
}
