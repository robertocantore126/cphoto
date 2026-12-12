/* Lightcraft / Storytold unified Photo Look adjustment layer (L0):
 * 12 curated film & cinematic presets + live tone (exposure, contrast, highlights, shadows,
 * whites, blacks, matte fade), white balance (temperature, tint), color (vibrance, saturation),
 * and split-toning (shadow/highlight hue, saturation, balance) with master intensity. */
#define PC_MEM_TAG MEM_MISC
#include "adjust.h"
#include "trace/trace.h"
#include <math.h>
#include <string.h>

typedef struct {
	const char *name;
	float exposure, contrast, highlights, shadows, whites, blacks, fade;
	float temp, tint, vibrance, saturation;
	float sh_hue, sh_sat, hi_hue, hi_sat, balance;
} LookPresetDef;

static const LookPresetDef LOOK_PRESETS[ADJ_LOOK_PRESET_COUNT] = {
	/* name, exp, cont, hi, sh, wh, bl, fade, temp, tint, vib, sat, shH, shS, hiH, hiS, bal */
	{ "Neutral (Custom)",  0.00f,   0,   0,   0,   0,   0,  0,   0,   0,   0,    0,   0,  0,   0,  0,   0 },
	{ "Golden Hour",       0.15f,  12, -25,  30,  10,  -5,  6,  32,   8,  26,    8,  32, 18,  42, 24,  15 },
	{ "Teal & Orange",     0.05f,  22, -20,  18,  12, -12,  4,  10,  -4,  22,    6, 196, 36,  32, 32,   0 },
	{ "Portra 400",        0.18f,   8, -30,  26,   8,   6, 12,  14,   6,  12,   -6,  40, 10,  36, 14,  10 },
	{ "Moody Noir",       -0.10f,  42, -18, -22,  18, -24,  8,   0,   0,   0, -100, 215, 10,  45,  6, -15 },
	{ "Matte Film",        0.08f,  -8, -22,  24, -10,  12, 24,   8,   4,  -6,  -16, 210, 14,  38, 16,   5 },
	{ "Classic Chrome",    0.00f,  24, -26, -10,   6, -14,  6,  -8,  -4,  -8,  -22, 205, 16,  42, 10, -10 },
	{ "Kodachrome 64",     0.06f,  28, -12,  -8,  14, -16,  0,  12,   4,  20,   14,  25, 12,  44, 14,   5 },
	{ "Cyberpunk Neon",   -0.05f,  30, -15,  14,  16, -18,  4, -18,  24,  38,   18, 228, 42, 315, 36,   0 },
	{ "Bleached Bypass",   0.00f,  46, -24, -18,  20, -22,  5,  -6,  -2, -24,  -58, 200, 14,  50,  8,   0 },
	{ "Pastel Dream",      0.28f, -14, -28,  38,  18,  14, 18,  10,  14,  14,  -14, 290, 14,  34, 18,  20 },
	{ "Vintage Sepia",     0.05f,  14, -20,  12,  -6,   8, 18,  28,   6,   0, -100,  34, 34,  42, 28,   0 },
};

const char *adj_look_preset_name(int idx) {
	if (idx < 0 || idx >= ADJ_LOOK_PRESET_COUNT) return LOOK_PRESETS[0].name;
	return LOOK_PRESETS[idx].name;
}

void adj_look_apply_preset(Adjust *a, int preset) {
	if (!a) return;
	if (preset < 0 || preset >= ADJ_LOOK_PRESET_COUNT) preset = 0;
	const LookPresetDef *p = &LOOK_PRESETS[preset];
	a->look_preset = preset;
	if (a->look_intensity <= 0.0f) a->look_intensity = 100.0f;
	a->look_exposure = p->exposure;
	a->look_contrast = p->contrast;
	a->look_highlights = p->highlights;
	a->look_shadows = p->shadows;
	a->look_whites = p->whites;
	a->look_blacks = p->blacks;
	a->look_fade = p->fade;
	a->look_temp = p->temp;
	a->look_tint = p->tint;
	a->look_vibrance = p->vibrance;
	a->look_saturation = p->saturation;
	a->look_sh_hue = p->sh_hue;
	a->look_sh_sat = p->sh_sat;
	a->look_hi_hue = p->hi_hue;
	a->look_hi_sat = p->hi_sat;
	a->look_balance = p->balance;
}

bool adj_look_is_identity(const Adjust *a) {
	if (!a || a->look_intensity <= 0.001f) return true;
	return fabsf(a->look_exposure) < 1e-4f && fabsf(a->look_contrast) < 1e-4f &&
		fabsf(a->look_highlights) < 1e-4f && fabsf(a->look_shadows) < 1e-4f &&
		fabsf(a->look_whites) < 1e-4f && fabsf(a->look_blacks) < 1e-4f &&
		fabsf(a->look_fade) < 1e-4f && fabsf(a->look_temp) < 1e-4f &&
		fabsf(a->look_tint) < 1e-4f && fabsf(a->look_vibrance) < 1e-4f &&
		fabsf(a->look_saturation) < 1e-4f && fabsf(a->look_sh_sat) < 1e-4f &&
		fabsf(a->look_hi_sat) < 1e-4f;
}

bool adj_look_equal(const Adjust *a, const Adjust *b) {
	return a->look_preset == b->look_preset && a->look_intensity == b->look_intensity &&
		a->look_exposure == b->look_exposure && a->look_contrast == b->look_contrast &&
		a->look_highlights == b->look_highlights && a->look_shadows == b->look_shadows &&
		a->look_whites == b->look_whites && a->look_blacks == b->look_blacks &&
		a->look_fade == b->look_fade && a->look_temp == b->look_temp &&
		a->look_tint == b->look_tint && a->look_vibrance == b->look_vibrance &&
		a->look_saturation == b->look_saturation && a->look_sh_hue == b->look_sh_hue &&
		a->look_sh_sat == b->look_sh_sat && a->look_hi_hue == b->look_hi_hue &&
		a->look_hi_sat == b->look_hi_sat && a->look_balance == b->look_balance;
}

static float smoothstep01(float x) {
	x = fclamp(x, 0.0f, 1.0f);
	return x * x * (3.0f - 2.0f * x);
}

static float soft_light_ch(float b, float s) {
	return (1.0f - 2.0f * s) * b * b + 2.0f * s * b;
}

void adj_look_buf(float *rgba, int n, const Adjust *a, float mix, const float *coverage) {
	if (!rgba || n <= 0 || !a) return;
	float str = fclamp(a->look_intensity * 0.01f, 0.0f, 1.0f) * fclamp(mix, 0.0f, 1.0f);
	if (str <= 0.0f || adj_look_is_identity(a)) return;
	PC_COUNT(C_ADJUST_PIXELS, n);

	float exp_mul = powf(2.0f, a->look_exposure);
	float cont = a->look_contrast * 0.01f;
	float hi_k = a->look_highlights * 0.0045f;
	float sh_k = a->look_shadows * 0.0045f;
	float wh_k = a->look_whites * 0.0035f;
	float bl_k = a->look_blacks * 0.0035f;
	float fade = fclamp(a->look_fade * 0.0022f, 0.0f, 0.25f);
	float temp = a->look_temp * 0.0032f;
	float tint = a->look_tint * 0.0028f;
	float wb_r = 1.0f + temp + tint * 0.35f;
	float wb_g = 1.0f - tint * 0.65f;
	float wb_b = 1.0f - temp + tint * 0.35f;
	float wb_norm = 1.0f / fmaxf(0.299f * wb_r + 0.587f * wb_g + 0.114f * wb_b, 0.25f);
	wb_r *= wb_norm; wb_g *= wb_norm; wb_b *= wb_norm;

	float vib = a->look_vibrance * 0.01f;
	float sat = 1.0f + a->look_saturation * 0.01f;
	float sh_rgb[3] = { 0.5f, 0.5f, 0.5f }, hi_rgb[3] = { 0.5f, 0.5f, 0.5f };
	float sh_s = fclamp(a->look_sh_sat * 0.01f, 0.0f, 1.0f);
	float hi_s = fclamp(a->look_hi_sat * 0.01f, 0.0f, 1.0f);
	if (sh_s > 0.0f) hsl_to_rgb(a->look_sh_hue / 360.0f, 1.0f, 0.5f, sh_rgb);
	if (hi_s > 0.0f) hsl_to_rgb(a->look_hi_hue / 360.0f, 1.0f, 0.5f, hi_rgb);
	float bal = 0.5f - a->look_balance * 0.0035f;

	for (int i = 0; i < n; i++) {
		float *q = rgba + i * 4;
		if (q[3] <= 0.0f) continue;
		float m = coverage ? str * coverage[i] : str;
		if (m <= 0.0f) continue;

		float r = fclamp(q[0] * wb_r * exp_mul, 0.0f, 1.0f);
		float g = fclamp(q[1] * wb_g * exp_mul, 0.0f, 1.0f);
		float b = fclamp(q[2] * wb_b * exp_mul, 0.0f, 1.0f);

		/* Parametric tone zones (Highlights, Shadows, Whites, Blacks) */
		float L = 0.299f * r + 0.587f * g + 0.114f * b;
		float dL = sh_k * (1.0f - smoothstep01(L * 1.65f)) * (1.0f - L)
			+ hi_k * smoothstep01((L - 0.35f) * 1.65f) * L
			+ bl_k * (1.0f - smoothstep01(L * 3.0f))
			+ wh_k * smoothstep01((L - 0.65f) * 3.0f);
		if (fabsf(dL) > 1e-5f) {
			float nL = fclamp(L + dL, 0.0f, 1.0f);
			float k = L > 1e-4f ? nL / L : 1.0f;
			r = fclamp(L > 1e-4f ? r * k : nL, 0.0f, 1.0f);
			g = fclamp(L > 1e-4f ? g * k : nL, 0.0f, 1.0f);
			b = fclamp(L > 1e-4f ? b * k : nL, 0.0f, 1.0f);
		}

		/* Filmic S-curve contrast */
		if (fabsf(cont) > 1e-4f) {
			float c[3] = { r, g, b };
			for (int ch = 0; ch < 3; ch++) {
				float s_curve = smoothstep01(c[ch]);
				c[ch] = fclamp(c[ch] + (s_curve - c[ch]) * cont * 0.85f, 0.0f, 1.0f);
			}
			r = c[0]; g = c[1]; b = c[2];
		}

		/* Vibrance + Saturation */
		if (fabsf(vib) > 1e-4f || fabsf(sat - 1.0f) > 1e-4f) {
			float lum = 0.299f * r + 0.587f * g + 0.114f * b;
			float mx = fmax2(r, fmax2(g, b)), mn = fmin2(r, fmin2(g, b));
			float cur_s = mx > 1e-4f ? (mx - mn) / mx : 0.0f;
			float v_gain = 1.0f + vib * (1.0f - cur_s) * 0.65f;
			float tot = fmaxf(0.0f, sat * v_gain);
			r = fclamp(lum + (r - lum) * tot, 0.0f, 1.0f);
			g = fclamp(lum + (g - lum) * tot, 0.0f, 1.0f);
			b = fclamp(lum + (b - lum) * tot, 0.0f, 1.0f);
		}

		/* Split Toning (Soft-Light shadow/highlight tint) */
		if (sh_s > 0.0f || hi_s > 0.0f) {
			float lum = 0.299f * r + 0.587f * g + 0.114f * b;
			float hw = smoothstep01((lum - (bal - 0.3f)) / 0.6f);
			float sw = 1.0f - hw;
			float tr = 0.5f + (sh_rgb[0] - 0.5f) * sh_s * sw + (hi_rgb[0] - 0.5f) * hi_s * hw;
			float tg = 0.5f + (sh_rgb[1] - 0.5f) * sh_s * sw + (hi_rgb[1] - 0.5f) * hi_s * hw;
			float tb = 0.5f + (sh_rgb[2] - 0.5f) * sh_s * sw + (hi_rgb[2] - 0.5f) * hi_s * hw;
			r = fclamp(soft_light_ch(r, tr), 0.0f, 1.0f);
			g = fclamp(soft_light_ch(g, tg), 0.0f, 1.0f);
			b = fclamp(soft_light_ch(b, tb), 0.0f, 1.0f);
		}

		/* Matte Fade (lifted black floor) */
		if (fade > 0.0f) {
			r = fade + r * (1.0f - fade);
			g = fade + g * (1.0f - fade);
			b = fade + b * (1.0f - fade);
		}

		q[0] = q[0] + (r - q[0]) * m;
		q[1] = q[1] + (g - q[1]) * m;
		q[2] = q[2] + (b - q[2]) * m;
	}
}
