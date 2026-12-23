/* Pen tools & Paths panel. In Shape mode the path being drawn is a document path named PEN_SHAPE, so that every point can
 * be undone, and a shape of the Vector layer that follows it; when it is closed only the shape stays. */
#define PC_MEM_TAG MEM_UI
#include "app_vec.h"
#include "ops_vector.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

#define PEN_SHAPE "Pen Shape"

static struct {
	bool dragging;
	int drag_sub, drag_pt, drag_mode; /* 0=anchor, 1=in, 2=out, 3=whole_path, 4=freeform */
	double last_x, last_y;
	int mode; /* 0=Shape, 1=Path */
	const char *step;
	int item;       /* the shape that follows the path, in layer; -1: none yet */
	uint64_t layer;
	float *trail;   /* the line drawn by hand: x, y */
	int ntrail, room;
} g_pen = { .item = -1 };

static bool is_pen_tool(Tool t) {
	return t >= TOOL_PEN && t <= TOOL_DIRECT_SEL;
}

static int pen_shape_path(const Document *d) {
	for (int i = 0; d && i < d->npaths; i++) if (!strcmp(d->paths[i]->name, PEN_SHAPE)) return i;
	return -1;
}

static bool same_outline(const PathData *a, const PathData *b) {
	if (a->nsub != b->nsub) return false;
	for (int k = 0; k < a->nsub; k++)
		if (a->subs[k].n != b->subs[k].n || memcmp(a->subs[k].pts, b->subs[k].pts, (size_t)a->subs[k].n * sizeof a->subs[k].pts[0])) return false;
	return true;
}

/* Found by its outline, not remembered: an undo may have brought back an earlier path and its shape. */
static void find_shape(App *a, int pi) {
	const Document *d = a->s.doc;
	g_pen.item = -1;
	for (int i = d->nlayers - 1; i >= 0 && g_pen.item < 0; i--) {
		if (!vec_can_edit(&a->s, i)) continue;
		for (int k = shape_count(d->layers[i]->shape) - 1; k >= 0; k--) {
			const ShapeData *it = shape_item(d->layers[i]->shape, k);
			if (it->kind == SHAPE_CUSTOM && it->custom_path && same_outline(it->custom_path, d->paths[pi])) { g_pen.item = k; g_pen.layer = d->layers[i]->id; break; }
		}
	}
}

/* The shape follows the path; step: one step in History for both, NULL while the pointer is down. */
static void follow(App *a, int pi, const char *step) {
	const PathData *pd = a->s.doc->paths[pi];
	if (g_pen.mode == 0 && pd->nsub && pd->subs[0].n >= 2) {
		int li = g_pen.item >= 0 ? doc_find_layer_by_id(a->s.doc, g_pen.layer) : -1;
		if (li < 0 || g_pen.item >= shape_count(a->s.doc->layers[li]->shape)) li = -1;
		g_pen.item = app_vec_put_path(a, pd, li, g_pen.item, false, NULL);
		g_pen.layer = doc_active(a->s.doc)->id;
	}
	if (step) history_push(&a->s, step);
}

static int ensure_active_path(App *a) {
	Document *d = a->s.doc;
	if (!d) return -1;
	if (d->npaths <= 0) return doc_add_path(&a->s, "Work Path");
	return iclamp(d->active_path, 0, d->npaths - 1);
}

/* The path the pen adds to. */
static int pen_path(App *a) {
	if (g_pen.mode == 1) return ensure_active_path(a);
	int pi = pen_shape_path(a->s.doc);
	if (pi < 0) pi = doc_add_path(&a->s, PEN_SHAPE);
	if (pi >= 0) { a->s.doc->active_path = pi; find_shape(a, pi); }
	return pi;
}

static bool hit_anchor(const App *a, const PathData *pd, double dx, double dy, int *os, int *op, int *om) {
	double tol = 8.0 / fmax(0.1, a->zoom);
	for (int s = 0; s < pd->nsub; s++) {
		const PathSubpath *sp = &pd->subs[s];
		for (int i = 0; i < sp->n; i++) {
			const PathAnchor *pt = &sp->pts[i];
			if (pt->has_out && hypot(dx - pt->ox, dy - pt->oy) <= tol) { *os = s; *op = i; *om = 2; return true; }
			if (pt->has_in && hypot(dx - pt->ix, dy - pt->iy) <= tol) { *os = s; *op = i; *om = 1; return true; }
			if (hypot(dx - pt->ax, dy - pt->ay) <= tol) { *os = s; *op = i; *om = 0; return true; }
		}
	}
	return false;
}

static void hold(int sub, int pt, int mode, const char *step, double dx, double dy) {
	g_pen.dragging = true;
	g_pen.drag_sub = sub; g_pen.drag_pt = pt; g_pen.drag_mode = mode;
	g_pen.step = step;
	g_pen.last_x = dx; g_pen.last_y = dy;
}

static bool press_pen(App *a, double dx, double dy) {
	int pi = pen_path(a);
	if (pi < 0) return false;
	const PathData *pd = a->s.doc->paths[pi];
	int last = pd->nsub - 1;
	const PathSubpath *sp = last >= 0 ? &pd->subs[last] : NULL;
	if (sp && !sp->closed && sp->n >= 2 && hypot(dx - sp->pts[0].ax, dy - sp->pts[0].ay) <= 10.0 / fmax(0.1, a->zoom)) {
		if (g_pen.mode == 1) { path_close_subpath(&a->s, pi); return true; }
		doc_path_mut(a->s.doc, pi)->subs[last].closed = true;
		follow(a, pi, NULL);
		doc_drop_path(&a->s, pi); /* the next click begins another shape */
		history_push(&a->s, "New Shape");
		return true;
	}
	if (!path_put_anchor(&a->s, pi, (float)dx, (float)dy, (float)dx, (float)dy, (float)dx, (float)dy, false, true)) return false;
	follow(a, pi, NULL);
	pd = a->s.doc->paths[pi];
	hold(pd->nsub - 1, pd->subs[pd->nsub - 1].n - 1, 2, "Add Anchor Point", dx, dy);
	return true;
}

static void trail_add(double x, double y) {
	if (g_pen.ntrail >= g_pen.room) { g_pen.room = imax(1024, g_pen.room * 2); g_pen.trail = xrealloc(g_pen.trail, (size_t)g_pen.room * 2 * sizeof(float)); }
	g_pen.trail[g_pen.ntrail * 2] = (float)x;
	g_pen.trail[g_pen.ntrail++ * 2 + 1] = (float)y;
	g_pen.last_x = x; g_pen.last_y = y;
}

/* A line drawn by hand becomes few smooth curves; ended near its beginning it is closed. */
static void trail_done(App *a) {
	const float *t = g_pen.trail;
	int n = g_pen.ntrail;
	bool closed = n > 8 && hypot(t[0] - t[n * 2 - 2], t[1] - t[n * 2 - 1]) * a->zoom < 16.0 * a->ui.sc;
	PathData *pd = xcalloc(1, sizeof *pd);
	pd->refs = 1;
	pd->nsub = 1;
	float tol = (float)fmax(g_vec.smooth * 2.0 / a->zoom, 0.3);
	if (n >= 3 && op_points_to_subpath(t, n, closed, tol, &pd->subs[0])) {
		if (g_pen.mode == 0) app_vec_put_path(a, pd, -1, 0, !closed, "Freehand Shape");
		else {
			int pi = ensure_active_path(a);
			PathData *mp = pi < 0 ? NULL : doc_path_mut(a->s.doc, pi);
			if (mp && mp->nsub < PATH_MAX_SUBPATHS) { mp->subs[mp->nsub++] = pd->subs[0]; history_push(&a->s, "Freehand Path"); }
		}
	}
	path_release(pd);
	g_pen.ntrail = 0;
}

bool app_pen_press(App *a, int sx, int sy, int button, int mods) {
	(void)mods;
	if (button != 0 || !a->s.doc || !is_pen_tool(a->s.tool)) return false;
	double dx, dy;
	app_scr_to_doc(a, sx + 0.5, sy + 0.5, &dx, &dy);
	Tool t = a->s.tool;
	if (t == TOOL_PEN) return press_pen(a, dx, dy);
	if (t == TOOL_PEN_FREEFORM) {
		g_pen.ntrail = 0;
		hold(0, 0, 4, NULL, dx, dy);
		trail_add(dx, dy);
		return true;
	}
	int pi = ensure_active_path(a);
	if (pi < 0) return false;
	int sub = 0, pt = 0, mode = 0;
	if (!hit_anchor(a, a->s.doc->paths[pi], dx, dy, &sub, &pt, &mode)) return false;
	if (g_pen.mode == 0) find_shape(a, pi);
	if (t == TOOL_PEN_DEL) { path_delete_anchor(&a->s, pi, sub, pt); return true; }
	if (t == TOOL_PEN_CONVERT) {
		PathAnchor *an = &doc_path_mut(a->s.doc, pi)->subs[sub].pts[pt];
		an->smooth = !an->smooth;
		if (!an->smooth) { an->has_in = an->has_out = false; an->ix = an->ox = an->ax; an->iy = an->oy = an->ay; }
		history_push(&a->s, "Convert Anchor Point");
		return true;
	}
	if (t != TOOL_DIRECT_SEL && t != TOOL_PATH_SEL) return false;
	hold(sub, pt, t == TOOL_PATH_SEL ? 3 : mode, t == TOOL_PATH_SEL ? "Move Path" : "Move Anchor Point", dx, dy);
	return true;
}

bool app_pen_motion(App *a, double sx, double sy, int mods) {
	(void)mods;
	if (!g_pen.dragging || !a->s.doc) return false;
	double dx, dy;
	app_scr_to_doc(a, sx + 0.5, sy + 0.5, &dx, &dy);
	if (g_pen.drag_mode == 4) {
		if (hypot(dx - g_pen.last_x, dy - g_pen.last_y) * a->zoom >= 2.0 && g_pen.ntrail < 1 << 17) trail_add(dx, dy);
		return true;
	}
	if (a->s.doc->npaths <= 0) return true;
	int pi = iclamp(a->s.doc->active_path, 0, a->s.doc->npaths - 1);
	if (g_pen.drag_mode == 3) {
		PathData *mp = doc_path_mut(a->s.doc, pi);
		float ddx = (float)(dx - g_pen.last_x), ddy = (float)(dy - g_pen.last_y);
		for (int s = 0; s < mp->nsub; s++)
			for (int i = 0; i < mp->subs[s].n; i++) {
				PathAnchor *an = &mp->subs[s].pts[i];
				an->ax += ddx; an->ay += ddy; an->ix += ddx; an->iy += ddy; an->ox += ddx; an->oy += ddy;
			}
		g_pen.last_x = dx; g_pen.last_y = dy;
		return true;
	}
	if (g_pen.drag_mode == 2 && hypot(dx - g_pen.last_x, dy - g_pen.last_y) * a->zoom < 3.0) return true; /* a click makes a corner */
	path_move_anchor(&a->s, pi, g_pen.drag_sub, g_pen.drag_pt, (float)dx, (float)dy, g_pen.drag_mode);
	if (a->s.tool == TOOL_PEN) follow(a, pi, NULL);
	return true;
}

bool app_pen_release(App *a, int sx, int sy, int mods) {
	(void)sx; (void)sy; (void)mods;
	if (!g_pen.dragging) return false;
	g_pen.dragging = false;
	if (!a->s.doc) return true;
	if (g_pen.drag_mode == 4) trail_done(a);
	else if (a->s.doc->npaths > 0 && g_pen.step) history_push(&a->s, g_pen.step);
	return true;
}

/* Enter or Escape: the open path is finished as it is. */
bool app_pen_key(App *a, int vk, int mods) {
	if (!a->s.doc || a->s.tool != TOOL_PEN || mods || (vk != VK_RETURN && vk != VK_ESCAPE) || g_pen.dragging || g_pen.mode) return false;
	int pi = pen_shape_path(a->s.doc);
	if (pi < 0) return false;
	doc_drop_path(&a->s, pi);
	history_push(&a->s, "New Shape");
	return true;
}

static void line_to(App *a, double x0, double y0, double x1, double y1) {
	double sx0, sy0, sx1, sy1;
	app_doc_to_scr(a, x0, y0, &sx0, &sy0);
	app_doc_to_scr(a, x1, y1, &sx1, &sy1);
	draw_line(&a->ui.fb, (float)sx0, (float)sy0, (float)sx1, (float)sy1, 1.2f * a->ui.sc, a->ui.t.accent);
}

static void curve(App *a, const PathAnchor *p0, const PathAnchor *p1) {
	bool bent = p0->has_out || p1->has_in;
	double ox = p0->has_out ? p0->ox : p0->ax, oy = p0->has_out ? p0->oy : p0->ay, ix = p1->has_in ? p1->ix : p1->ax, iy = p1->has_in ? p1->iy : p1->ay;
	double px = p0->ax, py = p0->ay;
	for (int k = 1, n = bent ? 24 : 1; k <= n; k++) {
		double t = (double)k / n, u = 1 - t;
		double x = bent ? u * u * u * p0->ax + 3 * u * u * t * ox + 3 * u * t * t * ix + t * t * t * p1->ax : p1->ax;
		double y = bent ? u * u * u * p0->ay + 3 * u * u * t * oy + 3 * u * t * t * iy + t * t * t * p1->ay : p1->ay;
		line_to(a, px, py, x, y);
		px = x; py = y;
	}
}

static void draw_anchor(App *a, const PathAnchor *an) {
	Fb *fb = &a->ui.fb;
	double sx, sy;
	float r = 3.0f * a->ui.sc;
	for (int h = 0; h < 2; h++) {
		if (!(h ? an->has_out : an->has_in)) continue;
		float hx = h ? an->ox : an->ix, hy = h ? an->oy : an->iy;
		line_to(a, an->ax, an->ay, hx, hy);
		app_doc_to_scr(a, hx, hy, &sx, &sy);
		fill_circle(fb, (float)sx, (float)sy, r, a->ui.t.accent);
	}
	app_doc_to_scr(a, an->ax, an->ay, &sx, &sy);
	Rect b = rect_make((int)lround(sx - r), (int)lround(sy - r), (int)lround(sx + r), (int)lround(sy + r));
	fill_rect(fb, b, rgb(255, 255, 255));
	stroke_rrect(fb, b, 0, fmax2(1.0f, a->ui.sc), a->ui.t.accent);
}

void app_pen_draw_overlay(App *a) {
	Tool t = a->s.tool;
	if (!a->s.doc || !is_pen_tool(t)) return;
	for (int i = 1; g_pen.dragging && g_pen.drag_mode == 4 && i < g_pen.ntrail; i++)
		line_to(a, g_pen.trail[i * 2 - 2], g_pen.trail[i * 2 - 1], g_pen.trail[i * 2], g_pen.trail[i * 2 + 1]);
	bool draws = t == TOOL_PEN || t == TOOL_PEN_FREEFORM;
	int pi = draws && g_pen.mode == 0 ? pen_shape_path(a->s.doc) : a->s.doc->npaths > 0 ? iclamp(a->s.doc->active_path, 0, a->s.doc->npaths - 1) : -1;
	if (pi < 0) return;
	const PathData *pd = a->s.doc->paths[pi];
	for (int s = 0; s < pd->nsub; s++) {
		const PathSubpath *sp = &pd->subs[s];
		for (int i = 0; i < (sp->closed ? sp->n : sp->n - 1); i++) curve(a, &sp->pts[i], &sp->pts[(i + 1) % sp->n]);
		for (int i = 0; i < sp->n; i++) draw_anchor(a, &sp->pts[i]);
	}
	const PathSubpath *last = pd->nsub ? &pd->subs[pd->nsub - 1] : NULL;
	if (t != TOOL_PEN || g_pen.dragging || !last || last->closed || !last->n || !rect_contains(a->canvas_r, a->ui.mx, a->ui.my)) return;
	double x, y; /* what a click here would add */
	app_scr_to_doc(a, a->ui.mx + 0.5, a->ui.my + 0.5, &x, &y);
	PathAnchor to = { .ax = (float)x, .ay = (float)y };
	curve(a, &last->pts[last->n - 1], &to);
}

bool app_pen_options_bar(App *a, Rect bar, int x) {
	if (!is_pen_tool(a->s.tool)) return false;
	Ui *u = &a->ui;
	int pi = a->s.doc && a->s.doc->npaths > 0 ? iclamp(a->s.doc->active_path, 0, a->s.doc->npaths - 1) : -1;
	static const char *modes[] = { "Shape", "Path" };
	x = gui_label_at(a, x, bar, "Mode:");
	ui_dropdown(u, uid("pn.mode", 0), gui_field_at(a, &x, bar, S(u, 78)), modes, 2, &g_pen.mode, NULL);
	if (a->s.tool == TOOL_PEN_FREEFORM) {
		x = gui_label_at(a, x, bar, "Smooth:");
		ui_number(u, uid("pn.sm", 0), gui_field_at(a, &x, bar, S(u, 52)), &g_vec.smooth, 0.4f, 30, 0.05f, "px", 1);
	}
	if (g_pen.mode == 0) { app_vec_paint_bar(a, bar, &x); return true; }
	if (ui_text_button(u, uid("pn.new", 0), gui_field_at(a, &x, bar, S(u, 76)), "New Path", false, a->s.doc != NULL)) doc_add_path(&a->s, NULL);
	if (ui_text_button(u, uid("pn.shp", 0), gui_field_at(a, &x, bar, S(u, 80)), "To Shape", false, pi >= 0) && pi >= 0) app_vec_put_path(a, a->s.doc->paths[pi], -1, 0, false, "Path to Shape");
	if (ui_text_button(u, uid("pn.sel", 0), gui_field_at(a, &x, bar, S(u, 84)), "Selection", false, pi >= 0))
		path_to_selection(&a->s, pi, SEL_NEW, true);
	if (ui_text_button(u, uid("pn.fill", 0), gui_field_at(a, &x, bar, S(u, 52)), "Fill", false, pi >= 0))
		path_fill(&a->s, pi);
	if (ui_text_button(u, uid("pn.str", 0), gui_field_at(a, &x, bar, S(u, 60)), "Stroke", false, pi >= 0))
		path_stroke(&a->s, pi, 2.0f);
	return true;
}

void app_pen_panel_paths(App *a, Rect body) {
	Ui *u = &a->ui;
	Document *d = a->s.doc;
	int pad = S(u, 6), rh = S(u, 26), y = body.y0 + pad;
	if (d) {
		for (int i = 0; i < d->npaths; i++) {
			Rect row = rect_xywh(body.x0 + S(u, 4), y, rect_w(body) - S(u, 8), rh);
			if (i == d->active_path) fill_rect(&u->fb, row, u->t.row_selected);
			else if (ui_hover(u, row)) fill_rect(&u->fb, row, u->t.hover);
			draw_text(&u->fb, rect_make(row.x0 + S(u, 10), row.y0, row.x1 - S(u, 6), row.y1), d->paths[i]->name, FONT_BODY, u->t.text, ALIGN_LEFT);
			if (ui_clicked(u, uid("ph.row", i), row)) d->active_path = i;
			y += rh;
		}
	}
	int by = body.y1 - S(u, 30), bx = body.x1 - S(u, 10);
	bool has_p = d && d->npaths > 0;
	if (ui_icon_button(u, uid("ph.fdel", 0), rect_xywh(bx - S(u, 24), by, S(u, 24), S(u, 24)), "trash", false, has_p))
		doc_delete_path(&a->s, d->active_path);
	bx -= S(u, 28);
	if (ui_icon_button(u, uid("ph.fnew", 0), rect_xywh(bx - S(u, 24), by, S(u, 24), S(u, 24)), "square-plus", false, d != NULL))
		doc_add_path(&a->s, NULL);
	bx -= S(u, 28);
	if (ui_icon_button(u, uid("ph.fshp", 0), rect_xywh(bx - S(u, 24), by, S(u, 24), S(u, 24)), "pentagon", false, has_p))
		app_vec_put_path(a, d->paths[d->active_path], -1, 0, false, "Path to Shape");
	bx -= S(u, 28);
	if (ui_icon_button(u, uid("ph.ffromsel", 0), rect_xywh(bx - S(u, 24), by, S(u, 24), S(u, 24)), "pen-tool", false, d && d->has_selection))
		selection_to_path(&a->s, 1.25f);
	bx -= S(u, 28);
	if (ui_icon_button(u, uid("ph.fsel", 0), rect_xywh(bx - S(u, 24), by, S(u, 24), S(u, 24)), "square-dashed", false, has_p))
		path_to_selection(&a->s, d->active_path, SEL_NEW, true);
}
