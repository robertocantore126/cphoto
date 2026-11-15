/* Gradient and Paint Bucket options + live Gradient Swatch & Preset Popover. */
#define PC_MEM_TAG MEM_UI
#include "app.h"
#include <stdio.h>

static bool g_grad_pop;
static Rect g_grad_anchor;

static void draw_grad_ramp(App *a, Rect r, int preset, bool transparency, bool reverse) {
	Ui *u = &a->ui;
	int w = rect_w(r), h = rect_h(r);
	if (w <= 2 || h <= 2) return;
	for (int y = r.y0 + 1; y < r.y1 - 1; y++) {
		int cy = (y - r.y0) / imax(1, S(u, 5));
		for (int x = r.x0 + 1; x < r.x1 - 1; x++) {
			float t = (float)(x - r.x0 - 1) / (float)imax(1, w - 3);
			float col[4];
			op_gradient_eval_preset(preset, transparency, reverse, t, a->s.fg, a->s.bg, col);
			int cx = (x - r.x0) / imax(1, S(u, 5));
			float bgv = ((cx + cy) & 1) ? 0.72f : 0.50f;
			float al = col[3];
			uint8_t cr = (uint8_t)lroundf(fclamp(col[0] * al + bgv * (1.0f - al), 0, 1) * 255.0f);
			uint8_t cg = (uint8_t)lroundf(fclamp(col[1] * al + bgv * (1.0f - al), 0, 1) * 255.0f);
			uint8_t cb = (uint8_t)lroundf(fclamp(col[2] * al + bgv * (1.0f - al), 0, 1) * 255.0f);
			u->fb.px[(size_t)y * u->fb.w + x] = rgb(cr, cg, cb);
		}
	}
	stroke_rrect(&u->fb, r, u->t.radius_sm, fmax2(1.0f, u->sc), u->t.field_border);
}

void gui_opts_gradient(App *a, Rect bar) {
	Ui *u = &a->ui;
	Session *s = &a->s;
	int x = gui_bar_icon(a, bar, "gradient");
	int sw_h = S(u, 22), sw_w = S(u, 96);
	Rect sw = rect_xywh(x, (bar.y0 + bar.y1 - sw_h) / 2, sw_w, sw_h);
	draw_grad_ramp(a, sw, s->grad.preset, s->grad.transparency, s->grad.reverse);
	g_grad_anchor = sw;
	if (ui_hover(u, sw) && u->pressed && !u->press_consumed) {
		u->press_consumed = true;
		g_grad_pop = !g_grad_pop;
	}
	x = sw.x1 + S(u, 10);
	static const char *types[] = { "Linear", "Radial", "Angle", "Reflected", "Diamond" };
	int t = (int)s->grad.type;
	x = gui_label_at(a, x, bar, "Type:");
	if (ui_dropdown(u, uid("opt.gtype", 0), gui_field_at(a, &x, bar, S(u, 96)), types, 5, &t, NULL)) s->grad.type = (GradientType)t;
	x = gui_label_at(a, x, bar, "Mode:");
	gui_blend_dropdown(a, uid("opt.gmode", 0), gui_field_at(a, &x, bar, S(u, 118)), &s->grad.mode);
	float op = s->grad.opacity * 100;
	x = gui_label_at(a, x, bar, "Opacity:");
	if (ui_number(u, uid("opt.gop", 0), gui_field_at(a, &x, bar, S(u, 52)), &op, 1, 100, 0.5f, "%", 0)) s->grad.opacity = op / 100;
	Rect opsl = rect_xywh(x - S(u, 6), (bar.y0 + bar.y1 - S(u, 22)) / 2, S(u, 68), S(u, 22));
	if (ui_slider(u, uid("opt.gopsl", 0), opsl, &op, 1, 100, 100, 0)) s->grad.opacity = op / 100;
	x = opsl.x1 + S(u, 10);
	ui_checkbox(u, uid("opt.grev", 0), rect_xywh(x, bar.y0, S(u, 76), rect_h(bar)), "Reverse", &s->grad.reverse);
	x += S(u, 82);
	ui_checkbox(u, uid("opt.gdith", 0), rect_xywh(x, bar.y0, S(u, 72), rect_h(bar)), "Dither", &s->grad.dither);
	x += S(u, 78);
	ui_checkbox(u, uid("opt.gtrans", 0), rect_xywh(x, bar.y0, S(u, 108), rect_h(bar)), "Transparency", &s->grad.transparency);
}

static Rect grad_pop_rect(Ui *u) {
	int pw = S(u, 232), ph = S(u, 154);
	int px = iclamp(g_grad_anchor.x0, S(u, 4), u->fb.w - pw - S(u, 4));
	int py = g_grad_anchor.y1 + S(u, 4);
	return rect_xywh(px, py, pw, ph);
}

bool gui_opts_grad_takes_press(App *a) {
	if (!g_grad_pop || a->s.tool != TOOL_GRADIENT) return false;
	return rect_contains(grad_pop_rect(&a->ui), a->ui.mx, a->ui.my);
}

void gui_opts_grad_overlay(App *a) {
	if (!g_grad_pop) return;
	if (a->s.tool != TOOL_GRADIENT) { g_grad_pop = false; return; }
	Ui *u = &a->ui;
	Rect pop = grad_pop_rect(u);
	int pw = rect_w(pop);
	if (ui_key(u, VK_ESCAPE) || (u->pressed && !u->press_consumed && !rect_contains(pop, u->mx, u->my) && !rect_contains(g_grad_anchor, u->mx, u->my))) {
		g_grad_pop = false;
		return;
	}
	fill_rrect(&u->fb, rect_make(pop.x0 + S(u, 2), pop.y0 + S(u, 4), pop.x1 + S(u, 2), pop.y1 + S(u, 5)), u->t.radius, rgba(0, 0, 0, 96));
	fill_rrect(&u->fb, pop, u->t.radius, u->t.card);
	stroke_rrect(&u->fb, pop, u->t.radius, fmax2(1.0f, u->sc), u->t.field_border);
	static const char *names[4] = { "FG to BG", "FG to Transparent", "Black to White", "Spectrum" };
	int y = pop.y0 + S(u, 10);
	for (int i = 0; i < 4; i++) {
		Rect row = rect_xywh(pop.x0 + S(u, 8), y, pw - S(u, 16), S(u, 30));
		bool hov = ui_hover(u, row);
		if (a->s.grad.preset == i || hov)
			fill_rrect(&u->fb, row, u->t.radius_sm, a->s.grad.preset == i ? u->t.pressed : u->t.hover);
		Rect sw = rect_xywh(row.x0 + S(u, 4), row.y0 + S(u, 5), S(u, 76), S(u, 20));
		draw_grad_ramp(a, sw, i, a->s.grad.transparency, a->s.grad.reverse);
		draw_text(&u->fb, rect_make(sw.x1 + S(u, 8), row.y0, row.x1 - S(u, 4), row.y1), names[i], FONT_SMALL, u->t.text, ALIGN_LEFT);
		if (hov && u->pressed && !u->press_consumed) {
			u->press_consumed = true;
			a->s.grad.preset = i;
			g_grad_pop = false;
			return;
		}
		y += S(u, 34);
	}
	if (rect_contains(pop, u->mx, u->my) && u->pressed) u->press_consumed = true;
}

void gui_opts_bucket(App *a, Rect bar) {
	Ui *u = &a->ui;
	Session *s = &a->s;
	int x = gui_bar_icon(a, bar, "paint-bucket");
	x = gui_label_at(a, x, bar, "Mode:");
	gui_blend_dropdown(a, uid("opt.bmode", 0), gui_field_at(a, &x, bar, S(u, 130)), &s->bucket.mode);
	float op = s->bucket.opacity * 100;
	x = gui_label_at(a, x, bar, "Opacity:");
	if (ui_number(u, uid("opt.bop", 0), gui_field_at(a, &x, bar, S(u, 52)), &op, 1, 100, 0.5f, "%", 0)) s->bucket.opacity = op / 100;
	Rect opsl = rect_xywh(x - S(u, 6), (bar.y0 + bar.y1 - S(u, 22)) / 2, S(u, 68), S(u, 22));
	if (ui_slider(u, uid("opt.bopsl", 0), opsl, &op, 1, 100, 100, 0)) s->bucket.opacity = op / 100;
	x = opsl.x1 + S(u, 10);
	x = gui_label_at(a, x, bar, "Tolerance:");
	ui_number(u, uid("opt.btol", 0), gui_field_at(a, &x, bar, S(u, 52)), &s->bucket.tolerance, 0, 255, 0.5f, NULL, 0);
	ui_checkbox(u, uid("opt.baa", 0), rect_xywh(x, bar.y0, S(u, 86), rect_h(bar)), "Anti-alias", &s->bucket.antialias);
	x += S(u, 94);
	ui_checkbox(u, uid("opt.bcont", 0), rect_xywh(x, bar.y0, S(u, 96), rect_h(bar)), "Contiguous", &s->bucket.contiguous);
	x += S(u, 104);
	ui_checkbox(u, uid("opt.ball", 0), rect_xywh(x, bar.y0, S(u, 90), rect_h(bar)), "All Layers", &s->bucket.all_layers);
}
