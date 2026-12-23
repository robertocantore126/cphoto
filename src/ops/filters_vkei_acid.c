/* Filter > Stylize > Visual Kei Acid: a picture blended with its own graded negative. Worked out
 * from a layered canvas (a chroma blend of an amber glow, a Value blend of the inverted poster
 * pasted a few pixels low, a lightness curve) and folded into one pass over the source.
 *
 *   1 glow      the picture through an amber tritone, highlights only, blurred; only its chroma is used
 *   2 burst     the source takes the glow's chroma (LCh), so near-greys jump to full colour
 *   3 negative  the Visual Kei Poster grade + bloom + smoke, the same burst, contrast, inverted
 *   4 value     the burst takes the negative's HSV value, read `relief` higher up: the slip is
 *               what draws the embossed double outlines
 *   5 lift      a soft LCh lightness curve
 *
 * Parameters (FilterExParams):
 *   base.amount  Strength, %        wl_min  Colour Burst, %     wl_max  Negative, %
 *   amp_min      Contrast, %        amp_max Glow Size, % of the shorter side
 *   dx           Relief, % of the shorter side                  noise   Smoke, %
 *   cell         Smoke Seed
 * Sizes follow the picture, so it reads the whole layer (filter_ex_needs_full). */
#define PC_MEM_TAG MEM_MISC
#include "filters.h"
#include "color.h"
#include "trace/alloc.h"
#include <math.h>
#include <string.h>

typedef struct {
	const FilterExParams *p;
	const FilterPass *f;
	float *glow, *bloom; /* RGBA; after the mix pass bloom[3] holds the negative's value */
	FilterExParams poster;
	int relief;
	float side;
} AcidJob;

static float acid_curve(float t, const float (*pt)[2], int n) {
	if (t <= pt[0][0]) return pt[0][1];
	for (int i = 1; i < n; i++)
		if (t <= pt[i][0]) return pt[i - 1][1] + (pt[i][1] - pt[i - 1][1]) * (t - pt[i - 1][0]) / (pt[i][0] - pt[i - 1][0]);
	return pt[n - 1][1];
}

/* the glow keeps the highlights: levels 95..250, gamma 0.8 */
static float acid_levels(float v) {
	return powf(fclamp((v * 255.0f - 95.0f) / 155.0f, 0.0f, 1.0f), 1.25f);
}

static void acid_amber(const float *in, float *o) {
	static const float R[6][2] = { { 0, 0 }, { 28, 14 }, { 90, 172 }, { 140, 232 }, { 180, 252 }, { 255, 255 } };
	static const float G[7][2] = { { 0, 0 }, { 60, 2 }, { 110, 40 }, { 160, 138 }, { 205, 216 }, { 240, 252 }, { 255, 255 } };
	static const float B[6][2] = { { 0, 0 }, { 110, 3 }, { 170, 20 }, { 215, 112 }, { 245, 232 }, { 255, 248 } };
	float y = 0.34f * fclamp(in[0], 0, 1) + 0.52f * fclamp(in[1], 0, 1) + 0.14f * fclamp(in[2], 0, 1);
	float t = powf(fclamp((y - 0.045f) / 0.955f, 0.0f, 1.0f), 0.865f);
	t = 255.0f * fclamp(t + 0.405f * t * (1.0f - t) * (2.0f * t - 1.0f), 0.0f, 1.0f);
	o[0] = acid_levels(acid_curve(t, R, 6) / 255.0f);
	o[1] = acid_levels(acid_curve(t, G, 7) / 255.0f);
	o[2] = acid_levels(acid_curve(t, B, 6) / 255.0f);
	o[3] = 1.0f;
}

static float acid_chroma_of(const float c[3]) {
	float lab[3];
	color_srgb_to_lab(c, lab);
	return hypotf(lab[1], lab[2]);
}

/* c with LCh chroma `want`, its hue and lightness kept; a true grey has no hue and stays grey */
static void acid_set_chroma(const float c[3], float want, float out[3]) {
	float lab[3];
	color_srgb_to_lab(c, lab);
	float have = hypotf(lab[1], lab[2]);
	float k = fmaxf(want, 0.0f) / fmaxf(have, 1e-4f);
	float hue = fclamp((have - 0.3f) / 1.2f, 0.0f, 1.0f);
	lab[1] *= k * hue;
	lab[2] *= k * hue;
	color_lab_to_srgb(lab, out);
}

static float acid_hash(int x, int y, uint32_t s) {
	uint32_t h = (uint32_t)x * 0x8da6b343u ^ (uint32_t)y * 0xd8163841u ^ s * 0xcb1ab31fu;
	h ^= h >> 15; h *= 0x2c1b3c6du; h ^= h >> 12; h *= 0x297a2d39u; h ^= h >> 15;
	return (float)(h >> 8) * (1.0f / 16777216.0f);
}

/* 0 (smoke) .. 1 (clear): vertical streaks of value noise, u and v in units of the shorter side */
static float acid_smoke(float u, float v, uint32_t seed) {
	float sum = 0.0f, amp = 0.5f, fx = 6.0f, fy = 3.2f;
	for (uint32_t o = 0; o < 4; o++, amp *= 0.5f, fx *= 2.1f, fy *= 1.5f) {
		float x = u * fx, y = v * fy, x0 = floorf(x), y0 = floorf(y), tx = x - x0, ty = y - y0;
		int xi = (int)x0, yi = (int)y0;
		uint32_t s = seed * 8u + o;
		tx = tx * tx * (3.0f - 2.0f * tx); ty = ty * ty * (3.0f - 2.0f * ty);
		float a = acid_hash(xi, yi, s), b = acid_hash(xi + 1, yi, s), c = acid_hash(xi, yi + 1, s), d = acid_hash(xi + 1, yi + 1, s);
		sum += amp * (a + (b - a) * tx + (c + (d - c) * tx - a - (b - a) * tx) * ty);
	}
	return fclamp((sum - 0.34f) / 0.20f, 0.0f, 1.0f);
}

static void acid_prepare_rows(void *ctx, int y0, int y1) {
	AcidJob *j = ctx;
	for (size_t i = (size_t)y0 * j->f->w; i < (size_t)y1 * j->f->w; i++) {
		float *b = j->bloom + i * 4;
		acid_amber(j->f->in + i * 4, j->glow + i * 4);
		filter_vkei_pixel(&j->poster, j->f->in + i * 4, b);
		for (int k = 0; k < 3; k++) b[k] = acid_levels(b[k]);
		b[3] = 1.0f;
	}
}

/* out = the colour burst, bloom[3] = the negative's value */
static void acid_mix_rows(void *ctx, int y0, int y1) {
	static const float SMOKE[3] = { 0.54f, 0.0f, 0.03f };
	AcidJob *j = ctx;
	const FilterPass *f = j->f;
	float burst = fmaxf(j->p->wl_min, 0.0f) * 0.01f, smoke = fclamp(j->p->noise * 0.01f, 0.0f, 1.0f);
	float gain = 1.0f + 0.573f * fmaxf(j->p->amp_min, 0.0f) * 0.01f;
	uint32_t seed = (uint32_t)fmaxf(j->p->cell, 0.0f);
	for (int y = y0; y < y1; y++)
		for (int x = 0; x < f->w; x++) {
			size_t i = ((size_t)y * (size_t)f->w + (size_t)x) * 4;
			const float *in = f->in + i;
			float c = acid_chroma_of(j->glow + i), k[4];
			acid_set_chroma(in, acid_chroma_of(in) * (1.0f - fminf(burst, 1.0f)) + (c * 0.6f + 2.0f) * burst, f->out + i);
			filter_vkei_pixel(&j->poster, in, k);
			float clear = smoke > 0.0f ? acid_smoke((float)(f->x0 + x) / j->side, (float)(f->y0 + y) / j->side, seed) : 1.0f;
			for (int n = 0; n < 3; n++) {
				k[n] = 1.0f - (1.0f - k[n]) * (1.0f - 0.764f * j->bloom[i + n]);
				k[n] *= 1.0f - smoke * (1.0f - clear) * (1.0f - SMOKE[n]);
			}
			float q[3];
			acid_set_chroma(k, acid_chroma_of(k) * (1.0f - fminf(burst, 1.0f)) + (c * 0.768f - 7.65f) * burst, q);
			float mn = fminf(q[0], fminf(q[1], q[2]));
			j->bloom[i + 3] = 1.0f - fclamp((mn - 0.58f) * gain + 0.58f, 0.0f, 1.0f);
		}
}

static void acid_finish_rows(void *ctx, int y0, int y1) {
	static const float LIFT[11][2] = { { 0, 5 }, { 15, 14.8f }, { 25, 25.1f }, { 35, 35.3f }, { 45, 45.4f }, { 55, 54.7f },
		{ 65, 61.7f }, { 75, 73 }, { 85, 82.8f }, { 95, 90.4f }, { 100, 94 } };
	AcidJob *j = ctx;
	const FilterPass *f = j->f;
	float amount = fclamp(j->p->base.amount * 0.01f, 0.0f, 1.0f), neg = fclamp(j->p->wl_max * 0.01f, 0.0f, 1.0f);
	for (int y = y0; y < y1; y++) {
		int sy = y - j->relief > 0 ? y - j->relief : 0;
		for (int x = 0; x < f->w; x++) {
			size_t i = ((size_t)y * (size_t)f->w + (size_t)x) * 4;
			const float *in = f->in + i;
			float *o = f->out + i, c[3], lab[3];
			float m = fmaxf(o[0], fmaxf(o[1], o[2]));
			float v = m + (j->bloom[((size_t)sy * (size_t)f->w + (size_t)x) * 4 + 3] - m) * neg;
			float w = fclamp((m - 0.004f) / 0.02f, 0.0f, 1.0f); /* black has no hue: it turns grey */
			for (int k = 0; k < 3; k++) c[k] = v * (1.0f - w) + w * o[k] * v / fmaxf(m, 1e-4f);
			color_srgb_to_lab(c, lab);
			lab[0] = acid_curve(lab[0], LIFT, 11);
			color_lab_to_srgb(lab, c);
			for (int k = 0; k < 3; k++) o[k] = in[k] + (c[k] - in[k]) * amount;
			o[3] = in[3];
		}
	}
}

static void acid_blur(const FilterPass *f, float *px, float *tmp, float radius) {
	FilterParams gp = { 0 };
	gp.kind = FILTER_GAUSSIAN_BLUR;
	gp.radius = fmaxf(radius, 0.1f);
	FilterPass bp = { px, tmp, f->w, f->h, f->x0, f->y0, 0, 0, f->w, f->h };
	memcpy(tmp, px, (size_t)f->w * (size_t)f->h * 4 * sizeof(float));
	filter_apply(&gp, &bp);
	memcpy(px, tmp, (size_t)f->w * (size_t)f->h * 4 * sizeof(float));
}

void filter_vkei_acid_defaults(FilterExParams *p) {
	p->base.amount = 100.0f; p->wl_min = 100.0f; p->wl_max = 100.0f; p->amp_min = 100.0f;
	p->amp_max = 1.3f; p->dx = 0.28f; p->noise = 42.0f; p->cell = 77.0f;
}

void filter_vkei_acid_apply(const FilterExParams *p, const FilterPass *f) {
	size_t bytes = (size_t)f->w * (size_t)f->h * 4 * sizeof(float);
	AcidJob j = { p, f, xmalloc_try(bytes), xmalloc_try(bytes) };
	if (!j.glow || !j.bloom) { /* no room: leave the picture as it is */
		memcpy(f->out, f->in, bytes);
		xfree(j.glow);
		xfree(j.bloom);
		return;
	}
	filter_ex_defaults(FILTER_VKEI, &j.poster);
	j.poster.mode = 1; j.poster.wl_min = 130.0f; j.poster.wl_max = 110.0f; j.poster.amp_min = 55.0f;
	j.side = (float)imax(1, imin(f->w, f->h));
	j.relief = (int)lroundf(fclamp(p->dx, 0.0f, 10.0f) * 0.01f * j.side);
	filter_par_rows(f->h, acid_prepare_rows, &j);
	/* f->out is free until the mix pass: the blurs use it as their second buffer */
	float radius = fclamp(p->amp_max, 0.0f, 10.0f) * 0.01f * j.side;
	acid_blur(f, j.glow, f->out, radius);
	acid_blur(f, j.bloom, f->out, radius);
	filter_par_rows(f->h, acid_mix_rows, &j);
	filter_par_rows(f->h, acid_finish_rows, &j);
	xfree(j.glow);
	xfree(j.bloom);
}
