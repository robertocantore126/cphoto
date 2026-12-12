/* LightCraft inline flyout bodies (Curve, Color/B&W Mixer, Color Grading, Defringe, SDR). */
#define PC_MEM_TAG MEM_UI
#include "app.h"
#include "gui_look.h"
#include <math.h>
#include <stdio.h>

static void fly_slider(Ui *u, Rect body, int *yp, uint32_t id, const char *lbl,
	float *v, float lo, float hi, float def, int dec, const char *suf,
	LookTrackStyle trk, uint32_t c0, uint32_t c1, bool en, const char *tip, bool *ch, bool *cm) {
	int rh = S(u, 45);
	Rect r = rect_make(body.x0, *yp, body.x1, *yp + rh);
	if (r.y1 >= body.y0 && r.y0 <= body.y1) {
		int res = gui_look_slider_row(u, id, r, lbl, v, lo, hi, def, dec, suf, trk, c0, c1, en, tip);
		if (res) { *ch = true; if (res == 2) *cm = true; }
	}
	*yp += rh;
}

static float eval_param_curve(const Adjust *n, float x) {
	float sh = expf(-(x - 0.12f) * (x - 0.12f) / 0.045f);
	float dk = expf(-(x - 0.36f) * (x - 0.36f) / 0.045f);
	float lt = expf(-(x - 0.64f) * (x - 0.64f) / 0.045f);
	float hi = expf(-(x - 0.88f) * (x - 0.88f) / 0.045f);
	float y = x + (n->look_tc_sh * sh + n->look_tc_darks * dk +
		n->look_tc_lights * lt + n->look_tc_hi * hi) * 0.0022f;
	float lift = (n->look_fade * 0.01f) * 0.18f;
	y = lift + y * (1.0f - lift);
	return fclamp(y, 0.0f, 1.0f);
}

static void draw_curve_flyout(App *a, Rect body, int *yp, Adjust *n, bool *ch, bool *cm) {
	Ui *u = &a->ui;
	int x0 = body.x0 + S(u, 24), x1 = body.x1 - S(u, 22);
	int row_h = S(u, 30), bw = S(u, 26);
	if (*yp + row_h >= body.y0 && *yp <= body.y1) {
		static const Color dots[5] = { 0, 0xFFE2E2E2u, 0xFFE05252u, 0xFF52C062u, 0xFF5286E0u };
		for (int i = 0; i < 5; i++) {
			Rect tr = rect_xywh(x0 + i * (bw + S(u, 4)), *yp + S(u, 3), bw, S(u, 24));
			if (i == 0) {
				fill_rrect(&u->fb, tr, (float)S(u, 4), LC_BTN_HOV);
				draw_text(&u->fb, tr, "P", FONT_SEMIBOLD, LC_TEXT, ALIGN_CENTER);
				fill_rect(&u->fb, rect_make(tr.x0 + 3, tr.y1 - 2, tr.x1 - 3, tr.y1), u->t.accent);
			} else {
				stroke_circle(&u->fb, 0.5f * (tr.x0 + tr.x1), 0.5f * (tr.y0 + tr.y1), (float)S(u, 5.5f), 1.4f, with_alpha(dots[i], 96));
				if (rect_contains(tr, u->mx, u->my))
					ui_tip(u, true, uid("lk.cc", i), tr, "Point curve channels not yet wired");
			}
		}
	}
	*yp += row_h + S(u, 4);

	int side = imin(x1 - x0, S(u, 210));
	Rect gr = rect_xywh(x0 + ((x1 - x0) - side) / 2, *yp, side, side);
	if (gr.y1 >= body.y0 && gr.y0 <= body.y1 && side > 32) {
		fill_rrect(&u->fb, gr, (float)S(u, 4), rgb(0x1e, 0x1e, 0x1e));
		stroke_rrect(&u->fb, gr, (float)S(u, 4), 1.0f, rgb(0x3a, 0x3a, 0x3a));
		for (int k = 1; k < 4; k++) {
			int gx = gr.x0 + side * k / 4, gy = gr.y0 + side * k / 4;
			fill_rect(&u->fb, rect_make(gx, gr.y0 + 1, gx + 1, gr.y1 - 1), rgb(0x2d, 0x2d, 0x2d));
			fill_rect(&u->fb, rect_make(gr.x0 + 1, gy, gr.x1 - 1, gy + 1), rgb(0x2d, 0x2d, 0x2d));
		}
		draw_line(&u->fb, (float)gr.x0, (float)gr.y1, (float)gr.x1, (float)gr.y0, 1.0f, rgb(0x4a, 0x4a, 0x4a));
		float px = (float)gr.x0, py = (float)gr.y1 - eval_param_curve(n, 0.0f) * (float)side;
		for (int i = 1; i <= 48; i++) {
			float fx = (float)i / 48.0f;
			float nx = (float)gr.x0 + fx * (float)side;
			float ny = (float)gr.y1 - eval_param_curve(n, fx) * (float)side;
			draw_line(&u->fb, px, py, nx, ny, 1.8f, LC_TEXT);
			px = nx; py = ny;
		}
	}
	*yp += side + S(u, 8);

	fly_slider(u, body, yp, uid("lk.tch", 0), "Highlights", &n->look_tc_hi, -100, 100, 0, 0, "", TRACK_CENTERED, 0, 0, true, NULL, ch, cm);
	fly_slider(u, body, yp, uid("lk.tcl", 0), "Lights", &n->look_tc_lights, -100, 100, 0, 0, "", TRACK_CENTERED, 0, 0, true, NULL, ch, cm);
	fly_slider(u, body, yp, uid("lk.tcd", 0), "Darks", &n->look_tc_darks, -100, 100, 0, 0, "", TRACK_CENTERED, 0, 0, true, NULL, ch, cm);
	fly_slider(u, body, yp, uid("lk.tcs", 0), "Shadows", &n->look_tc_sh, -100, 100, 0, 0, "", TRACK_CENTERED, 0, 0, true, NULL, ch, cm);
	fly_slider(u, body, yp, uid("lk.fad", 0), "Fade", &n->look_fade, 0, 100, 0, 0, "%", TRACK_PLAIN, 0, 0, true, NULL, ch, cm);
	fly_slider(u, body, yp, uid("lk.crs", 0), "Refine Saturation", &n->look_tc_refine_sat, 0, 100, 100, 0, "", TRACK_PLAIN, 0, 0, true, NULL, ch, cm);
}

static uint32_t band_hue_deg(int b) {
	static const uint32_t H[8] = { 0, 30, 58, 120, 180, 225, 275, 325 };
	return H[iclamp(b, 0, 7)];
}

static uint32_t scale_rgb(uint32_t c, float f) {
	int r = iclamp((int)(((c >> 16) & 255) * f), 0, 255);
	int g = iclamp((int)(((c >> 8) & 255) * f), 0, 255);
	int b = iclamp((int)((c & 255) * f), 0, 255);
	return ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
}

static void draw_mixer_band_row(Ui *u, Rect body, int *yp, Adjust *n, int b, int ch_idx,
	const char *lbl, bool *ch, bool *cm) {
	uint32_t bc = LOOK_BAND_COLORS[b];
	LookTrackStyle trk = ch_idx == 0 ? TRACK_RAINBOW : (ch_idx == 1 ? TRACK_MIXER_SAT : TRACK_MIXER_LUM);
	uint32_t c0 = ch_idx == 0 ? band_hue_deg(b) : (ch_idx == 1 ? 0x7a7a7au : scale_rgb(bc, 0.25f));
	uint32_t c1 = ch_idx == 0 ? 0 : (ch_idx == 1 ? bc : scale_rgb(bc, 1.35f));
	fly_slider(u, body, yp, uid("lk.mx", b * 4 + ch_idx), lbl, &n->look_mixer[b][ch_idx],
		-100, 100, 0, 0, "", trk, c0, c1, true, NULL, ch, cm);
}

static void draw_mixer_flyout(App *a, Rect body, int *yp, Adjust *n, bool *ch, bool *cm) {
	Ui *u = &a->ui;
	int x0 = body.x0 + S(u, 24), x1 = body.x1 - S(u, 22), gap = S(u, 4);
	int ph = S(u, 24);
	if (!n->look_bw) {
		int hw = (x1 - x0 - gap) / 2;
		if (*yp + ph >= body.y0 && *yp <= body.y1) {
			if (gui_look_pill(u, uid("lk.mt", 0), rect_xywh(x0, *yp, hw, ph), "Mixer", a->look_ui.mixer_tab == 0, true, NULL))
				a->look_ui.mixer_tab = 0;
			gui_look_pill(u, uid("lk.mt", 1), rect_xywh(x0 + hw + gap, *yp, hw, ph), "Point Color", false, false, "Point Color not yet wired");
		}
		*yp += ph + S(u, 8);
		if (*yp + ph >= body.y0 && *yp <= body.y1) {
			int lw = S(u, 48), sw = (x1 - x0 - lw - gap) / 2;
			draw_text(&u->fb, rect_xywh(x0, *yp, lw, ph), "Adjust", FONT_SMALL, LC_DIM, ALIGN_LEFT);
			if (gui_look_pill(u, uid("lk.mm", 0), rect_xywh(x0 + lw, *yp, sw, ph), "HSL", a->look_ui.mixer_mode == 0, true, NULL))
				a->look_ui.mixer_mode = 0;
			if (gui_look_pill(u, uid("lk.mm", 1), rect_xywh(x0 + lw + sw + gap, *yp, sw, ph), "Color", a->look_ui.mixer_mode == 1, true, NULL))
				a->look_ui.mixer_mode = 1;
		}
		*yp += ph + S(u, 8);
	}

	if (n->look_bw || a->look_ui.mixer_mode == 0) {
		if (!n->look_bw) {
			static const char *grps[4] = { "Hue", "Sat", "Lum", "All" };
			int gw = (x1 - x0 - gap * 3) / 4;
			if (*yp + ph >= body.y0 && *yp <= body.y1) {
				for (int g = 0; g < 4; g++) {
					if (gui_look_pill(u, uid("lk.mg", g), rect_xywh(x0 + g * (gw + gap), *yp, gw, ph), grps[g], a->look_ui.mixer_grp == g, true, NULL))
						a->look_ui.mixer_grp = g;
				}
			}
			*yp += ph + S(u, 6);
		}
		int g = n->look_bw ? 2 : a->look_ui.mixer_grp;
		int c_start = (g == 3) ? 0 : g, c_end = (g == 3) ? 2 : g;
		static const char *c_titles[3] = { "Hue", "Saturation", "Luminance" };
		for (int c = c_start; c <= c_end; c++) {
			if (g == 3) {
				gui_look_subtitle(u, rect_make(body.x0, *yp, body.x1, *yp + S(u, 26)), c_titles[c]);
				*yp += S(u, 26);
			}
			for (int b = 0; b < 8; b++)
				draw_mixer_band_row(u, body, yp, n, b, c, LOOK_BAND_NAMES[b], ch, cm);
		}
	} else {
		int sw = (x1 - x0 - gap * 7) / 8;
		int sh = S(u, 20);
		if (*yp + sh >= body.y0 && *yp <= body.y1) {
			for (int b = 0; b < 8; b++) {
				Rect sr = rect_xywh(x0 + b * (sw + gap), *yp, sw, sh);
				uint32_t bc = LOOK_BAND_COLORS[b];
				fill_rrect(&u->fb, sr, (float)S(u, 10), rgb((int)((bc >> 16) & 255), (int)((bc >> 8) & 255), (int)(bc & 255)));
				if (a->look_ui.mixer_band == b) stroke_rrect(&u->fb, sr, (float)S(u, 10), 2.0f, LC_TEXT);
				if (ui_clicked(u, uid("lk.msw", b), sr)) a->look_ui.mixer_band = b;
			}
		}
		*yp += sh + S(u, 8);
		int b = iclamp(a->look_ui.mixer_band, 0, 7);
		draw_mixer_band_row(u, body, yp, n, b, 0, "Hue", ch, cm);
		draw_mixer_band_row(u, body, yp, n, b, 1, "Saturation", ch, cm);
		draw_mixer_band_row(u, body, yp, n, b, 2, "Luminance", ch, cm);
	}
}

static void draw_grading_flyout(App *a, Rect body, int *yp, Adjust *n, bool *ch, bool *cm) {
	Ui *u = &a->ui;
	int x0 = body.x0 + S(u, 24), x1 = body.x1 - S(u, 22), gap = S(u, 4), ph = S(u, 24);
	static const char *tabs[4] = { "3-Way", "Shadows", "Midtones", "High" };
	int tw = (x1 - x0 - gap * 3) / 4;
	if (*yp + ph >= body.y0 && *yp <= body.y1) {
		for (int t = 0; t < 4; t++) {
			if (gui_look_pill(u, uid("lk.gt", t), rect_xywh(x0 + t * (tw + gap), *yp, tw, ph), tabs[t], a->look_ui.grade_tab == t, true, NULL))
				a->look_ui.grade_tab = t;
		}
	}
	*yp += ph + S(u, 10);

	int tab = iclamp(a->look_ui.grade_tab, 0, 3);
	if (tab == 0) {
		int ws = imin((x1 - x0 - gap) / 2, S(u, 128));
		int wh = ws + S(u, 16);
		Rect mid_r = rect_xywh(x0 + ((x1 - x0) - ws) / 2, *yp, ws, wh);
		if (mid_r.y1 >= body.y0 && mid_r.y0 <= body.y1) {
			int r = gui_look_color_wheel(u, uid("lk.gw", 1), mid_r, "Midtones", &n->look_grade[1][0], &n->look_grade[1][1], false);
			if (r) { *ch = true; if (r == 2) *cm = true; }
		}
		*yp += wh + S(u, 4);
		Rect sh_r = rect_xywh(x0, *yp, ws, wh);
		Rect hi_r = rect_xywh(x1 - ws, *yp, ws, wh);
		if (sh_r.y1 >= body.y0 && sh_r.y0 <= body.y1) {
			int r0 = gui_look_color_wheel(u, uid("lk.gw", 0), sh_r, "Shadows", &n->look_grade[0][0], &n->look_grade[0][1], false);
			int r2 = gui_look_color_wheel(u, uid("lk.gw", 2), hi_r, "Highlights", &n->look_grade[2][0], &n->look_grade[2][1], false);
			if (r0 || r2) { *ch = true; if (r0 == 2 || r2 == 2) *cm = true; }
		}
		*yp += wh + S(u, 8);
		fly_slider(u, body, yp, uid("lk.gl", 0), "Shadows Luminance", &n->look_grade[0][2], -100, 100, 0, 0, "", TRACK_CENTERED, 0, 0, true, NULL, ch, cm);
		fly_slider(u, body, yp, uid("lk.gl", 1), "Midtones Luminance", &n->look_grade[1][2], -100, 100, 0, 0, "", TRACK_CENTERED, 0, 0, true, NULL, ch, cm);
		fly_slider(u, body, yp, uid("lk.gl", 2), "Highlights Luminance", &n->look_grade[2][2], -100, 100, 0, 0, "", TRACK_CENTERED, 0, 0, true, NULL, ch, cm);
	} else {
		static const char *wname[3] = { "Shadows", "Midtones", "Highlights" };
		int wi = tab - 1;
		int ws = imin(x1 - x0, S(u, 176));
		int wh = ws + S(u, 16);
		Rect wr = rect_xywh(x0 + ((x1 - x0) - ws) / 2, *yp, ws, wh);
		if (wr.y1 >= body.y0 && wr.y0 <= body.y1) {
			int r = gui_look_color_wheel(u, uid("lk.gws", wi), wr, wname[wi], &n->look_grade[wi][0], &n->look_grade[wi][1], true);
			if (r) { *ch = true; if (r == 2) *cm = true; }
		}
		*yp += wh + S(u, 8);
		fly_slider(u, body, yp, uid("lk.ghs", wi), "Hue", &n->look_grade[wi][0], 0, 360, 0, 0, "\xC2\xB0", TRACK_RAINBOW, 180, 0, true, NULL, ch, cm);
		fly_slider(u, body, yp, uid("lk.gss", wi), "Saturation", &n->look_grade[wi][1], 0, 100, 0, 0, "%", TRACK_PLAIN, 0, 0, true, NULL, ch, cm);
		fly_slider(u, body, yp, uid("lk.gls", wi), "Luminance", &n->look_grade[wi][2], -100, 100, 0, 0, "", TRACK_CENTERED, 0, 0, true, NULL, ch, cm);
	}
	fly_slider(u, body, yp, uid("lk.gbl", 0), "Blending", &n->look_blending, 0, 100, 50, 0, "%", TRACK_PLAIN, 0, 0, true, NULL, ch, cm);
	fly_slider(u, body, yp, uid("lk.gba", 0), "Balance", &n->look_balance, -100, 100, 0, 0, "", TRACK_CENTERED, 0, 0, true, NULL, ch, cm);
}

static void draw_defringe_flyout(App *a, Rect body, int *yp, Adjust *n, bool *ch, bool *cm) {
	Ui *u = &a->ui;
	gui_look_subtitle(u, rect_make(body.x0, *yp, body.x1, *yp + S(u, 28)), "Manual");
	*yp += S(u, 28);
	bool p_en = n->look_def_purple > 1e-4f, g_en = n->look_def_green > 1e-4f;
	fly_slider(u, body, yp, uid("lk.dfp", 0), "Purple Amount", &n->look_def_purple, 0, 20, 0, 0, "", TRACK_GRADIENT, 0x7a7a7au, 0xa040d0u, true, NULL, ch, cm);
	fly_slider(u, body, yp, uid("lk.dfp", 1), "Purple Hue Low", &n->look_def_purple_lo, 0, 90, 30, 0, "", TRACK_GRADIENT, 0x6040e0u, 0xd040b0u, p_en, "Inactive until Purple Amount > 0", ch, cm);
	fly_slider(u, body, yp, uid("lk.dfp", 2), "Purple Hue High", &n->look_def_purple_hi, 10, 100, 70, 0, "", TRACK_GRADIENT, 0x6040e0u, 0xd040b0u, p_en, "Inactive until Purple Amount > 0", ch, cm);
	fly_slider(u, body, yp, uid("lk.dfg", 0), "Green Amount", &n->look_def_green, 0, 20, 0, 0, "", TRACK_GRADIENT, 0x7a7a7au, 0x40c040u, true, NULL, ch, cm);
	fly_slider(u, body, yp, uid("lk.dfg", 1), "Green Hue Low", &n->look_def_green_lo, 0, 90, 40, 0, "", TRACK_GRADIENT, 0xc0d030u, 0x30c0b0u, g_en, "Inactive until Green Amount > 0", ch, cm);
	fly_slider(u, body, yp, uid("lk.dfg", 2), "Green Hue High", &n->look_def_green_hi, 10, 100, 60, 0, "", TRACK_GRADIENT, 0xc0d030u, 0x30c0b0u, g_en, "Inactive until Green Amount > 0", ch, cm);

	gui_look_subtitle(u, rect_make(body.x0, *yp, body.x1, *yp + S(u, 28)), "Lateral Chromatic Aberration");
	*yp += S(u, 28);
	fly_slider(u, body, yp, uid("lk.car", 0), "Red/Cyan Fringe", &n->look_ca_red, -100, 100, 0, 0, "", TRACK_GRADIENT, 0x30c0c0u, 0xe04040u, true, NULL, ch, cm);
	fly_slider(u, body, yp, uid("lk.cab", 0), "Blue/Yellow Fringe", &n->look_ca_blue, -100, 100, 0, 0, "", TRACK_GRADIENT, 0xd0c030u, 0x4060e0u, true, NULL, ch, cm);
}

void app_look_draw_flyout(App *a, Rect body, int *yp, int flyout_id, Adjust *n, bool *ch, bool *cm) {
	if (flyout_id == LFLY_CURVE) draw_curve_flyout(a, body, yp, n, ch, cm);
	else if (flyout_id == LFLY_MIXER) draw_mixer_flyout(a, body, yp, n, ch, cm);
	else if (flyout_id == LFLY_GRADING) draw_grading_flyout(a, body, yp, n, ch, cm);
	else if (flyout_id == LFLY_DEFRINGE) draw_defringe_flyout(a, body, yp, n, ch, cm);
}
