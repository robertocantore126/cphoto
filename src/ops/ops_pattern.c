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

static inline float grad_srgb_to_lin(float c) {
	return c <= 0.04045f ? c / 12.92f : powf((c + 0.055f) / 1.055f, 2.4f);
}

static inline float grad_lin_to_srgb(float c) {
	c = fclamp(c, 0.0f, 1.0f);
	return c <= 0.0031308f ? 12.92f * c : 1.055f * powf(c, 1.0f / 2.4f) - 0.055f;
}

static void grad_to_oklab(const float rgb[3], float out[3]) {
	float r = grad_srgb_to_lin(fclamp(rgb[0], 0.0f, 1.0f));
	float g = grad_srgb_to_lin(fclamp(rgb[1], 0.0f, 1.0f));
	float b = grad_srgb_to_lin(fclamp(rgb[2], 0.0f, 1.0f));
	float l = cbrtf(fmaxf(0.41222146f * r + 0.53633255f * g + 0.051445995f * b, 0.0f));
	float m = cbrtf(fmaxf(0.2119035f * r + 0.6806995f * g + 0.10739696f * b, 0.0f));
	float s = cbrtf(fmaxf(0.08830246f * r + 0.28171885f * g + 0.6299787f * b, 0.0f));
	out[0] = 0.21045426f * l + 0.7936178f * m - 0.004072047f * s;
	out[1] = 1.9779985f * l - 2.4285922f * m + 0.4505937f * s;
	out[2] = 0.025904037f * l + 0.78277177f * m - 0.80867577f * s;
}

static void grad_from_oklab(const float p[3], float rgb[3]) {
	float l = p[0] + 0.39633778f * p[1] + 0.21580376f * p[2];
	float m = p[0] - 0.105561346f * p[1] - 0.06385417f * p[2];
	float s = p[0] - 0.08948418f * p[1] - 1.2914855f * p[2];
	l = l * l * l; m = m * m * m; s = s * s * s;
	rgb[0] = grad_lin_to_srgb(4.0767417f * l - 3.3077116f * m + 0.23096994f * s);
	rgb[1] = grad_lin_to_srgb(-1.268438f * l + 2.6097574f * m - 0.34131938f * s);
	rgb[2] = grad_lin_to_srgb(-0.0041960863f * l - 0.7034186f * m + 1.7076147f * s);
}

static float grad_bias(float u, float mid, float smooth) {
	u = fclamp(u, 0.0f, 1.0f);
	float m = (mid > 0.0f) ? fclamp(mid, 0.05f, 0.95f) : 0.5f;
	float w = (u <= m) ? (0.5f * u / m) : (0.5f + 0.5f * (u - m) / (1.0f - m));
	float sm = fclamp(smooth, 0.0f, 1.0f);
	if (sm > 1e-4f) {
		float ss = w * w * (3.0f - 2.0f * w);
		w = w + (ss - w) * sm;
	}
	return fclamp(w, 0.0f, 1.0f);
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
			float u = span > 1e-6f ? (v - g->cat[i - 1]) / span : 0.0f;
			float k = grad_bias(u, g->cmid[i - 1], g->smoothness);
			if (g->method == GRAD_METHOD_PERCEPTUAL) {
				float a_lab[3], b_lab[3], m_lab[3];
				grad_to_oklab(g->crgb[i - 1], a_lab);
				grad_to_oklab(g->crgb[i], b_lab);
				for (int c = 0; c < 3; c++) m_lab[c] = a_lab[c] + (b_lab[c] - a_lab[c]) * k;
				grad_from_oklab(m_lab, rgba);
			} else if (g->method == GRAD_METHOD_LINEAR) {
				for (int c = 0; c < 3; c++) {
					float a_lin = grad_srgb_to_lin(g->crgb[i - 1][c]);
					float b_lin = grad_srgb_to_lin(g->crgb[i][c]);
					rgba[c] = grad_lin_to_srgb(a_lin + (b_lin - a_lin) * k);
				}
			} else {
				for (int c = 0; c < 3; c++) rgba[c] = g->crgb[i - 1][c] + (g->crgb[i][c] - g->crgb[i - 1][c]) * k;
			}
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
		float u = span > 1e-6f ? (v - g->aat[i - 1]) / span : 0.0f;
		float k = grad_bias(u, g->amid[i - 1], g->smoothness);
		rgba[3] = g->aalpha[i - 1] + (g->aalpha[i] - g->aalpha[i - 1]) * k;
		return;
	}
}

/* The last tables made: a gradient is asked for once per tile and per effect, and a table costs more than the pixels
 * of a small tile. A table is found by all that op_gradient_sample reads. */
typedef struct { int nc, na, method; float smooth, v[FX_MAX_STOPS * 8]; } LutKey;
enum { LUTS = 64 };
static struct { LutKey key; FxGradLut lut; bool set; } g_luts[LUTS];
static PlatRw g_luts_lock;

void op_gradient_lut_build(const FxGradient *g, FxGradLut *lut) {
	LutKey k;
	memset(&k, 0, sizeof k); /* compared as bytes */
	k.nc = iclamp(g->nc, 0, FX_MAX_STOPS); k.na = iclamp(g->na, 0, FX_MAX_STOPS); k.method = g->method; k.smooth = g->smoothness;
	float *v = k.v;
	for (int i = 0; i < k.nc; i++) { *v++ = g->cat[i]; *v++ = g->cmid[i]; memcpy(v, g->crgb[i], 3 * sizeof *v); v += 3; }
	for (int i = 0; i < k.na; i++) { *v++ = g->aat[i]; *v++ = g->amid[i]; *v++ = g->aalpha[i]; }
	uint64_t h = 1469598103934665603ULL;
	for (size_t i = 0; i < sizeof k / 4; i++) { uint32_t w; memcpy(&w, (const char *)&k + i * 4, 4); h = (h ^ w) * 1099511628211ULL; }
	int at = (int)(h >> 40 & (LUTS - 1));
	plat_rw_shared(&g_luts_lock);
	bool have = g_luts[at].set && memcmp(&g_luts[at].key, &k, sizeof k) == 0;
	if (have) *lut = g_luts[at].lut;
	plat_rw_shared_done(&g_luts_lock);
	if (have) return;
	for (int i = 0; i < FX_GRAD_LUT_N; i++)
		op_gradient_sample(g, (float)i / (float)(FX_GRAD_LUT_N - 1), lut->rgba[i]);
	plat_rw_exclusive(&g_luts_lock);
	g_luts[at].key = k; g_luts[at].lut = *lut; g_luts[at].set = true;
	plat_rw_exclusive_done(&g_luts_lock);
}

/* What a gradient at 100 % spans in a w x h frame along the direction (c, s): the chord through the
 * centre (Linear, Reflected) and the diameter (Radial, Diamond). PhotoCraft effects::gradient_units,
 * fitted on Photoshop's renderings. */
static void grad_units(float c, float s, float w, float h, float *chord, float *len) {
	*len = fmaxf(sqrtf(c * w * c * w + s * h * s * h), 1.0f);
	*chord = fmaxf(fminf(w / fmaxf(fabsf(c), 1e-6f), h / fmaxf(fabsf(s), 1e-6f)), 1.0f);
}

float op_gradient_t(const FxGradient *g, float x, float y, Rect bounds) {
	const float pi = 3.14159265358979323846f;
	float t;
	if (g->has_vec) {
		float vx = x - g->x0, vy = y - g->y0;
		float dx = g->x1 - g->x0, dy = g->y1 - g->y0;
		float len2 = dx * dx + dy * dy;
		float len = sqrtf(len2);
		switch (g->style) {
		case FX_GRAD_RADIAL: t = len > 1e-4f ? sqrtf(vx * vx + vy * vy) / len : 1.0f; break;
		case FX_GRAD_ANGLE: {
			float a = atan2f(vy, vx) - atan2f(dy, dx);
			t = a / (2.0f * pi);
			t -= floorf(t);
			break;
		}
		case FX_GRAD_REFLECTED: t = len2 > 1e-6f ? fabsf((vx * dx + vy * dy) / len2) : 1.0f; break;
		case FX_GRAD_DIAMOND: {
			float ux = len2 > 1e-6f ? (vx * dx + vy * dy) / len2 : 1.0f;
			float uy = len2 > 1e-6f ? (-vx * dy + vy * dx) / len2 : 1.0f;
			t = fabsf(ux) + fabsf(uy); /* a corner at the end point, the same diamond as without a vector */
			break;
		}
		default: t = len2 > 1e-6f ? (vx * dx + vy * dy) / len2 : 1.0f; break;
		}
		t = fclamp(t, 0.0f, 1.0f);
		return g->reverse ? 1.0f - t : t;
	}
	float w = (float)imax(rect_w(bounds), 1), h = (float)imax(rect_h(bounds), 1);
	float cx = (float)bounds.x0 + w * 0.5f, cy = (float)bounds.y0 + h * 0.5f;
	float rad = g->angle * pi / 180.0f, s = sinf(rad), c = cosf(rad);
	float dx = x - cx, dy = y - cy, along = dx * c - dy * s, across = dx * s + dy * c;
	float len, chord;
	grad_units(c, s, w, h, &chord, &len);
	float sc = fmaxf(g->scale, 1e-3f);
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

void op_gradient_ensure_vec(FxGradient *g, Rect bounds) {
	if (!g || g->has_vec) return;
	const float pi = 3.14159265358979323846f;
	float w = (float)imax(rect_w(bounds), 1), h = (float)imax(rect_h(bounds), 1);
	float cx = (float)bounds.x0 + w * 0.5f, cy = (float)bounds.y0 + h * 0.5f;
	float rad = g->angle * pi / 180.0f, s = sinf(rad), c = cosf(rad);
	float sc = fmaxf(g->scale, 1e-3f);
	float len, chord;
	grad_units(c, s, w, h, &chord, &len);
	len *= sc;
	chord *= sc;
	if (g->style == FX_GRAD_RADIAL || g->style == FX_GRAD_DIAMOND || g->style == FX_GRAD_REFLECTED || g->style == FX_GRAD_ANGLE) {
		float r = (g->style == FX_GRAD_REFLECTED ? chord : len) * 0.5f;
		g->x0 = cx; g->y0 = cy;
		g->x1 = cx + c * r; g->y1 = cy - s * r;
	} else {
		float half = chord * 0.5f;
		g->x0 = cx - c * half; g->y0 = cy + s * half;
		g->x1 = cx + c * half; g->y1 = cy - s * half;
	}
	g->has_vec = true;
}

void op_gradient_init_preset(FxGradient *g, int preset, const float fg[4], const float bg[4]) {
	if (!g) return;
	bool fresh = g->scale <= 0.0f;
	int style = g->style;
	float angle = fresh ? 90.0f : g->angle;
	float scale = fresh ? 1.0f : g->scale; /* the whole object, as Photoshop and PhotoCraft */
	bool reverse = g->reverse, align = fresh ? true : g->align, dither = g->dither, has_vec = g->has_vec;
	float x0 = g->x0, y0 = g->y0, x1 = g->x1, y1 = g->y1;
	memset(g, 0, sizeof *g);
	g->style = style; g->angle = angle; g->scale = scale;
	g->reverse = reverse; g->align = align; g->dither = dither;
	g->has_vec = has_vec; g->x0 = x0; g->y0 = y0; g->x1 = x1; g->y1 = y1;
	g->method = GRAD_METHOD_PERCEPTUAL;
	g->smoothness = 1.0f;
	for (int i = 0; i < FX_MAX_STOPS; i++) { g->cmid[i] = 0.5f; g->amid[i] = 0.5f; }

	g->na = 2;
	g->aat[0] = 0.0f; g->aat[1] = 1.0f;
	g->aalpha[0] = 1.0f; g->aalpha[1] = 1.0f;

	if (preset == 1) { /* FG to Transparent */
		g->nc = 2; g->cat[0] = 0.0f; g->cat[1] = 1.0f;
		g->ckind[0] = GRAD_STOP_FG; g->ckind[1] = GRAD_STOP_FG;
		memcpy(g->crgb[0], fg, 12); memcpy(g->crgb[1], fg, 12);
		g->aalpha[0] = fg[3]; g->aalpha[1] = 0.0f;
	} else if (preset == 2) { /* Black to White */
		g->nc = 2; g->cat[0] = 0.0f; g->cat[1] = 1.0f;
		g->crgb[1][0] = g->crgb[1][1] = g->crgb[1][2] = 1.0f;
	} else if (preset == 3) { /* Spectrum */
		static const float sp[7][3] = {
			{ 1, 0, 0 }, { 1, 1, 0 }, { 0, 1, 0 }, { 0, 1, 1 }, { 0, 0, 1 }, { 1, 0, 1 }, { 1, 0, 0 }
		};
		g->nc = 7;
		for (int i = 0; i < 7; i++) {
			g->cat[i] = (float)i / 6.0f;
			memcpy(g->crgb[i], sp[i], 12);
		}
	} else if (preset == 4) { /* Sunset */
		g->nc = 4;
		g->cat[0] = 0.0f;  g->crgb[0][0] = 0.16f; g->crgb[0][1] = 0.09f; g->crgb[0][2] = 0.34f;
		g->cat[1] = 0.38f; g->crgb[1][0] = 0.78f; g->crgb[1][1] = 0.21f; g->crgb[1][2] = 0.38f;
		g->cat[2] = 0.74f; g->crgb[2][0] = 0.98f; g->crgb[2][1] = 0.56f; g->crgb[2][2] = 0.22f;
		g->cat[3] = 1.0f;  g->crgb[3][0] = 1.00f; g->crgb[3][1] = 0.89f; g->crgb[3][2] = 0.54f;
	} else if (preset == 5) { /* Ocean */
		g->nc = 3;
		g->cat[0] = 0.0f;  g->crgb[0][0] = 0.04f; g->crgb[0][1] = 0.15f; g->crgb[0][2] = 0.36f;
		g->cat[1] = 0.52f; g->crgb[1][0] = 0.08f; g->crgb[1][1] = 0.55f; g->crgb[1][2] = 0.68f;
		g->cat[2] = 1.0f;  g->crgb[2][0] = 0.62f; g->crgb[2][1] = 0.94f; g->crgb[2][2] = 0.88f;
	} else { /* FG to BG */
		g->nc = 2; g->cat[0] = 0.0f; g->cat[1] = 1.0f;
		g->ckind[0] = GRAD_STOP_FG; g->ckind[1] = GRAD_STOP_BG;
		memcpy(g->crgb[0], fg, 12); memcpy(g->crgb[1], bg, 12);
		g->aalpha[0] = fg[3]; g->aalpha[1] = bg[3];
	}
}

void op_gradient_resolve_fg_bg(FxGradient *g, const float fg[3], const float bg[3]) {
	if (!g) return;
	for (int i = 0; i < g->nc && i < FX_MAX_STOPS; i++) {
		if (g->ckind[i] == GRAD_STOP_FG) memcpy(g->crgb[i], fg, 12);
		else if (g->ckind[i] == GRAD_STOP_BG) memcpy(g->crgb[i], bg, 12);
	}
}

int op_gradient_sort_color_stops(FxGradient *g, int track_idx) {
	if (!g || g->nc <= 1) return track_idx;
	int n = imin(g->nc, FX_MAX_STOPS);
	for (int i = 1; i < n; i++) {
		float p = fclamp(g->cat[i], 0.0f, 1.0f), m = g->cmid[i];
		float rgb[3] = { g->crgb[i][0], g->crgb[i][1], g->crgb[i][2] };
		uint8_t ck = g->ckind[i];
		int j = i - 1;
		while (j >= 0 && g->cat[j] > p) {
			g->cat[j + 1] = g->cat[j];
			g->cmid[j + 1] = g->cmid[j];
			g->ckind[j + 1] = g->ckind[j];
			memcpy(g->crgb[j + 1], g->crgb[j], 12);
			if (track_idx == j) track_idx = j + 1;
			else if (track_idx == j + 1) track_idx = j;
			j--;
		}
		g->cat[j + 1] = p;
		g->cmid[j + 1] = m;
		g->ckind[j + 1] = ck;
		memcpy(g->crgb[j + 1], rgb, 12);
		if (track_idx == i) track_idx = j + 1;
	}
	return track_idx;
}

int op_gradient_sort_alpha_stops(FxGradient *g, int track_idx) {
	if (!g || g->na <= 1) return track_idx;
	int n = imin(g->na, FX_MAX_STOPS);
	for (int i = 1; i < n; i++) {
		float p = fclamp(g->aat[i], 0.0f, 1.0f), a = g->aalpha[i], m = g->amid[i];
		int j = i - 1;
		while (j >= 0 && g->aat[j] > p) {
			g->aat[j + 1] = g->aat[j];
			g->aalpha[j + 1] = g->aalpha[j];
			g->amid[j + 1] = g->amid[j];
			if (track_idx == j) track_idx = j + 1;
			else if (track_idx == j + 1) track_idx = j;
			j--;
		}
		g->aat[j + 1] = p;
		g->aalpha[j + 1] = a;
		g->amid[j + 1] = m;
		if (track_idx == i) track_idx = j + 1;
	}
	return track_idx;
}

int op_gradient_add_color_stop(FxGradient *g, float pos, const float rgb[3]) {
	if (!g || g->nc >= FX_MAX_STOPS) return -1;
	int k = g->nc++;
	g->cat[k] = fclamp(pos, 0.0f, 1.0f);
	memcpy(g->crgb[k], rgb, 12);
	g->cmid[k] = 0.5f;
	g->ckind[k] = GRAD_STOP_USER;
	return op_gradient_sort_color_stops(g, k);
}

int op_gradient_del_color_stop(FxGradient *g, int idx) {
	if (!g || g->nc <= 2 || idx < 0 || idx >= g->nc) return idx;
	for (int i = idx; i < g->nc - 1; i++) {
		g->cat[i] = g->cat[i + 1];
		g->cmid[i] = g->cmid[i + 1];
		g->ckind[i] = g->ckind[i + 1];
		memcpy(g->crgb[i], g->crgb[i + 1], 12);
	}
	g->nc--;
	return iclamp(idx, 0, g->nc - 1);
}

int op_gradient_add_alpha_stop(FxGradient *g, float pos, float alpha) {
	if (!g || g->na >= FX_MAX_STOPS) return -1;
	int k = g->na++;
	g->aat[k] = fclamp(pos, 0.0f, 1.0f);
	g->aalpha[k] = fclamp(alpha, 0.0f, 1.0f);
	g->amid[k] = 0.5f;
	return op_gradient_sort_alpha_stops(g, k);
}

int op_gradient_del_alpha_stop(FxGradient *g, int idx) {
	if (!g || g->na <= 2 || idx < 0 || idx >= g->na) return idx;
	for (int i = idx; i < g->na - 1; i++) {
		g->aat[i] = g->aat[i + 1];
		g->aalpha[i] = g->aalpha[i + 1];
		g->amid[i] = g->amid[i + 1];
	}
	g->na--;
	return iclamp(idx, 0, g->na - 1);
}

typedef struct { PatternTile pat; float inv_s, cs, sn, opacity; BlendMode mode; bool atop; } PatFill;
static void pat_fill_free(void *p) { xfree(((PatFill *)p)->pat.rgba); }

static void pat_row(void *ctx, int x0, int y, int n, float *px, const float *cov) {
	const PatFill *f = ctx;
	for (int i = 0; i < n; i++, px += 4) {
		float sx = (float)(x0 + i), sy = (float)y, src[4], out[4];
		float eff = f->opacity * (cov ? cov[i] : 1.0f);
		if (eff <= 0.0f) continue;
		sample_tile_bilinear(&f->pat, (sx * f->cs - sy * f->sn) * f->inv_s, (sx * f->sn + sy * f->cs) * f->inv_s, src);
		if (f->atop) composite_atop(f->mode, px, src, eff, out);
		else composite(f->mode, px, src, eff, out);
		memcpy(px, out, sizeof out);
	}
}

Rect op_fill_pattern(Document *d, Layer *l, const PatternTile *pat, float scale, float angle_deg, BlendMode mode, float opacity, bool preserve_alpha) {
	if (!d || !l || !doc_ptr_can(d, l, LOCK_ACT_PAINT) || !pat || !pat->rgba || pat->w <= 0 || pat->h <= 0)
		return rect_make(0, 0, 0, 0);
	Rect r = d->has_selection ? rect_isect(sel_bounds(d), doc_bounds(d)) : doc_bounds(d);
	if (rect_is_empty(r)) return rect_make(0, 0, 0, 0);
	float rad = -angle_deg * 0.0174532925f;
	PatFill f = { { pat->w, pat->h, xmalloc((size_t)pat->w * pat->h * 4) }, 1.0f / fmax2(scale, 0.05f), cosf(rad), sinf(rad), opacity, mode,
		preserve_alpha || doc_ptr_alpha_locked(d, l) };
	memcpy(f.pat.rgba, pat->rgba, (size_t)pat->w * pat->h * 4);
	ops_map_pixels_later(d, l, r, pat_row, &f, sizeof f, pat_fill_free, f.atop);
	return r;
}
