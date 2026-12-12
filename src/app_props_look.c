/* Lightcraft (storytold/lightcraft) sectioned Properties UI for ADJ_PHOTO_LOOK. */
#define PC_MEM_TAG MEM_UI
#include "app.h"
#include <stdio.h>

static int g_look_sec;   /* 0=Basic, 1=Tone Curve, 2=Color Mixer, 3=Color Grading, 4=Effects, 5=Calibration */
static int g_mixer_band; /* 0..7: Red, Orange, Yellow, Green, Aqua, Blue, Purple, Magenta */
static int g_grade_whl;  /* 0..3: Shadows, Midtones, Highlights, Global */

static void look_slider(App *a, Rect body, Rect content, int *yp, int pad, int fh,
	const char *id, const char *label, float *val, float lo, float hi, float def, int dec, const char *suf,
	bool *changed, bool *commit) {
	Ui *u = &a->ui;
	int y = *yp;
	bool vis = (y >= content.y0 && y + fh <= content.y1);
	draw_text(&u->fb, rect_make(body.x0 + pad, y, body.x1 - pad - S(u, 78), y + fh), label, FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	float step = dec > 0 ? 0.05f : 1.0f;
	int rn = vis ? ui_number(u, uid(id, 1), rect_make(body.x1 - pad - S(u, 74), y, body.x1 - pad, y + fh), val, lo, hi, step, suf, dec) : 0;
	y += fh + S(u, 2);
	int rs = (y >= content.y0 && y + S(u, 18) <= content.y1)
		? ui_slider(u, uid(id, 2), rect_make(body.x0 + pad - S(u, 7), y, body.x1 - pad + S(u, 7), y + S(u, 18)), val, lo, hi, def, dec) : 0;
	*yp = y + S(u, 24);
	if (rn || rs) { *changed = true; if (rn == 2 || rs == 2) *commit = true; }
}

static void draw_basic_and_curve(App *a, Rect body, Rect content, int *yp, int pad, int fh,
	Adjust *n, bool *ch, bool *cm) {
	if (g_look_sec == 0) {
		look_slider(a, body, content, yp, pad, fh, "lk.amt", "Amount", &n->look_intensity, 0, 200, 100, 0, "%", ch, cm);
		look_slider(a, body, content, yp, pad, fh, "lk.tmp", "Temp", &n->look_temp, -100, 100, 0, 0, "", ch, cm);
		look_slider(a, body, content, yp, pad, fh, "lk.tnt", "Tint", &n->look_tint, -100, 100, 0, 0, "", ch, cm);
		look_slider(a, body, content, yp, pad, fh, "lk.exp", "Exposure", &n->look_exposure, -5, 5, 0, 2, " EV", ch, cm);
		look_slider(a, body, content, yp, pad, fh, "lk.con", "Contrast", &n->look_contrast, -100, 100, 0, 0, "", ch, cm);
		look_slider(a, body, content, yp, pad, fh, "lk.hi",  "Highlights", &n->look_highlights, -100, 100, 0, 0, "", ch, cm);
		look_slider(a, body, content, yp, pad, fh, "lk.sh",  "Shadows", &n->look_shadows, -100, 100, 0, 0, "", ch, cm);
		look_slider(a, body, content, yp, pad, fh, "lk.wh",  "Whites", &n->look_whites, -100, 100, 0, 0, "", ch, cm);
		look_slider(a, body, content, yp, pad, fh, "lk.bl",  "Blacks", &n->look_blacks, -100, 100, 0, 0, "", ch, cm);
		look_slider(a, body, content, yp, pad, fh, "lk.vib", "Vibrance", &n->look_vibrance, -100, 100, 0, 0, "", ch, cm);
		look_slider(a, body, content, yp, pad, fh, "lk.sat", "Saturation", &n->look_saturation, -100, 100, 0, 0, "", ch, cm);
	} else {
		look_slider(a, body, content, yp, pad, fh, "lk.tch", "Highlights", &n->look_tc_hi, -100, 100, 0, 0, "", ch, cm);
		look_slider(a, body, content, yp, pad, fh, "lk.tcl", "Lights", &n->look_tc_lights, -100, 100, 0, 0, "", ch, cm);
		look_slider(a, body, content, yp, pad, fh, "lk.tcd", "Darks", &n->look_tc_darks, -100, 100, 0, 0, "", ch, cm);
		look_slider(a, body, content, yp, pad, fh, "lk.tcs", "Shadows", &n->look_tc_sh, -100, 100, 0, 0, "", ch, cm);
		look_slider(a, body, content, yp, pad, fh, "lk.fad", "Fade (Matte)", &n->look_fade, 0, 100, 0, 0, "%", ch, cm);
	}
}

static void draw_mixer_and_grading(App *a, Rect body, Rect content, int *yp, int pad, int fh,
	Adjust *n, bool *ch, bool *cm) {
	Ui *u = &a->ui;
	int y = *yp, lw = S(u, 52);
	if (g_look_sec == 2) {
		static const char *bands[8] = { "Red", "Orange", "Yellow", "Green", "Aqua", "Blue", "Purple", "Magenta" };
		draw_text(&u->fb, rect_make(body.x0 + pad, y, body.x0 + pad + lw, y + fh), "Band", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
		if (y >= content.y0 && y + fh <= content.y1)
			ui_dropdown(u, uid("lk.band", 0), rect_make(body.x0 + pad + lw, y, body.x1 - pad, y + fh), bands, 8, &g_mixer_band, NULL);
		*yp = y + fh + S(u, 8);
		int b = iclamp(g_mixer_band, 0, 7);
		if (!n->look_bw) {
			look_slider(a, body, content, yp, pad, fh, "lk.mh", "Hue", &n->look_mixer[b][0], -100, 100, 0, 0, "", ch, cm);
			look_slider(a, body, content, yp, pad, fh, "lk.ms", "Saturation", &n->look_mixer[b][1], -100, 100, 0, 0, "", ch, cm);
		}
		look_slider(a, body, content, yp, pad, fh, "lk.ml", n->look_bw ? "B&W Mix" : "Luminance", &n->look_mixer[b][2], -100, 100, 0, 0, "", ch, cm);
	} else {
		static const char *wheels[4] = { "Shadows", "Midtones", "Highlights", "Global" };
		draw_text(&u->fb, rect_make(body.x0 + pad, y, body.x0 + pad + lw, y + fh), "Wheel", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
		if (y >= content.y0 && y + fh <= content.y1)
			ui_dropdown(u, uid("lk.whl", 0), rect_make(body.x0 + pad + lw, y, body.x1 - pad, y + fh), wheels, 4, &g_grade_whl, NULL);
		*yp = y + fh + S(u, 8);
		int w = iclamp(g_grade_whl, 0, 3);
		look_slider(a, body, content, yp, pad, fh, "lk.gh", "Hue", &n->look_grade[w][0], 0, 360, 0, 0, "\xC2\xB0", ch, cm);
		look_slider(a, body, content, yp, pad, fh, "lk.gs", "Saturation", &n->look_grade[w][1], 0, 100, 0, 0, "%", ch, cm);
		look_slider(a, body, content, yp, pad, fh, "lk.gl", "Luminance", &n->look_grade[w][2], -100, 100, 0, 0, "", ch, cm);
		look_slider(a, body, content, yp, pad, fh, "lk.gbl", "Blending", &n->look_blending, 0, 100, 50, 0, "%", ch, cm);
		look_slider(a, body, content, yp, pad, fh, "lk.gba", "Balance", &n->look_balance, -100, 100, 0, 0, "", ch, cm);
	}
}

static void draw_effects_and_cal(App *a, Rect body, Rect content, int *yp, int pad, int fh,
	Adjust *n, bool *ch, bool *cm) {
	if (g_look_sec == 4) {
		look_slider(a, body, content, yp, pad, fh, "lk.tex", "Texture", &n->look_texture, -100, 100, 0, 0, "", ch, cm);
		look_slider(a, body, content, yp, pad, fh, "lk.clr", "Clarity", &n->look_clarity, -100, 100, 0, 0, "", ch, cm);
		look_slider(a, body, content, yp, pad, fh, "lk.dhz", "Dehaze", &n->look_dehaze, -100, 100, 0, 0, "", ch, cm);
		look_slider(a, body, content, yp, pad, fh, "lk.va",  "Vignette", &n->look_vig_amount, -100, 100, 0, 0, "", ch, cm);
		look_slider(a, body, content, yp, pad, fh, "lk.vm",  "Vig Midpoint", &n->look_vig_mid, 0, 100, 50, 0, "", ch, cm);
		look_slider(a, body, content, yp, pad, fh, "lk.vr",  "Vig Roundness", &n->look_vig_round, -100, 100, 0, 0, "", ch, cm);
		look_slider(a, body, content, yp, pad, fh, "lk.vf",  "Vig Feather", &n->look_vig_feather, 0, 100, 50, 0, "", ch, cm);
		look_slider(a, body, content, yp, pad, fh, "lk.vh",  "Vig Highlights", &n->look_vig_hi, 0, 100, 0, 0, "", ch, cm);
		look_slider(a, body, content, yp, pad, fh, "lk.ga",  "Grain Amount", &n->look_grain_amount, 0, 100, 0, 0, "", ch, cm);
		look_slider(a, body, content, yp, pad, fh, "lk.gsz", "Grain Size", &n->look_grain_size, 0, 100, 25, 0, "", ch, cm);
		look_slider(a, body, content, yp, pad, fh, "lk.gr",  "Grain Rough", &n->look_grain_rough, 0, 100, 50, 0, "", ch, cm);
	} else {
		look_slider(a, body, content, yp, pad, fh, "lk.cs",  "Shadows Tint", &n->look_cal_sh_tint, -100, 100, 0, 0, "", ch, cm);
		look_slider(a, body, content, yp, pad, fh, "lk.crh", "Red Hue", &n->look_cal_r_hue, -100, 100, 0, 0, "", ch, cm);
		look_slider(a, body, content, yp, pad, fh, "lk.crs", "Red Sat", &n->look_cal_r_sat, -100, 100, 0, 0, "", ch, cm);
		look_slider(a, body, content, yp, pad, fh, "lk.cgh", "Green Hue", &n->look_cal_g_hue, -100, 100, 0, 0, "", ch, cm);
		look_slider(a, body, content, yp, pad, fh, "lk.cgs", "Green Sat", &n->look_cal_g_sat, -100, 100, 0, 0, "", ch, cm);
		look_slider(a, body, content, yp, pad, fh, "lk.cbh", "Blue Hue", &n->look_cal_b_hue, -100, 100, 0, 0, "", ch, cm);
		look_slider(a, body, content, yp, pad, fh, "lk.cbs", "Blue Sat", &n->look_cal_b_sat, -100, 100, 0, 0, "", ch, cm);
	}
}

void app_props_photo_look(App *a, Rect body, Rect content, int *yp, int pad, int fh,
	Adjust *next, bool *changed, bool *commit) {
	Ui *u = &a->ui;
	int y = *yp, lw = S(u, 52);
	static const char *looks[ADJ_LOOK_PRESET_COUNT];
	for (int i = 0; i < ADJ_LOOK_PRESET_COUNT; i++) looks[i] = adj_look_preset_name(i);
	int pick = iclamp(next->look_preset, 0, ADJ_LOOK_PRESET_COUNT - 1);
	draw_text(&u->fb, rect_make(body.x0 + pad, y, body.x0 + pad + lw, y + fh), "Look", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	if (y >= content.y0 && y + fh <= content.y1 &&
		ui_dropdown(u, uid("pp.look", 0), rect_make(body.x0 + pad + lw, y, body.x1 - pad, y + fh),
			looks, ADJ_LOOK_PRESET_COUNT, &pick, NULL) && pick != next->look_preset) {
		adj_look_apply_preset(next, pick);
		*changed = *commit = true;
	}
	y += fh + S(u, 6);
	if (y >= content.y0 && y + fh <= content.y1 &&
		ui_checkbox(u, uid("pp.lkbw", 0), rect_make(body.x0 + pad, y, body.x1 - pad, y + fh), "Black & White Treatment", &next->look_bw))
		*changed = *commit = true;
	y += fh + S(u, 6);
	static const char *secs[6] = { "Basic & Light", "Tone Curve", "Color Mixer (8-Band)", "Color Grading (4 Wheels)", "Effects / Vignette / Grain", "Calibration" };
	draw_text(&u->fb, rect_make(body.x0 + pad, y, body.x0 + pad + lw, y + fh), "Section", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	if (y >= content.y0 && y + fh <= content.y1)
		ui_dropdown(u, uid("pp.lksec", 0), rect_make(body.x0 + pad + lw, y, body.x1 - pad, y + fh), secs, 6, &g_look_sec, NULL);
	*yp = y + fh + S(u, 10);
	if (g_look_sec <= 1) draw_basic_and_curve(a, body, content, yp, pad, fh, next, changed, commit);
	else if (g_look_sec <= 3) draw_mixer_and_grading(a, body, content, yp, pad, fh, next, changed, commit);
	else draw_effects_and_cal(a, body, content, yp, pad, fh, next, changed, commit);
}
