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

static void gen_builtin(PatternKind kind, const uint8_t uf[4], const uint8_t ub[4], uint8_t *rgba, int *ow, int *oh) {
	*ow = kind == PAT_BRICK ? 32 : (kind == PAT_HEX_GRID ? 28 : 16);
	*oh = 16;
	switch (kind) {
		case PAT_DIAGONAL_STRIPES: gen_stripes(rgba, *ow, *oh, uf, ub); break;
		case PAT_DOTS: gen_dots(rgba, *ow, *oh, uf, ub); break;
		case PAT_CROSSHATCH: gen_crosshatch(rgba, *ow, *oh, uf, ub); break;
		case PAT_BRICK: gen_brick(rgba, *ow, *oh, uf, ub); break;
		case PAT_HEX_GRID: gen_hex(rgba, *ow, *oh, uf, ub); break;
		default: gen_checker(rgba, *ow, *oh, uf, ub); break;
	}
}

void op_pattern_builtin_tile(PatternKind kind, const float fg[4], const float bg[4], uint8_t *rgba_2048, int *out_w, int *out_h) {
	uint8_t uf[4], ub[4];
	rgba_to_u8(fg, uf);
	rgba_to_u8(bg, ub);
	gen_builtin(kind, uf, ub, rgba_2048, out_w, out_h);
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
	uint8_t tmp[32 * 16 * 4];
	op_pattern_builtin_tile(kind, fg, bg, tmp, &out->w, &out->h);
	size_t bytes = (size_t)out->w * out->h * 4;
	out->rgba = xmalloc(bytes);
	memcpy(out->rgba, tmp, bytes);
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

void op_pattern_sample(const PatternTile *pat, float u, float v, float out[4]) {
	sample_tile_bilinear(pat, u, v, out);
}

void op_gradient_sample(const FxGradient *g, float t, float rgba[4]) {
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

float op_gradient_t(const FxGradient *g, float x, float y, Rect bounds) {
	const float pi = 3.14159265358979323846f;
	float w = (float)imax(rect_w(bounds), 1), h = (float)imax(rect_h(bounds), 1);
	float cx = (float)bounds.x0 + w * 0.5f, cy = (float)bounds.y0 + h * 0.5f;
	float rad = g->angle * pi / 180.0f, s = sinf(rad), c = cosf(rad);
	float dx = x - cx, dy = y - cy, along = dx * c - dy * s, across = dx * s + dy * c;
	float len = fmaxf(sqrtf(c * w * c * w + s * h * s * h), 1.0f);
	float chord = fmaxf(fmin2(w / fmaxf(fabsf(c), 1e-6f), h / fmaxf(fabsf(s), 1e-6f)), 1.0f);
	float sc = fmaxf(g->scale, 1e-3f), t;
	chord *= sc;
	len *= sc;
	switch (g->style) {
	case FX_GRAD_RADIAL: t = sqrtf(dx * dx + dy * dy) / (len * 0.5f); break;
	case FX_GRAD_DIAMOND: t = (fabsf(along) + fabsf(across)) / (len * 0.5f); break;
	case FX_GRAD_ANGLE:
		t = (rad - atan2f(-dy, dx)) / (2.0f * pi);
		t -= floorf(t);
		break;
	case FX_GRAD_REFLECTED: t = fabsf((along - 0.5f * (c - s)) / (chord * 0.5f)); break;
	default: t = (along - 0.5f * (c - s)) / chord + 0.5f; break;
	}
	t = fclamp(t, 0.0f, 1.0f);
	return g->reverse ? 1.0f - t : t;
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
