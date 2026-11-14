/* Curves' graph editor (port of crates/ui-egui/src/dialogs/adjust_editors/curves.rs): a square
 * graph with the quarter grid and the identity diagonal, the spline through the selected
 * channel's points and the points themselves. A click adds a point, a drag moves it, a drag off
 * the graph or Delete removes it; the Input and Output fields under the graph edit the selected
 * point in levels (0..255), as Photoshop's dialog does. No histogram behind the graph yet. */
#define PC_MEM_TAG MEM_UI
#include "app.h"
#include "trace/trace.h"
#include <stdio.h>

/* ---- graph geometry: input 0..1 left to right, output 0..1 bottom to top ---- */

static float curve_x_of(Rect g, int cx) { return fclamp((float)(cx - g.x0) / (float)imax(1, rect_w(g) - 1), 0, 1); }
static float curve_y_of(Rect g, int cy) { return 1.0f - fclamp((float)(cy - g.y0) / (float)imax(1, rect_h(g) - 1), 0, 1); }
static int curve_sx(Rect g, float x) { return g.x0 + (int)lroundf(fclamp(x, 0, 1) * (float)(rect_w(g) - 1)); }
static int curve_sy(Rect g, float y) { return g.y1 - 1 - (int)lroundf(fclamp(y, 0, 1) * (float)(rect_h(g) - 1)); }

/* A value kept inside lo..hi, the bounds swapped when two points crossed (their inputs can be
 * less than a level apart). */
static float between(float v, float lo, float hi) {
	if (lo > hi) { float t = lo; lo = hi; hi = t; }
	return fclamp(v, lo, hi);
}

static void draw_curve_graph(App *a, Rect g, const CurveChannel *c, int sel) {
	Ui *u = &a->ui;
	fill_rrect(&u->fb, g, u->t.radius_sm, u->t.field);
	stroke_rrect(&u->fb, g, u->t.radius_sm, fmax2(1, u->sc), u->t.field_border);
	for (int i = 1; i < 4; i++) { /* the quarter grid */
		int x = g.x0 + rect_w(g) * i / 4, y = g.y0 + rect_h(g) * i / 4;
		fill_rect(&u->fb, rect_make(x, g.y0 + 1, x + 1, g.y1 - 1), u->t.separator);
		fill_rect(&u->fb, rect_make(g.x0 + 1, y, g.x1 - 1, y + 1), u->t.separator);
	}
	draw_line(&u->fb, (float)g.x0, (float)(g.y1 - 1), (float)(g.x1 - 1), (float)g.y0, fmax2(1, u->sc), u->t.separator);
	CurveSpline sp;
	curve_spline_init(&sp, c);
	float px = (float)curve_sx(g, 0), py = (float)curve_sy(g, curve_spline_at(&sp, 0));
	for (int x = 1; x < rect_w(g); x++) {
		float nx = curve_x_of(g, g.x0 + x), sx = (float)curve_sx(g, nx), sy = (float)curve_sy(g, curve_spline_at(&sp, nx));
		draw_line(&u->fb, px, py, sx, sy, fmax2(1.5f, u->sc * 1.5f), u->t.text);
		px = sx;
		py = sy;
	}
	for (int i = 0; i < c->n; i++) {
		float cx = (float)curve_sx(g, c->p[i].input), cy = (float)curve_sy(g, c->p[i].output);
		float rad = (float)S(u, i == sel ? 4.0f : 3.0f);
		fill_circle(&u->fb, cx, cy, rad, i == sel ? u->t.accent : u->t.text);
	}
}

/* A press grabs the nearest point within a few points, or adds one there; a drag moves the
 * grabbed point between its neighbours (a curve keeps its points in input order); a release
 * outside the graph removes it, and Delete removes it in place. One history step per gesture. */
static void curve_graph_input(App *a, Rect g, Adjust *next, int ch, bool live, bool *changed, bool *commit) {
	Ui *u = &a->ui;
	CurveChannel *c = &next->curve[ch];
	int hit = S(u, 7);
	if (live && u->pressed && !u->press_consumed && ui_hover(u, g)) {
		int pick = -1;
		for (int i = 0; i < c->n; i++) {
			int dx = curve_sx(g, c->p[i].input) - u->mx, dy = curve_sy(g, c->p[i].output) - u->my;
			if (dx > -hit && dx < hit && dy > -hit && dy < hit) { pick = i; break; }
		}
		if (pick < 0 && c->n < ADJ_CURVE_MAX) { /* a new point, inserted in input order */
			float nx = curve_x_of(g, u->mx), ny = curve_y_of(g, u->my);
			pick = c->n++;
			while (pick > 0 && c->p[pick - 1].input > nx) { c->p[pick] = c->p[pick - 1]; pick--; }
			c->p[pick] = (CurvePoint){ nx, ny };
		}
		a->curve_point = pick;
		a->curve_drag = pick >= 0;
		u->press_consumed = true;
		u->active = uid("pp.curve", ch);
		if (a->curve_drag) *changed = true;
	}
	if (a->curve_drag && a->curve_point >= 0 && a->curve_point < c->n) {
		CurvePoint *p = &c->p[a->curve_point];
		float lo = a->curve_point > 0 ? c->p[a->curve_point - 1].input + 1e-4f : 0.0f;
		float hi = a->curve_point + 1 < c->n ? c->p[a->curve_point + 1].input - 1e-4f : 1.0f;
		float ni = between(curve_x_of(g, u->mx), lo, hi), no = curve_y_of(g, u->my);
		if (ni != p->input || no != p->output) {
			p->input = ni;
			p->output = no;
			*changed = true;
		}
	}
	if (a->curve_drag && u->released) {
		a->curve_drag = false;
		if (!rect_contains(g, u->mx, u->my) && c->n > 2) { /* dragged off the graph: remove it */
			int i = iclamp(a->curve_point, 0, c->n - 1);
			memmove(&c->p[i], &c->p[i + 1], (size_t)(c->n - i - 1) * sizeof c->p[0]);
			c->n--;
			a->curve_point = iclamp(i, 0, c->n - 1);
			*changed = true;
		}
		*commit = true;
	}
	if (live && ui_hover(u, g) && c->n > 2 && ui_key(u, VK_DELETE)) {
		int i = iclamp(a->curve_point, 0, c->n - 1);
		memmove(&c->p[i], &c->p[i + 1], (size_t)(c->n - i - 1) * sizeof c->p[0]);
		c->n--;
		a->curve_point = iclamp(i, 0, c->n - 1);
		*changed = *commit = true;
	}
}

/* ---- the selected point, in levels ---- */

static int point_field(App *a, Rect body, int y, int pad, int fh, const char *label, int which, float *v, float lo, float hi) {
	Ui *u = &a->ui;
	draw_text(&u->fb, rect_make(body.x0 + pad, y, body.x1 - pad - S(u, 80), y + fh), label, FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	Rect field = rect_make(body.x1 - pad - S(u, 74), y, body.x1 - pad, y + fh);
	return ui_number(u, uid("pp.curvefield", which), field, v, lo, hi, (hi - lo) / 300.0f, "", 0);
}

static void point_fields(App *a, Rect body, Rect content, int *y, int pad, int fh, Adjust *next, int ch, bool *changed, bool *commit) {
	Ui *u = &a->ui;
	CurveChannel *c = &next->curve[ch];
	int idx = iclamp(a->curve_point, 0, imax(0, c->n - 1));
	CurvePoint *p = &c->p[idx];
	float in = p->input * 255.0f, out = p->output * 255.0f;
	float lo = idx > 0 ? c->p[idx - 1].input * 255.0f + 0.5f : 0.0f;
	float hi = idx + 1 < c->n ? c->p[idx + 1].input * 255.0f - 0.5f : 255.0f;
	bool live = *y >= content.y0 && *y + 2 * (fh + S(u, 8)) <= content.y1;
	int ri = 0, ro = 0;
	if (live) {
		ri = point_field(a, body, *y, pad, fh, "Input", 1, &in, lo, hi);
		ro = point_field(a, body, *y + fh + S(u, 8), pad, fh, "Output", 2, &out, 0, 255);
	}
	*y += 2 * (fh + S(u, 8));
	if (!ri && !ro) return;
	float ni = between(in / 255.0f, 0, 1), no = fclamp(out / 255.0f, 0, 1);
	if (ni != p->input || no != p->output) {
		p->input = ni;
		p->output = no;
		*changed = true;
	}
	if (ri == 2 || ro == 2) *commit = true;
}

void app_props_curves(App *a, Rect body, Rect content, int *y, Adjust *next, bool *changed, bool *commit) {
	Ui *u = &a->ui;
	int pad = S(u, 12), fh = S(u, 24);
	int ch = iclamp(a->adj_channel, 0, 3);
	CurveChannel *c = &next->curve[ch];
	if (c->n < 2) curve_identity(c);
	int size = imax(imin(body.x1 - body.x0 - pad * 2, S(u, 190)), S(u, 60));
	Rect g = rect_make(body.x0 + pad, *y, body.x0 + pad + size, *y + size);
	bool live = *y >= content.y0 && *y + size <= content.y1;
	draw_curve_graph(a, g, c, iclamp(a->curve_point, 0, c->n - 1));
	curve_graph_input(a, g, next, ch, live, changed, commit);
	*y += size + S(u, 10);
	a->curve_point = iclamp(a->curve_point, 0, c->n - 1);
	point_fields(a, body, content, y, pad, fh, next, ch, changed, commit);
}
