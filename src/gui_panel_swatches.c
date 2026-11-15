/* Swatches, Gradients and Patterns: PhotoCraft's sample grids and preset lists, drawn as shells.
 * Every control is dead until cphoto has presets behind them (preset_panels.rs, swatches_ui.rs). */
#define PC_MEM_TAG MEM_UI
#include "app.h"

static const uint32_t SAMPLES[] = {
	0x000000, 0x404040, 0x808080, 0xC0C0C0, 0xFFFFFF, 0xED1C24, 0xF26522, 0xFFF200, 0x8DC63F, 0x00A651,
	0x00A99D, 0x00AEEF, 0x0072BC, 0x2E3192, 0x662D91, 0x92278F, 0xEC008C, 0xED145B, 0x8C6239, 0xC69C6D,
	0xF5D0A9, 0x754C24, 0x3C2415, 0xFFE4C4,
};

void gui_panel_swatches(App *a, Rect body) {
	if (cphoto_env_on("CPHOTO_PANELS_REAL")) { gui_panels_real_swatches(a, body); return; }
	Ui *u = &a->ui;
	ui_disabled_push(u, true);
	int cs = S(u, 22), gap = S(u, 4);
	int cols = imax(1, (rect_w(body) - S(u, 20)) / (cs + gap));
	for (int i = 0; i < (int)(sizeof SAMPLES / sizeof SAMPLES[0]); i++) {
		Rect sr = rect_xywh(body.x0 + S(u, 10) + (i % cols) * (cs + gap), body.y0 + S(u, 10) + (i / cols) * (cs + gap), cs, cs);
		uint32_t v = SAMPLES[i];
		fill_rect(&u->fb, sr, rgb((v >> 16) & 255, (v >> 8) & 255, v & 255));
	}
	int by = body.y1 - S(u, 30);
	int bx = body.x0 + S(u, 10);
	const char *icons[] = { "square-plus", "trash", "circle-dot" };
	for (int i = 0; i < 3; i++) {
		ui_icon_button(u, uid("sw.foot", i), rect_xywh(bx, by, S(u, 24), S(u, 24)), icons[i], false, true);
		bx += S(u, 28);
	}
	ui_disabled_pop(u);
}

void gui_panel_gradients(App *a, Rect body) {
	if (cphoto_env_on("CPHOTO_PANELS_REAL")) { gui_panels_real_gradients(a, body); return; }
	Ui *u = &a->ui;
	ui_disabled_push(u, true);
	int rh = S(u, 26);
	for (int i = 0; i < 8; i++) {
		Rect row = rect_xywh(body.x0 + S(u, 8), body.y0 + S(u, 8) + i * rh, rect_w(body) - S(u, 16), rh - S(u, 4));
		stroke_rrect(&u->fb, row, u->t.radius_sm, 1, u->t.field_border);
		int steps = imax(1, rect_w(row) - 2);
		for (int x = 0; x < steps; x++) {
			int v = 255 - (int)((float)x / (float)steps * 255);
			fill_rect(&u->fb, rect_make(row.x0 + 1 + x, row.y0 + 1, row.x0 + 2 + x, row.y1 - 1), rgb(v, v, v));
		}
	}
	ui_disabled_pop(u);
}

void gui_panel_patterns(App *a, Rect body) {
	if (cphoto_env_on("CPHOTO_PANELS_REAL")) { gui_panels_real_patterns(a, body); return; }
	Ui *u = &a->ui;
	ui_disabled_push(u, true);
	int cs = S(u, 40), gap = S(u, 6);
	int cols = imax(1, (rect_w(body) - S(u, 20)) / (cs + gap));
	for (int i = 0; i < 12; i++) {
		Rect sr = rect_xywh(body.x0 + S(u, 10) + (i % cols) * (cs + gap), body.y0 + S(u, 10) + (i / cols) * (cs + gap), cs, cs);
		fill_rect(&u->fb, sr, u->t.field);
		stroke_rrect(&u->fb, sr, u->t.radius_sm, 1, u->t.field_border);
		for (int y = 0; y < cs; y += 8)
			for (int x = 0; x < cs; x += 8)
				if (((x / 8 + y / 8) & 1) == 0) fill_rect(&u->fb, rect_xywh(sr.x0 + x, sr.y0 + y, 8, 8), u->t.hover);
	}
	ui_disabled_pop(u);
}
