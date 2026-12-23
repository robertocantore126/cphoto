/* What is drawn over the canvas for the selected shapes: their outline, the box with its handles, their points. */
#define PC_MEM_TAG MEM_UI
#include "app_vec.h"
#include "ops_vector.h"
#include "ops_vector_poly.h"
#include <math.h>

enum { OUTLINES = 24 }; /* more selected shapes than this show only their box */

static void seg(App *a, double x0, double y0, double x1, double y1, Color c) {
	double sx0, sy0, sx1, sy1;
	app_doc_to_scr(a, x0, y0, &sx0, &sy0);
	app_doc_to_scr(a, x1, y1, &sx1, &sy1);
	draw_line(&a->ui.fb, (float)sx0, (float)sy0, (float)sx1, (float)sy1, 1.2f * a->ui.sc, c);
}

static void outline(App *a, const PathData *pd) {
	Poly pl = { 0 };
	double least = 2.0 / a->zoom; /* pieces shorter than two pixels of the screen are drawn together */
	for (int k = 0; k < pd->nsub; k++) {
		vec_flatten(&pd->subs[k], &pl);
		if (pl.n < 2) continue;
		VPt from = pl.pts[0];
		for (int i = 1; i <= pl.n; i++) {
			bool end = i == pl.n;
			if (end && !pl.closed) break;
			VPt to = pl.pts[end ? 0 : i];
			if (i < pl.n - 1 && hypot(to.x - from.x, to.y - from.y) < least) continue;
			seg(a, from.x, from.y, to.x, to.y, a->ui.t.accent);
			from = to;
		}
	}
	xfree(pl.pts);
}

static void knob(App *a, double sx, double sy, bool round, bool on) {
	Fb *fb = &a->ui.fb;
	float r = 4.0f * a->ui.sc;
	Color in = on ? a->ui.t.accent : rgb(255, 255, 255);
	if (round) {
		fill_circle(fb, (float)sx, (float)sy, r + a->ui.sc, a->ui.t.accent);
		fill_circle(fb, (float)sx, (float)sy, r - 0.2f, in);
		return;
	}
	Rect b = rect_make((int)lround(sx - r), (int)lround(sy - r), (int)lround(sx + r), (int)lround(sy + r));
	fill_rect(fb, b, in);
	stroke_rrect(fb, b, 0, fmax2(1.0f, a->ui.sc), a->ui.t.accent);
}

static void points(App *a, const PathData *pd) {
	for (int k = 0; k < pd->nsub; k++)
		for (int i = 0; i < pd->subs[k].n; i++) {
			const PathAnchor *p = &pd->subs[k].pts[i];
			bool on = k == g_vec.sub && i == g_vec.at;
			double x, y;
			for (int h = 0; h < 2; h++) {
				if (!(h ? p->has_out : p->has_in)) continue;
				float hx = h ? p->ox : p->ix, hy = h ? p->oy : p->iy;
				seg(a, p->ax, p->ay, hx, hy, a->ui.t.accent);
				app_doc_to_scr(a, hx, hy, &x, &y);
				fill_circle(&a->ui.fb, (float)x, (float)y, 3.2f * a->ui.sc, a->ui.t.accent);
			}
			app_doc_to_scr(a, p->ax, p->ay, &x, &y);
			knob(a, x, y, false, on);
		}
}

static void box(App *a, const VecFrame *f) {
	double x[9], y[9];
	for (int h = 0; h <= VEC_TURN; h++) vec_handle_at(a, f, h, &x[h], &y[h]);
	bool small = hypot(x[4] - x[0], y[4] - y[0]) < 30.0 * a->ui.sc;
	for (int h = 0; h < 8; h += 2)
		draw_line(&a->ui.fb, (float)x[h], (float)y[h], (float)x[(h + 2) & 7], (float)y[(h + 2) & 7], fmax2(1.0f, a->ui.sc), a->ui.t.accent);
	if (g_vec.hold != VH_NONE || g_vec.repeat) return;
	draw_line(&a->ui.fb, (float)x[1], (float)y[1], (float)x[VEC_TURN], (float)y[VEC_TURN], fmax2(1.0f, a->ui.sc), a->ui.t.accent);
	for (int h = 0; h <= VEC_TURN; h++) if (!small || h == VEC_TURN || !(h & 1)) knob(a, x[h], y[h], h == VEC_TURN, false);
}

static void turning_point(App *a) {
	double x, y;
	float r = 7.0f * a->ui.sc;
	app_doc_to_scr(a, g_vec.rep.x, g_vec.rep.y, &x, &y);
	for (int k = 0; k < 2; k++) {
		Color c = k ? a->ui.t.accent : rgba(0, 0, 0, 160);
		float w = (k ? 1.6f : 3.6f) * a->ui.sc;
		stroke_circle(&a->ui.fb, (float)x, (float)y, r, w, c);
		draw_line(&a->ui.fb, (float)x - r * 1.7f, (float)y, (float)x + r * 1.7f, (float)y, w, c);
		draw_line(&a->ui.fb, (float)x, (float)y - r * 1.7f, (float)x, (float)y + r * 1.7f, w, c);
	}
}

void app_vec_draw(App *a) {
	Tool t = a->s.tool;
	app_vec_repeat_sync(a);
	int idx = vec_is_tool(t) || vec_is_point_tool(t) || t == TOOL_GRADIENT ? app_vec_layer(a) : -1;
	if (idx < 0) return;
	const ShapeData *all = a->s.doc->layers[idx]->shape;
	int n = shape_count(all), many = vec_picked(&g_vec.pick, n);
	if (!many) return;
	PathData *pd = xmalloc(sizeof *pd);
	for (int i = 0; i < n && many <= OUTLINES && !vec_is_draw_tool(t); i++) { /* over what was just drawn the box is enough */
		if (!g_vec.pick.on[i]) continue;
		op_shape_to_path(shape_item(all, i), pd);
		outline(a, pd);
		if (vec_is_point_tool(t) && i == g_vec.last) points(a, pd);
	}
	xfree(pd);
	VecFrame f;
	if (!vec_is_point_tool(t) && t != TOOL_GRADIENT && vec_frame_of(all, &g_vec.pick, &f)) box(a, &f);
	if (g_vec.repeat) turning_point(a);
}
