/* The colour picker (dialogs/color_picker_ui.rs): the SV field with its hue bar, HSB and RGB
 * fields, the hex field, and Only Web Colors / Add to Swatches dead until cphoto has swatches. */
#define PC_MEM_TAG MEM_UI
#include "gui_dialog.h"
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

void app_open_color_dialog(App *a, int target) {
	a->dlg_color_target = target;
	float *c = target == 0 ? a->s.fg : a->s.bg;
	rgb_to_hsv(c, a->dlg_hsv);
	a->dialog = DLG_COLOR;
	a->dlg_readonly = false;
	a->ui.focus = 0;
}

void gui_dlg_color(App *a) {
	Ui *u = &a->ui;
	int w = S(u, 420), h = S(u, 340), y = 0;
	Rect c = gui_dialog_begin(a, "Color Picker", w, h, &y);
	float *col = a->dlg_color_target == 0 ? a->s.fg : a->s.bg;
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
	/* the right column: the new/current chips, HSB, RGB and hex */
	int rx = hue.x1 + S(u, 14), fw = S(u, 54);
	Rect fresh = rect_xywh(rx, y, S(u, 60), S(u, 40));
	fill_rect(&u->fb, fresh, color_f(col));
	stroke_rrect(&u->fb, fresh, 0, 1, u->t.field_border);
	int ry = y + S(u, 48);
	float hsv100[3] = { a->dlg_hsv[0] * 360, a->dlg_hsv[1] * 100, a->dlg_hsv[2] * 100 };
	const char *hsv_labels[3] = { "H:", "S:", "B:" };
	for (int i = 0; i < 3; i++) {
		draw_text(&u->fb, rect_make(rx, ry, rx + S(u, 18), ry + S(u, 24)), hsv_labels[i], FONT_BODY, u->t.text_dim, ALIGN_LEFT);
		float before = hsv100[i];
		int res = ui_number(u, uid("dlg.hsv", i), rect_xywh(rx + S(u, 20), ry, fw, S(u, 24)), &hsv100[i],
			i == 0 ? 0 : 0, i == 0 ? 360 : 100, 0.5f, i == 0 ? "\xC2\xB0" : "%", 0);
		if (res || hsv100[i] != before) {
			a->dlg_hsv[i] = hsv100[i] / (i == 0 ? 360.0f : 100.0f);
			hsv_to_rgb(a->dlg_hsv, col);
			col[3] = 1;
		}
		ry += S(u, 28);
	}
	float rgb100[3] = { col[0] * 255, col[1] * 255, col[2] * 255 };
	const char *rgb_labels[3] = { "R:", "G:", "B:" };
	for (int i = 0; i < 3; i++) {
		draw_text(&u->fb, rect_make(rx, ry, rx + S(u, 18), ry + S(u, 24)), rgb_labels[i], FONT_BODY, u->t.text_dim, ALIGN_LEFT);
		if (ui_number(u, uid("dlg.rgb", i), rect_xywh(rx + S(u, 20), ry, fw, S(u, 24)), &rgb100[i], 0, 255, 0.5f, NULL, 0)) {
			col[i] = rgb100[i] / 255.0f;
			rgb_to_hsv(col, a->dlg_hsv);
		}
		ry += S(u, 28);
	}
	char hex[16];
	snprintf(hex, sizeof hex, "#%02X%02X%02X", (int)(col[0] * 255 + 0.5f), (int)(col[1] * 255 + 0.5f), (int)(col[2] * 255 + 0.5f));
	draw_text(&u->fb, rect_make(rx, ry, rx + S(u, 18), ry + S(u, 24)), "#", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	Rect hexf = rect_xywh(rx + S(u, 20), ry, S(u, 80), S(u, 24));
	fill_rrect(&u->fb, hexf, u->t.radius_sm, u->t.field);
	stroke_rrect(&u->fb, hexf, u->t.radius_sm, 1, u->t.field_border);
	draw_text(&u->fb, rect_make(hexf.x0 + S(u, 6), hexf.y0, hexf.x1, hexf.y1), hex, FONT_BODY, u->t.text, ALIGN_LEFT);
	ui_disabled_push(u, true);
	bool web = false, add = false;
	ui_checkbox(u, uid("dlg.web", 0), rect_xywh(sq.x0, sq.y1 + S(u, 8), S(u, 160), S(u, 24)), "Only Web Colors", &web);
	ui_text_button(u, uid("dlg.swatch", 0), rect_xywh(sq.x0 + S(u, 170), sq.y1 + S(u, 8), S(u, 130), S(u, 24)), "Add to Swatches", false, true);
	(void)add;
	ui_disabled_pop(u);
	int res = gui_dialog_buttons(a, c, uid("dlg.color.btn", 0));
	if (res == 2) { /* Reset: the default colours */
		float *c2 = a->dlg_color_target == 0 ? a->s.fg : a->s.bg;
		c2[0] = c2[1] = c2[2] = 0;
		c2[3] = 1;
		rgb_to_hsv(c2, a->dlg_hsv);
	} else if (res > 0) {
		a->dialog = DLG_NONE;
		a->dlg_readonly = false;
	} else if (res < 0) {
		a->dialog = DLG_NONE;
		a->dlg_readonly = false;
	}
}
