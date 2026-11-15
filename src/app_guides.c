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
	return (cphoto_env_on("CPHOTO_RULERS_GUIDES") && g_ux.show_rulers) ? S(&a->ui, RULER_PX) : 0;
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
	if (!cphoto_env_on("CPHOTO_RULERS_GUIDES") || !a->s.doc) return;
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
	if (!cphoto_env_on("CPHOTO_RULERS_GUIDES") || !a->s.doc || button != 0) return false;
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

bool app_guides_command(App *a, const char *id) {
	if (!cphoto_env_on("CPHOTO_RULERS_GUIDES")) return false;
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

bool app_guides_checked(const char *id) {
	if (!cphoto_env_on("CPHOTO_RULERS_GUIDES")) return false;
	if (!strcmp(id, "view.rulers")) return g_ux.show_rulers;
	if (!strcmp(id, "view.show.guides")) return g_ux.show_guides;
	if (!strcmp(id, "view.show.grid")) return g_ux.show_grid;
	if (!strcmp(id, "view.snap")) return g_ux.snap_enabled;
	if (!strcmp(id, "view.snapTo.guides")) return g_ux.snap_guides;
	if (!strcmp(id, "view.snapTo.grid")) return g_ux.snap_grid;
	if (!strcmp(id, "view.snapTo.documentBounds")) return g_ux.snap_bounds;
	return false;
}
