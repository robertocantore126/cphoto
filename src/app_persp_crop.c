/* Perspective Crop Tool UI (port of photocraft ui-egui perspective_crop_ui.rs). */
#define PC_MEM_TAG MEM_UI
#include "app.h"
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { PCROP_DRAG_NONE = 0, PCROP_DRAG_BOX, PCROP_DRAG_CORNER, PCROP_DRAG_EDGE, PCROP_DRAG_MOVE };

static struct {
	bool has_quad, show_grid, drag_moved;
	int nplaced, drag, drag_idx;
	uint64_t doc_id;
	int doc_w, doc_h;
	double quad[4][2], placed[4][2], quad0[4][2], start[2], cur_doc[2];
	int down_sx, down_sy;
	char w_str[32], h_str[32], res_str[32];
} g_pc = { .show_grid = true };

bool app_persp_crop_pending(const App *a) {
	return a && a->s.tool == TOOL_PERSPECTIVE_CROP && a->s.doc &&
		g_pc.doc_id == a->s.doc->id && (g_pc.has_quad || g_pc.nplaced > 0);
}

bool app_persp_crop_has_quad(const App *a) {
	return a && a->s.tool == TOOL_PERSPECTIVE_CROP && a->s.doc &&
		g_pc.doc_id == a->s.doc->id && g_pc.has_quad;
}

bool app_persp_crop_blocks_menu(const App *a, const char *id) {
	if (!id || !app_persp_crop_has_quad(a)) return false;
	if (!strncmp(id, "file.", 5)) {
		if (!strcmp(id, "file.close") || !strcmp(id, "file.save") ||
		    !strcmp(id, "file.saveAs") || !strcmp(id, "file.exit"))
			return false;
		return true;
	}
	if (!strncmp(id, "window.arrange.", 15) || !strncmp(id, "window.workspace.", 17)) return true;
	if (!strcmp(id, "window.panel.adjustments") || !strcmp(id, "window.adjustments")) return true;
	return false;
}

void app_persp_crop_cancel(App *a) {
	(void)a;
	g_pc.has_quad = false;
	g_pc.nplaced = 0;
	g_pc.drag = PCROP_DRAG_NONE;
}

static bool is_blank(const char *s) {
	if (!s) return true;
	while (*s && isspace((unsigned char)*s)) s++;
	return !*s;
}

static bool parse_dim_px(const char *s, double dpi, double *out_px) {
	if (!s) return false;
	while (*s && isspace((unsigned char)*s)) s++;
	if (!*s) return false;
	char *end = NULL;
	double v = strtod(s, &end);
	if (end == s || !isfinite(v) || v <= 0.0) return false;
	while (*end && isspace((unsigned char)*end)) end++;
	double mul = 1.0;
	if (!_stricmp(end, "in") || !_stricmp(end, "inch") || !_stricmp(end, "inches")) mul = dpi;
	else if (!_stricmp(end, "cm")) mul = dpi / 2.54;
	else if (!_stricmp(end, "mm")) mul = dpi / 25.4;
	else if (*end && _stricmp(end, "px") != 0) return false;
	*out_px = v * mul;
	return isfinite(*out_px) && *out_px > 0.0;
}

static double parse_res_dpi(const char *s, const Document *d) {
	double def = (d && d->dpi > 0.0f) ? (double)d->dpi : 72.0;
	if (!s) return 0.0;
	while (*s && isspace((unsigned char)*s)) s++;
	if (!*s) return 0.0;
	char *end = NULL;
	double v = strtod(s, &end);
	if (end == s || !isfinite(v) || v < 1.0) return def;
	return v;
}

bool app_persp_crop_commit(App *a) {
	if (!app_persp_crop_has_quad(a)) return false;
	const Document *d = a->s.doc;
	double opt_dpi = parse_res_dpi(g_pc.res_str, d);
	double conv_dpi = opt_dpi > 0.0 ? opt_dpi : (d->dpi > 0.0f ? (double)d->dpi : 72.0);
	double ow = 0.0, oh = 0.0;
	/* blank = size from the quad; text that is not a positive size stops the crop and says so */
	bool w_ok = parse_dim_px(g_pc.w_str, conv_dpi, &ow) || is_blank(g_pc.w_str);
	bool h_ok = parse_dim_px(g_pc.h_str, conv_dpi, &oh) || is_blank(g_pc.h_str);
	if (!w_ok || !h_ok) {
		snprintf(a->s.status, sizeof a->s.status, "Perspective Crop: %s must be a positive size (px, in, cm or mm) or empty",
			!w_ok ? "Width" : "Height");
		if (a->s.sv.message) a->s.sv.message(a->s.sv.app, "cphoto", a->s.status);
		return false;
	}
	char err[256] = { 0 };
	if (!engine_perspective_crop(&a->s, g_pc.quad, ow, oh, (float)opt_dpi, INTERP_BICUBIC, err, sizeof err)) {
		if (err[0]) {
			snprintf(a->s.status, sizeof a->s.status, "%s", err);
			if (strstr(err, "unsupported layers types") && a->s.sv.message)
				a->s.sv.message(a->s.sv.app, "cphoto", err);
		}
		return false;
	}
	app_persp_crop_cancel(a);
	g_pc.doc_w = a->s.doc->w;
	g_pc.doc_h = a->s.doc->h;
	app_fit(a);
	return true;
}

void app_persp_crop_sync(App *a) {
	if (!a->s.doc || a->s.tool != TOOL_PERSPECTIVE_CROP) {
		app_persp_crop_cancel(a);
		return;
	}
	if ((g_pc.has_quad || g_pc.nplaced > 0) &&
		(g_pc.doc_id != a->s.doc->id || g_pc.doc_w != a->s.doc->w || g_pc.doc_h != a->s.doc->h)) {
		app_persp_crop_cancel(a);
	}
}

static void order_clicked_quad(const double in[4][2], double out[4][2]) {
	double cx = 0.0, cy = 0.0;
	for (int i = 0; i < 4; i++) { cx += in[i][0]; cy += in[i][1]; }
	cx *= 0.25; cy *= 0.25;
	int ord[4] = { 0, 1, 2, 3 };
	double ang[4];
	for (int i = 0; i < 4; i++) ang[i] = atan2(in[i][1] - cy, in[i][0] - cx);
	for (int i = 0; i < 4; i++) {
		for (int j = i + 1; j < 4; j++) {
			if (ang[ord[j]] < ang[ord[i]]) { int t = ord[i]; ord[i] = ord[j]; ord[j] = t; }
		}
	}
	int tl = 0;
	double best = 1e30;
	for (int i = 0; i < 4; i++) {
		double s = in[ord[i]][0] + in[ord[i]][1];
		if (s < best) { best = s; tl = i; }
	}
	for (int i = 0; i < 4; i++) {
		int k = ord[(tl + i) & 3];
		out[i][0] = in[k][0];
		out[i][1] = in[k][1];
	}
}

static bool point_in_quad(const double q[4][2], double x, double y) {
	bool inside = false;
	for (int i = 0, j = 3; i < 4; j = i++) {
		double xi = q[i][0], yi = q[i][1], xj = q[j][0], yj = q[j][1];
		if (((yi > y) != (yj > y)) && (x < (xj - xi) * (y - yi) / ((yj - yi) != 0.0 ? (yj - yi) : 1e-12) + xi))
			inside = !inside;
	}
	return inside;
}

bool app_persp_crop_options_bar(App *a, Rect bar, int x) {
	if (a->s.tool != TOOL_PERSPECTIVE_CROP) return false;
	Ui *u = &a->ui;
	Document *d = a->s.doc;
	int bh = S(u, 24), cy = (bar.y0 + bar.y1 - bh) / 2;
	bool dummy = false;
	x = gui_label_at(a, x, bar, "W:");
	ui_text_field(u, uid("pc.w", 0), rect_xywh(x, cy, S(u, 58), bh), g_pc.w_str, sizeof g_pc.w_str, &dummy);
	x += S(u, 62);
	if (ui_icon_button(u, uid("pc.sw", 0), rect_xywh(x, cy, bh, bh), "arrow-left-right", false, true)) {
		char tmp[32];
		snprintf(tmp, sizeof tmp, "%s", g_pc.w_str);
		snprintf(g_pc.w_str, sizeof g_pc.w_str, "%s", g_pc.h_str);
		snprintf(g_pc.h_str, sizeof g_pc.h_str, "%s", tmp);
	}
	x += bh + S(u, 6);
	x = gui_label_at(a, x, bar, "H:");
	ui_text_field(u, uid("pc.h", 0), rect_xywh(x, cy, S(u, 58), bh), g_pc.h_str, sizeof g_pc.h_str, &dummy);
	x += S(u, 64);
	x = gui_label_at(a, x, bar, "Res:");
	ui_text_field(u, uid("pc.r", 0), rect_xywh(x, cy, S(u, 52), bh), g_pc.res_str, sizeof g_pc.res_str, &dummy);
	x += S(u, 56);
	x = gui_label_at(a, x, bar, "ppi");
	if (ui_text_button(u, uid("pc.fi", 0), rect_xywh(x, cy, S(u, 82), bh), "Front Image", false, d != NULL)) {
		snprintf(g_pc.w_str, sizeof g_pc.w_str, "%d px", d->w);
		snprintf(g_pc.h_str, sizeof g_pc.h_str, "%d px", d->h);
		snprintf(g_pc.res_str, sizeof g_pc.res_str, "%.0f", d->dpi > 0 ? d->dpi : 72.0f);
	}
	x += S(u, 88);
	if (ui_text_button(u, uid("pc.cl", 0), rect_xywh(x, cy, S(u, 52), bh), "Clear", false, true)) {
		g_pc.w_str[0] = 0; g_pc.h_str[0] = 0; g_pc.res_str[0] = 0;
	}
	x += S(u, 58);
	ui_checkbox(u, uid("pc.gr", 0), rect_xywh(x, bar.y0, S(u, 94), rect_h(bar)), "Show Grid", &g_pc.show_grid);
	if (app_persp_crop_pending(a)) {
		int rx = bar.x1 - S(u, 10) - bh;
		if (ui_icon_button(u, uid("pc.ok", 0), rect_xywh(rx, cy, bh, bh), "check", true, g_pc.has_quad))
			app_persp_crop_commit(a);
		rx -= bh + S(u, 4);
		if (ui_icon_button(u, uid("pc.no", 0), rect_xywh(rx, cy, bh, bh), "x", false, true))
			app_persp_crop_cancel(a);
	}
	return true;
}

bool app_persp_crop_press(App *a, int sx, int sy, int button, int mods) {
	(void)mods;
	if (a->s.tool != TOOL_PERSPECTIVE_CROP || !a->s.doc || button != 0) return false;
	const Document *d = a->s.doc;
	const char *ref = engine_persp_crop_refusal(d);
	if (ref) {
		if (a->s.sv.message) a->s.sv.message(a->s.sv.app, "cphoto", ref);
		return true;
	}
	if (!g_pc.has_quad && g_pc.nplaced == 0 && d->has_selection) cmd_run(&a->s, "select.deselect");
	double dx, dy;
	app_scr_to_doc(a, sx + 0.5, sy + 0.5, &dx, &dy);
	g_pc.cur_doc[0] = dx; g_pc.cur_doc[1] = dy;
	if (g_pc.has_quad) {
		double tol = 10.0 / fmax(a->zoom, 0.05);
		for (int i = 0; i < 4; i++) {
			if (hypot(dx - g_pc.quad[i][0], dy - g_pc.quad[i][1]) <= tol) {
				g_pc.drag = PCROP_DRAG_CORNER; g_pc.drag_idx = i;
				memcpy(g_pc.quad0, g_pc.quad, sizeof g_pc.quad);
				g_pc.start[0] = dx; g_pc.start[1] = dy;
				return true;
			}
		}
		for (int i = 0; i < 4; i++) {
			int j = (i + 1) & 3;
			double mx = (g_pc.quad[i][0] + g_pc.quad[j][0]) * 0.5;
			double my = (g_pc.quad[i][1] + g_pc.quad[j][1]) * 0.5;
			if (hypot(dx - mx, dy - my) <= tol) {
				g_pc.drag = PCROP_DRAG_EDGE; g_pc.drag_idx = i;
				memcpy(g_pc.quad0, g_pc.quad, sizeof g_pc.quad);
				g_pc.start[0] = dx; g_pc.start[1] = dy;
				return true;
			}
		}
		if (point_in_quad(g_pc.quad, dx, dy)) {
			if (a->ui.dbl) {
				app_persp_crop_commit(a);
				return true;
			}
			g_pc.drag = PCROP_DRAG_MOVE;
			memcpy(g_pc.quad0, g_pc.quad, sizeof g_pc.quad);
			g_pc.start[0] = dx; g_pc.start[1] = dy;
			return true;
		}
		return true;
	}
	g_pc.drag = PCROP_DRAG_BOX;
	g_pc.drag_moved = false;
	g_pc.down_sx = sx; g_pc.down_sy = sy;
	g_pc.start[0] = dx; g_pc.start[1] = dy;
	g_pc.doc_id = d->id; g_pc.doc_w = d->w; g_pc.doc_h = d->h;
	return true;
}

bool app_persp_crop_motion(App *a, double sx, double sy, int mods) {
	if (a->s.tool != TOOL_PERSPECTIVE_CROP || !a->s.doc) return false;
	double dx, dy;
	app_scr_to_doc(a, sx + 0.5, sy + 0.5, &dx, &dy);
	g_pc.cur_doc[0] = dx; g_pc.cur_doc[1] = dy;
	if (g_pc.drag == PCROP_DRAG_NONE) return g_pc.nplaced > 0;
	if (g_pc.drag == PCROP_DRAG_BOX) {
		if (!g_pc.drag_moved && hypot(sx - g_pc.down_sx, sy - g_pc.down_sy) >= 4.0) g_pc.drag_moved = true;
		if (g_pc.drag_moved) {
			double x0 = fmin(g_pc.start[0], dx), x1 = fmax(g_pc.start[0], dx);
			double y0 = fmin(g_pc.start[1], dy), y1 = fmax(g_pc.start[1], dy);
			g_pc.quad[0][0] = x0; g_pc.quad[0][1] = y0;
			g_pc.quad[1][0] = x1; g_pc.quad[1][1] = y0;
			g_pc.quad[2][0] = x1; g_pc.quad[2][1] = y1;
			g_pc.quad[3][0] = x0; g_pc.quad[3][1] = y1;
			g_pc.has_quad = true;
			g_pc.nplaced = 0;
		}
	} else if (g_pc.drag == PCROP_DRAG_CORNER) {
		double ddx = dx - g_pc.start[0], ddy = dy - g_pc.start[1];
		if (mods & KMOD_SHIFT) { if (fabs(ddx) >= fabs(ddy)) ddy = 0.0; else ddx = 0.0; }
		int i = g_pc.drag_idx;
		g_pc.quad[i][0] = g_pc.quad0[i][0] + ddx;
		g_pc.quad[i][1] = g_pc.quad0[i][1] + ddy;
	} else if (g_pc.drag == PCROP_DRAG_EDGE) {
		double ddx = dx - g_pc.start[0], ddy = dy - g_pc.start[1];
		int i = g_pc.drag_idx, j = (i + 1) & 3;
		g_pc.quad[i][0] = g_pc.quad0[i][0] + ddx; g_pc.quad[i][1] = g_pc.quad0[i][1] + ddy;
		g_pc.quad[j][0] = g_pc.quad0[j][0] + ddx; g_pc.quad[j][1] = g_pc.quad0[j][1] + ddy;
	} else if (g_pc.drag == PCROP_DRAG_MOVE) {
		double ddx = dx - g_pc.start[0], ddy = dy - g_pc.start[1];
		for (int i = 0; i < 4; i++) {
			g_pc.quad[i][0] = g_pc.quad0[i][0] + ddx;
			g_pc.quad[i][1] = g_pc.quad0[i][1] + ddy;
		}
	}
	return true;
}

bool app_persp_crop_release(App *a, int sx, int sy, int mods) {
	if (a->s.tool != TOOL_PERSPECTIVE_CROP || g_pc.drag == PCROP_DRAG_NONE) return false;
	app_persp_crop_motion(a, sx, sy, mods); /* motion adds the half-pixel centre itself */
	int prev_drag = g_pc.drag;
	g_pc.drag = PCROP_DRAG_NONE;
	if (prev_drag == PCROP_DRAG_BOX) {
		if (g_pc.drag_moved) {
			if (fabs(g_pc.quad[1][0] - g_pc.quad[0][0]) < 2.0 || fabs(g_pc.quad[2][1] - g_pc.quad[0][1]) < 2.0)
				g_pc.has_quad = false;
		} else if (g_pc.nplaced < 4) {
			double dx, dy;
			app_scr_to_doc(a, sx + 0.5, sy + 0.5, &dx, &dy);
			g_pc.placed[g_pc.nplaced][0] = dx;
			g_pc.placed[g_pc.nplaced][1] = dy;
			g_pc.nplaced++;
			if (g_pc.nplaced == 4) {
				order_clicked_quad(g_pc.placed, g_pc.quad);
				g_pc.has_quad = true;
				g_pc.nplaced = 0;
			}
		}
	}
	return true;
}

static void dim_outside_poly(Fb *fb, Rect cr, const double sq[4][2]) {
	for (int y = cr.y0; y < cr.y1; y++) {
		double py = y + 0.5, xs[4];
		int nx = 0;
		for (int i = 0; i < 4; i++) {
			int j = (i + 1) & 3;
			double y0 = sq[i][1], y1 = sq[j][1];
			if ((y0 <= py && y1 > py) || (y1 <= py && y0 > py))
				xs[nx++] = sq[i][0] + (py - y0) * (sq[j][0] - sq[i][0]) / (y1 - y0);
		}
		int ix0 = cr.x1, ix1 = cr.x0;
		if (nx >= 2) {
			double lo = xs[0], hi = xs[0];
			for (int k = 1; k < nx; k++) { if (xs[k] < lo) lo = xs[k]; if (xs[k] > hi) hi = xs[k]; }
			ix0 = iclamp((int)ceil(lo), cr.x0, cr.x1);
			ix1 = iclamp((int)floor(hi), cr.x0, cr.x1);
		}
		uint32_t *row = fb->px + (size_t)y * fb->w;
		for (int x = cr.x0; x < imin(ix0, cr.x1); x++) {
			uint32_t p = row[x];
			row[x] = (p & 0xFF000000u) | ((((p >> 16) & 255) * 2 / 5) << 16) | ((((p >> 8) & 255) * 2 / 5) << 8) | ((p & 255) * 2 / 5);
		}
		for (int x = imax(ix0, ix1); x < cr.x1; x++) {
			uint32_t p = row[x];
			row[x] = (p & 0xFF000000u) | ((((p >> 16) & 255) * 2 / 5) << 16) | ((((p >> 8) & 255) * 2 / 5) << 8) | ((p & 255) * 2 / 5);
		}
	}
}

void app_persp_crop_draw(App *a) {
	if (a->s.tool != TOOL_PERSPECTIVE_CROP || !a->s.doc || g_pc.doc_id != a->s.doc->id) return;
	Fb *fb = &a->ui.fb;
	float sc = a->ui.sc;
	if (!g_pc.has_quad && g_pc.nplaced > 0) {
		double sp[5][2];
		for (int i = 0; i < g_pc.nplaced; i++) app_doc_to_scr(a, g_pc.placed[i][0], g_pc.placed[i][1], &sp[i][0], &sp[i][1]);
		app_doc_to_scr(a, g_pc.cur_doc[0], g_pc.cur_doc[1], &sp[g_pc.nplaced][0], &sp[g_pc.nplaced][1]);
		for (int i = 0; i < g_pc.nplaced; i++) {
			draw_line(fb, (float)sp[i][0], (float)sp[i][1], (float)sp[i + 1][0], (float)sp[i + 1][1], 1.5f * sc, rgb(255, 255, 255));
			fill_rect(fb, rect_xywh((int)lround(sp[i][0]) - S(&a->ui, 4), (int)lround(sp[i][1]) - S(&a->ui, 4), S(&a->ui, 8), S(&a->ui, 8)), rgb(255, 255, 255));
		}
		return;
	}
	if (!g_pc.has_quad) return;
	double sq[4][2];
	for (int i = 0; i < 4; i++) app_doc_to_scr(a, g_pc.quad[i][0], g_pc.quad[i][1], &sq[i][0], &sq[i][1]);
	bool valid = warp_convex_quad_any_winding(g_pc.quad);
	if (valid) dim_outside_poly(fb, rect_isect(a->canvas_r, rect_make(0, 0, fb->w, fb->h)), sq);
	Color lc = valid ? rgb(255, 255, 255) : rgb(230, 60, 60);
	if (g_pc.show_grid && valid) {
		double unit[4] = { 0.0, 0.0, 1.0, 1.0 };
		Homography gh;
		if (homography_rect_to_quad(unit, sq, &gh)) {
			Color gc = rgba(255, 255, 255, 110);
			for (int k = 1; k < 8; k++) {
				double t = k / 8.0, x0, y0, x1, y1;
				homography_apply(&gh, t, 0.0, &x0, &y0); homography_apply(&gh, t, 1.0, &x1, &y1);
				draw_line(fb, (float)x0, (float)y0, (float)x1, (float)y1, sc, gc);
				homography_apply(&gh, 0.0, t, &x0, &y0); homography_apply(&gh, 1.0, t, &x1, &y1);
				draw_line(fb, (float)x0, (float)y0, (float)x1, (float)y1, sc, gc);
			}
		}
	}
	for (int i = 0; i < 4; i++) {
		int j = (i + 1) & 3;
		draw_line(fb, (float)sq[i][0], (float)sq[i][1], (float)sq[j][0], (float)sq[j][1], 1.5f * sc, lc);
		fill_rect(fb, rect_xywh((int)lround(sq[i][0]) - S(&a->ui, 4), (int)lround(sq[i][1]) - S(&a->ui, 4), S(&a->ui, 8), S(&a->ui, 8)), lc);
		double mx = (sq[i][0] + sq[j][0]) * 0.5, my = (sq[i][1] + sq[j][1]) * 0.5;
		fill_rect(fb, rect_xywh((int)lround(mx) - S(&a->ui, 3), (int)lround(my) - S(&a->ui, 3), S(&a->ui, 6), S(&a->ui, 6)), lc);
	}
}

bool app_persp_crop_key(App *a, int vk, int mods) {
	if (a->s.tool != TOOL_PERSPECTIVE_CROP || !a->s.doc) return false;
	if (vk == VK_RETURN && g_pc.has_quad) { app_persp_crop_commit(a); return true; }
	if (vk == VK_ESCAPE && (g_pc.has_quad || g_pc.nplaced > 0)) { app_persp_crop_cancel(a); return true; }
	if ((mods & (KMOD_CTRL | KMOD_ALT)) || !g_pc.has_quad) return false;
	double step = (mods & KMOD_SHIFT) ? 10.0 : 1.0, dx = 0.0, dy = 0.0;
	if (vk == VK_LEFT) dx = -step; else if (vk == VK_RIGHT) dx = step;
	else if (vk == VK_UP) dy = -step; else if (vk == VK_DOWN) dy = step;
	else return false;
	for (int i = 0; i < 4; i++) { g_pc.quad[i][0] += dx; g_pc.quad[i][1] += dy; }
	return true;
}

LPCWSTR app_persp_crop_cursor(App *a) {
	if (a->s.tool != TOOL_PERSPECTIVE_CROP || !a->s.doc) return NULL;
	if (!g_pc.has_quad) return IDC_CROSS;
	double mx, my;
	app_scr_to_doc(a, a->ui.mx + 0.5, a->ui.my + 0.5, &mx, &my);
	double tol = 10.0 / fmax(a->zoom, 0.05);
	for (int i = 0; i < 4; i++)
		if (hypot(mx - g_pc.quad[i][0], my - g_pc.quad[i][1]) <= tol) return IDC_SIZEALL;
	for (int i = 0; i < 4; i++) {
		int j = (i + 1) & 3;
		if (hypot(mx - (g_pc.quad[i][0] + g_pc.quad[j][0]) * 0.5, my - (g_pc.quad[i][1] + g_pc.quad[j][1]) * 0.5) <= tol)
			return IDC_SIZEALL;
	}
	return point_in_quad(g_pc.quad, mx, my) ? IDC_SIZEALL : IDC_ARROW;
}
