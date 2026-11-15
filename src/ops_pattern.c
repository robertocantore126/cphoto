#define PC_MEM_TAG MEM_SCRATCH
#include "ops.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

static void put_px(uint8_t *dst, int idx, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
	dst[idx * 4 + 0] = r;
	dst[idx * 4 + 1] = g;
	dst[idx * 4 + 2] = b;
	dst[idx * 4 + 3] = a;
}

static void rgba_to_u8(const float c[4], uint8_t u[4]) {
	for (int i = 0; i < 4; i++) u[i] = (uint8_t)(fclamp(c[i], 0.0f, 1.0f) * 255.0f + 0.5f);
}

static void gen_checker(uint8_t *out, int w, int h, const uint8_t fg[4], const uint8_t bg[4]) {
	for (int y = 0; y < h; y++)
		for (int x = 0; x < w; x++) {
			const uint8_t *c = (((x / 8) + (y / 8)) & 1) == 0 ? fg : bg;
			put_px(out, y * w + x, c[0], c[1], c[2], c[3]);
		}
}

static void gen_stripes(uint8_t *out, int w, int h, const uint8_t fg[4], const uint8_t bg[4]) {
	for (int y = 0; y < h; y++)
		for (int x = 0; x < w; x++) {
			int d = (x + y) % 8;
			const uint8_t *c = d < 3 ? fg : bg;
			put_px(out, y * w + x, c[0], c[1], c[2], c[3]);
		}
}

static void gen_dots(uint8_t *out, int w, int h, const uint8_t fg[4], const uint8_t bg[4]) {
	for (int y = 0; y < h; y++)
		for (int x = 0; x < w; x++) {
			float dx = (float)x + 0.5f - (float)w * 0.5f;
			float dy = (float)y + 0.5f - (float)h * 0.5f;
			float dist = sqrtf(dx * dx + dy * dy);
			float t = fclamp(3.7f - dist, 0.0f, 1.0f);
			uint8_t u[4];
			for (int k = 0; k < 4; k++) u[k] = (uint8_t)(bg[k] + (fg[k] - bg[k]) * t + 0.5f);
			put_px(out, y * w + x, u[0], u[1], u[2], u[3]);
		}
}

static void gen_crosshatch(uint8_t *out, int w, int h, const uint8_t fg[4], const uint8_t bg[4]) {
	for (int y = 0; y < h; y++)
		for (int x = 0; x < w; x++) {
			bool line = (x % 8 == 0) || (y % 8 == 0);
			const uint8_t *c = line ? fg : bg;
			put_px(out, y * w + x, c[0], c[1], c[2], c[3]);
		}
}

static void gen_brick(uint8_t *out, int w, int h, const uint8_t fg[4], const uint8_t bg[4]) {
	for (int y = 0; y < h; y++)
		for (int x = 0; x < w; x++) {
			bool mortar = (y == 0 || y == 8 || (y < 8 && x == 0) || (y >= 8 && x == 16));
			const uint8_t *c = mortar ? bg : fg;
			put_px(out, y * w + x, c[0], c[1], c[2], c[3]);
		}
}

static void gen_hex(uint8_t *out, int w, int h, const uint8_t fg[4], const uint8_t bg[4]) {
	for (int y = 0; y < h; y++)
		for (int x = 0; x < w; x++) {
			int px = x % 14, py = y % 12;
			int d1 = abs(px - 7), d2 = abs(py - 6);
			bool edge = (py == 0 && d1 >= 4) || (py == 6 && d1 <= 3) || (abs(d1 * 6 - (6 - d2) * 3) <= 4 && d2 > 0);
			const uint8_t *c = edge ? fg : bg;
			put_px(out, y * w + x, c[0], c[1], c[2], c[3]);
		}
}

void op_pattern_generate(PatternKind kind, const PatternTile *custom, const float fg[4], const float bg[4], PatternTile *out) {
	memset(out, 0, sizeof *out);
	if (kind == PAT_CUSTOM && custom && custom->rgba && custom->w > 0 && custom->h > 0) {
		size_t bytes = (size_t)custom->w * custom->h * 4;
		out->w = custom->w;
		out->h = custom->h;
		out->rgba = xmalloc(bytes);
		memcpy(out->rgba, custom->rgba, bytes);
		return;
	}
	uint8_t uf[4], ub[4];
	rgba_to_u8(fg, uf);
	rgba_to_u8(bg, ub);
	out->w = kind == PAT_BRICK ? 32 : (kind == PAT_HEX_GRID ? 28 : 16);
	out->h = 16;
	out->rgba = xmalloc((size_t)out->w * out->h * 4);
	switch (kind) {
		case PAT_DIAGONAL_STRIPES: gen_stripes(out->rgba, out->w, out->h, uf, ub); break;
		case PAT_DOTS: gen_dots(out->rgba, out->w, out->h, uf, ub); break;
		case PAT_CROSSHATCH: gen_crosshatch(out->rgba, out->w, out->h, uf, ub); break;
		case PAT_BRICK: gen_brick(out->rgba, out->w, out->h, uf, ub); break;
		case PAT_HEX_GRID: gen_hex(out->rgba, out->w, out->h, uf, ub); break;
		default: gen_checker(out->rgba, out->w, out->h, uf, ub); break;
	}
}

void pattern_tile_free(PatternTile *t) {
	if (!t) return;
	xfree(t->rgba);
	t->rgba = NULL;
	t->w = t->h = 0;
}

bool op_define_pattern(const Document *d, const Layer *l, Rect area, PatternTile *out) {
	memset(out, 0, sizeof *out);
	if (!d) return false;
	Rect r = rect_isect(area, doc_bounds(d));
	if (rect_is_empty(r)) r = doc_bounds(d);
	int w = imin(rect_w(r), 4096), h = imin(rect_h(r), 4096);
	if (w <= 0 || h <= 0) return false;
	r.x1 = r.x0 + w;
	r.y1 = r.y0 + h;
	out->w = w;
	out->h = h;
	out->rgba = xmalloc((size_t)w * h * 4);
	op_read_source_region_u8(d, l, r, l == NULL, out->rgba);
	if (d->has_selection) {
		float *mask = xmalloc((size_t)w * h * sizeof(float));
		surface_read_mask_region(&d->selection, r, mask);
		for (int i = 0; i < w * h; i++) {
			float a = fclamp(mask[i], 0.0f, 1.0f);
			out->rgba[i * 4 + 3] = (uint8_t)(out->rgba[i * 4 + 3] * a + 0.5f);
		}
		xfree(mask);
	}
	return true;
}

static void sample_tile_bilinear(const PatternTile *p, float u, float v, float out[4]) {
	float fu = u - floorf(u / (float)p->w) * (float)p->w;
	float fv = v - floorf(v / (float)p->h) * (float)p->h;
	int x0 = ((int)floorf(fu)) % p->w;
	int y0 = ((int)floorf(fv)) % p->h;
	if (x0 < 0) x0 += p->w;
	if (y0 < 0) y0 += p->h;
	int x1 = (x0 + 1) % p->w, y1 = (y0 + 1) % p->h;
	float tx = fu - floorf(fu), ty = fv - floorf(fv);
	const uint8_t *p00 = p->rgba + ((size_t)y0 * p->w + x0) * 4;
	const uint8_t *p10 = p->rgba + ((size_t)y0 * p->w + x1) * 4;
	const uint8_t *p01 = p->rgba + ((size_t)y1 * p->w + x0) * 4;
	const uint8_t *p11 = p->rgba + ((size_t)y1 * p->w + x1) * 4;
	for (int c = 0; c < 4; c++) {
		float a = (p00[c] + (p10[c] - p00[c]) * tx);
		float b = (p01[c] + (p11[c] - p01[c]) * tx);
		out[c] = (a + (b - a) * ty) * (1.0f / 255.0f);
	}
}

Rect op_fill_pattern(Document *d, Layer *l, const PatternTile *pat, float scale, float angle_deg, BlendMode mode, float opacity, bool preserve_alpha) {
	if (!d || !l || layer_pixels_locked(l) || !pat || !pat->rgba || pat->w <= 0 || pat->h <= 0)
		return rect_make(0, 0, 0, 0);
	if (!cphoto_env_on("CPHOTO_PATTERNS")) {
		float c[4] = { pat->rgba[0] / 255.0f, pat->rgba[1] / 255.0f, pat->rgba[2] / 255.0f, pat->rgba[3] / 255.0f };
		return op_fill(d, l, c, mode, opacity, preserve_alpha);
	}
	Rect r = d->has_selection ? rect_isect(sel_bounds(d), doc_bounds(d)) : doc_bounds(d);
	if (rect_is_empty(r)) return rect_make(0, 0, 0, 0);
	int w = rect_w(r), h = rect_h(r);
	float inv_s = 1.0f / fmax2(scale, 0.05f);
	float rad = -angle_deg * 0.0174532925f;
	float cs = cosf(rad), sn = sinf(rad);
	bool atop = preserve_alpha || layer_alpha_locked(l);
	float *dst = xmalloc((size_t)w * h * 4 * sizeof(float));
	surface_read_rgba_region(&l->pixels, r, dst);
	float *sel = NULL;
	if (d->has_selection) {
		sel = xmalloc((size_t)w * h * sizeof(float));
		surface_read_mask_region(&d->selection, r, sel);
	}
	for (int y = 0; y < h; y++) {
		for (int x = 0; x < w; x++) {
			float sx = (float)(r.x0 + x), sy = (float)(r.y0 + y);
			float u = (sx * cs - sy * sn) * inv_s;
			float v = (sx * sn + sy * cs) * inv_s;
			float src[4], out[4];
			sample_tile_bilinear(pat, u, v, src);
			float eff = opacity * (sel ? sel[y * w + x] : 1.0f);
			if (eff <= 0.0f) continue;
			float *dp = dst + ((size_t)y * w + x) * 4;
			if (atop) composite_atop(mode, dp, src, eff, out);
			else composite(mode, dp, src, eff, out);
			memcpy(dp, out, sizeof out);
		}
	}
	surface_write_rgba_region(&l->pixels, r, dst);
	xfree(dst);
	xfree(sel);
	return r;
}
