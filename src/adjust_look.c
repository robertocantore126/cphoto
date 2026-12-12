/* Lightcraft (storytold/lightcraft) unified non-destructive Develop / Photo Look adjustment layer:
 * Profile/Look presets + Treatment (Color/B&W), White Balance, Light, Parametric Tone Curve,
 * Color (Vibrance/Saturation), 8-Band Color Mixer / B&W Mix, 4-Wheel Color Grading (Shadows,
 * Midtones, Highlights, Global + Blending/Balance), Effects (Texture/Clarity/Dehaze),
 * Post-Crop Vignette, Film Grain, and Camera Calibration (Shadows Tint + RGB Primary Hue/Sat). */
#define PC_MEM_TAG MEM_MISC
#include "adjust.h"
#include "trace/trace.h"
#include <math.h>
#include <string.h>

typedef struct {
	const char *name;
	bool bw;
	float exp, cont, hi, sh, wh, bl, fade, temp, tint, vib, sat;
	float sh_h, sh_s, mid_h, mid_s, hi_h, hi_s, bal;
	float clarity, dehaze, vig, grain;
} LookPresetDef;

static const LookPresetDef LOOK_PRESETS[ADJ_LOOK_PRESET_COUNT] = {
	{ "Neutral (Custom)", false,  0.00f,  0,   0,   0,   0,   0,  0,   0,   0,   0,   0,   0,  0,   0,  0,   0,  0,   0,   0,   0,   0,  0 },
	{ "Golden Hour",      false,  0.15f, 12, -25,  30,  10,  -5,  6,  32,   8,  26,   8,  32, 18,  38,  8,  42, 24,  15,   8,   6, -14,  8 },
	{ "Teal & Orange",    false,  0.05f, 22, -20,  18,  12, -12,  4,  10,  -4,  22,   6, 196, 36,  28, 10,  32, 32,   0,  14,  10, -18, 10 },
	{ "Portra 400",       false,  0.18f,  8, -30,  26,   8,   6, 12,  14,   6,  12,  -6,  40, 10,  34,  6,  36, 14,  10,  -6,   0, -10, 18 },
	{ "Moody Noir",       true,  -0.10f, 42, -18, -22,  18, -24,  8,   0,   0,   0,   0, 215, 10,   0,  0,  45,  6, -15,  22,  14, -28, 22 },
	{ "Matte Film",       false,  0.08f, -8, -22,  24, -10,  12, 24,   8,   4,  -6, -16, 210, 14,  36,  6,  38, 16,   5,  -8,  -6, -12, 16 },
	{ "Classic Chrome",   false,  0.00f, 24, -26, -10,   6, -14,  6,  -8,  -4,  -8, -22, 205, 16, 210,  4,  42, 10, -10,  12,   8, -14, 14 },
	{ "Kodachrome 64",    false,  0.06f, 28, -12,  -8,  14, -16,  0,  12,   4,  20,  14,  25, 12,  35,  6,  44, 14,   5,  16,   8, -12, 12 },
	{ "Cyberpunk Neon",   false, -0.05f, 30, -15,  14,  16, -18,  4, -18,  24,  38,  18, 228, 42, 285, 16, 315, 36,   0,  18,  12, -22, 10 },
	{ "Bleached Bypass",  false,  0.00f, 46, -24, -18,  20, -22,  5,  -6,  -2, -24, -58, 200, 14, 200,  6,  50,  8,   0,  26,  14, -20, 16 },
	{ "Pastel Dream",     false,  0.28f,-14, -28,  38,  18,  14, 18,  10,  14,  14, -14, 290, 14, 330,  8,  34, 18,  20, -12,  -8,  -6,  8 },
	{ "Vintage Sepia",    true,   0.05f, 14, -20,  12,  -6,   8, 18,  28,   6,   0,   0,  34, 34,  38, 20,  42, 28,   0,   6,   0, -24, 24 },
};

const char *adj_look_preset_name(int idx) {
	if (idx < 0 || idx >= ADJ_LOOK_PRESET_COUNT) return LOOK_PRESETS[0].name;
	return LOOK_PRESETS[idx].name;
}

void adj_look_init_defaults(Adjust *a) {
	if (!a) return;
	a->look_preset = 0; a->look_bw = false; a->look_intensity = 100.0f;
	a->look_temp = a->look_tint = a->look_exposure = a->look_contrast = 0.0f;
	a->look_highlights = a->look_shadows = a->look_whites = a->look_blacks = 0.0f;
	a->look_tc_hi = a->look_tc_lights = a->look_tc_darks = a->look_tc_sh = a->look_fade = 0.0f;
	a->look_vibrance = a->look_saturation = 0.0f;
	memset(a->look_mixer, 0, sizeof a->look_mixer);
	memset(a->look_grade, 0, sizeof a->look_grade);
	a->look_blending = 50.0f; a->look_balance = 0.0f;
	a->look_texture = a->look_clarity = a->look_dehaze = 0.0f;
	a->look_vig_amount = 0.0f; a->look_vig_mid = 50.0f; a->look_vig_round = 0.0f;
	a->look_vig_feather = 50.0f; a->look_vig_hi = 0.0f;
	a->look_grain_amount = 0.0f; a->look_grain_size = 25.0f; a->look_grain_rough = 50.0f;
	a->look_cal_sh_tint = 0.0f;
	a->look_cal_r_hue = a->look_cal_r_sat = 0.0f;
	a->look_cal_g_hue = a->look_cal_g_sat = 0.0f;
	a->look_cal_b_hue = a->look_cal_b_sat = 0.0f;
	a->look_vig_style = 0;
	a->look_off = 0;
}

void adj_look_effective(const Adjust *a, Adjust *out) {
	*out = *a;
	int off = a->look_off;
	if (off & (1 << LOOK_SEC_LIGHT)) {
		out->look_exposure = out->look_contrast = out->look_highlights = out->look_shadows = 0.0f;
		out->look_whites = out->look_blacks = 0.0f;
		out->look_tc_hi = out->look_tc_lights = out->look_tc_darks = out->look_tc_sh = out->look_fade = 0.0f;
	}
	if (off & (1 << LOOK_SEC_COLOR)) {
		out->look_temp = out->look_tint = out->look_vibrance = out->look_saturation = 0.0f;
		memset(out->look_mixer, 0, sizeof out->look_mixer);
		memset(out->look_grade, 0, sizeof out->look_grade);
	}
	if (off & (1 << LOOK_SEC_EFFECTS)) {
		out->look_texture = out->look_clarity = out->look_dehaze = 0.0f;
		out->look_vig_amount = out->look_grain_amount = 0.0f;
	}
	if (off & (1 << LOOK_SEC_CALIBRATION)) {
		out->look_cal_sh_tint = 0.0f;
		out->look_cal_r_hue = out->look_cal_r_sat = 0.0f;
		out->look_cal_g_hue = out->look_cal_g_sat = 0.0f;
		out->look_cal_b_hue = out->look_cal_b_sat = 0.0f;
	}
}

void adj_look_apply_preset(Adjust *a, int preset) {
	if (!a) return;
	if (preset < 0 || preset >= ADJ_LOOK_PRESET_COUNT) preset = 0;
	float keep_int = a->look_intensity > 0.0f ? a->look_intensity : 100.0f;
	adj_look_init_defaults(a);
	const LookPresetDef *p = &LOOK_PRESETS[preset];
	a->look_preset = preset; a->look_bw = p->bw; a->look_intensity = keep_int;
	a->look_exposure = p->exp; a->look_contrast = p->cont;
	a->look_highlights = p->hi; a->look_shadows = p->sh;
	a->look_whites = p->wh; a->look_blacks = p->bl; a->look_fade = p->fade;
	a->look_temp = p->temp; a->look_tint = p->tint;
	a->look_vibrance = p->vib; a->look_saturation = p->sat;
	a->look_grade[0][0] = p->sh_h; a->look_grade[0][1] = p->sh_s;
	a->look_grade[1][0] = p->mid_h; a->look_grade[1][1] = p->mid_s;
	a->look_grade[2][0] = p->hi_h; a->look_grade[2][1] = p->hi_s;
	a->look_balance = p->bal;
	a->look_clarity = p->clarity; a->look_dehaze = p->dehaze;
	a->look_vig_amount = p->vig; a->look_grain_amount = p->grain;
}

bool adj_look_has_spatial(const Adjust *a) {
	if (!a || a->look_intensity <= 0.001f || (a->look_off & (1 << LOOK_SEC_EFFECTS))) return false;
	return fabsf(a->look_vig_amount) > 1e-3f || a->look_grain_amount > 1e-3f;
}

bool adj_look_is_identity(const Adjust *a) {
	if (!a || a->look_intensity <= 0.001f) return true;
	Adjust eff;
	adj_look_effective(a, &eff);
	if (eff.look_bw || adj_look_has_spatial(&eff)) return false;
	if (fabsf(eff.look_temp) > 1e-4f || fabsf(eff.look_tint) > 1e-4f ||
		fabsf(eff.look_exposure) > 1e-4f || fabsf(eff.look_contrast) > 1e-4f ||
		fabsf(eff.look_highlights) > 1e-4f || fabsf(eff.look_shadows) > 1e-4f ||
		fabsf(eff.look_whites) > 1e-4f || fabsf(eff.look_blacks) > 1e-4f ||
		fabsf(eff.look_tc_hi) > 1e-4f || fabsf(eff.look_tc_lights) > 1e-4f ||
		fabsf(eff.look_tc_darks) > 1e-4f || fabsf(eff.look_tc_sh) > 1e-4f ||
		fabsf(eff.look_fade) > 1e-4f || fabsf(eff.look_vibrance) > 1e-4f ||
		fabsf(eff.look_saturation) > 1e-4f || fabsf(eff.look_texture) > 1e-4f ||
		fabsf(eff.look_clarity) > 1e-4f || fabsf(eff.look_dehaze) > 1e-4f ||
		fabsf(eff.look_cal_sh_tint) > 1e-4f || fabsf(eff.look_cal_r_hue) > 1e-4f ||
		fabsf(eff.look_cal_r_sat) > 1e-4f || fabsf(eff.look_cal_g_hue) > 1e-4f ||
		fabsf(eff.look_cal_g_sat) > 1e-4f || fabsf(eff.look_cal_b_hue) > 1e-4f ||
		fabsf(eff.look_cal_b_sat) > 1e-4f) return false;
	for (int i = 0; i < 8; i++)
		for (int j = 0; j < 3; j++) if (fabsf(eff.look_mixer[i][j]) > 1e-4f) return false;
	for (int i = 0; i < 4; i++)
		if (fabsf(eff.look_grade[i][1]) > 1e-4f || fabsf(eff.look_grade[i][2]) > 1e-4f) return false;
	return true;
}

bool adj_look_equal(const Adjust *a, const Adjust *b) {
	return a->look_preset == b->look_preset && a->look_bw == b->look_bw &&
		a->look_intensity == b->look_intensity && a->look_temp == b->look_temp &&
		a->look_tint == b->look_tint && a->look_exposure == b->look_exposure &&
		a->look_contrast == b->look_contrast && a->look_highlights == b->look_highlights &&
		a->look_shadows == b->look_shadows && a->look_whites == b->look_whites &&
		a->look_blacks == b->look_blacks && a->look_tc_hi == b->look_tc_hi &&
		a->look_tc_lights == b->look_tc_lights && a->look_tc_darks == b->look_tc_darks &&
		a->look_tc_sh == b->look_tc_sh && a->look_fade == b->look_fade &&
		a->look_vibrance == b->look_vibrance && a->look_saturation == b->look_saturation &&
		memcmp(a->look_mixer, b->look_mixer, sizeof a->look_mixer) == 0 &&
		memcmp(a->look_grade, b->look_grade, sizeof a->look_grade) == 0 &&
		a->look_blending == b->look_blending && a->look_balance == b->look_balance &&
		a->look_texture == b->look_texture && a->look_clarity == b->look_clarity &&
		a->look_dehaze == b->look_dehaze && a->look_vig_amount == b->look_vig_amount &&
		a->look_vig_mid == b->look_vig_mid && a->look_vig_round == b->look_vig_round &&
		a->look_vig_feather == b->look_vig_feather && a->look_vig_hi == b->look_vig_hi &&
		a->look_grain_amount == b->look_grain_amount && a->look_grain_size == b->look_grain_size &&
		a->look_grain_rough == b->look_grain_rough && a->look_cal_sh_tint == b->look_cal_sh_tint &&
		a->look_cal_r_hue == b->look_cal_r_hue && a->look_cal_r_sat == b->look_cal_r_sat &&
		a->look_cal_g_hue == b->look_cal_g_hue && a->look_cal_g_sat == b->look_cal_g_sat &&
		a->look_cal_b_hue == b->look_cal_b_hue && a->look_cal_b_sat == b->look_cal_b_sat &&
		a->look_vig_style == b->look_vig_style && a->look_off == b->look_off;
}

static float smooth01(float x) { x = fclamp(x, 0.0f, 1.0f); return x * x * (3.0f - 2.0f * x); }
static float soft_light(float b, float s) { return (1.0f - 2.0f * s) * b * b + 2.0f * s * b; }

static void build_calibration_mat(const Adjust *a, float M[3][3]) {
	/* White-preserving 3x3 primary hue/saturation calibration matrix (Lightcraft Calibration). */
	float rh = a->look_cal_r_hue * 0.0022f, rs = a->look_cal_r_sat * 0.0035f;
	float gh = a->look_cal_g_hue * 0.0022f, gs = a->look_cal_g_sat * 0.0035f;
	float bh = a->look_cal_b_hue * 0.0022f, bs = a->look_cal_b_sat * 0.0035f;
	float raw[3][3] = {
		{ 1.0f + rs,       fmaxf(0.0f, -gh) - 0.5f * gs, fmaxf(0.0f,  bh) - 0.5f * bs },
		{ fmaxf(0.0f, rh) - 0.5f * rs, 1.0f + gs,        fmaxf(0.0f, -bh) - 0.5f * bs },
		{ fmaxf(0.0f, -rh) - 0.5f * rs, fmaxf(0.0f, gh) - 0.5f * gs, 1.0f + bs        },
	};
	for (int r = 0; r < 3; r++) {
		float sum = raw[r][0] + raw[r][1] + raw[r][2];
		float inv = fabsf(sum) > 1e-4f ? 1.0f / sum : 1.0f;
		for (int c = 0; c < 3; c++) M[r][c] = raw[r][c] * inv;
	}
}

static void apply_8band_mixer(const Adjust *a, float c[3]) {
	static const float HUES[8] = { 0, 30, 60, 120, 180, 225, 270, 315 };
	Hsl hsl = rgb_to_hsl(c);
	float hdeg = hsl.h * 360.0f;
	float w[8] = { 0 };
	for (int b = 0; b < 8; b++) {
		float prev = HUES[(b + 7) & 7], next = HUES[(b + 1) & 7], cur = HUES[b];
		float d = hdeg - cur;
		if (d > 180.0f) d -= 360.0f;
		if (d < -180.0f) d += 360.0f;
		float span = d >= 0.0f ? (next - cur) : (cur - prev);
		if (span <= 0.0f) span += 360.0f;
		float t = 1.0f - fabsf(d) / fmaxf(span, 15.0f);
		if (t > 0.0f) w[b] = smooth01(t);
	}
	if (a->look_bw) {
		float g = 0.299f * c[0] + 0.587f * c[1] + 0.114f * c[2];
		float dl = 0.0f;
		for (int b = 0; b < 8; b++) dl += w[b] * a->look_mixer[b][2] * 0.004f;
		g = fclamp(g + dl * hsl.s, 0.0f, 1.0f);
		c[0] = c[1] = c[2] = g;
		return;
	}
	float dh = 0.0f, ds = 0.0f, dl = 0.0f;
	for (int b = 0; b < 8; b++) {
		if (w[b] <= 0.0f) continue;
		dh += w[b] * a->look_mixer[b][0] * 0.30f;
		ds += w[b] * a->look_mixer[b][1] * 0.01f;
		dl += w[b] * a->look_mixer[b][2] * 0.0045f;
	}
	if (fabsf(dh) > 1e-4f || fabsf(ds) > 1e-4f || fabsf(dl) > 1e-4f) {
		float nh = hsl.h + dh / 360.0f; nh -= floorf(nh);
		float ns = fclamp(hsl.s * (1.0f + ds), 0.0f, 1.0f);
		float nl = fclamp(hsl.l + dl * hsl.s, 0.0f, 1.0f);
		hsl_to_rgb(nh, ns, nl, c);
	}
}

static void apply_4wheel_grading(const Adjust *a, float c[3]) {
	float blend_w = 0.18f + fclamp(a->look_blending * 0.01f, 0.0f, 1.0f) * 0.55f;
	float bal = 0.5f - a->look_balance * 0.0035f;
	float lum = 0.299f * c[0] + 0.587f * c[1] + 0.114f * c[2];
	float hw = smooth01((lum - (bal - blend_w)) / fmaxf(2.0f * blend_w, 0.05f));
	float sw = 1.0f - hw;
	float mw = 4.0f * sw * hw;
	float wts[4] = { sw, mw, hw, 1.0f };
	float tr = 0.5f, tg = 0.5f, tb = 0.5f, dlum = 0.0f;
	bool any = false;
	for (int i = 0; i < 4; i++) {
		float s = fclamp(a->look_grade[i][1] * 0.01f, 0.0f, 1.0f);
		float l = a->look_grade[i][2] * 0.0028f;
		if (s > 1e-4f) {
			float wr[3]; hsl_to_rgb(a->look_grade[i][0] / 360.0f, 1.0f, 0.5f, wr);
			tr += (wr[0] - 0.5f) * s * wts[i] * 0.65f;
			tg += (wr[1] - 0.5f) * s * wts[i] * 0.65f;
			tb += (wr[2] - 0.5f) * s * wts[i] * 0.65f;
			any = true;
		}
		if (fabsf(l) > 1e-4f) { dlum += l * wts[i]; any = true; }
	}
	if (!any) return;
	c[0] = fclamp(soft_light(c[0], fclamp(tr, 0.0f, 1.0f)) + dlum, 0.0f, 1.0f);
	c[1] = fclamp(soft_light(c[1], fclamp(tg, 0.0f, 1.0f)) + dlum, 0.0f, 1.0f);
	c[2] = fclamp(soft_light(c[2], fclamp(tb, 0.0f, 1.0f)) + dlum, 0.0f, 1.0f);
}

void adj_look_buf(float *rgba, int n, const Adjust *in_a, float mix, const float *coverage) {
	if (!rgba || n <= 0 || !in_a) return;
	Adjust eff;
	adj_look_effective(in_a, &eff);
	const Adjust *a = &eff;
	float amt = fclamp(a->look_intensity * 0.01f, 0.0f, 2.0f);
	float str = fclamp(amt, 0.0f, 1.0f) * fclamp(mix, 0.0f, 1.0f);
	if (str <= 0.0f || adj_look_is_identity(a)) return;
	PC_COUNT(C_ADJUST_PIXELS, n);

	float boost = amt > 1.0f ? amt : 1.0f;
	float cal[3][3]; build_calibration_mat(a, cal);
	float sh_tint = a->look_cal_sh_tint * 0.0022f;
	float exp_mul = powf(2.0f, a->look_exposure * boost);
	float cont = (a->look_contrast + a->look_clarity * 0.35f + a->look_texture * 0.15f) * 0.01f * boost;
	float dehaze = a->look_dehaze * 0.003f * boost;
	float temp = a->look_temp * 0.0032f * boost, tint = a->look_tint * 0.0028f * boost;
	float wb_r = 1.0f + temp + tint * 0.35f, wb_g = 1.0f - tint * 0.65f, wb_b = 1.0f - temp + tint * 0.35f;
	float wbn = 1.0f / fmaxf(0.299f * wb_r + 0.587f * wb_g + 0.114f * wb_b, 0.25f);
	wb_r *= wbn; wb_g *= wbn; wb_b *= wbn;
	float fade = fclamp(a->look_fade * 0.0022f, 0.0f, 0.25f);
	float vib = (a->look_vibrance + a->look_dehaze * 0.25f) * 0.01f * boost;
	float sat = 1.0f + a->look_saturation * 0.01f * boost;

	for (int i = 0; i < n; i++) {
		float *q = rgba + i * 4;
		if (q[3] <= 0.0f) continue;
		float m = coverage ? str * coverage[i] : str;
		if (m <= 0.0f) continue;

		/* 1. White Balance + Calibration + Exposure */
		float c[3] = { q[0] * wb_r, q[1] * wb_g, q[2] * wb_b };
		float cr = fclamp((cal[0][0] * c[0] + cal[0][1] * c[1] + cal[0][2] * c[2]) * exp_mul, 0.0f, 1.0f);
		float cg = fclamp((cal[1][0] * c[0] + cal[1][1] * c[1] + cal[1][2] * c[2]) * exp_mul, 0.0f, 1.0f);
		float cb = fclamp((cal[2][0] * c[0] + cal[2][1] * c[1] + cal[2][2] * c[2]) * exp_mul, 0.0f, 1.0f);
		if (fabsf(sh_tint) > 1e-4f) {
			float L0 = 0.299f * cr + 0.587f * cg + 0.114f * cb;
			float sw = 1.0f - smooth01(L0 * 2.2f);
			cg = fclamp(cg - sh_tint * sw, 0.0f, 1.0f);
			cr = fclamp(cr + sh_tint * 0.5f * sw, 0.0f, 1.0f);
			cb = fclamp(cb + sh_tint * 0.5f * sw, 0.0f, 1.0f);
		}
		c[0] = cr; c[1] = cg; c[2] = cb;

		/* 2. Light + Parametric Tone Curve + Dehaze + Contrast */
		float L = 0.299f * c[0] + 0.587f * c[1] + 0.114f * c[2];
		float dL = a->look_shadows * 0.0045f * (1.0f - smooth01(L * 1.65f)) * (1.0f - L)
			+ a->look_highlights * 0.0045f * smooth01((L - 0.35f) * 1.65f) * L
			+ a->look_blacks * 0.0035f * (1.0f - smooth01(L * 3.0f))
			+ a->look_whites * 0.0035f * smooth01((L - 0.65f) * 3.0f)
			+ a->look_tc_sh * 0.0030f * (1.0f - smooth01(L * 3.2f))
			+ a->look_tc_darks * 0.0030f * smooth01(L * 3.0f) * (1.0f - smooth01((L - 0.25f) * 2.5f))
			+ a->look_tc_lights * 0.0030f * smooth01((L - 0.35f) * 2.5f) * (1.0f - smooth01((L - 0.70f) * 3.0f))
			+ a->look_tc_hi * 0.0030f * smooth01((L - 0.68f) * 3.2f)
			- dehaze * (1.0f - L) * 0.65f;
		if (fabsf(dL) > 1e-5f) {
			float nL = fclamp(L + dL, 0.0f, 1.0f), k = L > 1e-4f ? nL / L : 1.0f;
			for (int ch = 0; ch < 3; ch++) c[ch] = fclamp(L > 1e-4f ? c[ch] * k : nL, 0.0f, 1.0f);
		}
		if (fabsf(cont) > 1e-4f) {
			for (int ch = 0; ch < 3; ch++) {
				float sc = smooth01(c[ch]);
				c[ch] = fclamp(c[ch] + (sc - c[ch]) * cont * 0.85f, 0.0f, 1.0f);
			}
		}

		/* 3. 8-Band Color Mixer (or B&W Mix) + Vibrance / Saturation */
		apply_8band_mixer(a, c);
		if (!a->look_bw && (fabsf(vib) > 1e-4f || fabsf(sat - 1.0f) > 1e-4f)) {
			float lum = 0.299f * c[0] + 0.587f * c[1] + 0.114f * c[2];
			float mx = fmax2(c[0], fmax2(c[1], c[2])), mn = fmin2(c[0], fmin2(c[1], c[2]));
			float tot = fmaxf(0.0f, sat * (1.0f + vib * (1.0f - (mx > 1e-4f ? (mx - mn) / mx : 0.0f)) * 0.65f));
			for (int ch = 0; ch < 3; ch++) c[ch] = fclamp(lum + (c[ch] - lum) * tot, 0.0f, 1.0f);
		}

		/* 4. 4-Wheel Color Grading + Matte Fade */
		apply_4wheel_grading(a, c);
		if (fade > 0.0f) for (int ch = 0; ch < 3; ch++) c[ch] = fade + c[ch] * (1.0f - fade);

		for (int ch = 0; ch < 3; ch++) q[ch] = q[ch] + (c[ch] - q[ch]) * m;
	}
}

static float grain_hash(int x, int y) {
	uint32_t h = (uint32_t)x * 374761393u + (uint32_t)y * 668265263u + 1442695041u;
	h = (h ^ (h >> 13)) * 1274126177u;
	h ^= (h >> 16);
	return (float)(h & 0xFFFFu) * (1.0f / 32767.5f) - 1.0f;
}

void adj_look_spatial_tile(float *rgba, int rx0, int ry0, int rw, int rh, int doc_w, int doc_h,
	const Adjust *a, float mix, const float *coverage) {
	if (!rgba || rw <= 0 || rh <= 0 || doc_w <= 0 || doc_h <= 0 || !a) return;
	float str = fclamp(a->look_intensity * 0.01f, 0.0f, 1.0f) * fclamp(mix, 0.0f, 1.0f);
	if (str <= 0.0f || !adj_look_has_spatial(a)) return;
	float vig = a->look_vig_amount * 0.01f;
	float mid = 0.25f + fclamp(a->look_vig_mid * 0.01f, 0.0f, 1.0f) * 0.85f;
	float feath = 0.08f + fclamp(a->look_vig_feather * 0.01f, 0.0f, 1.0f) * 0.80f;
	float rnd = fclamp(a->look_vig_round * 0.01f, -1.0f, 1.0f);
	float vhi = fclamp(a->look_vig_hi * 0.01f, 0.0f, 1.0f);
	float g_amt = fclamp(a->look_grain_amount * 0.0018f, 0.0f, 0.20f);
	int g_step = imax(1, 1 + (int)(fclamp(a->look_grain_size * 0.01f, 0.0f, 1.0f) * 3.0f));
	float g_rough = 0.4f + fclamp(a->look_grain_rough * 0.01f, 0.0f, 1.0f) * 0.6f;
	float inv_hw = 2.0f / (float)imax(doc_w, 1), inv_hh = 2.0f / (float)imax(doc_h, 1);

	for (int y = 0; y < rh; y++) {
		float ny = ((float)(ry0 + y) + 0.5f) * inv_hh - 1.0f;
		for (int x = 0; x < rw; x++) {
			int idx = y * rw + x;
			float *q = rgba + (size_t)idx * 4;
			if (q[3] <= 0.0f) continue;
			float m = coverage ? str * coverage[idx] : str;
			if (m <= 0.0f) continue;
			float c[3] = { q[0], q[1], q[2] };
			if (fabsf(vig) > 1e-4f) {
				float nx = ((float)(rx0 + x) + 0.5f) * inv_hw - 1.0f;
				float p = rnd >= 0.0f ? 2.0f : (2.0f + (-rnd) * 2.5f);
				float rad = powf(powf(fabsf(nx), p) + powf(fabsf(ny), p), 1.0f / p);
				float vf = smooth01((rad - (mid - feath * 0.5f)) / fmaxf(feath, 0.05f));
				if (vig < 0.0f) {
					float L = 0.299f * c[0] + 0.587f * c[1] + 0.114f * c[2];
					float prot = a->look_vig_style == 2 ? 1.0f : (1.0f - vhi * smooth01((L - 0.5f) * 2.0f));
					if (a->look_vig_style == 2) {
						float k = fclamp(-vig * vf, 0.0f, 1.0f);
						for (int ch = 0; ch < 3; ch++) c[ch] *= (1.0f - k);
					} else {
						float mul = fmaxf(0.0f, 1.0f + vig * vf * prot);
						for (int ch = 0; ch < 3; ch++) c[ch] *= mul;
					}
				} else {
					for (int ch = 0; ch < 3; ch++) c[ch] = fclamp(c[ch] + (1.0f - c[ch]) * vig * vf, 0.0f, 1.0f);
				}
			}
			if (g_amt > 1e-5f) {
				int gx = (rx0 + x) / g_step, gy = (ry0 + y) / g_step;
				float n0 = grain_hash(gx, gy), n1 = grain_hash(rx0 + x, ry0 + y);
				float gn = (n0 * (1.0f - g_rough * 0.5f) + n1 * (g_rough * 0.5f)) * g_amt;
				float L = 0.299f * c[0] + 0.587f * c[1] + 0.114f * c[2];
				float midw = 1.0f - fabsf(L * 2.0f - 1.0f) * 0.45f;
				for (int ch = 0; ch < 3; ch++) c[ch] = fclamp(c[ch] + gn * midw, 0.0f, 1.0f);
			}
			for (int ch = 0; ch < 3; ch++) q[ch] = q[ch] + (c[ch] - q[ch]) * m;
		}
	}
}
