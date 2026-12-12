/* Every adjustment's parameter rows (adjust_params.h). Labels and ranges are PhotoCraft's
 * (engine adjust_params.rs, ui adjust_editors), the ones the Properties panel showed. */
#define PC_MEM_TAG MEM_MISC
#include "adjust_params.h"
#include <stddef.h>
#include <string.h>

#define O(field) ((uint16_t)offsetof(Adjust, field))
#define NUM(k, l, field, lo_, hi_, m, d, suf, ...) \
	{ .key = k, .label = l, .widget = APW_NUMBER, .off = O(field), .sel_from = -1, .sel_to = -1, \
	  .lo = lo_, .hi = hi_, .mul = m, .dec = d, .suffix = suf, __VA_ARGS__ }
#define NUMSEL(k, l, field, stride_, s0, s1, lo_, hi_, m, d, suf, ...) \
	{ .key = k, .label = l, .widget = APW_NUMBER, .off = O(field), .stride = (uint16_t)(stride_), \
	  .sel_from = s0, .sel_to = s1, .lo = lo_, .hi = hi_, .mul = m, .dec = d, .suffix = suf, __VA_ARGS__ }
#define CHK(k, l, field) \
	{ .key = k, .label = l, .widget = APW_CHECK, .off = O(field), .sel_from = -1, .sel_to = -1, .lo = 0, .hi = 1, .custom_ui = true }
#define COL(k, l, field) \
	{ .key = k, .label = l, .widget = APW_COLOR, .off = O(field), .sel_from = -1, .sel_to = -1, .lo = 0, .hi = 1, .custom_ui = true }
#define WHEN(field, v) .cond = (uint16_t)(O(field) + 1), .cond_val = v
#define ROWS(a) a, (int)(sizeof a / sizeof a[0])
#define SELS(a) a, (int)(sizeof a / sizeof a[0])

static const char *const CHANNELS[] = { "rgb", "red", "green", "blue" };
static const char *const TONES[] = { "shadows", "midtones", "highlights" };
static const char *const OUTPUTS[] = { "red", "green", "blue" };
static const char *const HUE_RANGES[] = { "master", "reds", "yellows", "greens", "cyans", "blues", "magentas" };
static const char *const SEL_RANGES[] = { "reds", "yellows", "greens", "cyans", "blues", "magentas", "whites", "neutrals", "blacks" };

static const AdjustParamDesc R_BC[] = {
	NUM("brightness", "Brightness", brightness, -150, 150, 1, 0, ""),
	NUM("contrast", "Contrast", contrast, -50, 100, 1, 0, ""),
};
#define LV sizeof(LevelsChannel)
static const AdjustParamDesc R_LEVELS[] = {
	NUMSEL("input_black", "Input Black", levels[0].in_black, LV, 0, 3, 0, 253, 255, 0, ""),
	NUMSEL("gamma", "Gamma", levels[0].gamma, LV, 0, 3, 0.1f, 9.99f, 1, 2, ""),
	NUMSEL("input_white", "Input White", levels[0].in_white, LV, 0, 3, 2, 255, 255, 0, ""),
	NUMSEL("output_black", "Output Black", levels[0].out_black, LV, 0, 3, 0, 255, 255, 0, ""),
	NUMSEL("output_white", "Output White", levels[0].out_white, LV, 0, 3, 0, 255, 255, 0, ""),
};
static const AdjustParamDesc R_CURVES[] = {
	{ .key = "points", .label = "Points", .widget = APW_CURVE, .off = O(curve[0]), .stride = sizeof(CurveChannel),
	  .sel_from = 0, .sel_to = 3, .lo = 0, .hi = 255, .mul = 255, .custom_ui = true },
};
static const AdjustParamDesc R_EXPOSURE[] = {
	NUM("exposure", "Exposure", exposure, -20, 20, 1, 2, ""),
	NUM("offset", "Offset", exposure_offset, -0.5f, 0.5f, 1, 4, ""),
	NUM("gamma", "Gamma Correction", exposure_gamma, 0.01f, 9.99f, 1, 2, ""),
};
static const AdjustParamDesc R_VIBRANCE[] = {
	NUM("vibrance", "Vibrance", vibrance, -100, 100, 1, 0, ""),
	NUM("saturation", "Saturation", vibrance_saturation, -100, 100, 1, 0, ""),
};
#define HR sizeof(HueRangePara)
static const AdjustParamDesc R_HUE[] = {
	CHK("colorize", "Colorize", hs_colorize),
	NUMSEL("hue", "Hue", hue, 0, 0, 0, -180, 180, 1, 0, "\xC2\xB0", WHEN(hs_colorize, false)),
	NUMSEL("hue", "Hue", hue, 0, 0, 0, 0, 360, 1, 0, "\xC2\xB0", WHEN(hs_colorize, true)),
	NUMSEL("saturation", "Saturation", saturation, 0, 0, 0, -100, 100, 1, 0, "", WHEN(hs_colorize, false)),
	NUMSEL("saturation", "Saturation", saturation, 0, 0, 0, 0, 100, 1, 0, "", WHEN(hs_colorize, true)),
	NUMSEL("lightness", "Lightness", lightness, 0, 0, 0, -100, 100, 1, 0, ""),
	NUMSEL("hue", "Hue", hs_range[0].hue, HR, 1, 6, -180, 180, 1, 0, "\xC2\xB0", WHEN(hs_colorize, false)),
	NUMSEL("saturation", "Saturation", hs_range[0].saturation, HR, 1, 6, -100, 100, 1, 0, "", WHEN(hs_colorize, false)),
	NUMSEL("lightness", "Lightness", hs_range[0].lightness, HR, 1, 6, -100, 100, 1, 0, "", WHEN(hs_colorize, false)),
};
#define B3 (3 * sizeof(float))
static const AdjustParamDesc R_BALANCE[] = {
	NUMSEL("cyan_red", "Cyan / Red", balance[0][0], B3, 0, 2, -100, 100, 1, 0, ""),
	NUMSEL("magenta_green", "Magenta / Green", balance[0][1], B3, 0, 2, -100, 100, 1, 0, ""),
	NUMSEL("yellow_blue", "Yellow / Blue", balance[0][2], B3, 0, 2, -100, 100, 1, 0, ""),
	CHK("preserve_luminosity", "Preserve Luminosity", balance_preserve),
};
static const AdjustParamDesc R_BW[] = {
	NUM("reds", "Reds", bw[0], -200, 300, 1, 0, "%"),
	NUM("yellows", "Yellows", bw[1], -200, 300, 1, 0, "%"),
	NUM("greens", "Greens", bw[2], -200, 300, 1, 0, "%"),
	NUM("cyans", "Cyans", bw[3], -200, 300, 1, 0, "%"),
	NUM("blues", "Blues", bw[4], -200, 300, 1, 0, "%"),
	NUM("magentas", "Magentas", bw[5], -200, 300, 1, 0, "%"),
	CHK("tint", "Tint", bw_tint_on),
	COL("tint_color", "Tint Color", bw_tint),
};
static const AdjustParamDesc R_PHOTO[] = {
	COL("color", "Color", filter_color),
	NUM("density", "Density", filter_density, 0, 100, 100, 0, "%"),
	CHK("preserve_luminosity", "Preserve Luminosity", filter_preserve),
};
#define M4 (4 * sizeof(float))
static const AdjustParamDesc R_MIXER[] = {
	CHK("monochrome", "Monochrome", mixer_mono),
	NUMSEL("red", "Red", mixer[0][0], M4, 0, 2, -200, 200, 100, 0, "%"),
	NUMSEL("green", "Green", mixer[0][1], M4, 0, 2, -200, 200, 100, 0, "%"),
	NUMSEL("blue", "Blue", mixer[0][2], M4, 0, 2, -200, 200, 100, 0, "%"),
	NUMSEL("constant", "Constant", mixer[0][3], M4, 0, 2, -200, 200, 100, 0, "%"),
};
static const AdjustParamDesc R_SELECTIVE[] = {
	CHK("relative", "Relative", sel_relative),
	NUMSEL("cyan", "Cyan", sel[0][0], M4, 0, 8, -100, 100, 1, 0, "%"),
	NUMSEL("magenta", "Magenta", sel[0][1], M4, 0, 8, -100, 100, 1, 0, "%"),
	NUMSEL("yellow", "Yellow", sel[0][2], M4, 0, 8, -100, 100, 1, 0, "%"),
	NUMSEL("black", "Black", sel[0][3], M4, 0, 8, -100, 100, 1, 0, "%"),
};
static const AdjustParamDesc R_POSTERIZE[] = { NUM("levels", "Levels", posterize, 2, 255, 1, 0, "") };
static const AdjustParamDesc R_THRESHOLD[] = { NUM("level", "Threshold Level", threshold, 1, 255, 255, 0, "") };
static const AdjustParamDesc R_GRADIENT[] = {
	COL("shadow_color", "Shadow Color", grad_stop[0]),
	COL("highlight_color", "Highlight Color", grad_stop[1]),
	CHK("reverse", "Reverse", grad_reverse),
	CHK("dither", "Dither", grad_dither),
};
/* the built-in looks; 9 (a custom .cube file) needs a file the panel picks */
static const AdjustParamDesc R_LUT[] = {
	{ .key = "preset", .label = "Preset", .widget = APW_ENUM, .off = O(lut_preset), .sel_from = -1, .sel_to = -1,
	  .lo = 0, .hi = 8, .name_fn = adj_lut_preset_name, .nnames = 9, .custom_ui = true },
	NUM("strength", "Strength", lut_strength, 0, 100, 100, 0, "%", .custom_ui = true),
	CHK("tetrahedral", "Tetrahedral", lut_tetrahedral),
	CHK("dither", "Dither", lut_dither),
};
static const AdjustParamDesc R_PHOTO_LOOK[] = {
	NUM("intensity",  "Amount",        look_intensity,   0,    200,  1, 0, "%", .custom_ui = true),
	NUM("temp",       "Temperature",   look_temp,       -100,  100,  1, 0, "",  .custom_ui = true),
	NUM("tint",       "Tint",          look_tint,       -100,  100,  1, 0, "",  .custom_ui = true),
	NUM("exposure",   "Exposure",      look_exposure,   -5,    5,    1, 2, " EV", .custom_ui = true),
	NUM("contrast",   "Contrast",      look_contrast,   -100,  100,  1, 0, "",  .custom_ui = true),
	NUM("highlights", "Highlights",    look_highlights, -100,  100,  1, 0, "",  .custom_ui = true),
	NUM("shadows",    "Shadows",       look_shadows,    -100,  100,  1, 0, "",  .custom_ui = true),
	NUM("whites",     "Whites",        look_whites,     -100,  100,  1, 0, "",  .custom_ui = true),
	NUM("blacks",     "Blacks",        look_blacks,     -100,  100,  1, 0, "",  .custom_ui = true),
	NUM("tc_hi",      "Curve Highs",   look_tc_hi,      -100,  100,  1, 0, "",  .custom_ui = true),
	NUM("tc_lights",  "Curve Lights",  look_tc_lights,  -100,  100,  1, 0, "",  .custom_ui = true),
	NUM("tc_darks",   "Curve Darks",   look_tc_darks,   -100,  100,  1, 0, "",  .custom_ui = true),
	NUM("tc_sh",      "Curve Shadows", look_tc_sh,      -100,  100,  1, 0, "",  .custom_ui = true),
	NUM("fade",       "Fade (Matte)",  look_fade,        0,    100,  1, 0, "%", .custom_ui = true),
	NUM("vibrance",   "Vibrance",      look_vibrance,   -100,  100,  1, 0, "",  .custom_ui = true),
	NUM("saturation", "Saturation",    look_saturation, -100,  100,  1, 0, "",  .custom_ui = true),
	NUM("texture",    "Texture",       look_texture,    -100,  100,  1, 0, "",  .custom_ui = true),
	NUM("clarity",    "Clarity",       look_clarity,    -100,  100,  1, 0, "",  .custom_ui = true),
	NUM("dehaze",     "Dehaze",        look_dehaze,     -100,  100,  1, 0, "",  .custom_ui = true),
	NUM("cal_sh",     "Shadows Tint",  look_cal_sh_tint,-100,  100,  1, 0, "",  .custom_ui = true),
	NUM("cal_rh",     "Red Hue",       look_cal_r_hue,  -100,  100,  1, 0, "",  .custom_ui = true),
	NUM("cal_rs",     "Red Sat",       look_cal_r_sat,  -100,  100,  1, 0, "",  .custom_ui = true),
	NUM("cal_gh",     "Green Hue",     look_cal_g_hue,  -100,  100,  1, 0, "",  .custom_ui = true),
	NUM("cal_gs",     "Green Sat",     look_cal_g_sat,  -100,  100,  1, 0, "",  .custom_ui = true),
	NUM("cal_bh",     "Blue Hue",      look_cal_b_hue,  -100,  100,  1, 0, "",  .custom_ui = true),
	NUM("cal_bs",     "Blue Sat",      look_cal_b_sat,  -100,  100,  1, 0, "",  .custom_ui = true),
};

static const AdjustSpec SPECS[] = {
	{ ADJ_INVERT, "invert", "Invert", NULL, 0, NULL, 0, -1 },
	{ ADJ_DESATURATE, "desaturate", "Desaturate", NULL, 0, NULL, 0, -1 },
	{ ADJ_EQUALIZE, "equalize", "Equalize", NULL, 0, NULL, 0, -1 },
	{ ADJ_BRIGHTNESS_CONTRAST, "brightnessContrast", "Brightness/Contrast", ROWS(R_BC), NULL, 0, -1 },
	{ ADJ_LEVELS, "levels", "Levels", ROWS(R_LEVELS), SELS(CHANNELS), 0 },
	{ ADJ_CURVES, "curves", "Curves", ROWS(R_CURVES), SELS(CHANNELS), 0 },
	{ ADJ_EXPOSURE, "exposure", "Exposure", ROWS(R_EXPOSURE), NULL, 0, -1 },
	{ ADJ_VIBRANCE, "vibrance", "Vibrance", ROWS(R_VIBRANCE), NULL, 0, -1 },
	{ ADJ_HUE_SATURATION, "hueSaturation", "Hue/Saturation", ROWS(R_HUE), SELS(HUE_RANGES), 0 },
	{ ADJ_COLOR_BALANCE, "colorBalance", "Color Balance", ROWS(R_BALANCE), SELS(TONES), 1 },
	{ ADJ_BLACK_WHITE, "blackWhite", "Black & White", ROWS(R_BW), NULL, 0, -1 },
	{ ADJ_PHOTO_FILTER, "photoFilter", "Photo Filter", ROWS(R_PHOTO), NULL, 0, -1 },
	{ ADJ_CHANNEL_MIXER, "channelMixer", "Channel Mixer", ROWS(R_MIXER), SELS(OUTPUTS), -1 },
	{ ADJ_SELECTIVE_COLOR, "selectiveColor", "Selective Color", ROWS(R_SELECTIVE), SELS(SEL_RANGES), -1 },
	{ ADJ_POSTERIZE, "posterize", "Posterize", ROWS(R_POSTERIZE), NULL, 0, -1 },
	{ ADJ_THRESHOLD, "threshold", "Threshold", ROWS(R_THRESHOLD), NULL, 0, -1 },
	{ ADJ_GRADIENT_MAP, "gradientMap", "Gradient Map", ROWS(R_GRADIENT), NULL, 0, -1 },
	{ ADJ_COLOR_LOOKUP, "colorLookup", "Color Lookup", ROWS(R_LUT), NULL, 0, -1 },
	{ ADJ_PHOTO_LOOK, "photoLook", "Photo Look", ROWS(R_PHOTO_LOOK), NULL, 0, -1 },
};

int adjust_spec_count(void) { return (int)(sizeof SPECS / sizeof SPECS[0]); }
const AdjustSpec *adjust_spec_at(int i) { return i >= 0 && i < adjust_spec_count() ? &SPECS[i] : NULL; }

const AdjustSpec *adjust_spec(AdjustKind k) {
	for (int i = 0; i < adjust_spec_count(); i++)
		if (SPECS[i].kind == k) return &SPECS[i];
	return NULL;
}

bool adjust_param_has_sel(const AdjustParamDesc *d, int sel) {
	return d->sel_from < 0 || (sel >= d->sel_from && sel <= d->sel_to);
}

bool adjust_param_active(const Adjust *a, const AdjustParamDesc *d) {
	if (!d->cond) return true;
	return *(const bool *)((const char *)a + d->cond - 1) == d->cond_val;
}

void *adjust_param_ptr(Adjust *a, const AdjustParamDesc *d, int sel) {
	size_t extra = d->sel_from >= 0 ? (size_t)(sel - d->sel_from) * d->stride : 0;
	return (char *)a + d->off + extra;
}

float adjust_param_get(const Adjust *a, const AdjustParamDesc *d, int sel) {
	const void *p = adjust_param_ptr((Adjust *)a, d, sel);
	float mul = d->mul != 0.0f ? d->mul : 1.0f;
	switch (d->widget) {
	case APW_NUMBER: return *(const float *)p * mul;
	case APW_CHECK: return *(const bool *)p ? 1.0f : 0.0f;
	case APW_ENUM: return (float)*(const int *)p;
	default: return 0.0f;
	}
}

void adjust_param_set(Adjust *a, const AdjustParamDesc *d, int sel, float shown) {
	void *p = adjust_param_ptr(a, d, sel);
	float mul = d->mul != 0.0f ? d->mul : 1.0f;
	switch (d->widget) {
	case APW_NUMBER: *(float *)p = shown / mul; break;
	case APW_CHECK: *(bool *)p = shown != 0.0f; break;
	case APW_ENUM: *(int *)p = (int)lroundf(shown); break;
	default: break;
	}
}
