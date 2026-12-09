/* Shape tools & Shape Properties (TO8, CPHOTO_SHAPES_TOOL). */
#define PC_MEM_TAG MEM_UI
#include "app.h"
#include "gui_dialog.h"
#include "gui_dlg_gradient.h"
#include "gui_grad_presets.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static struct {
	bool dragging;
	double x0, y0, x1, y1;
	ShapeData def;
	float pick_rgb[3];
	int pick_which; /* 0=none, 1=fill, 2=stroke */
	int pick_layer;
} g_sh;

static void init_shape_def(const App *a) {
	if (g_sh.def.sides >= 3) return;
	memset(&g_sh.def, 0, sizeof g_sh.def);
	g_sh.def.refs = 1;
	g_sh.def.sides = 5;
	g_sh.def.inner_ratio = 0.45f;
	g_sh.def.fill_kind = 1;
	memcpy(g_sh.def.fill_rgb, a->s.fg, 16);
	op_gradient_init_preset(&g_sh.def.fill_grad, 0, a->s.fg, a->s.bg);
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
	if (button != 0 || !a->s.doc || !is_shape_tool(a->s.tool)) return false;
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
	memcpy(sd.fill_rgb, a->s.fg, 16);
	if (a->s.grad.has_custom && a->s.grad.custom.nc >= 2) sd.fill_grad = a->s.grad.custom;
	else op_gradient_init_preset(&sd.fill_grad, a->s.grad.preset, a->s.fg, a->s.bg);
	sd.fill_grad.has_vec = false;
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
	if (!is_shape_tool(a->s.tool)) return false;
	init_shape_def(a);
	Ui *u = &a->ui;
	static const char *fmodes[] = { "None", "Solid", "Gradient" };
	int fk = iclamp(g_sh.def.fill_kind, 0, 2);
	x = gui_label_at(a, x, bar, "Fill:");
	if (ui_dropdown(u, uid("sh.fk", 0), gui_field_at(a, &x, bar, S(u, 88)), fmodes, 3, &fk, NULL))
		g_sh.def.fill_kind = fk;
	bool str_on = g_sh.def.stroke_kind > 0;
	x = gui_label_at(a, x, bar, "Stroke:");
	if (ui_checkbox(u, uid("sh.son", 0), gui_field_at(a, &x, bar, S(u, 48)), "On", &str_on))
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

static bool shape_color_row(App *a, Rect body, int *y, int pad, int fh, const char *lbl, uint32_t id, float rgb_io[4], int which) {
	Ui *u = &a->ui;
	int lw = S(u, 52);
	draw_text(&u->fb, rect_make(body.x0 + pad, *y, body.x0 + pad + lw, *y + fh), lbl, FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	Rect sw = rect_xywh(body.x0 + pad + lw, *y + S(u, 2), S(u, 48), fh - S(u, 4));
	fill_rrect(&u->fb, sw, u->t.radius_sm, color_f(rgb_io));
	stroke_rrect(&u->fb, sw, u->t.radius_sm, fmax2(1, u->sc), u->t.field_border);
	bool ch = false;
	if (ui_clicked(u, id, sw)) {
		memcpy(g_sh.pick_rgb, rgb_io, 12);
		g_sh.pick_which = which;
		g_sh.pick_layer = a->s.doc ? a->s.doc->active : -1;
		app_open_color_for(a, g_sh.pick_rgb, DLG_NONE);
	}
	Rect fgb = rect_make(sw.x1 + S(u, 6), *y, body.x1 - pad, *y + fh);
	if (ui_text_button(u, uid("ps.fg", which), fgb, "Use Foreground", false, true)) {
		memcpy(rgb_io, a->s.fg, 12);
		rgb_io[3] = 1.0f;
		ch = true;
	}
	*y += fh + S(u, 6);
	return ch;
}

static void shape_grad_props(App *a, Rect body, int *y, int pad, int fh, ShapeData *copy, bool *ch, bool *commit) {
	Ui *u = &a->ui;
	if (copy->fill_grad.nc < 2) op_gradient_init_preset(&copy->fill_grad, 0, a->s.fg, a->s.bg);
	Rect bar = rect_make(body.x0 + pad, *y, body.x1 - pad, *y + S(u, 22));
	grad_draw_ramp_rect(u, bar, &copy->fill_grad, false);
	if (ui_clicked(u, uid("ps.gbar", 0), bar))
		gui_open_gradient_editor(a, GRAD_TARGET_SHAPE, NULL, a->s.doc->active, -1, DLG_NONE, false);
	*y += S(u, 26);
	if (ui_text_button(u, uid("ps.ged", 0), rect_make(body.x0 + pad, *y, body.x1 - pad, *y + fh), "Edit Gradient...", false, true))
		gui_open_gradient_editor(a, GRAD_TARGET_SHAPE, NULL, a->s.doc->active, -1, DLG_NONE, false);
	*y += fh + S(u, 6);
	static const char *styles[] = { "Linear", "Radial", "Angle", "Reflected", "Diamond" };
	int st = iclamp(copy->fill_grad.style, 0, 4);
	int lw = S(u, 52);
	draw_text(&u->fb, rect_make(body.x0 + pad, *y, body.x0 + pad + lw, *y + fh), "Style", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	if (ui_dropdown(u, uid("ps.gst", 0), rect_make(body.x0 + pad + lw, *y, body.x1 - pad, *y + fh), styles, 5, &st, NULL) && st != copy->fill_grad.style) {
		copy->fill_grad.style = st; *ch = *commit = true;
	}
	*y += fh + S(u, 6);
	float ang = copy->fill_grad.angle, sc = fclamp(copy->fill_grad.scale > 0.0f ? copy->fill_grad.scale : 1.0f, 0.1f, 4.0f) * 100.0f;
	draw_text(&u->fb, rect_make(body.x0 + pad, *y, body.x0 + pad + lw, *y + fh), "Angle", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	int ra = ui_number(u, uid("ps.gang", 0), rect_make(body.x0 + pad + lw, *y, body.x1 - pad, *y + fh), &ang, -180, 180, 1, "\xC2\xB0", 0);
	if (ra) { copy->fill_grad.angle = ang; copy->fill_grad.has_vec = false; *ch = true; if (ra == 2) *commit = true; }
	*y += fh + S(u, 6);
	draw_text(&u->fb, rect_make(body.x0 + pad, *y, body.x0 + pad + lw, *y + fh), "Scale", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	int rs = ui_number(u, uid("ps.gsc", 0), rect_make(body.x0 + pad + lw, *y, body.x1 - pad, *y + fh), &sc, 10, 400, 1, "%", 0);
	if (rs) { copy->fill_grad.scale = fclamp(sc * 0.01f, 0.1f, 4.0f); copy->fill_grad.has_vec = false; *ch = true; if (rs == 2) *commit = true; }
	*y += fh + S(u, 6);
	if (ui_checkbox(u, uid("ps.grev", 0), rect_xywh(body.x0 + pad, *y, S(u, 86), fh), "Reverse", &copy->fill_grad.reverse)) *ch = *commit = true;
	if (ui_checkbox(u, uid("ps.gdth", 0), rect_make(body.x0 + pad + S(u, 90), *y, body.x1 - pad, *y + fh), "Dither", &copy->fill_grad.dither)) *ch = *commit = true;
	*y += fh + S(u, 8);
}

void app_shapes_properties(App *a, Rect body, Layer *l) {
	if (!l || l->kind != LAYER_SHAPE || !l->shape) return;
	Ui *u = &a->ui;
	ShapeData copy = *l->shape;
	int pad = S(u, 12), fh = S(u, 24), y = body.y0 + pad, lw = S(u, 52);
	bool ch = false, commit = false;
	if (g_sh.pick_which != 0 && a->s.doc && g_sh.pick_layer == a->s.doc->active) {
		float *dst = g_sh.pick_which == 1 ? copy.fill_rgb : copy.stroke_rgb;
		if (memcmp(dst, g_sh.pick_rgb, 12) != 0) { memcpy(dst, g_sh.pick_rgb, 12); dst[3] = 1.0f; ch = true; }
		if (a->dialog != DLG_COLOR) { g_sh.pick_which = 0; commit = true; }
	}
	draw_text(&u->fb, rect_make(body.x0 + pad, y, body.x1 - pad, y + fh), "Vector Shape", FONT_MEDIUM, u->t.text, ALIGN_LEFT);
	y += fh + S(u, 8);
	fill_rect(&u->fb, rect_make(body.x0 + pad, y, body.x1 - pad, y + imax(1, S(u, 1))), u->t.separator);
	y += S(u, 8);
	static const char *fmodes[] = { "None", "Solid Color", "Gradient" };
	int fk = iclamp(copy.fill_kind, 0, 2);
	draw_text(&u->fb, rect_make(body.x0 + pad, y, body.x0 + pad + lw, y + fh), "Fill", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	if (ui_dropdown(u, uid("ps.fk", 0), rect_make(body.x0 + pad + lw, y, body.x1 - pad, y + fh), fmodes, 3, &fk, NULL) && fk != copy.fill_kind) {
		copy.fill_kind = fk;
		if (fk == 2 && copy.fill_grad.nc < 2) op_gradient_init_preset(&copy.fill_grad, a->s.grad.preset, a->s.fg, a->s.bg);
		ch = commit = true;
	}
	y += fh + S(u, 6);
	if (copy.fill_kind == 1) {
		if (shape_color_row(a, body, &y, pad, fh, "Color", uid("ps.fcol", 0), copy.fill_rgb, 1)) ch = commit = true;
	} else if (copy.fill_kind == 2) {
		shape_grad_props(a, body, &y, pad, fh, &copy, &ch, &commit);
	}
	bool son = copy.stroke_kind > 0;
	if (ui_checkbox(u, uid("ps.son", 0), rect_make(body.x0 + pad, y, body.x1 - pad, y + fh), "Stroke", &son)) { copy.stroke_kind = son ? 1 : 0; ch = commit = true; }
	y += fh + S(u, 6);
	if (copy.stroke_kind > 0) {
		if (shape_color_row(a, body, &y, pad, fh, "Color", uid("ps.scol", 0), copy.stroke_rgb, 2)) ch = commit = true;
		draw_text(&u->fb, rect_make(body.x0 + pad, y, body.x0 + pad + lw, y + fh), "Width", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
		int rw = ui_number(u, uid("ps.sw", 0), rect_make(body.x0 + pad + lw, y, body.x1 - pad, y + fh), &copy.stroke_width, 0.5f, 100.0f, 0.5f, "px", 1);
		if (rw) { ch = true; if (rw == 2) commit = true; }
		y += fh + S(u, 6);
		static const char *aligns[] = { "Center", "Inside", "Outside" };
		int al = iclamp(copy.stroke_align, 0, 2);
		draw_text(&u->fb, rect_make(body.x0 + pad, y, body.x0 + pad + lw, y + fh), "Align", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
		if (ui_dropdown(u, uid("ps.sal", 0), rect_make(body.x0 + pad + lw, y, body.x1 - pad, y + fh), aligns, 3, &al, NULL) && al != copy.stroke_align) {
			copy.stroke_align = al; ch = commit = true;
		}
		y += fh + S(u, 6);
	}
	if (copy.kind == SHAPE_RECT) {
		draw_text(&u->fb, rect_make(body.x0 + pad, y, body.x0 + pad + lw, y + fh), "Radius", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
		int rc = ui_number(u, uid("ps.cr", 0), rect_make(body.x0 + pad + lw, y, body.x1 - pad, y + fh), &copy.corner_r, 0.0f, 500.0f, 1.0f, "px", 0);
		if (rc) { ch = true; if (rc == 2) commit = true; }
	}
	if (ch || commit) layer_shape_set(&a->s, a->s.doc->active, &copy, commit);
}
