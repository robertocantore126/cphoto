/* Brush, Pencil, Eraser options bar + Photoshop/Photopea-style Brush Preset & Slider popover. */
#define PC_MEM_TAG MEM_UI
#include "app.h"
#include <stdio.h>

static bool g_brush_pop;
static Rect g_brush_anchor;

static BrushSettings *active_brush_for_bar(App *a) {
	BrushSettings *b = session_brush(&a->s);
	if (b) return b;
	Tool t = a->s.tool;
	if (t == TOOL_CLONE_STAMP || t == TOOL_HEALING || t == TOOL_SPOT_HEALING ||
	    t == TOOL_DODGE || t == TOOL_BURN || t == TOOL_SPONGE ||
	    t == TOOL_BLUR || t == TOOL_SHARPEN || t == TOOL_SMUDGE)
		return &a->s.retouch_brush;
	return NULL;
}

void gui_opts_brush_pill(App *a, Rect bar, int *x, const BrushSettings *b) {
	Ui *u = &a->ui;
	int h = S(u, 24), w = S(u, 82);
	Rect pill = rect_xywh(*x, (bar.y0 + bar.y1 - h) / 2, w, h);
	*x += w + S(u, 10);
	bool hov = ui_hover(u, pill);
	fill_rrect(&u->fb, pill, u->t.radius_sm, g_brush_pop ? u->t.pressed : (hov ? u->t.hover : u->t.field));
	stroke_rrect(&u->fb, pill, u->t.radius_sm, fmax2(1.0f, u->sc), g_brush_pop ? u->t.accent : u->t.field_border);
	int cx = pill.x0 + S(u, 14), cy = (pill.y0 + pill.y1) / 2;
	float rad = fclamp(b->size * 0.16f, 2.5f, 8.0f) * u->sc;
	if (b->hardness < 0.6f)
		fill_circle(&u->fb, (float)cx, (float)cy, rad + 1.5f * u->sc, rgba((u->t.text >> 16) & 255, (u->t.text >> 8) & 255, u->t.text & 255, 80));
	fill_circle(&u->fb, (float)cx, (float)cy, rad, u->t.text);
	char sz[24];
	snprintf(sz, sizeof sz, "%.0f", b->size);
	draw_text(&u->fb, rect_make(pill.x0 + S(u, 26), pill.y0, pill.x1 - S(u, 18), pill.y1), sz, FONT_SMALL, u->t.text, ALIGN_LEFT);
	ui_icon(u, "chevron-down", pill.x1 - S(u, 10), cy, S(u, 12), u->t.text_dim);
	g_brush_anchor = pill;
	if (hov && u->pressed && !u->press_consumed) {
		u->press_consumed = true;
		g_brush_pop = !g_brush_pop;
	}
}

void gui_opts_paint(App *a, Rect bar) {
	Ui *u = &a->ui;
	Session *s = &a->s;
	int x = gui_bar_icon(a, bar, tool_icon(s->tool));
	BrushSettings *b = session_brush(s);
	if (!b) return;
	gui_opts_brush_pill(a, bar, &x, b);
	x = gui_label_at(a, x, bar, "Size:");
	ui_number(u, uid("opt.size", s->tool), gui_field_at(a, &x, bar, S(u, 56)), &b->size, 1, 5000, 0.5f, "px", 0);
	if (s->tool != TOOL_PENCIL) {
		float h = b->hardness * 100.0f;
		x = gui_label_at(a, x, bar, "Hard:");
		if (ui_number(u, uid("opt.hard", s->tool), gui_field_at(a, &x, bar, S(u, 50)), &h, 0, 100, 0.5f, "%", 0))
			b->hardness = h / 100.0f;
	}
	ui_separator_v(u, x - S(u, 4), bar.y0 + S(u, 8), bar.y1 - S(u, 8));
	x += S(u, 8);
	if (s->tool == TOOL_ERASER) {
		static const char *emodes[] = { "Brush", "Pencil" };
		int em = b->aliased ? 1 : 0;
		x = gui_label_at(a, x, bar, "Mode:");
		if (ui_dropdown(u, uid("opt.emode", 0), gui_field_at(a, &x, bar, S(u, 82)), emodes, 2, &em, NULL))
			b->aliased = (em == 1);
	} else {
		x = gui_label_at(a, x, bar, "Mode:");
		gui_blend_dropdown(a, uid("opt.mode", s->tool), gui_field_at(a, &x, bar, S(u, 118)), &b->mode);
	}
	float op = b->opacity * 100.0f;
	x = gui_label_at(a, x, bar, "Opacity:");
	if (ui_number(u, uid("opt.op", s->tool), gui_field_at(a, &x, bar, S(u, 50)), &op, 1, 100, 0.5f, "%", 0))
		b->opacity = op / 100.0f;
	Rect opsl = rect_xywh(x - S(u, 6), (bar.y0 + bar.y1 - S(u, 22)) / 2, S(u, 68), S(u, 22));
	if (ui_slider(u, uid("opt.opsl", s->tool), opsl, &op, 1, 100, 100, 0)) b->opacity = op / 100.0f;
	x = opsl.x1 + S(u, 6);
	Rect pr = rect_xywh(x, (bar.y0 + bar.y1 - S(u, 26)) / 2, S(u, 26), S(u, 26));
	if (ui_icon_button(u, uid("opt.po", s->tool), pr, "gauge", b->pressure_opacity, true))
		b->pressure_opacity = !b->pressure_opacity;
	x = pr.x1 + S(u, 8);
	if (s->tool != TOOL_PENCIL) {
		float fl = b->flow * 100.0f;
		x = gui_label_at(a, x, bar, "Flow:");
		if (ui_number(u, uid("opt.flow", s->tool), gui_field_at(a, &x, bar, S(u, 50)), &fl, 1, 100, 0.5f, "%", 0))
			b->flow = fl / 100.0f;
		Rect flsl = rect_xywh(x - S(u, 6), (bar.y0 + bar.y1 - S(u, 22)) / 2, S(u, 64), S(u, 22));
		if (ui_slider(u, uid("opt.flsl", s->tool), flsl, &fl, 1, 100, 100, 0)) b->flow = fl / 100.0f;
		x = flsl.x1 + S(u, 6);
	}
	Rect ps = rect_xywh(x, (bar.y0 + bar.y1 - S(u, 26)) / 2, S(u, 26), S(u, 26));
	if (ui_icon_button(u, uid("opt.ps", s->tool), ps, "circle-dot", b->pressure_size, true))
		b->pressure_size = !b->pressure_size;
	x = ps.x1 + S(u, 10);
	float smooth = b->smoothing * 100.0f;
	x = gui_label_at(a, x, bar, "Smooth:");
	if (ui_number(u, uid("opt.smooth", s->tool), gui_field_at(a, &x, bar, S(u, 50)), &smooth, 0, 100, 0.5f, "%", 0))
		b->smoothing = smooth / 100.0f;
}

static void draw_slider_row(Ui *u, Rect c, int *y, uint32_t id, const char *lbl, float *v, float lo, float hi, float reset, const char *fmt) {
	int rh = S(u, 22), pad = S(u, 10);
	draw_text(&u->fb, rect_make(c.x0 + pad, *y, c.x1 - pad, *y + S(u, 18)), lbl, FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
	char buf[32];
	snprintf(buf, sizeof buf, fmt, *v);
	draw_text(&u->fb, rect_make(c.x0 + pad, *y, c.x1 - pad, *y + S(u, 18)), buf, FONT_SMALL, u->t.text, ALIGN_RIGHT);
	*y += S(u, 18);
	ui_slider(u, id, rect_make(c.x0 + pad, *y, c.x1 - pad, *y + rh), v, lo, hi, reset, 0);
	*y += rh + S(u, 6);
}

static Rect brush_pop_rect(Ui *u) {
	int pw = S(u, 268), ph = S(u, 316);
	int px = iclamp(g_brush_anchor.x0, S(u, 4), u->fb.w - pw - S(u, 4));
	int py = g_brush_anchor.y1 + S(u, 4);
	return rect_xywh(px, py, pw, ph);
}

bool gui_opts_paint_takes_press(App *a) {
	if (!g_brush_pop || !active_brush_for_bar(a)) return false;
	return rect_contains(brush_pop_rect(&a->ui), a->ui.mx, a->ui.my);
}

void gui_opts_paint_overlay(App *a) {
	if (!g_brush_pop) return;
	BrushSettings *b = active_brush_for_bar(a);
	if (!b) { g_brush_pop = false; return; }
	Ui *u = &a->ui;
	Rect pop = brush_pop_rect(u);
	int pw = rect_w(pop);
	if (ui_key(u, VK_ESCAPE) || (u->pressed && !u->press_consumed && !rect_contains(pop, u->mx, u->my) && !rect_contains(g_brush_anchor, u->mx, u->my))) {
		g_brush_pop = false;
		return;
	}
	fill_rrect(&u->fb, rect_make(pop.x0 + S(u, 2), pop.y0 + S(u, 4), pop.x1 + S(u, 2), pop.y1 + S(u, 5)), u->t.radius, rgba(0, 0, 0, 96));
	fill_rrect(&u->fb, pop, u->t.radius, u->t.card);
	stroke_rrect(&u->fb, pop, u->t.radius, fmax2(1.0f, u->sc), u->t.field_border);
	int y = pop.y0 + S(u, 10);
	draw_slider_row(u, pop, &y, uid("bpop.sz", 0), "Size", &b->size, 1.0f, 1000.0f, 20.0f, "%.0f px");
	if (a->s.tool != TOOL_PENCIL) {
		float h = b->hardness * 100.0f;
		draw_slider_row(u, pop, &y, uid("bpop.hd", 0), "Hardness", &h, 0.0f, 100.0f, 80.0f, "%.0f%%");
		b->hardness = h / 100.0f;
	}
	float sp = b->spacing * 100.0f;
	draw_slider_row(u, pop, &y, uid("bpop.sp", 0), "Spacing", &sp, 1.0f, 200.0f, 15.0f, "%.0f%%");
	b->spacing = sp / 100.0f;
	draw_slider_row(u, pop, &y, uid("bpop.ang", 0), "Angle", &b->angle, -180.0f, 180.0f, 0.0f, "%.0f\xC2\xB0");

	y += S(u, 4);
	draw_text(&u->fb, rect_make(pop.x0 + S(u, 10), y, pop.x1 - S(u, 10), y + S(u, 16)), "Quick Presets", FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
	y += S(u, 20);
	static const struct { const char *name; float sz, hd, sp; bool psz, pop; } PRESETS[6] = {
		{ "Soft", 45, 0.0f, 0.15f, false, false },
		{ "Hard", 20, 1.0f, 0.12f, false, false },
		{ "Fine", 4, 0.9f, 0.10f, true, false },
		{ "Air", 90, 0.0f, 0.08f, false, true },
		{ "Ink", 14, 1.0f, 0.10f, true, true },
		{ "Stipple", 28, 0.6f, 0.85f, false, false },
	};
	int cw = (pw - S(u, 28)) / 3, ch = S(u, 26);
	for (int i = 0; i < 6; i++) {
		int col = i % 3, row = i / 3;
		Rect br = rect_xywh(pop.x0 + S(u, 10) + col * (cw + S(u, 4)), y + row * (ch + S(u, 4)), cw, ch);
		if (ui_text_button(u, uid("bpop.pr", i), br, PRESETS[i].name, false, true)) {
			b->size = PRESETS[i].sz;
			b->hardness = PRESETS[i].hd;
			b->spacing = PRESETS[i].sp;
			b->pressure_size = PRESETS[i].psz;
			b->pressure_opacity = PRESETS[i].pop;
		}
	}
	if (rect_contains(pop, u->mx, u->my) && u->pressed) u->press_consumed = true;
}
