/* Rulers, Guides, Grid, and Snap (UX10, gated by CPHOTO_RULERS_GUIDES). */
#define PC_MEM_TAG MEM_UI
#include "app.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

#define MAX_GUIDES 32
#define RULER_PX 20

typedef struct { bool horiz; float pos; } GuideItem;

static struct {
	bool show_rulers, show_guides, show_grid, snap_enabled;
	bool snap_guides, snap_grid, snap_bounds;
	float grid_spacing;
	int grid_subdivs;
	GuideItem guides[MAX_GUIDES];
	int nguides;
	int drag_idx;       /* -1 = none, >=0 = dragging guide, -2 = creating from ruler */
	bool drag_horiz;
} g_ux = { false, true, false, true, true, true, true, 32.0f, 4, {{0}}, 0, -1, false };

static int ruler_w(App *a) {
	return (g_ux.show_rulers) ? S(&a->ui, RULER_PX) : 0;
}

static void draw_rulers(App *a) {
	Ui *u = &a->ui;
	Rect cr = a->canvas_r;
	int rw = ruler_w(a);
	if (rw <= 0) return;
	fill_rect(&u->fb, rect_make(cr.x0, cr.y0, cr.x1, cr.y0 + rw), u->t.card);
	fill_rect(&u->fb, rect_make(cr.x0, cr.y0, cr.x0 + rw, cr.y1), u->t.card);
	fill_rect(&u->fb, rect_make(cr.x0, cr.y0, cr.x0 + rw, cr.y0 + rw), u->t.chrome);
	double step = 100.0;
	double z = a->zoom > 0.01 ? a->zoom : 1.0;
	while (step * z < 50.0) step *= 2.0;
	while (step * z > 180.0 && step > 10.0) step *= 0.5;
	double dx0, dy0, dx1, dy1;
	app_scr_to_doc(a, cr.x0 + rw, cr.y0 + rw, &dx0, &dy0);
	app_scr_to_doc(a, cr.x1, cr.y1, &dx1, &dy1);
	for (double x = floor(dx0 / step) * step; x <= dx1; x += step) {
		double sx, sy;
		app_doc_to_scr(a, x, 0, &sx, &sy);
		int ix = (int)llround(sx);
		if (ix < cr.x0 + rw || ix >= cr.x1) continue;
		fill_rect(&u->fb, rect_make(ix, cr.y0 + rw - S(u, 6), ix + 1, cr.y0 + rw), u->t.text_dim);
		char buf[16];
		snprintf(buf, sizeof buf, "%.0f", x);
		draw_text(&u->fb, rect_make(ix + 2, cr.y0 + 1, ix + S(u, 48), cr.y0 + rw - 2), buf, FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
	}
	for (double y = floor(dy0 / step) * step; y <= dy1; y += step) {
		double sx, sy;
		app_doc_to_scr(a, 0, y, &sx, &sy);
		int iy = (int)llround(sy);
		if (iy < cr.y0 + rw || iy >= cr.y1) continue;
		fill_rect(&u->fb, rect_make(cr.x0 + rw - S(u, 6), iy, cr.x0 + rw, iy + 1), u->t.text_dim);
	}
	fill_rect(&u->fb, rect_make(cr.x0, cr.y0 + rw - 1, cr.x1, cr.y0 + rw), u->t.separator);
	fill_rect(&u->fb, rect_make(cr.x0 + rw - 1, cr.y0, cr.x0 + rw, cr.y1), u->t.separator);
}

void app_guides_draw(App *a) {
	if (!a->s.doc) return;
	Ui *u = &a->ui;
	Document *d = a->s.doc;
	Rect cr = a->canvas_r;
	if (g_ux.show_grid && g_ux.grid_spacing >= 2.0f) {
		double step = g_ux.grid_spacing;
		if (step * a->zoom >= 6.0) {
			Color gc = rgba(128, 128, 128, 80);
			for (double x = 0; x <= d->w; x += step) {
				double sx, sy; app_doc_to_scr(a, x, 0, &sx, &sy);
				int ix = (int)llround(sx);
				if (ix >= cr.x0 && ix < cr.x1) fill_rect(&u->fb, rect_make(ix, cr.y0, ix + 1, cr.y1), gc);
			}
			for (double y = 0; y <= d->h; y += step) {
				double sx, sy; app_doc_to_scr(a, 0, y, &sx, &sy);
				int iy = (int)llround(sy);
				if (iy >= cr.y0 && iy < cr.y1) fill_rect(&u->fb, rect_make(cr.x0, iy, cr.x1, iy + 1), gc);
			}
		}
	}
	if (g_ux.show_guides) {
		Color gc = rgb(64, 210, 255);
		for (int i = 0; i < g_ux.nguides; i++) {
			double sx, sy;
			if (g_ux.guides[i].horiz) {
				app_doc_to_scr(a, 0, g_ux.guides[i].pos, &sx, &sy);
				int iy = (int)llround(sy);
				if (iy >= cr.y0 && iy < cr.y1) fill_rect(&u->fb, rect_make(cr.x0, iy, cr.x1, iy + 1), gc);
			} else {
				app_doc_to_scr(a, g_ux.guides[i].pos, 0, &sx, &sy);
				int ix = (int)llround(sx);
				if (ix >= cr.x0 && ix < cr.x1) fill_rect(&u->fb, rect_make(ix, cr.y0, ix + 1, cr.y1), gc);
			}
		}
	}
	draw_rulers(a);
}

bool app_guides_press(App *a, int sx, int sy, int button) {
	if (!a->s.doc || button != 0) return false;
	int rw = ruler_w(a);
	Rect cr = a->canvas_r;
	if (rw > 0 && sx >= cr.x0 + rw && sy >= cr.y0 && sy < cr.y0 + rw) {
		if (g_ux.nguides < MAX_GUIDES) {
			double dx, dy; app_scr_to_doc(a, sx, sy, &dx, &dy);
			g_ux.drag_idx = g_ux.nguides++;
			g_ux.guides[g_ux.drag_idx] = (GuideItem){ true, (float)dy };
			g_ux.show_guides = true;
			return true;
		}
	}
	if (rw > 0 && sy >= cr.y0 + rw && sx >= cr.x0 && sx < cr.x0 + rw) {
		if (g_ux.nguides < MAX_GUIDES) {
			double dx, dy; app_scr_to_doc(a, sx, sy, &dx, &dy);
			g_ux.drag_idx = g_ux.nguides++;
			g_ux.guides[g_ux.drag_idx] = (GuideItem){ false, (float)dx };
			g_ux.show_guides = true;
			return true;
		}
	}
	return false;
}

bool app_guides_motion(App *a, double sx, double sy) {
	if (g_ux.drag_idx < 0 || g_ux.drag_idx >= g_ux.nguides) return false;
	double dx, dy;
	app_scr_to_doc(a, sx, sy, &dx, &dy);
	g_ux.guides[g_ux.drag_idx].pos = (float)(g_ux.guides[g_ux.drag_idx].horiz ? dy : dx);
	return true;
}

bool app_guides_release(App *a, int sx, int sy) {
	if (g_ux.drag_idx < 0) return false;
	int rw = ruler_w(a);
	Rect cr = a->canvas_r;
	bool kill = (g_ux.guides[g_ux.drag_idx].horiz && sy < cr.y0 + rw) ||
		(!g_ux.guides[g_ux.drag_idx].horiz && sx < cr.x0 + rw);
	if (kill && g_ux.drag_idx < g_ux.nguides) {
		for (int i = g_ux.drag_idx; i + 1 < g_ux.nguides; i++) g_ux.guides[i] = g_ux.guides[i + 1];
		g_ux.nguides--;
	}
	g_ux.drag_idx = -1;
	return true;
}

/* The selected layers' content bounds in document space, union of the pixels that differ from
 * the default and of the offset the layer is placed at. */
static Rect selected_bounds(App *a) {
	Document *d = a->s.doc;
	Rect u = rect_make(0, 0, 0, 0);
	if (!d) return u;
	for (int i = 0; i < d->nlayers; i++) {
		const Layer *l = d->layers[i];
		if (!layer_is_selected(d, i) || l->kind == LAYER_GROUP) continue;
		Rect b = surface_content_bounds(&l->pixels);
		if (rect_is_empty(b)) continue;
		int ox = (int)lroundf((float)l->ox), oy = (int)lroundf((float)l->oy);
		b = rect_make(b.x0 + ox, b.y0 + oy, b.x1 + ox, b.y1 + oy);
		u = rect_is_empty(u) ? b : rect_make(imin(u.x0, b.x0), imin(u.y0, b.y0), imax(u.x1, b.x1), imax(u.y1, b.y1));
	}
	return u;
}

/* View > Fit Layer(s) on Screen: the selected layers' bounds fill the canvas. */
static void fit_layers(App *a) {
	Rect cr = a->canvas_r, b = selected_bounds(a);
	if (rect_is_empty(b) || rect_is_empty(cr)) return;
	double bw = rect_w(b), bh = rect_h(b);
	double z = fmin((rect_w(cr) - S(&a->ui, 40)) / bw, (rect_h(cr) - S(&a->ui, 40)) / bh);
	z = fmin(fmax(z, 0.01), 64.0);
	a->zoom = z;
	a->panx = (b.x0 + b.x1) / 2.0 - rect_w(cr) / 2.0 / z;
	a->pany = (b.y0 + b.y1) / 2.0 - rect_h(cr) / 2.0 / z;
	a->view_fitted = false;
}

/* View > 200%, Show > Pixel Grid / Selection Edges, Extras (Ctrl+H) and Screen Mode. */
bool app_view_command(App *a, const char *id) {
	if (!strcmp(id, "view.twoHundredPercent")) {
		if (!a->s.doc) return true;
		double sx = (a->canvas_r.x0 + a->canvas_r.x1) / 2.0, sy = (a->canvas_r.y0 + a->canvas_r.y1) / 2.0;
		app_zoom_at(a, 2.0, (int)sx, (int)sy, true);
		return true;
	}
	if (!strcmp(id, "view.fitLayersOnScreen")) { fit_layers(a); return true; }
	if (!strcmp(id, "view.show.pixelGrid")) { a->show_pixel_grid = !a->show_pixel_grid; a->dirty_chrome = true; return true; }
	if (!strcmp(id, "view.show.selectionEdges")) { a->show_selection_edges = !a->show_selection_edges; a->dirty_chrome = true; return true; }
	if (!strcmp(id, "view.extras")) { a->show_extras = !a->show_extras; a->dirty_chrome = true; return true; }
	if (!strncmp(id, "view.screenMode.", 16)) {
		if (!strcmp(id, "view.screenMode.standard")) a->screen_mode = 0;
		else if (!strcmp(id, "view.screenMode.fullScreenWithMenuBar")) a->screen_mode = 1;
		else if (!strcmp(id, "view.screenMode.fullScreen")) a->screen_mode = 2;
		else return false;
		a->dirty_chrome = true;
		return true;
	}
	return false;
}

bool app_guides_command(App *a, const char *id) {
	if (!strcmp(id, "view.rulers")) { g_ux.show_rulers = !g_ux.show_rulers; return true; }
	if (!strcmp(id, "view.show.guides")) { g_ux.show_guides = !g_ux.show_guides; return true; }
	if (!strcmp(id, "view.show.grid")) { g_ux.show_grid = !g_ux.show_grid; return true; }
	if (!strcmp(id, "view.snap")) { g_ux.snap_enabled = !g_ux.snap_enabled; return true; }
	if (!strcmp(id, "view.snapTo.guides")) { g_ux.snap_guides = !g_ux.snap_guides; return true; }
	if (!strcmp(id, "view.snapTo.grid")) { g_ux.snap_grid = !g_ux.snap_grid; return true; }
	if (!strcmp(id, "view.snapTo.documentBounds")) { g_ux.snap_bounds = !g_ux.snap_bounds; return true; }
	if (!strcmp(id, "view.snapTo.all")) { g_ux.snap_guides = g_ux.snap_grid = g_ux.snap_bounds = true; return true; }
	if (!strcmp(id, "view.clearGuides")) { g_ux.nguides = 0; return true; }
	(void)a;
	return false;
}

bool app_guides_checked(const App *a, const char *id) {
	if (!strcmp(id, "view.rulers")) return g_ux.show_rulers;
	if (!strcmp(id, "view.show.guides")) return g_ux.show_guides;
	if (!strcmp(id, "view.show.grid")) return g_ux.show_grid;
	if (!strcmp(id, "view.snap")) return g_ux.snap_enabled;
	if (!strcmp(id, "view.snapTo.guides")) return g_ux.snap_guides;
	if (!strcmp(id, "view.snapTo.grid")) return g_ux.snap_grid;
	if (!strcmp(id, "view.snapTo.documentBounds")) return g_ux.snap_bounds;
	if (!strcmp(id, "view.show.pixelGrid")) return a->show_pixel_grid;
	if (!strcmp(id, "view.show.selectionEdges")) return a->show_selection_edges;
	if (!strcmp(id, "view.extras")) return a->show_extras;
	if (!strcmp(id, "view.screenMode.standard")) return a->screen_mode == 0;
	if (!strcmp(id, "view.screenMode.fullScreenWithMenuBar")) return a->screen_mode == 1;
	if (!strcmp(id, "view.screenMode.fullScreen")) return a->screen_mode == 2;
	return false;
}
