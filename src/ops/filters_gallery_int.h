/* Internal helpers and window buffer for Filter Gallery (L2). */
#ifndef PC_FILTERS_GALLERY_INT_H
#define PC_FILTERS_GALLERY_INT_H

#include "filters_gallery.h"
#include "trace/alloc.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define FG_PI ((float)M_PI)
#define FG_TAU (2.0f * (float)M_PI)
#define FG_FRAC_1_SQRT2 0.70710678118654752440f

typedef struct {
	int x0, y0;
	int w, h;
	int bx0, by0, bw, bh;
	float *c; /* 3 floats per pixel (sRGB straight RGB) */
} FgWin;

static inline float fg_clamp(float v, float lo, float hi) {
	return v < lo ? lo : (v > hi ? hi : v);
}

static inline float fg_clamp01(float v) {
	return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
}

static inline int fg_iclamp(int v, int lo, int hi) {
	return v < lo ? lo : (v > hi ? hi : v);
}

static inline float fg_rem_euclid_f(float x, float m) {
	float r = fmodf(x, m);
	if (r < 0.0f) r += m;
	return r;
}

static inline int fg_rem_euclid_i(int x, int m) {
	int r = x % m;
	return r < 0 ? r + m : r;
}

static inline float fg_smoothstep(float e0, float e1, float x) {
	if (fabsf(e1 - e0) < 1e-9f) return x >= e1 ? 1.0f : 0.0f;
	float t = fg_clamp01((x - e0) / (e1 - e0));
	return t * t * (3.0f - 2.0f * t);
}

static inline float fg_lum(const float *p) {
	return 0.299f * p[0] + 0.587f * p[1] + 0.114f * p[2];
}

static inline void fg_mix3(const float *a, const float *b, float t, float *out) {
	out[0] = a[0] + (b[0] - a[0]) * t;
	out[1] = a[1] + (b[1] - a[1]) * t;
	out[2] = a[2] + (b[2] - a[2]) * t;
}

static inline float fg_posterize(float v, float levels) {
	float l = fmaxf(levels - 1.0f, 1.0f);
	return roundf(fg_clamp01(v) * l) / l;
}

static inline void fg_saturate(const float *p, float k, float *out) {
	float l = fg_lum(p);
	out[0] = l + (p[0] - l) * k;
	out[1] = l + (p[1] - l) * k;
	out[2] = l + (p[2] - l) * k;
}

static inline float fg_hash01(int x, int y, uint32_t c, uint32_t seed) {
	uint32_t h = ((uint32_t)x * 0x8da6b343u) ^ ((uint32_t)y * 0xd8163841u) ^
	             (c * 0xcb1ab31fu) ^ (seed * 0x9e3779b9u);
	h ^= h >> 16;
	h *= 0x7feb352du;
	h ^= h >> 15;
	h *= 0x846ca68bu;
	h ^= h >> 16;
	return (float)(h >> 8) / (float)(1u << 24);
}

static inline float fg_vnoise(float x, float y, uint32_t seed) {
	int ix = (int)floorf(x), iy = (int)floorf(y);
	float tx = x - (float)ix, ty = y - (float)iy;
	float sx = tx * tx * (3.0f - 2.0f * tx);
	float sy = ty * ty * (3.0f - 2.0f * ty);
	float h00 = fg_hash01(ix, iy, 0, seed), h10 = fg_hash01(ix + 1, iy, 0, seed);
	float h01 = fg_hash01(ix, iy + 1, 0, seed), h11 = fg_hash01(ix + 1, iy + 1, 0, seed);
	float top = h00 + (h10 - h00) * sx;
	float bot = h01 + (h11 - h01) * sx;
	return top + (bot - top) * sy;
}

static inline float fg_fbm(float x, float y, uint32_t seed) {
	return fg_vnoise(x, y, seed) * 0.57f +
	       fg_vnoise(x * 2.03f, y * 2.03f, seed ^ 0x51u) * 0.29f +
	       fg_vnoise(x * 4.1f, y * 4.1f, seed ^ 0xa3u) * 0.14f;
}

static inline void fg_win_at(const FgWin *w, int doc_x, int doc_y, float *out) {
	int xx = fg_iclamp(doc_x - w->x0, 0, w->w - 1);
	int yy = fg_iclamp(doc_y - w->y0, 0, w->h - 1);
	const float *p = w->c + ((size_t)yy * (size_t)w->w + (size_t)xx) * 3u;
	out[0] = p[0]; out[1] = p[1]; out[2] = p[2];
}

static inline void fg_win_sample(const FgWin *w, float doc_x, float doc_y, float *out) {
	float fx = fg_clamp(doc_x - 0.5f - (float)w->x0, 0.0f, (float)(w->w - 1));
	float fy = fg_clamp(doc_y - 0.5f - (float)w->y0, 0.0f, (float)(w->h - 1));
	int x0 = (int)floorf(fx), y0 = (int)floorf(fy);
	int x1 = x0 + 1 < w->w ? x0 + 1 : w->w - 1;
	int y1 = y0 + 1 < w->h ? y0 + 1 : w->h - 1;
	float ax = fx - (float)x0, ay = fy - (float)y0;
	const float *p00 = w->c + ((size_t)y0 * (size_t)w->w + (size_t)x0) * 3u;
	const float *p10 = w->c + ((size_t)y0 * (size_t)w->w + (size_t)x1) * 3u;
	const float *p01 = w->c + ((size_t)y1 * (size_t)w->w + (size_t)x0) * 3u;
	const float *p11 = w->c + ((size_t)y1 * (size_t)w->w + (size_t)x1) * 3u;
	for (int c = 0; c < 3; c++) {
		float top = p00[c] + (p10[c] - p00[c]) * ax;
		float bot = p01[c] + (p11[c] - p01[c]) * ax;
		out[c] = top + (bot - top) * ay;
	}
}

/* Shared geometry/blur/texture helpers (filters_gallery_util.c) */
void fg_box_blur_n(float *buf, size_t w, size_t h, size_t n, size_t r);
void fg_gauss_box_radii(float sigma, size_t out_radii[3]);
int fg_gs(float sigma);
void fg_gauss_blur_n(float *buf, size_t w, size_t h, size_t n, float sigma);
void fg_blur1(float *p, size_t w, size_t h, float sigma);
void fg_blur3(float *c, size_t w, size_t h, float sigma);
void fg_sobel(const float *p, size_t w, size_t h, float *gx, float *gy);
float *fg_grad_mag(const float *p, size_t w, size_t h);
void fg_line_blur(float *buf, size_t n, size_t w, size_t h, int dx, int dy, size_t r);
void fg_direction(const char *name, int *dx, int *dy);
void fg_kuwahara(FgWin *win, size_t r);
int fg_kuwahara_reach(size_t r);
void fg_unsharp(FgWin *win, float sigma, float amount);
float fg_strokes(int x, int y, int dx, int dy, float len, float wid, uint32_t seed);
void fg_paint_stroke(const FgWin *src, int x, int y, int dx, int dy, float len, float wid,
                     uint32_t seed, float *out_px, float *out_t);
void fg_light_dir(const char *name, float *lx, float *ly);
float fg_shade(float gx, float gy, float lx, float ly, float k);
float fg_texture_val(const char *kind, float x, float y, float scale);
void fg_texturize(FgWin *win, const char *kind, float scaling, float relief, const char *light, bool invert);
void fg_texturize_wt(FgWin *win, const char *kind, float scaling, float relief, const char *light, bool invert,
                     float (*wt_fn)(const float *px, void *ctx), void *ctx);
void fg_cell_point(int cx, int cy, float cell, uint32_t seed, float ox, float oy, float *px, float *py);
void fg_voronoi(float x, float y, float cell, uint32_t seed, float *d1, float *d2, float *p1x, float *p1y);
void fg_highlights(float *p, float l, float area, float intensity);
const float *fg_halftone_dot_ranks(void);
void fg_halftone_offsets(float gain, float out[256]);
float *fg_win_lum_alloc(const FgWin *win);
float *fg_win_clone_c(const FgWin *win);
const char *fg_effect_choice(const GalleryEffect *e, const char *key);
bool fg_effect_flag(const GalleryEffect *e, const char *key);

/* Category effect dispatchers */
bool fg_apply_cutout(const GalleryEffect *e, FgWin *win);
bool fg_apply_artistic(const GalleryEffect *e, FgWin *win);
bool fg_apply_brush(const GalleryEffect *e, FgWin *win);
bool fg_apply_sketch(const GalleryEffect *e, FgWin *win);
bool fg_apply_texture(const GalleryEffect *e, FgWin *win);

/* Cutout internal structures (filters_gallery_cutout*.c) */
typedef struct {
	float x, y;
} CutoutPt;

typedef struct {
	CutoutPt *pts;
	size_t n;
	bool closed;
	uint32_t left_reg, right_reg;
	float bbox[4];
} CutoutChain;

typedef struct {
	int levels;
	float simplicity;
	float fidelity;
} CutoutSettings;

void fg_cutout_follow_edges(const uint32_t *reg, const float *colours, size_t n_colours,
                            const float *c, size_t w, size_t h,
                            CutoutChain **out_chains, size_t *out_n);
void fg_cutout_fit_chain(CutoutChain *ch, const CutoutSettings *s);

#endif
