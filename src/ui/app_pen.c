/* Pen tools & Paths panel (TO9, CPHOTO_PEN_PATHS). */
#define PC_MEM_TAG MEM_UI
#include "app.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static struct {
	bool dragging;
	int drag_sub, drag_pt, drag_mode; /* 0=anchor, 1=in, 2=out, 3=whole_path, 4=freeform */
	double last_x, last_y;
	int mode; /* 0=Shape, 1=Path */
	int fill_kind; /* 0=None, 1=Solid, 2=Gradient */
	uint64_t shape_layer_id;
} g_pen = { .mode = 0, .fill_kind = 1 };

static bool is_pen_tool(Tool t) {
	return t >= TOOL_PEN && t <= TOOL_DIRECT_SEL;
}

static int find_pen_shape_layer(const Document *d) {
	if (!d || g_pen.shape_layer_id == 0) return -1;
	for (int i = 0; i < d->nlayers; i++)
		if (d->layers[i]->id == g_pen.shape_layer_id && d->layers[i]->kind == LAYER_SHAPE) return i;
	return -1;
}

static void sync_pen_shape(App *a, int pi, bool commit) {
	if (g_pen.mode != 0 || !a->s.doc) return;
	int li = find_pen_shape_layer(a->s.doc);
	if (li < 0) {
		if (path_to_shape_layer(&a->s, pi, g_pen.fill_kind, NULL)) {
			li = a->s.doc->active;
			if (li >= 0 && li < a->s.doc->nlayers) g_pen.shape_layer_id = a->s.doc->layers[li]->id;
		}
		return;
	}
	shape_sync_from_path(&a->s, li, pi, commit);
}

static int ensure_active_path(App *a) {
	Document *d = a->s.doc;
	if (!d) return -1;
	if (d->npaths <= 0) return doc_add_path(&a->s, "Work Path");
	return iclamp(d->active_path, 0, d->npaths - 1);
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

bool app_pen_press(App *a, int sx, int sy, int button, int mods) {
	(void)mods;
	if (button != 0 || !a->s.doc || !is_pen_tool(a->s.tool)) return false;
	double dx, dy;
	app_scr_to_doc(a, sx + 0.5, sy + 0.5, &dx, &dy);
	int pi = ensure_active_path(a);
	if (pi < 0) return false;
	const PathData *pd = a->s.doc->paths[pi];
	Tool t = a->s.tool;
	if (t == TOOL_PEN) {
		if (pd->nsub > 0 && !pd->subs[pd->nsub - 1].closed && pd->subs[pd->nsub - 1].n >= 2) {
			const PathAnchor *first = &pd->subs[pd->nsub - 1].pts[0];
			if (hypot(dx - first->ax, dy - first->ay) <= 10.0 / fmax(0.1, a->zoom)) {
				path_close_subpath(&a->s, pi);
				sync_pen_shape(a, pi, true);
				return true;
			}
		}
		path_add_anchor(&a->s, pi, (float)dx, (float)dy, (float)dx, (float)dy, (float)dx, (float)dy, false, true);
		sync_pen_shape(a, pi, false);
		const PathSubpath *sp = &a->s.doc->paths[pi]->subs[a->s.doc->paths[pi]->nsub - 1];
		g_pen.dragging = true;
		g_pen.drag_sub = a->s.doc->paths[pi]->nsub - 1;
		g_pen.drag_pt = sp->n - 1;
		g_pen.drag_mode = 2;
		return true;
	}
	if (t == TOOL_PEN_FREEFORM) {
		path_add_anchor(&a->s, pi, (float)dx, (float)dy, (float)dx, (float)dy, (float)dx, (float)dy, false, false);
		sync_pen_shape(a, pi, false);
		g_pen.dragging = true; g_pen.last_x = dx; g_pen.last_y = dy; g_pen.drag_mode = 4;
		return true;
	}
	int sub = 0, pt = 0, mode = 0;
	if (hit_anchor(a, pd, dx, dy, &sub, &pt, &mode)) {
		if (t == TOOL_PEN_DEL) { path_delete_anchor(&a->s, pi, sub, pt); sync_pen_shape(a, pi, true); return true; }
		if (t == TOOL_PEN_CONVERT) {
			PathData *mp = doc_path_mut(a->s.doc, pi);
			PathAnchor *an = &mp->subs[sub].pts[pt];
			an->smooth = !an->smooth;
			if (!an->smooth) { an->has_in = an->has_out = false; an->ix = an->ox = an->ax; an->iy = an->oy = an->ay; }
			history_push(&a->s, "Convert Anchor Point");
			sync_pen_shape(a, pi, true);
			return true;
		}
		if (t == TOOL_DIRECT_SEL || t == TOOL_PATH_SEL) {
			g_pen.dragging = true; g_pen.drag_sub = sub; g_pen.drag_pt = pt;
			g_pen.drag_mode = (t == TOOL_PATH_SEL) ? 3 : mode;
			g_pen.last_x = dx; g_pen.last_y = dy;
			return true;
		}
	}
	return false;
}

bool app_pen_motion(App *a, double sx, double sy, int mods) {
	(void)mods;
	if (!g_pen.dragging || !a->s.doc) return false;
	double dx, dy;
	app_scr_to_doc(a, sx + 0.5, sy + 0.5, &dx, &dy);
	int pi = iclamp(a->s.doc->active_path, 0, a->s.doc->npaths - 1);
	if (g_pen.drag_mode == 4) {
		if (hypot(dx - g_pen.last_x, dy - g_pen.last_y) >= 10.0) {
			path_add_anchor(&a->s, pi, (float)dx, (float)dy, (float)dx, (float)dy, (float)dx, (float)dy, false, false);
			sync_pen_shape(a, pi, false);
			g_pen.last_x = dx; g_pen.last_y = dy;
		}
		return true;
	}
	if (g_pen.drag_mode == 3) {
		PathData *mp = doc_path_mut(a->s.doc, pi);
		float ddx = (float)(dx - g_pen.last_x), ddy = (float)(dy - g_pen.last_y);
		for (int s = 0; s < mp->nsub; s++)
			for (int i = 0; i < mp->subs[s].n; i++) {
				PathAnchor *an = &mp->subs[s].pts[i];
				an->ax += ddx; an->ay += ddy; an->ix += ddx; an->iy += ddy; an->ox += ddx; an->oy += ddy;
			}
		sync_pen_shape(a, pi, false);
		g_pen.last_x = dx; g_pen.last_y = dy;
		return true;
	}
	path_move_anchor(&a->s, pi, g_pen.drag_sub, g_pen.drag_pt, (float)dx, (float)dy, g_pen.drag_mode);
	sync_pen_shape(a, pi, false);
	return true;
}

bool app_pen_release(App *a, int sx, int sy, int mods) {
	(void)sx; (void)sy; (void)mods;
	if (!g_pen.dragging) return false;
	g_pen.dragging = false;
	if (a->s.doc && a->s.doc->npaths > 0) {
		int pi = iclamp(a->s.doc->active_path, 0, a->s.doc->npaths - 1);
		if (g_pen.drag_mode == 4) path_close_subpath(&a->s, pi);
		if (g_pen.drag_mode == 3) history_push(&a->s, "Move Path");
		sync_pen_shape(a, pi, true);
	}
	return true;
}

static void draw_line_fb(Fb *fb, double x0, double y0, double x1, double y1, Color c) {
	int steps = imax(1, (int)ceil(hypot(x1 - x0, y1 - y0)));
	for (int i = 0; i <= steps; i++) {
		double t = (double)i / steps;
		int px = (int)llround(x0 + (x1 - x0) * t), py = (int)llround(y0 + (y1 - y0) * t);
		if (px >= fb->clip.x0 && py >= fb->clip.y0 && px < fb->clip.x1 && py < fb->clip.y1)
			fb->px[(size_t)py * fb->w + px] = c;
	}
}

void app_pen_draw_overlay(App *a) {
	if (!a->s.doc || a->s.doc->npaths <= 0) return;
	if (!is_pen_tool(a->s.tool)) return;
	int pi = iclamp(a->s.doc->active_path, 0, a->s.doc->npaths - 1);
	const PathData *pd = a->s.doc->paths[pi];
	Fb *fb = &a->ui.fb;
	Color lc = a->ui.t.accent;
	for (int s = 0; s < pd->nsub; s++) {
		const PathSubpath *sp = &pd->subs[s];
		int segs = sp->closed ? sp->n : sp->n - 1;
		for (int i = 0; i < segs; i++) {
			const PathAnchor *p0 = &sp->pts[i], *p1 = &sp->pts[(i + 1) % sp->n];
			double px0 = p0->ax, py0 = p0->ay;
			for (int k = 1; k <= 12; k++) {
				float t = k / 12.0f, u = 1.0f - t;
				float x1 = p0->has_out || p1->has_in
					? u*u*u*p0->ax + 3*u*u*t*(p0->has_out ? p0->ox : p0->ax) + 3*u*t*t*(p1->has_in ? p1->ix : p1->ax) + t*t*t*p1->ax
					: p0->ax + (p1->ax - p0->ax) * t;
				float y1 = p0->has_out || p1->has_in
					? u*u*u*p0->ay + 3*u*u*t*(p0->has_out ? p0->oy : p0->ay) + 3*u*t*t*(p1->has_in ? p1->iy : p1->ay) + t*t*t*p1->ay
					: p0->ay + (p1->ay - p0->ay) * t;
				double sx0, sy0, sx1, sy1;
				app_doc_to_scr(a, px0, py0, &sx0, &sy0);
				app_doc_to_scr(a, x1, y1, &sx1, &sy1);
				draw_line_fb(fb, sx0, sy0, sx1, sy1, lc);
				px0 = x1; py0 = y1;
			}
		}
		for (int i = 0; i < sp->n; i++) {
			const PathAnchor *an = &sp->pts[i];
			double sx, sy;
			app_doc_to_scr(a, an->ax, an->ay, &sx, &sy);
			if (an->has_in) {
				double hx, hy;
				app_doc_to_scr(a, an->ix, an->iy, &hx, &hy);
				draw_line_fb(fb, sx, sy, hx, hy, lc);
				fill_rect(fb, rect_xywh((int)hx - 2, (int)hy - 2, 4, 4), lc);
			}
			if (an->has_out) {
				double hx, hy;
				app_doc_to_scr(a, an->ox, an->oy, &hx, &hy);
				draw_line_fb(fb, sx, sy, hx, hy, lc);
				fill_rect(fb, rect_xywh((int)hx - 2, (int)hy - 2, 4, 4), lc);
			}
			fill_rect(fb, rect_xywh((int)sx - 3, (int)sy - 3, 6, 6), rgb(255, 255, 255));
			stroke_rrect(fb, rect_xywh((int)sx - 3, (int)sy - 3, 6, 6), 0, 1, lc);
		}
	}
}

bool app_pen_options_bar(App *a, Rect bar, int x) {
	if (!is_pen_tool(a->s.tool)) return false;
	Ui *u = &a->ui;
	int pi = a->s.doc && a->s.doc->npaths > 0 ? iclamp(a->s.doc->active_path, 0, a->s.doc->npaths - 1) : -1;
	static const char *modes[] = { "Shape", "Path" };
	x = gui_label_at(a, x, bar, "Mode:");
	if (ui_dropdown(u, uid("pn.mode", 0), gui_field_at(a, &x, bar, S(u, 78)), modes, 2, &g_pen.mode, NULL)) {
		if (g_pen.mode == 1) g_pen.shape_layer_id = 0;
	}
	if (g_pen.mode == 0) {
		static const char *fmodes[] = { "None", "Solid", "Gradient" };
		x = gui_label_at(a, x, bar, "Fill:");
		if (ui_dropdown(u, uid("pn.fk", 0), gui_field_at(a, &x, bar, S(u, 86)), fmodes, 3, &g_pen.fill_kind, NULL)) {
			int li = find_pen_shape_layer(a->s.doc);
			if (li >= 0 && a->s.doc->layers[li]->shape) {
				ShapeData sd = *a->s.doc->layers[li]->shape;
				sd.fill_kind = g_pen.fill_kind;
				layer_shape_set(&a->s, li, &sd, true);
			}
		}
		if (ui_text_button(u, uid("pn.new", 0), gui_field_at(a, &x, bar, S(u, 86)), "New Shape", false, a->s.doc != NULL)) {
			g_pen.shape_layer_id = 0;
			doc_add_path(&a->s, NULL);
		}
	}
	if (ui_text_button(u, uid("pn.shp", 0), gui_field_at(a, &x, bar, S(u, 80)), "To Shape", false, pi >= 0))
		path_to_shape_layer(&a->s, pi, g_pen.fill_kind, NULL);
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
		path_to_shape_layer(&a->s, d->active_path, g_pen.fill_kind, NULL);
	bx -= S(u, 28);
	if (ui_icon_button(u, uid("ph.ffromsel", 0), rect_xywh(bx - S(u, 24), by, S(u, 24), S(u, 24)), "pen-tool", false, d && d->has_selection))
		selection_to_path(&a->s, 1.25f);
	bx -= S(u, 28);
	if (ui_icon_button(u, uid("ph.fsel", 0), rect_xywh(bx - S(u, 24), by, S(u, 24), S(u, 24)), "square-dashed", false, has_p))
		path_to_selection(&a->s, d->active_path, SEL_NEW, true);
}
