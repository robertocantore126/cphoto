/* Gradient and Paint Bucket options. Everything cphoto's engine has is live; the preset swatch and
 * Transparency/Contiguous extras of PhotoCraft that cphoto lacks stay dead. */
#define PC_MEM_TAG MEM_UI
#include "app.h"
#include <stdio.h>

void gui_opts_gradient(App *a, Rect bar) {
	Ui *u = &a->ui;
	Session *s = &a->s;
	int x = gui_bar_icon(a, bar, "gradient");
	static const char *types[] = { "Linear", "Radial", "Angle", "Reflected", "Diamond" };
	int t = (int)s->grad.type;
	x = gui_label_at(a, x, bar, "Type:");
	if (ui_dropdown(u, uid("opt.gtype", 0), gui_field_at(a, &x, bar, S(u, 100)), types, 5, &t, NULL)) s->grad.type = (GradientType)t;
	x = gui_label_at(a, x, bar, "Mode:");
	gui_blend_dropdown(a, uid("opt.gmode", 0), gui_field_at(a, &x, bar, S(u, 130)), &s->grad.mode);
	float op = s->grad.opacity * 100;
	x = gui_label_at(a, x, bar, "Opacity:");
	if (ui_number(u, uid("opt.gop", 0), gui_field_at(a, &x, bar, S(u, 58)), &op, 1, 100, 0.5f, "%", 0)) s->grad.opacity = op / 100;
	ui_checkbox(u, uid("opt.grev", 0), rect_xywh(x, bar.y0, S(u, 80), rect_h(bar)), "Reverse", &s->grad.reverse);
	x += S(u, 86);
	ui_checkbox(u, uid("opt.gdith", 0), rect_xywh(x, bar.y0, S(u, 80), rect_h(bar)), "Dither", &s->grad.dither);
	x += S(u, 90);
	/* PhotoCraft's gradient preview and Transparency, before the engine has them */
	ui_disabled_push(u, true);
	Rect sw = rect_xywh(x, (bar.y0 + bar.y1 - S(u, 22)) / 2, S(u, 80), S(u, 22));
	stroke_rrect(&u->fb, sw, u->t.radius_sm, 1, u->t.field_border);
	draw_text(&u->fb, sw, "Foreground to Background", FONT_SMALL, u->t.text_faint, ALIGN_CENTER);
	x += S(u, 90);
	bool dummy = false;
	ui_checkbox(u, uid("opt.gtrans", 0), rect_xywh(x, bar.y0, S(u, 110), rect_h(bar)), "Transparency", &dummy);
	ui_disabled_pop(u);
}

void gui_opts_bucket(App *a, Rect bar) {
	Ui *u = &a->ui;
	Session *s = &a->s;
	int x = gui_bar_icon(a, bar, "paint-bucket");
	x = gui_label_at(a, x, bar, "Mode:");
	gui_blend_dropdown(a, uid("opt.bmode", 0), gui_field_at(a, &x, bar, S(u, 130)), &s->bucket.mode);
	float op = s->bucket.opacity * 100;
	x = gui_label_at(a, x, bar, "Opacity:");
	if (ui_number(u, uid("opt.bop", 0), gui_field_at(a, &x, bar, S(u, 58)), &op, 1, 100, 0.5f, "%", 0)) s->bucket.opacity = op / 100;
	x = gui_label_at(a, x, bar, "Tolerance:");
	ui_number(u, uid("opt.btol", 0), gui_field_at(a, &x, bar, S(u, 52)), &s->bucket.tolerance, 0, 255, 0.5f, NULL, 0);
	ui_checkbox(u, uid("opt.baa", 0), rect_xywh(x, bar.y0, S(u, 86), rect_h(bar)), "Anti-alias", &s->bucket.antialias);
	x += S(u, 94);
	ui_checkbox(u, uid("opt.bcont", 0), rect_xywh(x, bar.y0, S(u, 96), rect_h(bar)), "Contiguous", &s->bucket.contiguous);
	x += S(u, 104);
	ui_checkbox(u, uid("opt.ball", 0), rect_xywh(x, bar.y0, S(u, 90), rect_h(bar)), "All Layers", &s->bucket.all_layers);
	x += S(u, 100);
	ui_disabled_push(u, true);
	bool dummy = false;
	ui_checkbox(u, uid("opt.btrans", 0), rect_xywh(x, bar.y0, S(u, 150), rect_h(bar)), "Fill 50% Gray", &dummy);
	ui_disabled_pop(u);
}
