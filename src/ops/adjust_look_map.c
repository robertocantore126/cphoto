/* Declarative LightCraft Edit-panel map and ControlSpec::format implementation (L0). */
#define PC_MEM_TAG MEM_MISC
#include "adjust_look_map.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

#define FOFF(f) ((int)offsetof(Adjust, f))
#define TIP_UNBACKED "Not yet wired in Photo Look pipeline"

const char *const LOOK_BAND_NAMES[8] = {
	"Red", "Orange", "Yellow", "Green", "Aqua", "Blue", "Purple", "Magenta"
};

const uint32_t LOOK_BAND_COLORS[8] = {
	0xe04040u, 0xe08a30u, 0xd8c838u, 0x48b848u, 0x38b8b8u, 0x4878e0u, 0x9850d8u, 0xd848a0u
};

static const char *const SECTION_TITLES[LOOK_SEC_COUNT] = {
	"Light", "Color", "Effects", "Detail", "Optics", "Lens Blur", "Channel Mixer", "Calibration"
};

static const LookRowSpec PANEL_ROWS[] = {
	/* ---- Light ---- */
	{ LR_SLIDER, LOOK_SEC_LIGHT, "light.exposure",   "Exposure",   -8.0f,  8.0f, 0.0f, 2, " EV", TRACK_CENTERED, 0, 0, LDEP_NONE, LFLY_NONE, FOFF(look_exposure),   NULL },
	{ LR_SLIDER, LOOK_SEC_LIGHT, "light.contrast",   "Contrast",  -300.0f, 300.0f, 0.0f, 0, "",  TRACK_CENTERED, 0, 0, LDEP_NONE, LFLY_NONE, FOFF(look_contrast),   NULL },
	{ LR_SLIDER, LOOK_SEC_LIGHT, "light.highlights", "Highlights",-300.0f, 300.0f, 0.0f, 0, "",  TRACK_CENTERED, 0, 0, LDEP_NONE, LFLY_NONE, FOFF(look_highlights), NULL },
	{ LR_SLIDER, LOOK_SEC_LIGHT, "light.shadows",    "Shadows",   -300.0f, 300.0f, 0.0f, 0, "",  TRACK_CENTERED, 0, 0, LDEP_NONE, LFLY_NONE, FOFF(look_shadows),    NULL },
	{ LR_SLIDER, LOOK_SEC_LIGHT, "light.whites",     "Whites",    -300.0f, 300.0f, 0.0f, 0, "",  TRACK_CENTERED, 0, 0, LDEP_NONE, LFLY_NONE, FOFF(look_whites),     NULL },
	{ LR_SLIDER, LOOK_SEC_LIGHT, "light.blacks",     "Blacks",    -300.0f, 300.0f, 0.0f, 0, "",  TRACK_CENTERED, 0, 0, LDEP_NONE, LFLY_NONE, FOFF(look_blacks),     NULL },
	{ LR_FLYOUT, LOOK_SEC_LIGHT, "flyout.curve",     "Curve",      0, 0, 0, 0, "",               TRACK_PLAIN,    0, 0, LDEP_NONE, LFLY_CURVE, 0, NULL },
	{ LR_FLYOUT, LOOK_SEC_LIGHT, "flyout.sdr",       "SDR Rendition", 0, 0, 0, 0, "",            TRACK_PLAIN,    0, 0, LDEP_HDR_ON, LFLY_SDR, -1, "Requires HDR pipeline" },

	/* ---- Color ---- */
	{ LR_WB_ROW, LOOK_SEC_COLOR, "wb.mode",          "White Balance", 0, 0, 0, 0, "",            TRACK_PLAIN,    0, 0, LDEP_NONE, LFLY_NONE, FOFF(look_wb_mode), NULL },
	{ LR_SLIDER, LOOK_SEC_COLOR, "wb.tempRel",       "Temp",      -300.0f, 300.0f, 0.0f, 0, "",  TRACK_TEMP,     0, 0, LDEP_NONE, LFLY_NONE, FOFF(look_temp),       NULL },
	{ LR_SLIDER, LOOK_SEC_COLOR, "wb.tint",          "Tint",      -300.0f, 300.0f, 0.0f, 0, "",  TRACK_TINT,     0, 0, LDEP_NONE, LFLY_NONE, FOFF(look_tint),       NULL },
	{ LR_SLIDER, LOOK_SEC_COLOR, "color.vibrance",   "Vibrance",  -300.0f, 300.0f, 0.0f, 0, "",  TRACK_GRADIENT, 0x7a7a7au, 0xd8406au, LDEP_COLOR_ONLY, LFLY_NONE, FOFF(look_vibrance),   NULL },
	{ LR_SLIDER, LOOK_SEC_COLOR, "color.saturation", "Saturation",-100.0f, 400.0f, 0.0f, 0, "",  TRACK_GRADIENT, 0x7a7a7au, 0xe04a3au, LDEP_COLOR_ONLY, LFLY_NONE, FOFF(look_saturation), NULL },
	{ LR_FLYOUT, LOOK_SEC_COLOR, "flyout.mixer",     "Color Mixer", 0, 0, 0, 0, "",              TRACK_PLAIN,    0, 0, LDEP_NONE, LFLY_MIXER, 0, NULL },
	{ LR_FLYOUT, LOOK_SEC_COLOR, "flyout.grading",   "Color Grading", 0, 0, 0, 0, "",            TRACK_PLAIN,    0, 0, LDEP_NONE, LFLY_GRADING, 0, NULL },

	/* ---- Effects ---- */
	{ LR_SLIDER,   LOOK_SEC_EFFECTS, "effects.texture",    "Texture",   -400.0f, 400.0f,  0.0f, 0, "", TRACK_CENTERED, 0, 0, LDEP_NONE, LFLY_NONE, FOFF(look_texture),    NULL },
	{ LR_SLIDER,   LOOK_SEC_EFFECTS, "effects.clarity",    "Clarity",   -400.0f, 400.0f,  0.0f, 0, "", TRACK_CENTERED, 0, 0, LDEP_NONE, LFLY_NONE, FOFF(look_clarity),    NULL },
	{ LR_SLIDER,   LOOK_SEC_EFFECTS, "effects.dehaze",     "Dehaze",    -400.0f, 400.0f,  0.0f, 0, "", TRACK_CENTERED, 0, 0, LDEP_NONE, LFLY_NONE, FOFF(look_dehaze),     NULL },
	{ LR_SUBTITLE, LOOK_SEC_EFFECTS, "sub.vignette",       "Vignette",   0, 0, 0, 0, "",               TRACK_PLAIN,    0, 0, LDEP_NONE, LFLY_NONE, 0, NULL },
	{ LR_RADIO3,   LOOK_SEC_EFFECTS, "vignette.style",     "Style",      0, 2, 0, 0, "",               TRACK_PLAIN,    0, 0, LDEP_NONE, LFLY_NONE, FOFF(look_vig_style),  NULL },
	{ LR_SLIDER,   LOOK_SEC_EFFECTS, "vignette.amount",    "Amount",    -300.0f, 300.0f,  0.0f, 0, "", TRACK_GRADIENT, 0x101010u, 0xf0f0f0u, LDEP_NONE, LFLY_NONE, FOFF(look_vig_amount),  NULL },
	{ LR_SLIDER,   LOOK_SEC_EFFECTS, "vignette.midpoint",  "Midpoint",     0.0f, 100.0f, 50.0f, 0, "", TRACK_PLAIN,    0, 0, LDEP_VIG_AMT, LFLY_NONE, FOFF(look_vig_mid),    NULL },
	{ LR_SLIDER,   LOOK_SEC_EFFECTS, "vignette.feather",   "Feather",      0.0f, 100.0f, 50.0f, 0, "", TRACK_PLAIN,    0, 0, LDEP_VIG_AMT, LFLY_NONE, FOFF(look_vig_feather),NULL },
	{ LR_SLIDER,   LOOK_SEC_EFFECTS, "vignette.roundness", "Roundness", -100.0f, 100.0f,  0.0f, 0, "", TRACK_CENTERED, 0, 0, LDEP_VIG_AMT, LFLY_NONE, FOFF(look_vig_round),  NULL },
	{ LR_SLIDER,   LOOK_SEC_EFFECTS, "vignette.highlights","Highlights",   0.0f, 100.0f,  0.0f, 0, "", TRACK_PLAIN,    0, 0, LDEP_VIG_AMT, LFLY_NONE, FOFF(look_vig_hi),     NULL },
	{ LR_SUBTITLE, LOOK_SEC_EFFECTS, "sub.grain",          "Grain",      0, 0, 0, 0, "",               TRACK_PLAIN,    0, 0, LDEP_NONE, LFLY_NONE, 0, NULL },
	{ LR_SLIDER,   LOOK_SEC_EFFECTS, "grain.amount",       "Amount",       0.0f, 500.0f,  0.0f, 0, "", TRACK_PLAIN,    0, 0, LDEP_NONE, LFLY_NONE, FOFF(look_grain_amount), NULL },
	{ LR_SLIDER,   LOOK_SEC_EFFECTS, "grain.size",         "Size",         0.0f, 100.0f, 25.0f, 0, "", TRACK_PLAIN,    0, 0, LDEP_GRAIN_AMT, LFLY_NONE, FOFF(look_grain_size), NULL },
	{ LR_SLIDER,   LOOK_SEC_EFFECTS, "grain.roughness",    "Roughness",    0.0f, 100.0f, 50.0f, 0, "", TRACK_PLAIN,    0, 0, LDEP_GRAIN_AMT, LFLY_NONE, FOFF(look_grain_rough), NULL },

	/* ---- Detail ---- */
	{ LR_SLIDER,     LOOK_SEC_DETAIL, "detail.sharpenAmount",  "Sharpening",      0.0f, 1000.0f,  0.0f, 0, "", TRACK_PLAIN, 0, 0, LDEP_NONE, LFLY_NONE, FOFF(look_sharp_amt), NULL },
	{ LR_SLIDER,     LOOK_SEC_DETAIL, "detail.sharpenRadius",  "Radius",          0.5f,   20.0f,  1.0f, 1, "", TRACK_PLAIN, 0, 0, LDEP_SHARP_AMT, LFLY_NONE, FOFF(look_sharp_rad), NULL },
	{ LR_SLIDER,     LOOK_SEC_DETAIL, "detail.sharpenDetail",  "Detail",          0.0f,  300.0f, 25.0f, 0, "", TRACK_PLAIN, 0, 0, LDEP_SHARP_AMT, LFLY_NONE, FOFF(look_sharp_detail), NULL },
	{ LR_SLIDER,     LOOK_SEC_DETAIL, "detail.sharpenMasking", "Masking",         0.0f,  100.0f,  0.0f, 0, "", TRACK_PLAIN, 0, 0, LDEP_SHARP_AMT, LFLY_NONE, FOFF(look_sharp_mask), NULL },
	{ LR_SUBTITLE,   LOOK_SEC_DETAIL, "sub.aiDenoise",         "AI Denoise",      0, 0, 0, 0, "",             TRACK_PLAIN, 0, 0, LDEP_NONE, LFLY_NONE, -1, NULL },
	{ LR_AI_DENOISE, LOOK_SEC_DETAIL, "enhance.denoise",       "AI Denoise",      0.0f, 100.0f,  0.0f, 0, "", TRACK_PLAIN, 0, 0, LDEP_NONE, LFLY_NONE, -1, "Requires AI Denoise model" },
	{ LR_SUBTITLE,   LOOK_SEC_DETAIL, "sub.noiseReduction",    "Noise Reduction", 0, 0, 0, 0, "",             TRACK_PLAIN, 0, 0, LDEP_NONE, LFLY_NONE, 0, NULL },
	{ LR_SLIDER,     LOOK_SEC_DETAIL, "detail.nrLuminance",    "Luminance",       0.0f, 300.0f,  0.0f, 0, "", TRACK_PLAIN, 0, 0, LDEP_NONE, LFLY_NONE, FOFF(look_nr_lum), NULL },
	{ LR_SLIDER,     LOOK_SEC_DETAIL, "detail.nrDetail",       "Detail",          0.0f, 100.0f, 50.0f, 0, "", TRACK_PLAIN, 0, 0, LDEP_NONE, LFLY_NONE, FOFF(look_nr_detail), NULL },
	{ LR_SLIDER,     LOOK_SEC_DETAIL, "detail.nrContrast",     "Contrast",        0.0f, 100.0f,  0.0f, 0, "", TRACK_PLAIN, 0, 0, LDEP_NONE, LFLY_NONE, FOFF(look_nr_contrast), NULL },
	{ LR_SLIDER,     LOOK_SEC_DETAIL, "detail.nrColor",        "Color",           0.0f, 300.0f,  0.0f, 0, "", TRACK_PLAIN, 0, 0, LDEP_NONE, LFLY_NONE, FOFF(look_nr_color), NULL },
	{ LR_SLIDER,     LOOK_SEC_DETAIL, "detail.nrColorDetail",  "Color Detail",    0.0f, 100.0f, 50.0f, 0, "", TRACK_PLAIN, 0, 0, LDEP_NONE, LFLY_NONE, FOFF(look_nr_color_detail), NULL },
	{ LR_SLIDER,     LOOK_SEC_DETAIL, "detail.nrColorSmoothness", "Color Smoothness", 0.0f, 100.0f, 50.0f, 0, "", TRACK_PLAIN, 0, 0, LDEP_NONE, LFLY_NONE, FOFF(look_nr_color_smooth), NULL },
	{ LR_CHECKBOX,   LOOK_SEC_DETAIL, "detail.nrOutliers",     "Remove Hot Pixels", 0, 1, 0, 0, "",           TRACK_PLAIN, 0, 0, LDEP_NONE, LFLY_NONE, FOFF(look_nr_outliers), NULL },

	/* ---- Optics ---- */
	{ LR_CHECKBOX,     LOOK_SEC_OPTICS, "optics.remove_ca",          "Remove Chromatic Aberration", 0, 1, 0, 0, "", TRACK_PLAIN, 0, 0, LDEP_NONE, LFLY_NONE, FOFF(look_opt_ca), NULL },
	{ LR_CHECKBOX,     LOOK_SEC_OPTICS, "optics.lens_profile",       "Enable Lens Corrections",     0, 1, 0, 0, "", TRACK_PLAIN, 0, 0, LDEP_NONE, LFLY_NONE, FOFF(look_opt_lens), NULL },
	{ LR_LENS_READOUT, LOOK_SEC_OPTICS, "optics.lens",               "Lens Profile",                0, 0, 0, 0, "", TRACK_PLAIN, 0, 0, LDEP_NONE, LFLY_NONE, -1, "Standard spherical lens profile" },
	{ LR_SUBTITLE,     LOOK_SEC_OPTICS, "sub.manual",                "Manual",                      0, 0, 0, 0, "", TRACK_PLAIN, 0, 0, LDEP_NONE, LFLY_NONE, 0, NULL },
	{ LR_SLIDER,       LOOK_SEC_OPTICS, "optics.distortion",         "Distortion",       -300.0f, 300.0f,  0.0f, 0, "", TRACK_CENTERED, 0, 0, LDEP_NONE, LFLY_NONE, FOFF(look_opt_dist), NULL },
	{ LR_SLIDER,       LOOK_SEC_OPTICS, "optics.vignetting",         "Vignetting",       -300.0f, 300.0f,  0.0f, 0, "", TRACK_CENTERED, 0, 0, LDEP_NONE, LFLY_NONE, FOFF(look_opt_vig), NULL },
	{ LR_SLIDER,       LOOK_SEC_OPTICS, "optics.vignettingMidpoint", "Midpoint",            0.0f, 100.0f, 50.0f, 0, "", TRACK_PLAIN,    0, 0, LDEP_OPT_VIG, LFLY_NONE, FOFF(look_opt_vig_mid), NULL },
	{ LR_FLYOUT,       LOOK_SEC_OPTICS, "flyout.defringe",           "Defringe",            0, 0, 0, 0, "",             TRACK_PLAIN,    0, 0, LDEP_NONE, LFLY_DEFRINGE, 0, NULL },

	/* ---- Lens Blur ---- */
	{ LR_CHECKBOX,   LOOK_SEC_LENS_BLUR, "lensBlur.enabled",    "Apply",           0, 1, 0, 0, "",            TRACK_PLAIN, 0, 0, LDEP_NONE, LFLY_NONE, FOFF(look_lb_enabled), "Blur out-of-focus regions like a wide aperture" },
	{ LR_DROPDOWN,   LOOK_SEC_LENS_BLUR, "lensBlur.focus",      "In Focus",        0, 0, 0, 0, "",            TRACK_PLAIN, 0, 0, LDEP_NONE, LFLY_NONE, FOFF(look_lb_focus), NULL },
	{ LR_DROPDOWN,   LOOK_SEC_LENS_BLUR, "lensBlur.shape",      "Shape",           0, 0, 0, 0, "",            TRACK_PLAIN, 0, 0, LDEP_NONE, LFLY_NONE, FOFF(look_lb_shape), NULL },
	{ LR_SLIDER,     LOOK_SEC_LENS_BLUR, "lensBlur.amount",     "Amount",          0.0f, 250.0f,  0.0f, 0, "",TRACK_PLAIN, 0, 0, LDEP_LENS_BLUR, LFLY_NONE, FOFF(look_lb_amount), NULL },
	{ LR_SLIDER,     LOOK_SEC_LENS_BLUR, "lensBlur.boost",      "Boost",           0.0f, 300.0f,  0.0f, 0, "",TRACK_PLAIN, 0, 0, LDEP_LENS_BLUR, LFLY_NONE, FOFF(look_lb_boost), NULL },
	{ LR_SLIDER,     LOOK_SEC_LENS_BLUR, "lensBlur.transition", "Transition",      0.0f, 100.0f, 50.0f, 0, "",TRACK_PLAIN, 0, 0, LDEP_LENS_BLUR, LFLY_NONE, FOFF(look_lb_trans), NULL },
	{ LR_SUBTITLE,   LOOK_SEC_LENS_BLUR, "sub.brushRefinement", "Brush Refinement",0, 0, 0, 0, "",            TRACK_PLAIN, 0, 0, LDEP_NONE, LFLY_NONE, -1, NULL },
	{ LR_LENS_BRUSH, LOOK_SEC_LENS_BLUR, "lensBlur.brush",      "Brush Refinement",0, 0, 0, 0, "",            TRACK_PLAIN, 0, 0, LDEP_NONE, LFLY_NONE, -1, "Depth brush refinement not yet wired" },

	/* ---- Channel Mixer ---- */
	{ LR_CHMIX_BTNS, LOOK_SEC_CHANNEL_MIXER, "develop.mixerSwapRB",      "Swap Red and Blue", 0, 0, 0, 0, "",       TRACK_PLAIN,    0, 0, LDEP_NONE, LFLY_NONE, 0, NULL },
	{ LR_SUBTITLE,   LOOK_SEC_CHANNEL_MIXER, "sub.redOutput",            "Red Output",        0, 0, 0, 0, "",       TRACK_PLAIN,    0, 0, LDEP_NONE, LFLY_NONE, 0, NULL },
	{ LR_SLIDER,     LOOK_SEC_CHANNEL_MIXER, "channelMixer.red.red",     "Red",   -200.0f, 200.0f, 100.0f, 0, "",   TRACK_CENTERED, 0, 0, LDEP_NONE, LFLY_NONE, FOFF(look_chmix[0][0]), NULL },
	{ LR_SLIDER,     LOOK_SEC_CHANNEL_MIXER, "channelMixer.red.green",   "Green", -200.0f, 200.0f,   0.0f, 0, "",   TRACK_CENTERED, 0, 0, LDEP_NONE, LFLY_NONE, FOFF(look_chmix[0][1]), NULL },
	{ LR_SLIDER,     LOOK_SEC_CHANNEL_MIXER, "channelMixer.red.blue",    "Blue",  -200.0f, 200.0f,   0.0f, 0, "",   TRACK_CENTERED, 0, 0, LDEP_NONE, LFLY_NONE, FOFF(look_chmix[0][2]), NULL },
	{ LR_SUBTITLE,   LOOK_SEC_CHANNEL_MIXER, "sub.greenOutput",          "Green Output",      0, 0, 0, 0, "",       TRACK_PLAIN,    0, 0, LDEP_NONE, LFLY_NONE, 0, NULL },
	{ LR_SLIDER,     LOOK_SEC_CHANNEL_MIXER, "channelMixer.green.red",   "Red",   -200.0f, 200.0f,   0.0f, 0, "",   TRACK_CENTERED, 0, 0, LDEP_NONE, LFLY_NONE, FOFF(look_chmix[1][0]), NULL },
	{ LR_SLIDER,     LOOK_SEC_CHANNEL_MIXER, "channelMixer.green.green", "Green", -200.0f, 200.0f, 100.0f, 0, "",   TRACK_CENTERED, 0, 0, LDEP_NONE, LFLY_NONE, FOFF(look_chmix[1][1]), NULL },
	{ LR_SLIDER,     LOOK_SEC_CHANNEL_MIXER, "channelMixer.green.blue",  "Blue",  -200.0f, 200.0f,   0.0f, 0, "",   TRACK_CENTERED, 0, 0, LDEP_NONE, LFLY_NONE, FOFF(look_chmix[1][2]), NULL },
	{ LR_SUBTITLE,   LOOK_SEC_CHANNEL_MIXER, "sub.blueOutput",           "Blue Output",       0, 0, 0, 0, "",       TRACK_PLAIN,    0, 0, LDEP_NONE, LFLY_NONE, 0, NULL },
	{ LR_SLIDER,     LOOK_SEC_CHANNEL_MIXER, "channelMixer.blue.red",    "Red",   -200.0f, 200.0f,   0.0f, 0, "",   TRACK_CENTERED, 0, 0, LDEP_NONE, LFLY_NONE, FOFF(look_chmix[2][0]), NULL },
	{ LR_SLIDER,     LOOK_SEC_CHANNEL_MIXER, "channelMixer.blue.green",  "Green", -200.0f, 200.0f,   0.0f, 0, "",   TRACK_CENTERED, 0, 0, LDEP_NONE, LFLY_NONE, FOFF(look_chmix[2][1]), NULL },
	{ LR_SLIDER,     LOOK_SEC_CHANNEL_MIXER, "channelMixer.blue.blue",   "Blue",  -200.0f, 200.0f, 100.0f, 0, "",   TRACK_CENTERED, 0, 0, LDEP_NONE, LFLY_NONE, FOFF(look_chmix[2][2]), NULL },

	/* ---- Calibration ---- */
	{ LR_SUBTITLE, LOOK_SEC_CALIBRATION, "sub.shadows",             "Shadows",          0, 0, 0, 0, "", TRACK_PLAIN,    0, 0, LDEP_NONE, LFLY_NONE, 0, NULL },
	{ LR_SLIDER,   LOOK_SEC_CALIBRATION, "calibration.shadowsTint", "Shadows Tint",  -100.0f, 100.0f, 0.0f, 0, "", TRACK_TINT,     0, 0, LDEP_NONE, LFLY_NONE, FOFF(look_cal_sh_tint), NULL },
	{ LR_SUBTITLE, LOOK_SEC_CALIBRATION, "sub.redPrimary",          "Red Primary",      0, 0, 0, 0, "", TRACK_PLAIN,    0, 0, LDEP_NONE, LFLY_NONE, 0, NULL },
	{ LR_SLIDER,   LOOK_SEC_CALIBRATION, "calibration.redHue",      "Red Hue",       -100.0f, 100.0f, 0.0f, 0, "", TRACK_GRADIENT, 0xe0306au, 0xe08a30u, LDEP_NONE, LFLY_NONE, FOFF(look_cal_r_hue), NULL },
	{ LR_SLIDER,   LOOK_SEC_CALIBRATION, "calibration.redSat",      "Red Saturation",-100.0f, 100.0f, 0.0f, 0, "", TRACK_GRADIENT, 0x7a7a7au, 0xe03a3au, LDEP_NONE, LFLY_NONE, FOFF(look_cal_r_sat), NULL },
	{ LR_SUBTITLE, LOOK_SEC_CALIBRATION, "sub.greenPrimary",        "Green Primary",    0, 0, 0, 0, "", TRACK_PLAIN,    0, 0, LDEP_NONE, LFLY_NONE, 0, NULL },
	{ LR_SLIDER,   LOOK_SEC_CALIBRATION, "calibration.greenHue",    "Green Hue",     -100.0f, 100.0f, 0.0f, 0, "", TRACK_GRADIENT, 0xb0c030u, 0x30c08au, LDEP_NONE, LFLY_NONE, FOFF(look_cal_g_hue), NULL },
	{ LR_SLIDER,   LOOK_SEC_CALIBRATION, "calibration.greenSat",    "Green Saturation",-100.0f, 100.0f, 0.0f, 0, "", TRACK_GRADIENT, 0x7a7a7au, 0x40b050u, LDEP_NONE, LFLY_NONE, FOFF(look_cal_g_sat), NULL },
	{ LR_SUBTITLE, LOOK_SEC_CALIBRATION, "sub.bluePrimary",         "Blue Primary",     0, 0, 0, 0, "", TRACK_PLAIN,    0, 0, LDEP_NONE, LFLY_NONE, 0, NULL },
	{ LR_SLIDER,   LOOK_SEC_CALIBRATION, "calibration.blueHue",     "Blue Hue",      -100.0f, 100.0f, 0.0f, 0, "", TRACK_GRADIENT, 0x30a0d0u, 0x8040d0u, LDEP_NONE, LFLY_NONE, FOFF(look_cal_b_hue), NULL },
	{ LR_SLIDER,   LOOK_SEC_CALIBRATION, "calibration.blueSat",     "Blue Saturation",-100.0f, 100.0f, 0.0f, 0, "", TRACK_GRADIENT, 0x7a7a7au, 0x3a60e0u, LDEP_NONE, LFLY_NONE, FOFF(look_cal_b_sat), NULL },
};

const char *look_section_title(int sec) {
	return (sec >= 0 && sec < LOOK_SEC_COUNT) ? SECTION_TITLES[sec] : "";
}

bool look_section_has_live(int sec) {
	return sec >= 0 && sec < LOOK_SEC_COUNT;
}

const LookRowSpec *look_panel_rows(int *out_count) {
	if (out_count) *out_count = (int)(sizeof PANEL_ROWS / sizeof PANEL_ROWS[0]);
	return PANEL_ROWS;
}

bool look_row_dep_met(const LookRowSpec *r, const Adjust *a) {
	if (!r || !a) return false;
	switch (r->dep) {
	case LDEP_NONE:       return true;
	case LDEP_VIG_AMT:    return fabsf(a->look_vig_amount) > 1e-4f;
	case LDEP_GRAIN_AMT:  return a->look_grain_amount > 1e-4f;
	case LDEP_COLOR_ONLY: return !a->look_bw;
	case LDEP_SHARP_AMT:  return a->look_sharp_amt > 1e-4f;
	case LDEP_OPT_VIG:    return fabsf(a->look_opt_vig) > 1e-4f;
	case LDEP_LENS_BLUR:  return a->look_lb_enabled;
	case LDEP_HDR_ON:     return false;
	}
	return true;
}

/* LightCraft ControlSpec::format: fixed decimals, '+' only for positive values when lo < 0,
 * never prints '-0', appends suffix verbatim. */
void look_format_value(char *out, size_t cap, float v, float lo, int decimals, const char *suffix) {
	if (!out || cap == 0) return;
	if (decimals < 0) decimals = 0;
	if (decimals > 4) decimals = 4;
	double scale = 1.0;
	for (int i = 0; i < decimals; i++) scale *= 10.0;
	double rounded = floor((double)v * scale + 0.5) / scale;
	if (fabs(rounded) < 0.5 / scale) rounded = 0.0;
	const char *sign = (rounded > 0.0 && lo < 0.0f) ? "+" : "";
	snprintf(out, cap, "%s%.*f%s", sign, decimals, rounded, suffix ? suffix : "");
}

size_t look_panel_dump_tree(char *out, size_t cap) {
	if (!out || cap == 0) return 0;
	size_t pos = 0;
	int n = (int)(sizeof PANEL_ROWS / sizeof PANEL_ROWS[0]);
	for (int s = 0; s < LOOK_SEC_COUNT; s++) {
		pos += (size_t)snprintf(out + pos, cap > pos ? cap - pos : 0, "[%s]\n", SECTION_TITLES[s]);
		for (int i = 0; i < n; i++) {
			const LookRowSpec *r = &PANEL_ROWS[i];
			if (r->section != s) continue;
			const char *tag = r->kind == LR_SUBTITLE ? "sub" : r->kind == LR_FLYOUT ? "flyout"
				: r->kind == LR_SLIDER ? "slider" : "ctrl";
			pos += (size_t)snprintf(out + pos, cap > pos ? cap - pos : 0, "  %s %s (%s)\n", tag, r->label, r->id);
		}
	}
	return pos;
}

void look_reset_section(Adjust *a, int sec) {
	if (!a) return;
	if (sec == LOOK_SEC_LIGHT) {
		a->look_exposure = a->look_contrast = a->look_highlights = a->look_shadows = 0.0f;
		a->look_whites = a->look_blacks = 0.0f;
		a->look_tc_hi = a->look_tc_lights = a->look_tc_darks = a->look_tc_sh = a->look_fade = 0.0f;
		a->look_tc_refine_sat = 100.0f;
	} else if (sec == LOOK_SEC_COLOR) {
		a->look_temp = a->look_tint = a->look_vibrance = a->look_saturation = 0.0f;
		a->look_wb_mode = 0;
		memset(a->look_mixer, 0, sizeof a->look_mixer);
		memset(a->look_grade, 0, sizeof a->look_grade);
		a->look_blending = 50.0f;
		a->look_balance = 0.0f;
	} else if (sec == LOOK_SEC_EFFECTS) {
		a->look_texture = a->look_clarity = a->look_dehaze = 0.0f;
		a->look_vig_style = 0;
		a->look_vig_amount = 0.0f; a->look_vig_mid = 50.0f; a->look_vig_round = 0.0f;
		a->look_vig_feather = 50.0f; a->look_vig_hi = 0.0f;
		a->look_grain_amount = 0.0f; a->look_grain_size = 25.0f; a->look_grain_rough = 50.0f;
	} else if (sec == LOOK_SEC_DETAIL) {
		a->look_sharp_amt = 0.0f; a->look_sharp_rad = 1.0f; a->look_sharp_detail = 25.0f; a->look_sharp_mask = 0.0f;
		a->look_nr_lum = 0.0f; a->look_nr_detail = 50.0f; a->look_nr_contrast = 0.0f;
		a->look_nr_color = 0.0f; a->look_nr_color_detail = 50.0f; a->look_nr_color_smooth = 50.0f;
		a->look_nr_outliers = false;
	} else if (sec == LOOK_SEC_OPTICS) {
		a->look_opt_ca = a->look_opt_lens = false;
		a->look_opt_dist = a->look_opt_vig = 0.0f; a->look_opt_vig_mid = 50.0f;
		a->look_def_purple = 0.0f; a->look_def_purple_lo = 30.0f; a->look_def_purple_hi = 70.0f;
		a->look_def_green = 0.0f; a->look_def_green_lo = 40.0f; a->look_def_green_hi = 60.0f;
		a->look_ca_red = a->look_ca_blue = 0.0f;
	} else if (sec == LOOK_SEC_LENS_BLUR) {
		a->look_lb_enabled = false; a->look_lb_focus = 0; a->look_lb_shape = 0;
		a->look_lb_amount = a->look_lb_boost = 0.0f; a->look_lb_trans = 50.0f;
	} else if (sec == LOOK_SEC_CHANNEL_MIXER) {
		memset(a->look_chmix, 0, sizeof a->look_chmix);
		a->look_chmix[0][0] = a->look_chmix[1][1] = a->look_chmix[2][2] = 100.0f;
	} else if (sec == LOOK_SEC_CALIBRATION) {
		a->look_cal_sh_tint = 0.0f;
		a->look_cal_r_hue = a->look_cal_r_sat = 0.0f;
		a->look_cal_g_hue = a->look_cal_g_sat = 0.0f;
		a->look_cal_b_hue = a->look_cal_b_sat = 0.0f;
	}
	a->look_off &= ~(1 << sec);
}
