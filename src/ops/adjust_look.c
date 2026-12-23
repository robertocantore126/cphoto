/* Lightcraft (storytold/lightcraft) unified non-destructive Develop / Photo Look adjustment layer:
 * Profile/Look presets + Treatment (Color/B&W), White Balance, Light, Parametric Tone Curve,
 * Color (Vibrance/Saturation), 8-Band Color Mixer / B&W Mix, 4-Wheel Color Grading (Shadows,
 * Midtones, Highlights, Global + Blending/Balance), Effects (Texture/Clarity/Dehaze),
 * Post-Crop Vignette, Film Grain, and Camera Calibration (Shadows Tint + RGB Primary Hue/Sat). */
#define PC_MEM_TAG MEM_MISC
#include "adjust.h"
#include "plat.h"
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
	a->look_wb_mode = 0;
	a->look_tc_refine_sat = 100.0f;
	a->look_sharp_amt = 0.0f; a->look_sharp_rad = 1.0f; a->look_sharp_detail = 25.0f; a->look_sharp_mask = 0.0f;
	a->look_nr_lum = 0.0f; a->look_nr_detail = 50.0f; a->look_nr_contrast = 0.0f;
	a->look_nr_color = 0.0f; a->look_nr_color_detail = 50.0f; a->look_nr_color_smooth = 50.0f;
	a->look_nr_outliers = false;
	a->look_opt_ca = false; a->look_opt_lens = false;
	a->look_opt_dist = 0.0f; a->look_opt_vig = 0.0f; a->look_opt_vig_mid = 50.0f;
	a->look_def_purple = 0.0f; a->look_def_purple_lo = 30.0f; a->look_def_purple_hi = 70.0f;
	a->look_def_green = 0.0f; a->look_def_green_lo = 40.0f; a->look_def_green_hi = 60.0f;
	a->look_ca_red = 0.0f; a->look_ca_blue = 0.0f;
	a->look_lb_enabled = false; a->look_lb_focus = 0; a->look_lb_shape = 0;
	a->look_lb_amount = 0.0f; a->look_lb_boost = 0.0f; a->look_lb_trans = 50.0f;
	memset(a->look_chmix, 0, sizeof a->look_chmix);
	a->look_chmix[0][0] = a->look_chmix[1][1] = a->look_chmix[2][2] = 100.0f;
}

static bool chmix_is_id(const Adjust *a) {
	for (int r = 0; r < 3; r++)
		for (int c = 0; c < 3; c++)
			if (fabsf(a->look_chmix[r][c] - (r == c ? 100.0f : 0.0f)) > 1e-3f) return false;
	return true;
}

void adj_look_effective(const Adjust *a, Adjust *out) {
	*out = *a;
	int off = a->look_off;
	if (off & (1 << LOOK_SEC_LIGHT)) {
		out->look_exposure = out->look_contrast = out->look_highlights = out->look_shadows = 0.0f;
		out->look_whites = out->look_blacks = 0.0f;
		out->look_tc_hi = out->look_tc_lights = out->look_tc_darks = out->look_tc_sh = out->look_fade = 0.0f;
		out->look_tc_refine_sat = 100.0f;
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
	if (off & (1 << LOOK_SEC_DETAIL)) {
		out->look_sharp_amt = out->look_nr_lum = out->look_nr_color = 0.0f;
		out->look_nr_outliers = false;
	}
	if (off & (1 << LOOK_SEC_OPTICS)) {
		out->look_opt_ca = out->look_opt_lens = false;
		out->look_opt_dist = out->look_opt_vig = 0.0f;
		out->look_def_purple = out->look_def_green = out->look_ca_red = out->look_ca_blue = 0.0f;
	}
	if (off & (1 << LOOK_SEC_LENS_BLUR)) {
		out->look_lb_enabled = false;
		out->look_lb_amount = 0.0f;
	}
	if (off & (1 << LOOK_SEC_CHANNEL_MIXER)) {
		memset(out->look_chmix, 0, sizeof out->look_chmix);
		out->look_chmix[0][0] = out->look_chmix[1][1] = out->look_chmix[2][2] = 100.0f;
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
	if (!a || a->look_intensity <= 0.001f) return false;
	Adjust eff;
	adj_look_effective(a, &eff);
	if (fabsf(eff.look_vig_amount) > 1e-3f || eff.look_grain_amount > 1e-3f) return true;
	if (eff.look_sharp_amt > 1e-3f || eff.look_nr_lum > 1e-3f || eff.look_nr_color > 1e-3f || eff.look_nr_outliers) return true;
	if (eff.look_opt_ca || eff.look_opt_lens || fabsf(eff.look_opt_dist) > 1e-3f || fabsf(eff.look_opt_vig) > 1e-3f ||
		fabsf(eff.look_ca_red) > 1e-3f || fabsf(eff.look_ca_blue) > 1e-3f) return true;
	if (eff.look_lb_enabled && eff.look_lb_amount > 1e-3f) return true;
	return false;
}

bool adj_look_is_identity(const Adjust *a) {
	if (!a || a->look_intensity <= 0.001f) return true;
	Adjust eff;
	adj_look_effective(a, &eff);
	if (eff.look_bw || adj_look_has_spatial(&eff)) return false;
	if (!chmix_is_id(&eff)) return false;
	if (eff.look_def_purple > 1e-3f || eff.look_def_green > 1e-3f || fabsf(eff.look_tc_refine_sat - 100.0f) > 1e-3f) return false;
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
		a->look_vig_style == b->look_vig_style && a->look_off == b->look_off &&
		a->look_wb_mode == b->look_wb_mode && a->look_tc_refine_sat == b->look_tc_refine_sat &&
		a->look_sharp_amt == b->look_sharp_amt && a->look_sharp_rad == b->look_sharp_rad &&
		a->look_sharp_detail == b->look_sharp_detail && a->look_sharp_mask == b->look_sharp_mask &&
		a->look_nr_lum == b->look_nr_lum && a->look_nr_detail == b->look_nr_detail &&
		a->look_nr_contrast == b->look_nr_contrast && a->look_nr_color == b->look_nr_color &&
		a->look_nr_color_detail == b->look_nr_color_detail && a->look_nr_color_smooth == b->look_nr_color_smooth &&
		a->look_nr_outliers == b->look_nr_outliers && a->look_opt_ca == b->look_opt_ca &&
		a->look_opt_lens == b->look_opt_lens && a->look_opt_dist == b->look_opt_dist &&
		a->look_opt_vig == b->look_opt_vig && a->look_opt_vig_mid == b->look_opt_vig_mid &&
		a->look_def_purple == b->look_def_purple && a->look_def_purple_lo == b->look_def_purple_lo &&
		a->look_def_purple_hi == b->look_def_purple_hi && a->look_def_green == b->look_def_green &&
		a->look_def_green_lo == b->look_def_green_lo && a->look_def_green_hi == b->look_def_green_hi &&
		a->look_ca_red == b->look_ca_red && a->look_ca_blue == b->look_ca_blue &&
		a->look_lb_enabled == b->look_lb_enabled && a->look_lb_focus == b->look_lb_focus &&
		a->look_lb_shape == b->look_lb_shape && a->look_lb_amount == b->look_lb_amount &&
		a->look_lb_boost == b->look_lb_boost && a->look_lb_trans == b->look_lb_trans &&
		memcmp(a->look_chmix, b->look_chmix, sizeof a->look_chmix) == 0;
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

typedef struct {
	bool any;
	float blend_w, inv_2bw, bal;
	float wr[4][3], s[4], l[4];
} GradePre;

static void prep_4wheel_grading(const Adjust *a, GradePre *g) {
	memset(g, 0, sizeof *g);
	g->blend_w = 0.18f + fclamp(a->look_blending * 0.01f, 0.0f, 1.0f) * 0.55f;
	g->inv_2bw = 1.0f / fmaxf(2.0f * g->blend_w, 0.05f);
	g->bal = 0.5f - a->look_balance * 0.0035f;
	for (int i = 0; i < 4; i++) {
		g->s[i] = fclamp(a->look_grade[i][1] * 0.01f, 0.0f, 1.0f);
		g->l[i] = a->look_grade[i][2] * 0.0028f;
		if (g->s[i] > 1e-4f) {
			hsl_to_rgb(a->look_grade[i][0] / 360.0f, 1.0f, 0.5f, g->wr[i]);
			g->wr[i][0] = (g->wr[i][0] - 0.5f) * g->s[i] * 0.65f;
			g->wr[i][1] = (g->wr[i][1] - 0.5f) * g->s[i] * 0.65f;
			g->wr[i][2] = (g->wr[i][2] - 0.5f) * g->s[i] * 0.65f;
			g->any = true;
		}
		if (fabsf(g->l[i]) > 1e-4f) g->any = true;
	}
}

static inline void apply_4wheel_grading_pre(const GradePre *g, float c[3]) {
	float lum = 0.299f * c[0] + 0.587f * c[1] + 0.114f * c[2];
	float hw = smooth01((lum - (g->bal - g->blend_w)) * g->inv_2bw);
	float sw = 1.0f - hw;
	float mw = 4.0f * sw * hw;
	float wts[4] = { sw, mw, hw, 1.0f };
	float tr = 0.5f, tg = 0.5f, tb = 0.5f, dlum = 0.0f;
	for (int i = 0; i < 4; i++) {
		if (g->s[i] > 1e-4f) {
			tr += g->wr[i][0] * wts[i];
			tg += g->wr[i][1] * wts[i];
			tb += g->wr[i][2] * wts[i];
		}
		if (fabsf(g->l[i]) > 1e-4f) dlum += g->l[i] * wts[i];
	}
	c[0] = fclamp(soft_light(c[0], fclamp(tr, 0.0f, 1.0f)) + dlum, 0.0f, 1.0f);
	c[1] = fclamp(soft_light(c[1], fclamp(tg, 0.0f, 1.0f)) + dlum, 0.0f, 1.0f);
	c[2] = fclamp(soft_light(c[2], fclamp(tb, 0.0f, 1.0f)) + dlum, 0.0f, 1.0f);
}

static bool mixer_is_active(const Adjust *a) {
	if (a->look_bw) return true;
	for (int b = 0; b < 8; b++)
		if (fabsf(a->look_mixer[b][0]) > 1e-4f || fabsf(a->look_mixer[b][1]) > 1e-4f || fabsf(a->look_mixer[b][2]) > 1e-4f)
			return true;
	return false;
}

static inline void apply_defringe(const Adjust *a, float c[3]) {
	Hsl hsl = rgb_to_hsl(c);
	float deg = hsl.h * 360.0f, desat = 0.0f;
	if (a->look_def_purple > 1e-3f) {
		float lo = 240.0f + a->look_def_purple_lo * 0.9f, hi = 240.0f + a->look_def_purple_hi * 0.9f;
		if (deg >= lo && deg <= hi) desat = fmax2(desat, fclamp(a->look_def_purple * 0.05f, 0.0f, 1.0f));
	}
	if (a->look_def_green > 1e-3f) {
		float lo = 70.0f + a->look_def_green_lo * 1.1f, hi = 70.0f + a->look_def_green_hi * 1.1f;
		if (deg >= lo && deg <= hi) desat = fmax2(desat, fclamp(a->look_def_green * 0.05f, 0.0f, 1.0f));
	}
	if (desat > 0.0f) {
		float lum = 0.299f * c[0] + 0.587f * c[1] + 0.114f * c[2];
		for (int ch = 0; ch < 3; ch++) c[ch] = c[ch] + (lum - c[ch]) * desat;
	}
}

typedef struct { float sh, hi, bl, wh, tc_sh, tc_dk, tc_lt, tc_hi, dehaze; bool any; } LightPre;

static inline void apply_light_pre(const LightPre *lp, float c[3]) {
	float L = 0.299f * c[0] + 0.587f * c[1] + 0.114f * c[2], dL = 0.0f;
	if (lp->sh != 0.0f) dL += lp->sh * (1.0f - smooth01(L * 1.65f)) * (1.0f - L);
	if (lp->hi != 0.0f) dL += lp->hi * smooth01((L - 0.35f) * 1.65f) * L;
	if (lp->bl != 0.0f) dL += lp->bl * (1.0f - smooth01(L * 3.0f));
	if (lp->wh != 0.0f) dL += lp->wh * smooth01((L - 0.65f) * 3.0f);
	if (lp->tc_sh != 0.0f) dL += lp->tc_sh * (1.0f - smooth01(L * 3.2f));
	if (lp->tc_dk != 0.0f) dL += lp->tc_dk * smooth01(L * 3.0f) * (1.0f - smooth01((L - 0.25f) * 2.5f));
	if (lp->tc_lt != 0.0f) dL += lp->tc_lt * smooth01((L - 0.35f) * 2.5f) * (1.0f - smooth01((L - 0.70f) * 3.0f));
	if (lp->tc_hi != 0.0f) dL += lp->tc_hi * smooth01((L - 0.68f) * 3.2f);
	if (lp->dehaze != 0.0f) dL -= lp->dehaze * (1.0f - L);
	if (fabsf(dL) > 1e-5f) {
		float nL = fclamp(L + dL, 0.0f, 1.0f);
		if (L > 1e-4f) {
			float k = nL / L;
			c[0] = fclamp(c[0] * k, 0.0f, 1.0f); c[1] = fclamp(c[1] * k, 0.0f, 1.0f); c[2] = fclamp(c[2] * k, 0.0f, 1.0f);
		} else {
			c[0] = c[1] = c[2] = nL;
		}
	}
}

#define LOOK_LUT_DIM 33
#define LOOK_LUT_SLICE (LOOK_LUT_DIM * LOOK_LUT_DIM)
#define LOOK_LUT_LEN (LOOK_LUT_DIM * LOOK_LUT_DIM * LOOK_LUT_DIM)
#define LOOK_LUT_SLOTS 16

typedef struct {
	bool valid;
	Adjust key;
	float data[LOOK_LUT_LEN * 4]; /* RGBA32F padded for fast 16-byte loads */
} LookLutCache;

static PlatRw g_look_lut_lock;
static LookLutCache *g_look_luts[LOOK_LUT_SLOTS];
static uint32_t g_look_lut_next;

static void adj_look_eval_exact(float *rgba, int n, const Adjust *a, float str, const float *coverage);

/* Returns with g_look_lut_lock held shared; caller MUST call plat_rw_shared_done(&g_look_lut_lock). */
static const float *look_lut_acquire(const Adjust *a) {
	for (;;) {
		plat_rw_shared(&g_look_lut_lock);
		for (int i = 0; i < LOOK_LUT_SLOTS; i++) {
			if (g_look_luts[i] && g_look_luts[i]->valid && adj_look_equal(&g_look_luts[i]->key, a)) {
				PC_COUNT(C_ADJ_LUT_HIT, 1);
				return g_look_luts[i]->data;
			}
		}
		plat_rw_shared_done(&g_look_lut_lock);
		plat_rw_exclusive(&g_look_lut_lock);
		int found = -1;
		for (int i = 0; i < LOOK_LUT_SLOTS; i++) {
			if (g_look_luts[i] && g_look_luts[i]->valid && adj_look_equal(&g_look_luts[i]->key, a)) { found = i; break; }
		}
		if (found < 0) {
			int slot = (int)(g_look_lut_next++ & (LOOK_LUT_SLOTS - 1));
			if (!g_look_luts[slot]) g_look_luts[slot] = pc_calloc(1, sizeof(LookLutCache), MEM_CACHE);
			float *dst = g_look_luts[slot]->data;
			const float inv = 1.0f / (float)(LOOK_LUT_DIM - 1);
			for (int b = 0; b < LOOK_LUT_DIM; b++) {
				float fb = (float)b * inv;
				for (int g = 0; g < LOOK_LUT_DIM; g++) {
					float fg = (float)g * inv;
					for (int r = 0; r < LOOK_LUT_DIM; r++, dst += 4) {
						dst[0] = (float)r * inv; dst[1] = fg; dst[2] = fb; dst[3] = 1.0f;
					}
				}
			}
			adj_look_eval_exact(g_look_luts[slot]->data, LOOK_LUT_LEN, a, 1.0f, NULL);
			g_look_luts[slot]->key = *a;
			g_look_luts[slot]->valid = true;
			PC_COUNT(C_ADJ_LUT_MISS, 1);
		}
		plat_rw_exclusive_done(&g_look_lut_lock);
	}
}

static void look_lut_apply(float *rgba, int n, const float *lut, float str, const float *coverage) {
	const float scale = (float)(LOOK_LUT_DIM - 1);
	const int s_g = LOOK_LUT_DIM * 4, s_b = LOOK_LUT_SLICE * 4;
	for (int i = 0; i < n; i++) {
		float *q = rgba + i * 4;
		if (q[3] <= 0.0f) continue;
		float m = coverage ? str * coverage[i] : str;
		if (m <= 0.0f) continue;
		float rx = fclamp(q[0], 0.0f, 1.0f) * scale;
		float gx = fclamp(q[1], 0.0f, 1.0f) * scale;
		float bx = fclamp(q[2], 0.0f, 1.0f) * scale;
		int r0 = (int)rx, g0 = (int)gx, b0 = (int)bx;
		if (r0 >= LOOK_LUT_DIM - 1) r0 = LOOK_LUT_DIM - 2;
		if (g0 >= LOOK_LUT_DIM - 1) g0 = LOOK_LUT_DIM - 2;
		if (b0 >= LOOK_LUT_DIM - 1) b0 = LOOK_LUT_DIM - 2;
		float dr = rx - (float)r0, dg = gx - (float)g0, db = bx - (float)b0;
		const float *c000 = lut + (b0 * LOOK_LUT_SLICE + g0 * LOOK_LUT_DIM + r0) * 4;
		const float *c111 = c000 + s_b + s_g + 4;
		const float *a1, *a2;
		float w1, w2, w3;
		if (dr >= dg) {
			if (dg >= db) { a1 = c000 + 4; a2 = c000 + s_g + 4; w1 = dr - dg; w2 = dg - db; w3 = db; }
			else if (dr >= db) { a1 = c000 + 4; a2 = c000 + s_b + 4; w1 = dr - db; w2 = db - dg; w3 = dg; }
			else { a1 = c000 + s_b; a2 = c000 + s_b + 4; w1 = db - dr; w2 = dr - dg; w3 = dg; }
		} else {
			if (db >= dg) { a1 = c000 + s_b; a2 = c000 + s_b + s_g; w1 = db - dg; w2 = dg - dr; w3 = dr; }
			else if (db >= dr) { a1 = c000 + s_g; a2 = c000 + s_b + s_g; w1 = dg - db; w2 = db - dr; w3 = dr; }
			else { a1 = c000 + s_g; a2 = c000 + s_g + 4; w1 = dg - dr; w2 = dr - db; w3 = db; }
		}
		float w0 = 1.0f - w1 - w2 - w3;
		float o0 = c000[0] * w0 + a1[0] * w1 + a2[0] * w2 + c111[0] * w3;
		float o1 = c000[1] * w0 + a1[1] * w1 + a2[1] * w2 + c111[1] * w3;
		float o2 = c000[2] * w0 + a1[2] * w1 + a2[2] * w2 + c111[2] * w3;
		q[0] += (o0 - q[0]) * m;
		q[1] += (o1 - q[1]) * m;
		q[2] += (o2 - q[2]) * m;
	}
}

static _Thread_local bool t_look_exact;
bool adj_look_set_exact(bool on) { bool was = t_look_exact; t_look_exact = on; return was; }

void adj_look_buf(float *rgba, int n, const Adjust *in_a, float mix, const float *coverage) {
	if (!rgba || n <= 0 || !in_a) return;
	Adjust eff;
	adj_look_effective(in_a, &eff);
	const Adjust *a = &eff;
	float amt = fclamp(a->look_intensity * 0.01f, 0.0f, 2.0f);
	float str = fclamp(amt, 0.0f, 1.0f) * fclamp(mix, 0.0f, 1.0f);
	if (str <= 0.0f || adj_look_is_identity(a)) return;
	PC_COUNT(C_ADJUST_PIXELS, n);
	bool has_def = a->look_def_purple > 1e-3f || a->look_def_green > 1e-3f;
	if (n >= 2048 && !has_def && !t_look_exact) {
		const float *lut = look_lut_acquire(a);
		look_lut_apply(rgba, n, lut, str, coverage);
		plat_rw_shared_done(&g_look_lut_lock);
		return;
	}
	adj_look_eval_exact(rgba, n, a, str, coverage);
}

static void adj_look_eval_exact(float *rgba, int n, const Adjust *a, float str, const float *coverage) {
	float amt = fclamp(a->look_intensity * 0.01f, 0.0f, 2.0f);
	float boost = amt > 1.0f ? amt : 1.0f;
	float cal[3][3]; build_calibration_mat(a, cal);
	float sh_tint = a->look_cal_sh_tint * 0.0022f, exp_mul = powf(2.0f, a->look_exposure * boost);
	float cont = (a->look_contrast + a->look_clarity * 0.35f + a->look_texture * 0.15f) * 0.01f * boost;
	float dehaze = a->look_dehaze * 0.003f * boost;
	float temp = a->look_temp * 0.0032f * boost, tint = a->look_tint * 0.0028f * boost;
	float wb_r = 1.0f + temp + tint * 0.35f, wb_g = 1.0f - tint * 0.65f, wb_b = 1.0f - temp + tint * 0.35f;
	float wbn = 1.0f / fmaxf(0.299f * wb_r + 0.587f * wb_g + 0.114f * wb_b, 0.25f);
	float M[3][3];
	for (int r = 0; r < 3; r++) {
		M[r][0] = cal[r][0] * wb_r * wbn * exp_mul;
		M[r][1] = cal[r][1] * wb_g * wbn * exp_mul;
		M[r][2] = cal[r][2] * wb_b * wbn * exp_mul;
	}
	LightPre lp = { a->look_shadows * 0.0045f, a->look_highlights * 0.0045f, a->look_blacks * 0.0035f, a->look_whites * 0.0035f,
		a->look_tc_sh * 0.0030f, a->look_tc_darks * 0.0030f, a->look_tc_lights * 0.0030f, a->look_tc_hi * 0.0030f, dehaze * 0.65f, false };
	lp.any = fabsf(lp.sh) > 1e-6f || fabsf(lp.hi) > 1e-6f || fabsf(lp.bl) > 1e-6f || fabsf(lp.wh) > 1e-6f ||
		fabsf(lp.tc_sh) > 1e-6f || fabsf(lp.tc_dk) > 1e-6f || fabsf(lp.tc_lt) > 1e-6f || fabsf(lp.tc_hi) > 1e-6f || fabsf(lp.dehaze) > 1e-6f;
	float fade = fclamp(a->look_fade * 0.0022f, 0.0f, 0.25f), k_cont = cont * 0.85f;
	float vib = (a->look_vibrance + a->look_dehaze * 0.25f) * 0.01f * boost, sat = 1.0f + a->look_saturation * 0.01f * boost;
	bool has_sh_tint = fabsf(sh_tint) > 1e-4f, has_cont = fabsf(cont) > 1e-4f, has_mixer = mixer_is_active(a);
	bool has_vib_sat = !a->look_bw && (fabsf(vib) > 1e-4f || fabsf(sat - 1.0f) > 1e-4f);
	GradePre gp; prep_4wheel_grading(a, &gp);
	bool has_ref_sat = a->look_tc_refine_sat < 99.5f, has_chmix = !chmix_is_id(a);
	float ref_sat = fclamp(a->look_tc_refine_sat * 0.01f, 0.0f, 1.0f);
	bool has_def = a->look_def_purple > 1e-3f || a->look_def_green > 1e-3f;

	for (int i = 0; i < n; i++) {
		float *q = rgba + i * 4;
		if (q[3] <= 0.0f) continue;
		float m = coverage ? str * coverage[i] : str;
		if (m <= 0.0f) continue;
		float c[3] = {
			fclamp(M[0][0] * q[0] + M[0][1] * q[1] + M[0][2] * q[2], 0.0f, 1.0f),
			fclamp(M[1][0] * q[0] + M[1][1] * q[1] + M[1][2] * q[2], 0.0f, 1.0f),
			fclamp(M[2][0] * q[0] + M[2][1] * q[1] + M[2][2] * q[2], 0.0f, 1.0f),
		};
		if (has_sh_tint) {
			float sw = 1.0f - smooth01((0.299f * c[0] + 0.587f * c[1] + 0.114f * c[2]) * 2.2f);
			c[0] = fclamp(c[0] + sh_tint * 0.5f * sw, 0.0f, 1.0f);
			c[1] = fclamp(c[1] - sh_tint * sw, 0.0f, 1.0f);
			c[2] = fclamp(c[2] + sh_tint * 0.5f * sw, 0.0f, 1.0f);
		}
		if (lp.any) apply_light_pre(&lp, c);
		if (has_cont) for (int ch = 0; ch < 3; ch++) c[ch] = fclamp(c[ch] + (smooth01(c[ch]) - c[ch]) * k_cont, 0.0f, 1.0f);
		if (has_mixer) apply_8band_mixer(a, c);
		if (has_vib_sat) {
			float lum = 0.299f * c[0] + 0.587f * c[1] + 0.114f * c[2];
			float mx = fmax2(c[0], fmax2(c[1], c[2])), mn = fmin2(c[0], fmin2(c[1], c[2]));
			float tot = fmaxf(0.0f, sat * (1.0f + vib * (1.0f - (mx > 1e-4f ? (mx - mn) / mx : 0.0f)) * 0.65f));
			for (int ch = 0; ch < 3; ch++) c[ch] = fclamp(lum + (c[ch] - lum) * tot, 0.0f, 1.0f);
		}
		if (gp.any) apply_4wheel_grading_pre(&gp, c);
		if (has_ref_sat) {
			float lum = 0.299f * c[0] + 0.587f * c[1] + 0.114f * c[2];
			for (int ch = 0; ch < 3; ch++) c[ch] = fclamp(lum + (c[ch] - lum) * ref_sat, 0.0f, 1.0f);
		}
		if (has_chmix) {
			float r0 = c[0], g0 = c[1], b0 = c[2];
			c[0] = fclamp((a->look_chmix[0][0] * r0 + a->look_chmix[0][1] * g0 + a->look_chmix[0][2] * b0) * 0.01f, 0.0f, 1.0f);
			c[1] = fclamp((a->look_chmix[1][0] * r0 + a->look_chmix[1][1] * g0 + a->look_chmix[1][2] * b0) * 0.01f, 0.0f, 1.0f);
			c[2] = fclamp((a->look_chmix[2][0] * r0 + a->look_chmix[2][1] * g0 + a->look_chmix[2][2] * b0) * 0.01f, 0.0f, 1.0f);
		}
		if (has_def) apply_defringe(a, c);
		if (fade > 0.0f) for (int ch = 0; ch < 3; ch++) c[ch] = fade + c[ch] * (1.0f - fade);
		for (int ch = 0; ch < 3; ch++) q[ch] = q[ch] + (c[ch] - q[ch]) * m;
	}
}
