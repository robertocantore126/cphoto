/* Navigator, Histogram and Info: PhotoCraft's navigation thumbnail with its zoom slider, the
 * histogram, and the RGB/XY readouts. Shells: the controls are drawn complete and dead. */
#define PC_MEM_TAG MEM_UI
#include "app.h"
#include <stdio.h>

static void dead_slider(App *a, Rect r, float value) {
	Ui *u = &a->ui;
	float v = value;
	ui_disabled_push(u, true);
	ui_slider(u, uid("nav.zoom", 0), r, &v, 0, 100, 100, 0);
	ui_disabled_pop(u);
}

void gui_panel_navigator(App *a, Rect body) {
	if (cphoto_env_on("CPHOTO_PANELS_REAL")) { gui_panels_real_navigator(a, body); return; }
	Ui *u = &a->ui;
	int pad = S(u, 8);
	Rect frame = rect_make(body.x0 + pad, body.y0 + pad, body.x1 - pad, body.y1 - pad - S(u, 30));
	fill_rect(&u->fb, frame, rgb(30, 30, 30));
	stroke_rrect(&u->fb, frame, u->t.radius_sm, 1, u->t.field_border);
	if (a->s.doc) {
		double sc = fmin((double)(rect_w(frame) - S(u, 20)) / a->s.doc->w, (double)(rect_h(frame) - S(u, 20)) / a->s.doc->h);
		int tw = imax(1, (int)(a->s.doc->w * sc)), th = imax(1, (int)(a->s.doc->h * sc));
		Rect t = rect_xywh(body.x0 + (rect_w(body) - tw) / 2, frame.y0 + (rect_h(frame) - th) / 2, tw, th);
		fill_rect(&u->fb, t, u->t.card);
		stroke_rrect(&u->fb, t, 0, 1, u->t.text_faint);
	}
	Rect sl = rect_make(body.x0 + pad, body.y1 - S(u, 26), body.x1 - pad - S(u, 54), body.y1 - S(u, 8));
	dead_slider(a, sl, 50);
	char zoom[16];
	snprintf(zoom, sizeof zoom, "%.0f%%", a->zoom * 100);
	Rect zf = rect_make(body.x1 - pad - S(u, 50), body.y1 - S(u, 26), body.x1 - pad, body.y1 - S(u, 8));
	fill_rrect(&u->fb, zf, u->t.radius_sm, u->t.field);
	stroke_rrect(&u->fb, zf, u->t.radius_sm, 1, u->t.field_border);
	draw_text(&u->fb, zf, zoom, FONT_SMALL, u->t.text_faint, ALIGN_CENTER);
}

void gui_panel_histogram(App *a, Rect body) {
	if (cphoto_env_on("CPHOTO_PANELS_REAL")) { gui_panels_real_histogram(a, body); return; }
	Ui *u = &a->ui;
	int pad = S(u, 8);
	Rect frame = rect_make(body.x0 + pad, body.y0 + pad, body.x1 - pad, body.y1 - pad - S(u, 22));
	fill_rect(&u->fb, frame, rgb(24, 24, 24));
	stroke_rrect(&u->fb, frame, u->t.radius_sm, 1, u->t.field_border);
	/* the grey ramp of a Photoshop histogram, drawn as a shell */
	for (int x = 1; x < rect_w(frame); x++) {
		float f = (float)x / (float)imax(1, rect_w(frame));
		float bump = expf(-powf((f - 0.5f) * 3.2f, 2));
		int h = (int)(bump * (rect_h(frame) - 4) * 0.7f);
		fill_rect(&u->fb, rect_make(frame.x0 + x, frame.y1 - 1 - h, frame.x0 + x + 1, frame.y1 - 1), u->t.text_faint);
	}
	draw_text(&u->fb, rect_make(body.x0 + pad, body.y1 - S(u, 20), body.x1 - pad, body.y1), "Source: Entire Image", FONT_SMALL,
		u->t.text_faint, ALIGN_LEFT);
}

void gui_panel_info(App *a, Rect body) {
	if (cphoto_env_on("CPHOTO_PANELS_REAL")) { gui_panels_real_info(a, body); return; }
	Ui *u = &a->ui;
	const char *labels[] = { "R :", "G :", "B :", "X :", "Y :" };
	const char *values[] = { "--", "--", "--", "--", "--" };
	int rh = S(u, 20), y = body.y0 + S(u, 8), lx = body.x0 + S(u, 10);
	for (int i = 0; i < 5; i++) {
		draw_text(&u->fb, rect_make(lx, y, lx + S(u, 30), y + rh), labels[i], FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
		draw_text(&u->fb, rect_make(lx + S(u, 34), y, body.x1 - S(u, 10), y + rh), values[i], FONT_SMALL, u->t.text_faint, ALIGN_LEFT);
		y += rh;
	}
}
