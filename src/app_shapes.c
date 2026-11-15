/* Shape tools & Shape Properties (TO8, CPHOTO_SHAPES_TOOL). */
#define PC_MEM_TAG MEM_UI
#include "app.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static struct {
	bool dragging;
	double x0, y0, x1, y1;
	ShapeData def;
} g_sh;

static void init_shape_def(const App *a) {
	if (g_sh.def.sides >= 3) return;
	memset(&g_sh.def, 0, sizeof g_sh.def);
	g_sh.def.refs = 1;
	g_sh.def.sides = 5;
	g_sh.def.inner_ratio = 0.45f;
	g_sh.def.fill_kind = 1;
	memcpy(g_sh.def.fill_rgb, a->s.fg, 16);
	g_sh.def.stroke_kind = 0;
	memcpy(g_sh.def.stroke_rgb, a->s.bg, 16);
	g_sh.def.stroke_width = 2.0f;
}

static bool is_shape_tool(Tool t) {
	return t >= TOOL_SHAPE_RECT && t <= TOOL_SHAPE_CUSTOM;
}

static ShapeKind tool_to_shape_kind(Tool t) {
	return (ShapeKind)(t - TOOL_SHAPE_RECT);
}

bool app_shapes_press(App *a, int sx, int sy, int button, int mods) {
	(void)mods;
	if (!cphoto_env_on("CPHOTO_SHAPES_TOOL") || button != 0 || !a->s.doc || !is_shape_tool(a->s.tool)) return false;
	init_shape_def(a);
	app_scr_to_doc(a, sx + 0.5, sy + 0.5, &g_sh.x0, &g_sh.y0);
	g_sh.x1 = g_sh.x0; g_sh.y1 = g_sh.y0;
	g_sh.dragging = true;
	return true;
}

bool app_shapes_motion(App *a, double sx, double sy, int mods) {
	if (!g_sh.dragging) return false;
	double x1, y1;
	app_scr_to_doc(a, sx + 0.5, sy + 0.5, &x1, &y1);
	if (mods & KMOD_SHIFT) {
		double dx = x1 - g_sh.x0, dy = y1 - g_sh.y0;
		double d = fmax(fabs(dx), fabs(dy));
		x1 = g_sh.x0 + (dx < 0 ? -d : d);
		y1 = g_sh.y0 + (dy < 0 ? -d : d);
	}
	g_sh.x1 = x1; g_sh.y1 = y1;
	return true;
}

bool app_shapes_release(App *a, int sx, int sy, int mods) {
	if (!g_sh.dragging) return false;
	app_shapes_motion(a, (double)sx, (double)sy, mods);
	g_sh.dragging = false;
	double rx0 = fmin(g_sh.x0, g_sh.x1), ry0 = fmin(g_sh.y0, g_sh.y1);
	double rx1 = fmax(g_sh.x0, g_sh.x1), ry1 = fmax(g_sh.y0, g_sh.y1);
	if (rx1 - rx0 < 2.0 && ry1 - ry0 < 2.0) return true;
	ShapeData sd = g_sh.def;
	sd.kind = tool_to_shape_kind(a->s.tool);
	sd.x = (float)rx0; sd.y = (float)ry0;
	sd.w = (float)(rx1 - rx0); sd.h = (float)(ry1 - ry0);
	sd.line_x0 = (float)g_sh.x0; sd.line_y0 = (float)g_sh.y0;
	sd.line_x1 = (float)g_sh.x1; sd.line_y1 = (float)g_sh.y1;
	layer_new_shape(&a->s, &sd, tool_name(a->s.tool));
	return true;
}

void app_shapes_draw_overlay(App *a) {
	if (!g_sh.dragging || !a->s.doc) return;
	double sx0, sy0, sx1, sy1;
	app_doc_to_scr(a, fmin(g_sh.x0, g_sh.x1), fmin(g_sh.y0, g_sh.y1), &sx0, &sy0);
	app_doc_to_scr(a, fmax(g_sh.x0, g_sh.x1), fmax(g_sh.y0, g_sh.y1), &sx1, &sy1);
	stroke_rrect(&a->ui.fb, rect_make((int)sx0, (int)sy0, (int)sx1, (int)sy1), 0, 1.5f, a->ui.t.accent);
}

bool app_shapes_options_bar(App *a, Rect bar, int x) {
	if (!cphoto_env_on("CPHOTO_SHAPES_TOOL") || !is_shape_tool(a->s.tool)) return false;
	init_shape_def(a);
	Ui *u = &a->ui;
	bool fill_on = g_sh.def.fill_kind > 0;
	x = gui_label_at(a, x, bar, "Fill:");
	if (ui_checkbox(u, uid("sh.fon", 0), gui_field_at(a, &x, bar, S(u, 52)), "On", &fill_on))
		g_sh.def.fill_kind = fill_on ? 1 : 0;
	bool str_on = g_sh.def.stroke_kind > 0;
	x = gui_label_at(a, x, bar, "Stroke:");
	if (ui_checkbox(u, uid("sh.son", 0), gui_field_at(a, &x, bar, S(u, 52)), "On", &str_on))
		g_sh.def.stroke_kind = str_on ? 1 : 0;
	x = gui_label_at(a, x, bar, "Width:");
	ui_number(u, uid("sh.sw", 0), gui_field_at(a, &x, bar, S(u, 64)), &g_sh.def.stroke_width, 0.5f, 100.0f, 0.5f, "px", 1);
	if (a->s.tool == TOOL_SHAPE_RECT) {
		x = gui_label_at(a, x, bar, "Radius:");
		ui_number(u, uid("sh.cr", 0), gui_field_at(a, &x, bar, S(u, 64)), &g_sh.def.corner_r, 0.0f, 500.0f, 1.0f, "px", 0);
	} else if (a->s.tool == TOOL_SHAPE_POLYGON || a->s.tool == TOOL_SHAPE_STAR) {
		float sides = (float)g_sh.def.sides;
		x = gui_label_at(a, x, bar, "Sides:");
		if (ui_number(u, uid("sh.sd", 0), gui_field_at(a, &x, bar, S(u, 56)), &sides, 3.0f, 24.0f, 1.0f, "", 0))
			g_sh.def.sides = iclamp((int)lroundf(sides), 3, 24);
	}
	return true;
}

void app_shapes_properties(App *a, Rect body, Layer *l) {
	if (!l || l->kind != LAYER_SHAPE || !l->shape) return;
	Ui *u = &a->ui;
	ShapeData copy = *l->shape;
	int pad = S(u, 12), fh = S(u, 24), y = body.y0 + pad;
	bool ch = false, commit = false;
	draw_text(&u->fb, rect_make(body.x0 + pad, y, body.x1 - pad, y + fh), "Shape", FONT_MEDIUM, u->t.text, ALIGN_LEFT);
	y += fh + S(u, 8);
	bool fon = copy.fill_kind > 0;
	if (ui_checkbox(u, uid("ps.fon", 0), rect_make(body.x0 + pad, y, body.x1 - pad, y + fh), "Fill", &fon)) { copy.fill_kind = fon ? 1 : 0; ch = commit = true; }
	y += fh + S(u, 6);
	bool son = copy.stroke_kind > 0;
	if (ui_checkbox(u, uid("ps.son", 0), rect_make(body.x0 + pad, y, body.x1 - pad, y + fh), "Stroke", &son)) { copy.stroke_kind = son ? 1 : 0; ch = commit = true; }
	y += fh + S(u, 6);
	int rw = ui_number(u, uid("ps.sw", 0), rect_make(body.x0 + pad, y, body.x1 - pad, y + fh), &copy.stroke_width, 0.5f, 100.0f, 0.5f, "px", 1);
	if (rw) { ch = true; if (rw == 2) commit = true; }
	y += fh + S(u, 6);
	if (copy.kind == SHAPE_RECT) {
		int rc = ui_number(u, uid("ps.cr", 0), rect_make(body.x0 + pad, y, body.x1 - pad, y + fh), &copy.corner_r, 0.0f, 500.0f, 1.0f, "px", 0);
		if (rc) { ch = true; if (rc == 2) commit = true; }
	}
	if (ch) layer_shape_set(&a->s, a->s.doc->active, &copy, commit);
}
