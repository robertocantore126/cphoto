/* Gradient and Paint Bucket options + live Gradient Swatch & Preset Popover. */
#define PC_MEM_TAG MEM_UI
#include "app_vec.h"
#include "gui_dialog.h"
#include "gui_dlg_gradient.h"
#include "gui_grad_stops.h"
#include <stdio.h>

static bool g_grad_pop;
static Rect g_grad_anchor;

static void draw_grad_ramp_fx(Ui *u, Rect r, const FxGradient *g) {
	int w = rect_w(r), h = rect_h(r);
	if (w <= 2 || h <= 2) return;
	int y0 = imax(imax(r.y0 + 1, u->fb.clip.y0), 0), y1 = imin(imin(r.y1 - 1, u->fb.clip.y1), u->fb.h);
	int x0 = imax(imax(r.x0 + 1, u->fb.clip.x0), 0), x1 = imin(imin(r.x1 - 1, u->fb.clip.x1), u->fb.w);
	for (int y = y0; y < y1; y++) {
		int cy = (y - r.y0) / imax(1, S(u, 5));
		for (int x = x0; x < x1; x++) {
			float t = (float)(x - r.x0 - 1) / (float)imax(1, w - 3);
			float col[4];
			op_gradient_sample(g, g->reverse ? 1.0f - t : t, col);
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

static FxGradient *grad_active_target(App *a, bool *is_layer, Layer *scratch) {
	Document *d = a->s.doc;
	const Layer *l = d ? doc_active(d) : NULL;
	if (l && l->kind == LAYER_FILL && l->fill_kind == FILL_GRADIENT) {
		*is_layer = true;
		*scratch = *l;
		return &scratch->fill_grad;
	}
	*is_layer = false;
	if (!a->s.grad.has_custom || a->s.grad.custom.nc <= 0) /* unedited: shows the live colours */
		op_gradient_init_preset(&a->s.grad.custom, a->s.grad.preset, a->s.fg, a->s.bg);
	return &a->s.grad.custom;
}

static int grad_editor_top_bar(App *a, uint32_t id_base, int tx0, int tx1, int y, FxGradient *g, bool *ch, bool *cm) {
	Ui *u = &a->ui;
	int fh = S(u, 22);
	bool narrow = (tx1 - tx0) < S(u, 300);
	static const char *methods[3] = { "Classic", "Perceptual", "Linear" };
	int m = iclamp(g->method, 0, 2);
	draw_text(&u->fb, rect_xywh(tx0, y, S(u, 52), fh), "Method:", FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
	if (ui_dropdown(u, id_base + 50, rect_xywh(tx0 + S(u, 54), y, narrow ? (tx1 - tx0 - S(u, 54)) : S(u, 96), fh), methods, 3, &m, NULL) && m != g->method) {
		g->method = m; *ch = *cm = true;
	}
	int sy = narrow ? y + fh + S(u, 4) : y;
	float sm = fclamp(g->smoothness, 0.0f, 1.0f) * 100.0f;
	draw_text(&u->fb, rect_xywh(narrow ? tx0 : tx1 - S(u, 134), sy, S(u, 78), fh), "Smoothness:", FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
	int sn = ui_number(u, id_base + 51, rect_xywh(tx1 - S(u, 54), sy, S(u, 54), fh), &sm, 0, 100, 1, "%", 0);
	if (sn) { g->smoothness = fclamp(sm * 0.01f, 0.0f, 1.0f); *ch = true; if (sn == 2) *cm = true; }
	return (narrow ? fh * 2 + S(u, 4) : fh) + S(u, 6);
}

/* The inline editor of the Properties panel and the tool popover: Method and Smoothness over the
 * shared stop editor (gui_grad_stops.c), one GradStops per place it is drawn. */
static GradStops *grad_editor_state(uint32_t id_base) {
	static struct { uint32_t id; GradStops st; } slots[4];
	for (int i = 0; i < 4; i++) if (slots[i].id == id_base) return &slots[i].st;
	for (int i = 0; i < 4; i++)
		if (slots[i].id == 0) { slots[i].id = id_base; grad_stops_reset(&slots[i].st); return &slots[i].st; }
	return &slots[3].st;
}

int gui_grad_editor(App *a, uint32_t id_base, Rect r, FxGradient *g, bool *changed, bool *commit) {
	Ui *u = &a->ui;
	bool ch = false, cm = false;
	GradStops *st = grad_editor_state(id_base);
	if (g->nc <= 0) op_gradient_init_preset(g, 0, a->s.fg, a->s.bg);
	if (g->na <= 0) { g->na = 2; g->aat[0] = 0.0f; g->aat[1] = 1.0f; g->aalpha[0] = 1.0f; g->aalpha[1] = 1.0f; }
	int pad = S(u, 6), tx0 = r.x0 + pad, tx1 = r.x1 - pad, y = r.y0;
	int res = grad_stops_pick_poll(a, st, g);
	y += grad_editor_top_bar(a, id_base, tx0, tx1, y, g, &ch, &cm);
	int bh = grad_stops_bar_h(u, false);
	Rect bar = rect_make(tx0 + pad, y, tx1 - pad, y + bh);
	/* keys only while the pointer is over the editor: Delete elsewhere is the panel's */
	bool keys = ui_hover(u, rect_make(r.x0, r.y0, r.x1, y + bh + grad_stops_fields_h(u, st, false)));
	res |= grad_stops_bar(a, st, id_base + 60, bar, g, false, keys);
	y += bh + S(u, 8);
	res |= grad_stops_fields(a, st, id_base + 80, rect_make(tx0, y, tx1, y), &y, g, false, a->dialog);
	if (res & GS_CHANGED) ch = true;
	if (res & GS_COMMIT) cm = true;
	if (changed) *changed = ch;
	if (commit) *commit = cm;
	return y - r.y0;
}

static void draw_grad_ramp(App *a, Rect r, int preset, bool transparency, bool reverse) {
	Ui *u = &a->ui;
	FxGradient g = { 0 };
	op_gradient_init_preset(&g, preset, a->s.fg, a->s.bg);
	g.reverse = reverse;
	if (!transparency) { for (int i = 0; i < g.na; i++) g.aalpha[i] = 1.0f; }
	draw_grad_ramp_fx(u, r, &g);
}

void gui_opts_gradient(App *a, Rect bar) {
	Ui *u = &a->ui;
	Session *s = &a->s;
	bool is_layer = false;
	Layer scratch;
	FxGradient *ag = grad_active_target(a, &is_layer, &scratch);

	int x = gui_bar_icon(a, bar, "gradient");
	if (app_vec_grad_bar(a, bar, x)) return;
	int sw_h = S(u, 22), sw_w = S(u, 96);
	Rect sw = rect_xywh(x, (bar.y0 + bar.y1 - sw_h) / 2, sw_w, sw_h);
	draw_grad_ramp_fx(u, sw, ag);
	g_grad_anchor = sw;
	if (ui_hover(u, sw) && u->pressed && !u->press_consumed) {
		u->press_consumed = true;
		g_grad_pop = false;
		gui_open_gradient_editor(a, is_layer ? GRAD_TARGET_FILL : GRAD_TARGET_TOOL, NULL,
			is_layer && a->s.doc ? a->s.doc->active : -1, -1, DLG_NONE, false);
	}
	x = sw.x1 + S(u, 10);
	static const char *types[] = { "Linear", "Radial", "Angle", "Reflected", "Diamond" };
	int t = is_layer ? ag->style : (int)s->grad.type;
	x = gui_label_at(a, x, bar, "Type:");
	if (ui_dropdown(u, uid("opt.gtype", 0), gui_field_at(a, &x, bar, S(u, 92)), types, 5, &t, NULL)) {
		s->grad.type = (GradientType)t;
		if (is_layer) {
			ag->style = t;
			layer_fill_set(s, s->doc->active, &scratch, true);
		}
	}
	if (!is_layer) {
		x = gui_label_at(a, x, bar, "Mode:");
		gui_blend_dropdown(a, uid("opt.gmode", 0), gui_field_at(a, &x, bar, S(u, 112)), &s->grad.mode);
		float op = s->grad.opacity * 100;
		x = gui_label_at(a, x, bar, "Opacity:");
		if (ui_number(u, uid("opt.gop", 0), gui_field_at(a, &x, bar, S(u, 50)), &op, 1, 100, 0.5f, "%", 0)) s->grad.opacity = op / 100;
		Rect opsl = rect_xywh(x - S(u, 6), (bar.y0 + bar.y1 - S(u, 22)) / 2, S(u, 62), S(u, 22));
		if (ui_slider(u, uid("opt.gopsl", 0), opsl, &op, 1, 100, 100, 0)) s->grad.opacity = op / 100;
		x = opsl.x1 + S(u, 8);
	} else {
		static const char *methods[3] = { "Classic", "Perceptual", "Linear" };
		int m = iclamp(ag->method, 0, 2);
		x = gui_label_at(a, x, bar, "Method:");
		if (ui_dropdown(u, uid("opt.gmth", 0), gui_field_at(a, &x, bar, S(u, 92)), methods, 3, &m, NULL)) {
			ag->method = m;
			layer_fill_set(s, s->doc->active, &scratch, true);
		}
	}
	bool rev = is_layer ? ag->reverse : s->grad.reverse;
	if (ui_checkbox(u, uid("opt.grev", 0), rect_xywh(x, bar.y0, S(u, 74), rect_h(bar)), "Reverse", &rev)) {
		s->grad.reverse = rev;
		if (is_layer) { ag->reverse = rev; layer_fill_set(s, s->doc->active, &scratch, true); }
	}
	x += S(u, 78);
	bool dith = is_layer ? ag->dither : s->grad.dither;
	if (ui_checkbox(u, uid("opt.gdith", 0), rect_xywh(x, bar.y0, S(u, 68), rect_h(bar)), "Dither", &dith)) {
		s->grad.dither = dith;
		if (is_layer) { ag->dither = dith; layer_fill_set(s, s->doc->active, &scratch, true); }
	}
	x += S(u, 72);
	{
		ui_checkbox(u, uid("opt.gnd", 0), rect_xywh(x, bar.y0, S(u, 118), rect_h(bar)), "Non-Destructive", &s->grad.non_destructive);
		x += S(u, 122);
	}
	ui_checkbox(u, uid("opt.gtrans", 0), rect_xywh(x, bar.y0, S(u, 102), rect_h(bar)), "Transparency", &s->grad.transparency);
}

static Rect grad_pop_rect(Ui *u) {
	int pw = S(u, 376), ph = S(u, 222); /* presets row + Method + stop bar + two field rows */
	int px = iclamp(g_grad_anchor.x0, S(u, 4), u->fb.w - pw - S(u, 4));
	int py = g_grad_anchor.y1 + S(u, 4);
	return rect_xywh(px, py, pw, ph);
}

bool gui_opts_grad_popover_open(App *a) { return g_grad_pop && a->s.tool == TOOL_GRADIENT; }

bool gui_opts_grad_popover_at(App *a, int x, int y) {
	return gui_opts_grad_popover_open(a) && rect_contains(grad_pop_rect(&a->ui), x, y);
}

void gui_opts_grad_overlay(App *a) {
	if (!g_grad_pop) return;
	if (a->s.tool != TOOL_GRADIENT) { g_grad_pop = false; return; }
	Ui *u = &a->ui;
	Rect pop = grad_pop_rect(u);
	int pw = rect_w(pop);
	if (a->dialog != DLG_COLOR && (ui_key(u, VK_ESCAPE) || (u->pressed && !u->press_consumed && !rect_contains(pop, u->mx, u->my) && !rect_contains(g_grad_anchor, u->mx, u->my)))) {
		g_grad_pop = false;
		return;
	}
	fill_rrect(&u->fb, rect_make(pop.x0 + S(u, 2), pop.y0 + S(u, 4), pop.x1 + S(u, 2), pop.y1 + S(u, 5)), u->t.radius, rgba(0, 0, 0, 96));
	fill_rrect(&u->fb, pop, u->t.radius, u->t.card);
	stroke_rrect(&u->fb, pop, u->t.radius, fmax2(1.0f, u->sc), u->t.field_border);

	bool is_layer = false;
	Layer scratch;
	FxGradient *ag = grad_active_target(a, &is_layer, &scratch);
	bool ch = false, cm = false;

	/* Preset swatches row */
	int y = pop.y0 + S(u, 10), pad = S(u, 10);
	int sw_n = 6, sw_g = S(u, 4);
	int sw_w = (pw - pad * 2 - sw_g * (sw_n - 1)) / sw_n;
	int sw_h = S(u, 22);
	for (int i = 0; i < sw_n; i++) {
		Rect sr = rect_xywh(pop.x0 + pad + i * (sw_w + sw_g), y, sw_w, sw_h);
		draw_grad_ramp(a, sr, i, a->s.grad.transparency, ag->reverse);
		if (ui_hover(u, sr)) stroke_rrect(&u->fb, sr, u->t.radius_sm, fmax2(1.5f, u->sc), u->t.accent);
		if (ui_hover(u, sr) && u->pressed && !u->press_consumed) {
			u->press_consumed = true;
			a->s.grad.preset = i;
			op_gradient_init_preset(ag, i, a->s.fg, a->s.bg);
			if (!is_layer) a->s.grad.has_custom = false; /* a preset follows the colours again */
			ch = cm = true;
		}
	}
	y += sw_h + S(u, 10);

	bool ed_ch = false, ed_cm = false;
	gui_grad_editor(a, uid("opt.ged", 0), rect_make(pop.x0 + pad, y, pop.x1 - pad, pop.y1 - S(u, 8)), ag, &ed_ch, &ed_cm);
	ch = ch || ed_ch;
	cm = cm || ed_cm;
	if (!is_layer && (ed_ch || ed_cm)) a->s.grad.has_custom = true; /* edited stops stay as edited */
	if (is_layer && (ch || cm)) {
		a->s.grad.custom = *ag;
		layer_fill_set(&a->s, a->s.doc->active, &scratch, cm);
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
