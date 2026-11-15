/* Character, Paragraph, Actions, Layer Comps, Brushes, Channels and Paths: PhotoCraft's panels
 * cphoto cannot fill yet, drawn as their full shells with every control dead. */
#define PC_MEM_TAG MEM_UI
#include "app.h"
#include <stdio.h>

static void dead_row(App *a, Rect *body, const char *label, const char *value) {
	Ui *u = &a->ui;
	int fh = S(u, 24);
	Rect row = rect_xywh(body->x0 + S(u, 8), body->y0 + S(u, 8), rect_w(*body) - S(u, 16), fh);
	draw_text(&u->fb, rect_make(row.x0, row.y0, row.x0 + S(u, 80), row.y1), label, FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	ui_disabled_push(u, true);
	Rect f = rect_make(row.x0 + S(u, 82), row.y0, row.x1, row.y1);
	fill_rrect(&u->fb, f, u->t.radius_sm, u->t.field);
	stroke_rrect(&u->fb, f, u->t.radius_sm, 1, u->t.field_border);
	draw_text(&u->fb, rect_make(f.x0 + S(u, 6), f.y0, f.x1 - S(u, 6), f.y1), value, FONT_BODY, u->t.text_faint, ALIGN_LEFT);
	ui_disabled_pop(u);
	body->y0 = row.y1;
}

void gui_panel_character(App *a, Rect body) {
	if (cphoto_env_on("CPHOTO_TYPE_TOOL")) { app_type_panel_character(a, body); return; }
	dead_row(a, &body, "Font:", "Inter");
	dead_row(a, &body, "Style:", "Regular");
	dead_row(a, &body, "Size:", "24 pt");
	dead_row(a, &body, "Tracking:", "0");
	dead_row(a, &body, "Color:", "Foreground");
}

void gui_panel_paragraph(App *a, Rect body) {
	if (cphoto_env_on("CPHOTO_TYPE_TOOL")) { app_type_panel_paragraph(a, body); return; }
	Ui *u = &a->ui;
	ui_disabled_push(u, true);
	int bx = body.x0 + S(u, 8), by = body.y0 + S(u, 8);
	const char *icons[] = { "align-left", "align-center", "align-right", "align-justify" };
	for (int i = 0; i < 4; i++) {
		ui_icon_button(u, uid("pa.align", i), rect_xywh(bx, by, S(u, 26), S(u, 26)), icons[i], false, true);
		bx += S(u, 30);
	}
	ui_disabled_pop(u);
	body.y0 = by + S(u, 30);
	dead_row(a, &body, "Left indent:", "0 pt");
	dead_row(a, &body, "Right indent:", "0 pt");
	dead_row(a, &body, "Space before:", "0 pt");
}

void gui_panel_actions(App *a, Rect body) {
	Ui *u = &a->ui;
	int rh = S(u, 22);
	fb_set_clip(&u->fb, body);
	for (int i = 0; i < 6; i++) {
		Rect row = rect_xywh(body.x0 + S(u, 4), body.y0 + S(u, 6) + i * rh, rect_w(body) - S(u, 8), rh);
		if (i == 0) fill_rect(&u->fb, row, u->t.hover);
		ui_icon(u, i == 0 ? "folder" : "play", row.x0 + S(u, 12), (row.y0 + row.y1) / 2, S(u, 12), u->t.text_faint);
	}
	fb_reset_clip(&u->fb);
	ui_disabled_push(u, true);
	int by = body.y1 - S(u, 30), bx = body.x1 - S(u, 10);
	const char *icons[] = { "trash", "square-plus", "circle-dot" };
	for (int i = 0; i < 3; i++) {
		ui_icon_button(u, uid("ac.foot", i), rect_xywh(bx - S(u, 24), by, S(u, 24), S(u, 24)), icons[i], false, true);
		bx -= S(u, 28);
	}
	ui_disabled_pop(u);
}

void gui_panel_comps(App *a, Rect body) {
	Ui *u = &a->ui;
	ui_disabled_push(u, true);
	int rh = S(u, 22), y = body.y0 + S(u, 6);
	const char *names[] = { "Last Document State", "Current Comp" };
	for (int i = 0; i < 2; i++) {
		Rect row = rect_xywh(body.x0 + S(u, 4), y, rect_w(body) - S(u, 8), rh);
		if (i == 0) fill_rect(&u->fb, row, u->t.hover);
		ui_icon(u, "check", row.x0 + S(u, 12), (row.y0 + row.y1) / 2, S(u, 12), u->t.text_faint);
		draw_text(&u->fb, rect_make(row.x0 + S(u, 26), row.y0, row.x1 - S(u, 6), row.y1), names[i], FONT_BODY, u->t.text_faint, ALIGN_LEFT);
		y += rh;
	}
	ui_icon_button(u, uid("lc.foot", 0), rect_xywh(body.x1 - S(u, 34), body.y1 - S(u, 30), S(u, 24), S(u, 24)), "square-plus", false, true);
	ui_disabled_pop(u);
}

void gui_panel_brushes(App *a, Rect body) {
	Ui *u = &a->ui;
	ui_disabled_push(u, true);
	int cs = S(u, 34), gap = S(u, 6);
	int cols = imax(1, (rect_w(body) - S(u, 16)) / (cs + gap));
	for (int i = 0; i < 12; i++) {
		Rect sr = rect_xywh(body.x0 + S(u, 8) + (i % cols) * (cs + gap), body.y0 + S(u, 8) + (i / cols) * (cs + gap), cs, cs);
		stroke_rrect(&u->fb, sr, u->t.radius_sm, 1, u->t.field_border);
		fill_circle(&u->fb, (sr.x0 + sr.x1) / 2.0f, (sr.y0 + sr.y1) / 2.0f, cs * 0.3f, u->t.text_faint);
	}
	ui_disabled_pop(u);
}

void gui_panel_channels(App *a, Rect body) {
	if (cphoto_env_on("CPHOTO_PANELS_REAL")) { gui_panels_real_channels(a, body); return; }
	Ui *u = &a->ui;
	int rh = S(u, 26), y = body.y0 + S(u, 6);
	const char *names[] = { "RGB", "Red", "Green", "Blue" };
	for (int i = 0; i < 4; i++) {
		Rect row = rect_xywh(body.x0 + S(u, 4), y, rect_w(body) - S(u, 8), rh);
		if (i == 0) fill_rect(&u->fb, row, u->t.row_selected);
		ui_icon(u, "eye", row.x0 + S(u, 14), (row.y0 + row.y1) / 2, S(u, 13), u->t.text_faint);
		draw_text(&u->fb, rect_make(row.x0 + S(u, 30), row.y0, row.x1 - S(u, 6), row.y1), names[i], FONT_BODY,
			i == 0 ? u->t.text : u->t.text_dim, ALIGN_LEFT);
		y += rh;
	}
}

void gui_panel_paths(App *a, Rect body) {
	if (cphoto_env_on("CPHOTO_PEN_PATHS")) { app_pen_panel_paths(a, body); return; }
	Ui *u = &a->ui;
	ui_disabled_push(u, true);
	int by = body.y1 - S(u, 30), bx = body.x1 - S(u, 10);
	const char *icons[] = { "trash", "square-plus" };
	for (int i = 0; i < 2; i++) {
		ui_icon_button(u, uid("ph.foot", i), rect_xywh(bx - S(u, 24), by, S(u, 24), S(u, 24)), icons[i], false, true);
		bx -= S(u, 28);
	}
	ui_disabled_pop(u);
}
