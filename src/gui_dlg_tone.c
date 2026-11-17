/* Modal dialogs for Gradient Fill layers (FX10), PhotoCraft destructive Image > Adjustments
 * (Shadows/Highlights, HDR Toning, Match Color, Replace Color) (FX9), and 3D LUT file picker. */
#define PC_MEM_TAG MEM_UI
#include "gui_dialog.h"
#include <windows.h>
#include <commdlg.h>
#include <stdio.h>
#include <string.h>

static struct {
	int g_style;
	float g_angle, g_scale;
	bool g_reverse;
	ShadowsHighlightsParams sh;
	HdrToningParams hdr;
	MatchColorParams mc;
	ReplaceColorParams rc;
	bool init;
} g_t;

static void ensure_init(const App *a) {
	if (g_t.init) return;
	g_t.init = true;
	g_t.g_scale = 100.0f;
	g_t.g_angle = 90.0f;
	g_t.sh = op_shadows_highlights_default();
	g_t.hdr = op_hdr_toning_default();
	g_t.mc = op_match_color_default();
	g_t.rc = op_replace_color_default();
	if (a) memcpy(g_t.rc.color, a->s.fg, 3 * sizeof(float));
}

bool app_pick_lut_file(App *a, char *out, size_t cap) {
	char path[260] = { 0 };
	OPENFILENAMEA ofn = { sizeof ofn };
	ofn.hwndOwner = a ? a->hwnd : NULL;
	ofn.lpstrFilter = "3D LUT Files (*.cube;*.3dl)\0*.cube;*.3dl\0All Files\0*.*\0";
	ofn.lpstrFile = path;
	ofn.nMaxFile = sizeof path;
	ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
	if (!GetOpenFileNameA(&ofn)) return false;
	memset(out, 0, cap);
	snprintf(out, cap, "%s", path);
	return adj_lut_load_file(out);
}

void app_open_tone_dialog(App *a, int dlg) {
	ensure_init(a);
	if (dlg == DLG_TONE_REPLACE && a) memcpy(g_t.rc.color, a->s.fg, 3 * sizeof(float));
	if (dlg == DLG_TONE_MATCH && a && a->s.doc && g_t.mc.source_layer >= a->s.doc->nlayers)
		g_t.mc.source_layer = -1;
	a->dialog = dlg;
	a->dlg_readonly = false;
	a->dlg_variant = NULL;
	a->ui.focus = 0;
}

static void draw_gradient_fill_dlg(App *a) {
	Ui *u = &a->ui;
	int w = S(u, 420), h = S(u, 270), y = 0;
	Rect c = gui_dialog_begin(a, "New Fill Layer: Gradient", w, h, &y);
	static const char *styles[] = { "Linear", "Radial", "Angle", "Reflected", "Diamond" };
	Rect sf = gui_dialog_field(a, c, &y, "Style:", S(u, 150));
	ui_dropdown(u, uid("gf.style", 0), sf, styles, 5, &g_t.g_style, NULL);
	Rect af = gui_dialog_field(a, c, &y, "Angle:", S(u, 80));
	ui_number(u, uid("gf.angle", 0), af, &g_t.g_angle, -180, 180, 1, "\xC2\xB0", 0);
	Rect scf = gui_dialog_field(a, c, &y, "Scale:", S(u, 80));
	ui_number(u, uid("gf.scale", 0), scf, &g_t.g_scale, 10, 150, 1, "%", 0);
	Rect rf = gui_dialog_row(a, c, &y, S(u, 26));
	ui_checkbox(u, uid("gf.rev", 0), rf, "Reverse", &g_t.g_reverse);
	int res = gui_dialog_buttons(a, c, uid("gf.btn", 0));
	if (res == 2) { g_t.g_style = 0; g_t.g_angle = 90.0f; g_t.g_scale = 100.0f; g_t.g_reverse = false; }
	else if (res < 0) a->dialog = DLG_NONE;
	else if (res > 0) {
		FxGradient g = { 0 };
		g.nc = 2; g.cat[0] = 0.0f; g.cat[1] = 1.0f;
		memcpy(g.crgb[0], a->s.fg, 3 * sizeof(float));
		memcpy(g.crgb[1], a->s.bg, 3 * sizeof(float));
		g.na = 2; g.aat[0] = 0.0f; g.aat[1] = 1.0f;
		g.aalpha[0] = 1.0f; g.aalpha[1] = 0.0f;
		g.style = g_t.g_style; g.angle = g_t.g_angle;
		g.scale = fmaxf(g_t.g_scale * 0.01f, 0.1f);
		g.reverse = g_t.g_reverse; g.align = true;
		layer_new_fill(&a->s, FILL_GRADIENT, NULL, &g, 0, 1.0f, 0.0f);
		a->dialog = DLG_NONE;
	}
}

static void num_row(App *a, Rect c, int *y, const char *lbl, const char *id, float *v, float lo, float hi, float step, const char *suf, int dec) {
	Rect r = gui_dialog_field(a, c, y, lbl, S(&a->ui, 95));
	ui_number(&a->ui, uid(id, 0), r, v, lo, hi, step, suf, dec);
}

static void draw_sh_dlg(App *a) {
	Ui *u = &a->ui;
	int w = S(u, 420), h = S(u, 360), y = 0;
	Rect c = gui_dialog_begin(a, "Shadows/Highlights", w, h, &y);
	num_row(a, c, &y, "Shadows:", "sh.sa", &g_t.sh.shadow_amount, 0, 100, 1, "%", 0);
	num_row(a, c, &y, "Shadow Tone:", "sh.st", &g_t.sh.shadow_tone, 0, 100, 1, "%", 0);
	num_row(a, c, &y, "Shadow Radius:", "sh.sr", &g_t.sh.shadow_radius, 0, 500, 1, "px", 0);
	num_row(a, c, &y, "Highlights:", "sh.ha", &g_t.sh.highlight_amount, 0, 100, 1, "%", 0);
	num_row(a, c, &y, "Highlight Tone:", "sh.ht", &g_t.sh.highlight_tone, 0, 100, 1, "%", 0);
	num_row(a, c, &y, "Highlight Radius:", "sh.hr", &g_t.sh.highlight_radius, 0, 500, 1, "px", 0);
	num_row(a, c, &y, "Color:", "sh.col", &g_t.sh.color, -100, 100, 1, "", 0);
	num_row(a, c, &y, "Midtone:", "sh.mt", &g_t.sh.midtone, -100, 100, 1, "", 0);
	int res = gui_dialog_buttons(a, c, uid("sh.btn", 0));
	if (res == 2) g_t.sh = op_shadows_highlights_default();
	else if (res < 0) a->dialog = DLG_NONE;
	else if (res > 0) { session_tone_shadows_highlights(&a->s, &g_t.sh); a->dialog = DLG_NONE; }
}

static void draw_hdr_dlg(App *a) {
	Ui *u = &a->ui;
	int w = S(u, 420), h = S(u, 385), y = 0;
	Rect c = gui_dialog_begin(a, "HDR Toning", w, h, &y);
	num_row(a, c, &y, "Radius:", "hdr.rad", &g_t.hdr.radius, 1, 500, 1, "px", 0);
	num_row(a, c, &y, "Strength:", "hdr.str", &g_t.hdr.strength, 0.1f, 4.0f, 0.05f, "", 2);
	num_row(a, c, &y, "Gamma:", "hdr.gam", &g_t.hdr.gamma, 0.1f, 2.0f, 0.05f, "", 2);
	num_row(a, c, &y, "Exposure:", "hdr.exp", &g_t.hdr.exposure, -5, 5, 0.1f, "EV", 2);
	num_row(a, c, &y, "Detail:", "hdr.det", &g_t.hdr.detail, -100, 300, 1, "%", 0);
	num_row(a, c, &y, "Shadow:", "hdr.sh", &g_t.hdr.shadow, -100, 100, 1, "%", 0);
	num_row(a, c, &y, "Highlight:", "hdr.hi", &g_t.hdr.highlight, -100, 100, 1, "%", 0);
	num_row(a, c, &y, "Vibrance:", "hdr.vib", &g_t.hdr.vibrance, -100, 100, 1, "", 0);
	num_row(a, c, &y, "Saturation:", "hdr.sat", &g_t.hdr.saturation, -100, 100, 1, "", 0);
	int res = gui_dialog_buttons(a, c, uid("hdr.btn", 0));
	if (res == 2) g_t.hdr = op_hdr_toning_default();
	else if (res < 0) a->dialog = DLG_NONE;
	else if (res > 0) { session_tone_hdr_toning(&a->s, &g_t.hdr); a->dialog = DLG_NONE; }
}

static void draw_match_dlg(App *a) {
	Ui *u = &a->ui;
	int w = S(u, 420), h = S(u, 290), y = 0;
	Rect c = gui_dialog_begin(a, "Match Color", w, h, &y);
	num_row(a, c, &y, "Luminance:", "mc.lum", &g_t.mc.luminance, 1, 200, 1, "%", 0);
	num_row(a, c, &y, "Color Intensity:", "mc.int", &g_t.mc.intensity, 1, 200, 1, "%", 0);
	num_row(a, c, &y, "Fade:", "mc.fade", &g_t.mc.fade, 0, 100, 1, "%", 0);
	Rect nr = gui_dialog_row(a, c, &y, S(u, 26));
	ui_checkbox(u, uid("mc.neu", 0), nr, "Neutralize", &g_t.mc.neutralize);
	Rect sr = gui_dialog_field(a, c, &y, "Source Layer:", S(u, 150));
	const char *opts[16];
	opts[0] = "None (Current)";
	int nopt = 1, sel = 0;
	const Document *d = a->s.doc;
	if (d) {
		for (int i = 0; i < d->nlayers && nopt < 16; i++) {
			if (d->layers[i]->kind != LAYER_RASTER) continue;
			opts[nopt] = d->layers[i]->name;
			if (g_t.mc.source_layer == i) sel = nopt;
			nopt++;
		}
	}
	if (ui_dropdown(u, uid("mc.src", 0), sr, opts, nopt, &sel, NULL)) {
		if (sel == 0) g_t.mc.source_layer = -1;
		else if (d) {
			int cur = 0;
			for (int i = 0; i < d->nlayers; i++)
				if (d->layers[i]->kind == LAYER_RASTER && ++cur == sel) { g_t.mc.source_layer = i; break; }
		}
	}
	int res = gui_dialog_buttons(a, c, uid("mc.btn", 0));
	if (res == 2) g_t.mc = op_match_color_default();
	else if (res < 0) a->dialog = DLG_NONE;
	else if (res > 0) { session_tone_match_color(&a->s, &g_t.mc); a->dialog = DLG_NONE; }
}

static void draw_replace_dlg(App *a) {
	Ui *u = &a->ui;
	int w = S(u, 420), h = S(u, 290), y = 0;
	Rect c = gui_dialog_begin(a, "Replace Color", w, h, &y);
	Rect r = gui_dialog_row(a, c, &y, S(u, 30));
	fill_rrect(&u->fb, rect_xywh(r.x0, r.y0, S(u, 46), S(u, 26)), u->t.radius_sm, color_f(g_t.rc.color));
	stroke_rrect(&u->fb, rect_xywh(r.x0, r.y0, S(u, 46), S(u, 26)), u->t.radius_sm, 1, u->t.field_border);
	if (ui_text_button(u, uid("rc.fg", 0), rect_xywh(r.x0 + S(u, 54), r.y0, S(u, 130), S(u, 26)), "Use Foreground", false, true))
		memcpy(g_t.rc.color, a->s.fg, 3 * sizeof(float));
	num_row(a, c, &y, "Fuzziness:", "rc.fuzz", &g_t.rc.fuzziness, 0, 200, 1, "", 0);
	num_row(a, c, &y, "Hue:", "rc.h", &g_t.rc.hue, -180, 180, 1, "\xC2\xB0", 0);
	num_row(a, c, &y, "Saturation:", "rc.s", &g_t.rc.saturation, -100, 100, 1, "", 0);
	num_row(a, c, &y, "Lightness:", "rc.l", &g_t.rc.lightness, -100, 100, 1, "", 0);
	int res = gui_dialog_buttons(a, c, uid("rc.btn", 0));
	if (res == 2) { g_t.rc = op_replace_color_default(); memcpy(g_t.rc.color, a->s.fg, 3 * sizeof(float)); }
	else if (res < 0) a->dialog = DLG_NONE;
	else if (res > 0) { session_tone_replace_color(&a->s, &g_t.rc); a->dialog = DLG_NONE; }
}

void app_draw_tone_dialog(App *a) {
	ensure_init(a);
	switch (a->dialog) {
	case DLG_GRADIENT_FILL: draw_gradient_fill_dlg(a); break;
	case DLG_TONE_SH: draw_sh_dlg(a); break;
	case DLG_TONE_HDR: draw_hdr_dlg(a); break;
	case DLG_TONE_MATCH: draw_match_dlg(a); break;
	case DLG_TONE_REPLACE: draw_replace_dlg(a); break;
	default: break;
	}
}
