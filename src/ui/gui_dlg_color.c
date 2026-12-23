/* The colour picker (dialogs/color_picker_ui.rs): the SV field with its hue bar, HSB and RGB
 * fields, the hex field, and Only Web Colors / Add to Swatches dead until cphoto has swatches. */
#define PC_MEM_TAG MEM_UI
#include "gui_dialog.h"
#include "gui_dlg_gradient.h"
#include <stdio.h>

static void sync_hsv_dialog(App *a, float *c) {
	float rgbv[3];
	hsv_to_rgb(a->dlg_hsv, rgbv);
	if (fabsf(rgbv[0] - c[0]) > 1e-3f || fabsf(rgbv[1] - c[1]) > 1e-3f || fabsf(rgbv[2] - c[2]) > 1e-3f) {
		float h = a->dlg_hsv[0];
		rgb_to_hsv(c, a->dlg_hsv);
		if (a->dlg_hsv[1] <= 0 || a->dlg_hsv[2] <= 0) a->dlg_hsv[0] = h;
	}
}

void app_open_color_for(App *a, float *rgb, int return_dialog) {
	a->dlg_color_ptr = rgb;
	for (int i = 0; i < 3; i++) a->dlg_color_work[i] = a->dlg_color_saved[i] = fclamp(rgb[i], 0, 1);
	a->dlg_color_work[3] = 1.0f;
	a->dlg_color_return = return_dialog;
	a->dlg_color_dirty = false;
	rgb_to_hsv(a->dlg_color_work, a->dlg_hsv);
	a->dialog = DLG_COLOR;
	a->dlg_readonly = false;
	a->ui.focus = 0;
}

void app_open_color_dialog(App *a, int target) {
	a->dlg_color_target = target;
	app_open_color_for(a, target == 0 ? a->s.fg : a->s.bg, DLG_NONE);
}

static void draw_picker_fields(App *a, int rx, int y, float *col) {
	Ui *u = &a->ui;
	int fw = S(u, 64), step_y = S(u, 26);
	Rect fresh = rect_xywh(rx, y, S(u, 68), S(u, 36));
	fill_rect(&u->fb, fresh, color_f(col));
	stroke_rrect(&u->fb, fresh, 0, 1, u->t.field_border);
	int ry = y + S(u, 44);
	float hsv100[3] = { a->dlg_hsv[0] * 360, a->dlg_hsv[1] * 100, a->dlg_hsv[2] * 100 };
	static const char *const hsv_labels[3] = { "H:", "S:", "B:" };
	for (int i = 0; i < 3; i++) {
		draw_text(&u->fb, rect_make(rx, ry, rx + S(u, 18), ry + S(u, 22)), hsv_labels[i], FONT_BODY, u->t.text_dim, ALIGN_LEFT);
		float before = hsv100[i];
		int res = ui_number(u, uid("dlg.hsv", i), rect_xywh(rx + S(u, 20), ry, fw, S(u, 22)), &hsv100[i],
			0.0f, i == 0 ? 360.0f : 100.0f, 0.5f, i == 0 ? "\xC2\xB0" : "%", 0);
		if (res || hsv100[i] != before) {
			a->dlg_hsv[i] = hsv100[i] / (i == 0 ? 360.0f : 100.0f);
			hsv_to_rgb(a->dlg_hsv, col);
			col[3] = 1;
		}
		ry += step_y;
	}
	float rgb100[3] = { col[0] * 255, col[1] * 255, col[2] * 255 };
	static const char *const rgb_labels[3] = { "R:", "G:", "B:" };
	for (int i = 0; i < 3; i++) {
		draw_text(&u->fb, rect_make(rx, ry, rx + S(u, 18), ry + S(u, 22)), rgb_labels[i], FONT_BODY, u->t.text_dim, ALIGN_LEFT);
		if (ui_number(u, uid("dlg.rgb", i), rect_xywh(rx + S(u, 20), ry, fw, S(u, 22)), &rgb100[i], 0, 255, 0.5f, NULL, 0)) {
			col[i] = rgb100[i] / 255.0f;
			rgb_to_hsv(col, a->dlg_hsv);
		}
		ry += step_y;
	}
	char hex[16];
	snprintf(hex, sizeof hex, "#%02X%02X%02X", (int)(col[0] * 255 + 0.5f), (int)(col[1] * 255 + 0.5f), (int)(col[2] * 255 + 0.5f));
	draw_text(&u->fb, rect_make(rx, ry, rx + S(u, 18), ry + S(u, 22)), "#", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	Rect hexf = rect_xywh(rx + S(u, 20), ry, S(u, 86), S(u, 22));
	fill_rrect(&u->fb, hexf, u->t.radius_sm, u->t.field);
	stroke_rrect(&u->fb, hexf, u->t.radius_sm, 1, u->t.field_border);
	draw_text(&u->fb, rect_make(hexf.x0 + S(u, 6), hexf.y0, hexf.x1 - S(u, 4), hexf.y1), hex, FONT_BODY, u->t.text, ALIGN_LEFT);
}

void gui_dlg_color(App *a) {
	Ui *u = &a->ui;
	int w = S(u, 456), h = S(u, 376), y = 0;
	Rect c = gui_dialog_begin_nodim(a, "Color Picker", w, h, &y);
	if (!a->dlg_color_ptr) { a->dialog = DLG_NONE; return; }
	float *col = a->dlg_color_work; /* edited here, written to the target live below */
	sync_hsv_dialog(a, col);
	int pad = S(u, 18);
	Rect sq = rect_make(c.x0 + pad, y, c.x0 + pad + S(u, 200), y + S(u, 200));
	Rect hue = rect_make(sq.x1 + S(u, 10), sq.y0, sq.x1 + S(u, 24), sq.y1);
	float base[3], hh[3] = { a->dlg_hsv[0], 1, 1 };
	hsv_to_rgb(hh, base);
	GdiFlush();
	for (int py = sq.y0; py < sq.y1; py++) {
		float v = 1.0f - (float)(py - sq.y0) / (rect_h(sq) - 1);
		uint32_t *row = u->fb.px + (size_t)py * u->fb.w;
		for (int px = sq.x0; px < sq.x1; px++) {
			float sat = (float)(px - sq.x0) / (rect_w(sq) - 1);
			row[px] = rgb((int)((v * (1 - sat + sat * base[0])) * 255 + 0.5f), (int)((v * (1 - sat + sat * base[1])) * 255 + 0.5f),
				(int)((v * (1 - sat + sat * base[2])) * 255 + 0.5f));
		}
	}
	for (int py = hue.y0; py < hue.y1; py++) {
		float hv[3] = { 1.0f - (float)(py - hue.y0) / rect_h(hue), 1, 1 }, cc[3];
		hsv_to_rgb(hv, cc);
		fill_rect(&u->fb, rect_make(hue.x0, py, hue.x1, py + 1), rgb((int)(cc[0] * 255), (int)(cc[1] * 255), (int)(cc[2] * 255)));
	}
	float mx = sq.x0 + a->dlg_hsv[1] * (rect_w(sq) - 1), my = sq.y0 + (1 - a->dlg_hsv[2]) * (rect_h(sq) - 1);
	stroke_circle(&u->fb, mx, my, 5 * u->sc, 1.5f, rgb(0, 0, 0));
	stroke_circle(&u->fb, mx, my, 4 * u->sc, 1.2f, rgb(255, 255, 255));
	int hy = hue.y0 + (int)((1 - a->dlg_hsv[0]) * rect_h(hue));
	fill_rect(&u->fb, rect_make(hue.x0 - S(u, 2), hy - 1, hue.x1 + S(u, 2), hy + 1), rgb(255, 255, 255));
	if (u->pressed && !u->press_consumed && ui_hover(u, sq)) u->active = uid("dlg.sv", 0);
	if (u->pressed && !u->press_consumed && ui_hover(u, hue)) u->active = uid("dlg.hue", 0);
	if (u->down && u->active == uid("dlg.sv", 0)) {
		a->dlg_hsv[1] = fclamp((float)(u->mx - sq.x0) / (rect_w(sq) - 1), 0, 1);
		a->dlg_hsv[2] = 1 - fclamp((float)(u->my - sq.y0) / (rect_h(sq) - 1), 0, 1);
		hsv_to_rgb(a->dlg_hsv, col);
		col[3] = 1;
	}
	if (u->down && u->active == uid("dlg.hue", 0)) {
		a->dlg_hsv[0] = fclamp(1 - (float)(u->my - hue.y0) / rect_h(hue), 0, 0.9999f);
		hsv_to_rgb(a->dlg_hsv, col);
		col[3] = 1;
	}
	draw_picker_fields(a, hue.x1 + S(u, 16), y, col);
	ui_disabled_push(u, true);
	bool web = false;
	ui_checkbox(u, uid("dlg.web", 0), rect_xywh(sq.x0, sq.y1 + S(u, 10), S(u, 150), S(u, 24)), "Only Web Colors", &web);
	ui_text_button(u, uid("dlg.swatch", 0), rect_xywh(sq.x0, sq.y1 + S(u, 38), S(u, 134), S(u, 24)), "Add to Swatches", false, true);
	ui_disabled_pop(u);
	int res = gui_dialog_buttons(a, c, uid("dlg.color.btn", 0));
	if (res == 2) { /* Reset (Alt): back to the colour the picker opened on */
		for (int i = 0; i < 3; i++) col[i] = a->dlg_color_saved[i];
		rgb_to_hsv(col, a->dlg_hsv);
	}
	/* live, as Photoshop's picker updates what it edits while it is open */
	bool moved = false;
	for (int i = 0; i < 3; i++) {
		if (a->dlg_color_ptr[i] != col[i]) moved = true;
		a->dlg_color_ptr[i] = col[i];
	}
	if (moved) {
		a->dlg_color_dirty = true;
		/* over a Layer Style with Preview on, the canvas follows the colour */
		if (a->dlg_color_return == DLG_FX && a->fx_preview && a->s.doc && a->fx_layer >= 0 && a->fx_layer < a->s.doc->nlayers)
			session_refresh_layer_fx(&a->s, doc_layer_mut(a->s.doc, a->fx_layer));
		else if (a->dlg_color_return == DLG_GRADIENT_EDITOR)
			gui_gradient_editor_sync_live(a);
	}
	if (res < 0) { /* Cancel puts back what was there */
		for (int i = 0; i < 3; i++) a->dlg_color_ptr[i] = a->dlg_color_saved[i];
		a->dlg_color_dirty = true;
		if (a->dlg_color_return == DLG_GRADIENT_EDITOR)
			gui_gradient_editor_sync_live(a);
	}
	if ((res > 0 && res != 2) || res < 0) {
		a->dialog = a->dlg_color_return;
		a->dlg_readonly = false;
		a->dlg_color_ptr = NULL;
	}
}
