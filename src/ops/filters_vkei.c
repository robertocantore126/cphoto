/* Filter > Stylize > Visual Kei Poster: the colour of early-2000s visual kei flyers. Skin goes
 * pale mint (or ice blue) and almost blown out, saturated reds and oranges stay deep and
 * punchy, blacks are crushed with a cold cast, highlights glow and the print is grainy.
 *
 * Parameters (FilterExParams):
 *   base.amount  Strength, % (mix with the original)
 *   wl_min       Pale Skin, %  (how far warm, moderately saturated colours turn pale tint)
 *   wl_max       Reds, %       (how far saturated reds/oranges/magentas are deepened)
 *   amp_min      Contrast, %   (black crush + S-curve)
 *   amp_max      Glow, %       (screened blur of the highlights)
 *   base.radius  Glow size, px (its Gaussian radius)
 *   noise        Grain, %
 *   mode         0 Mint, 1 Ice Blue
 * Grain hashes document coordinates, so tiles and previews line up. */
#define PC_MEM_TAG MEM_MISC
#include "filters.h"
#include "color.h"
#include "trace/alloc.h"
#include <math.h>
#include <string.h>

static const float VK_TINT[2][3] = { { 0.80f, 1.00f, 0.93f }, { 0.86f, 0.94f, 1.04f } };

static float vk_smooth(float e0, float e1, float x) {
	float t = fclamp((x - e0) / (e1 - e0), 0.0f, 1.0f);
	return t * t * (3.0f - 2.0f * t);
}

/* lift then S-curve, after crushing the blacks below `black` */
static float vk_tone(float v, float black, float contrast, float lift) {
	float t = fclamp((v - black) / (1.0f - black), 0.0f, 1.0f);
	t = powf(t, lift);
	return fclamp(t + contrast * 0.9f * t * (1.0f - t) * (2.0f * t - 1.0f), 0.0f, 1.0f);
}

static float vk_hue_dist(float h, float c) {
	float d = fmodf(fabsf(h - c), 360.0f);
	return d > 180.0f ? 360.0f - d : d;
}

void filter_vkei_pixel(const FilterExParams *p, const float *in, float *o) {
	float pale = fclamp(p->wl_min * 0.01f, 0.0f, 2.0f), red = fclamp(p->wl_max * 0.01f, 0.0f, 2.0f);
	float contrast = fclamp(p->amp_min * 0.01f, 0.0f, 1.5f);
	const float *tint = VK_TINT[p->mode == 1];
	float r = fclamp(in[0], 0.0f, 1.0f), g = fclamp(in[1], 0.0f, 1.0f), b = fclamp(in[2], 0.0f, 1.0f);
	float mx = fmaxf(r, fmaxf(g, b)), mn = fminf(r, fminf(g, b)), c = mx - mn;
	float sat = mx > 0.0f ? c / mx : 0.0f, h = 0.0f;
	if (c > 1e-6f) {
		if (mx == r) h = fmodf((g - b) / c + 6.0f, 6.0f);
		else if (mx == g) h = (b - r) / c + 2.0f;
		else h = (r - g) / c + 4.0f;
		h *= 60.0f;
	}
	float luma = 0.299f * r + 0.587f * g + 0.114f * b;
	float black = 0.10f * contrast;
	float t = vk_tone(luma, black, contrast, 1.0f - 0.30f * contrast);

	/* weights: warm & moderately saturated = skin; grey = neutral; saturated red family */
	float skin = (1.0f - vk_smooth(25.0f, 50.0f, vk_hue_dist(h, 28.0f))) * (1.0f - vk_smooth(0.45f, 0.75f, sat)) * vk_smooth(0.04f, 0.15f, sat);
	float neutral = 1.0f - vk_smooth(0.05f, 0.25f, sat);
	float redw = (1.0f - vk_smooth(35.0f, 60.0f, vk_hue_dist(h, 0.0f))) * vk_smooth(0.45f, 0.7f, sat) * red;
	float pw = fmaxf(skin, neutral * 0.85f);
	float skin_share = pw > 1e-6f ? skin / pw : 0.0f;
	float tp = t + skin_share * ((1.0f - powf(1.0f - t, 1.0f + 0.9f * pale)) - t); /* skin blows out */
	float sh = (1.0f - tp) * (1.0f - tp) * (1.0f - tp);

	static const float pale_sh[3] = { 0.02f, 0.05f, 0.08f }, base_sh[3] = { 0.0f, 0.05f, 0.09f };
	float v = vk_tone(mx, black, contrast, 0.85f);
	float wp = fclamp(pw * pale, 0.0f, 1.0f);
	float src[3] = { r, g, b };
	for (int k = 0; k < 3; k++) {
		float pale_c = fclamp(tp * tint[k], 0.0f, 1.0f) * (1.0f - 0.5f * sh) + sh * 0.5f * pale_sh[k];
		float base = fclamp(t + (src[k] - luma) * (1.0f + 0.25f * contrast), 0.0f, 1.0f);
		base = base * (1.0f - 0.35f * sh) + sh * 0.35f * base_sh[k];
		/* reds keep the source's red/orange balance; green and blue sink toward crimson */
		float red_c = k == 0 ? v : v * (mx > 0.0f ? src[k] / mx : 0.0f) * (k == 1 ? 0.75f : 0.7f);
		float x = base + (red_c - base) * fminf(redw, 1.0f);
		o[k] = x + (pale_c - x) * wp;
	}
	o[3] = in[3];
}

static uint32_t vk_hash(uint32_t x, uint32_t y, uint32_t s) {
	uint32_t h = x * 0x8da6b343u ^ y * 0xd8163841u ^ s * 0xcb1ab31fu;
	h ^= h >> 15; h *= 0x2c1b3c6du; h ^= h >> 12; h *= 0x297a2d39u; h ^= h >> 15;
	return h;
}

/* roughly unit-variance noise from four uniform hashes */
static float vk_grain(int x, int y, unsigned seed) {
	float s = 0.0f;
	for (uint32_t i = 0; i < 4; i++) s += (float)(vk_hash((uint32_t)x, (uint32_t)y, seed * 4u + i) >> 8) * (1.0f / 16777216.0f);
	return (s - 2.0f) * 1.732f;
}

typedef struct { const FilterExParams *p; const FilterPass *f; } VkJob;

static void vk_rows(void *ctx, int y0, int y1) {
	VkJob *j = ctx;
	const FilterPass *f = j->f;
	for (int y = y0; y < y1; y++)
		for (int x = 0; x < f->w; x++) {
			size_t i = ((size_t)y * (size_t)f->w + (size_t)x) * 4;
			filter_vkei_pixel(j->p, f->in + i, f->out + i);
		}
}

int filter_vkei_halo(const FilterExParams *p) {
	return p->amp_max > 0.0f ? (int)ceilf(fmaxf(p->base.radius, 0.05f) * 3.0f) + 1 : 0;
}

void filter_vkei_apply(const FilterExParams *p, const FilterPass *f) {
	VkJob job = { p, f };
	filter_par_rows(f->h, vk_rows, &job); /* the whole buffer: the glow reads around the rect */
	size_t n = (size_t)f->w * (size_t)f->h;
	float glow = fclamp(p->amp_max * 0.01f, 0.0f, 2.0f);
	float *hi = NULL, *bl = NULL;
	if (glow > 0.0f) {
		hi = xmalloc_try(n * 4 * sizeof(float));
		bl = xmalloc_try(n * 4 * sizeof(float));
		if (hi && bl) {
			for (size_t i = 0; i < n; i++) {
				for (int k = 0; k < 3; k++) hi[i * 4 + k] = fclamp((f->out[i * 4 + k] - 0.6f) / 0.4f, 0.0f, 1.0f) * f->out[i * 4 + 3];
				hi[i * 4 + 3] = 1.0f;
			}
			memcpy(bl, hi, n * 4 * sizeof(float));
			FilterParams gp = { 0 };
			gp.kind = FILTER_GAUSSIAN_BLUR;
			gp.radius = fmaxf(p->base.radius, 0.05f);
			FilterPass bp = { hi, bl, f->w, f->h, f->x0, f->y0, f->rx, f->ry, f->rw, f->rh };
			filter_apply(&gp, &bp);
		} else glow = 0.0f;
	}
	float amount = fclamp(p->base.amount * 0.01f, 0.0f, 1.0f), grain = fmaxf(p->noise, 0.0f) * 0.01f * 0.08f;
	for (int y = f->ry; y < f->ry + f->rh; y++)
		for (int x = f->rx; x < f->rx + f->rw; x++) {
			size_t i = ((size_t)y * (size_t)f->w + (size_t)x) * 4;
			float *o = f->out + i;
			float gn = grain > 0.0f ? vk_grain(f->x0 + x, f->y0 + y, p->base.seed) * grain : 0.0f;
			for (int k = 0; k < 3; k++) {
				float v = o[k];
				if (glow > 0.0f) v = 1.0f - (1.0f - v) * (1.0f - fclamp(bl[i + k] * glow, 0.0f, 1.0f));
				v = fclamp(v + gn * (0.3f + v * (1.0f - v) * 2.8f), 0.0f, 1.0f);
				o[k] = f->in[i + k] + (v - f->in[i + k]) * amount;
			}
		}
	xfree(hi);
	xfree(bl);
}
