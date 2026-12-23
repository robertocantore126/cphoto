/* The shape tools and the two arrows: their options bar, and the canvas events that go to app_vec.c. */
#define PC_MEM_TAG MEM_UI
#include "app_vec.h"
#include "gui_dialog.h"
#include "gui_dlg_gradient.h"
#include "gui_grad_presets.h"
#include <math.h>
#include <stdio.h>

static bool ours(const App *a) { return a->s.doc && (vec_is_tool(a->s.tool) || vec_is_point_tool(a->s.tool) || a->s.tool == TOOL_GRADIENT); }

bool app_shapes_press(App *a, int sx, int sy, int button, int mods) {
	double dx, dy;
	if (button != 0 || !ours(a)) return false;
	if (app_gradient_press(a, sx, sy, button, mods)) return true; /* a handle of the gradient that is there */
	app_scr_to_doc(a, sx + 0.5, sy + 0.5, &dx, &dy);
	if (app_vec_press(a, dx, dy, sx, sy, mods)) return true;
	/* the arrows take the points of a document path only where there is one: without it the pen would begin one */
	return a->s.tool != TOOL_GRADIENT && !a->s.doc->npaths;
}

bool app_shapes_motion(App *a, double sx, double sy, int mods) {
	double dx, dy;
	if (g_vec.hold == VH_NONE || !a->s.doc) return false;
	app_scr_to_doc(a, sx + 0.5, sy + 0.5, &dx, &dy);
	return app_vec_motion(a, dx, dy, mods);
}

bool app_shapes_release(App *a, int sx, int sy, int mods) {
	if (g_vec.hold == VH_NONE) return false;
	app_shapes_motion(a, sx, sy, mods);
	return app_vec_release(a);
}

void app_shapes_draw_overlay(App *a) { app_vec_draw(a); }

/* ---- options bar ---- */

/* The number that makes the kind what it is, 0: none. */
static const char *sides_label(ShapeKind k) {
	return k == SHAPE_POLYGON ? "Sides:" : k == SHAPE_STAR ? "Points:" : k == SHAPE_FLOWER ? "Petals:" : k == SHAPE_SPIRAL ? "Turns:" : k == SHAPE_WAVE ? "Waves:" : NULL;
}
static const char *inner_label(ShapeKind k) {
	return k == SHAPE_STAR || k == SHAPE_FLOWER ? "Depth:" : k == SHAPE_RING ? "Hole:" : k == SHAPE_SPIRAL ? "Center:" : NULL;
}

/* The numbers of the kind of shape, in the bar. 1: changed, 2: and done. */
static int kind_numbers(App *a, Rect bar, int *x, ShapeData *v) {
	Ui *u = &a->ui;
	int r = 0;
	if (v->kind == SHAPE_RECT) {
		*x = gui_label_at(a, *x, bar, "Radius:");
		r = imax(r, ui_number(u, uid("sh.cr", 0), gui_field_at(a, x, bar, S(u, 58)), &v->corner_r, 0, 2000, 1, "px", 0));
	}
	const char *label = sides_label(v->kind);
	if (label) {
		float n = (float)v->sides;
		*x = gui_label_at(a, *x, bar, label);
		int c = ui_number(u, uid("sh.sd", 0), gui_field_at(a, x, bar, S(u, 44)), &n, v->kind == SHAPE_SPIRAL || v->kind == SHAPE_WAVE ? 1.0f : 3.0f, v->kind == SHAPE_SPIRAL ? 20.0f : v->kind == SHAPE_FLOWER ? 48.0f : v->kind == SHAPE_WAVE ? 60.0f : 24.0f, 0.2f, "", 0);
		if (c) v->sides = (int)lroundf(n);
		r = imax(r, c);
	}
	if ((label = inner_label(v->kind)) != NULL) {
		bool depth = v->kind == SHAPE_STAR || v->kind == SHAPE_FLOWER;
		float p = (depth ? 1.0f - v->inner_ratio : v->inner_ratio) * 100.0f;
		*x = gui_label_at(a, *x, bar, label);
		int c = ui_number(u, uid("sh.in", 0), gui_field_at(a, x, bar, S(u, 52)), &p, 0, 95, 1, "%", 0);
		if (c) v->inner_ratio = fclamp(depth ? 1.0f - p * 0.01f : p * 0.01f, 0.0f, 0.98f);
		r = imax(r, c);
	}
	return r;
}

/* Changes go to the selected shapes where there are any, and to the next one. */
static void changed(App *a, const ShapeData *was, const ShapeData *now, bool commit) {
	if (app_vec_shown(a)) { app_vec_paint(a, was, now, commit); return; }
	ShapeData *st = app_vec_style(a);
	*st = *now;
	st->fill_grad.has_vec = st->stroke_grad.has_vec = false;
}

static bool paint_kind(App *a, Rect bar, int *x, int which, ShapeData *v) {
	static const char *const LABEL[2] = { "Fill:", "Outline:" };
	static const char *kinds[] = { "None", "Color", "Gradient" };
	Ui *u = &a->ui;
	int *kind = which ? &v->stroke_kind : &v->fill_kind, k = iclamp(*kind, 0, 2);
	*x = gui_label_at(a, *x, bar, LABEL[which]);
	bool ch = ui_dropdown(u, uid("sh.kind", which), gui_field_at(a, x, bar, S(u, 98)), kinds, 3, &k, NULL);
	if (ch) *kind = k;
	return ch;
}

/* 1: changed, 2: and done. */
static int paint_numbers(App *a, Rect bar, int *x, ShapeData *v) {
	Ui *u = &a->ui;
	int r = paint_kind(a, bar, x, 0, v) ? 2 : 0;
	if (paint_kind(a, bar, x, 1, v)) r = 2;
	return imax(r, ui_number(u, uid("sh.sw", 0), gui_field_at(a, x, bar, S(u, 58)), &v->stroke_width, 0.1f, 500.0f, 0.1f, "px", 1));
}

static void new_layer_box(App *a, Rect bar, int *x) {
	Ui *u = &a->ui;
	ui_checkbox(u, uid("sh.nl", 0), rect_xywh(*x, bar.y0, S(u, 96), rect_h(bar)), "New Layer", &g_vec.new_layer);
	*x += S(u, 100);
}

bool app_vec_paint_bar(App *a, Rect bar, int *x) {
	const ShapeData *shown = app_vec_shown(a);
	ShapeData now = shown ? *shown : *app_vec_style(a), was = now;
	int r = paint_numbers(a, bar, x, &now);
	if (r) changed(a, &was, &now, r == 2);
	new_layer_box(a, bar, x);
	return r != 0;
}

static bool draw_bar(App *a, Rect bar, int x) {
	const ShapeData *shown = app_vec_shown(a);
	ShapeKind kind = (ShapeKind)(a->s.tool - TOOL_SHAPE_RECT);
	bool same = shown && shown->kind == kind;
	ShapeData now = shown ? *shown : *app_vec_style(a), was = now, next = *app_vec_style(a);
	int r = paint_numbers(a, bar, &x, &now);
	if (same) r = imax(r, kind_numbers(a, bar, &x, &now));
	else {
		next.kind = kind;
		if (kind_numbers(a, bar, &x, &next)) { ShapeData *st = app_vec_style(a); st->sides = next.sides; st->corner_r = next.corner_r; st->inner_ratio = next.inner_ratio; }
	}
	new_layer_box(a, bar, &x);
	if (r) changed(a, &was, &now, r == 2);
	return true;
}

bool app_vec_grad_bar(App *a, Rect bar, int x) {
	static const char *types[] = { "Linear", "Radial", "Angle", "Reflected", "Diamond" }, *where[] = { "Fill", "Outline" };
	Ui *u = &a->ui;
	const ShapeData *it = app_vec_shown(a);
	if (!it) return false;
	int line = app_vec_grad_on_line(it), h = S(u, 22);
	FxGradient g;
	app_vec_grad(a, &g, NULL);
	Rect ramp = rect_xywh(x, (bar.y0 + bar.y1 - h) / 2, S(u, 96), h);
	grad_draw_ramp_rect(u, ramp, &g, false);
	if (ui_clicked(u, uid("vg.ramp", 0), ramp)) gui_open_gradient_editor(a, GRAD_TARGET_SHAPE, NULL, a->s.doc->active, -1, DLG_NONE, false);
	x = ramp.x1 + S(u, 10);
	x = gui_label_at(a, x, bar, "Shape:");
	if (ui_dropdown(u, uid("vg.where", 0), gui_field_at(a, &x, bar, S(u, 86)), where, 2, &line, NULL)) g_vec.line_grad = line == 1;
	int t = iclamp(g.style, 0, 4);
	x = gui_label_at(a, x, bar, "Type:");
	bool ch = ui_dropdown(u, uid("vg.type", 0), gui_field_at(a, &x, bar, S(u, 92)), types, 5, &t, NULL);
	if (ch) g.style = t;
	if (ui_checkbox(u, uid("vg.rev", 0), rect_xywh(x, bar.y0, S(u, 74), rect_h(bar)), "Reverse", &g.reverse)) ch = true;
	if (ch) app_vec_grad_put(a, &g, true);
	return true;
}

static bool icon_at(App *a, Rect bar, int *x, const char *icon, int id, bool on) {
	Ui *u = &a->ui;
	int b = S(u, 26);
	bool hit = ui_icon_button(u, uid("va", id), rect_xywh(*x, (bar.y0 + bar.y1 - b) / 2, b, b), icon, false, on);
	*x += b + S(u, 2);
	return hit;
}

static bool text_at(App *a, Rect bar, int *x, const char *text, int w, int id, bool on) {
	Ui *u = &a->ui;
	return ui_text_button(u, uid("vt", id), gui_field_at(a, x, bar, S(u, w)), text, false, on);
}

static void repeat_bar(App *a, Rect bar, int x) {
	Ui *u = &a->ui;
	VecRepeat *r = &g_vec.rep;
	float n = (float)r->n, z = r->scale * 100.0f;
	int ch = 0;
	x = gui_label_at(a, x, bar, "Copies:");
	ch |= ui_number(u, uid("vr.n", 0), gui_field_at(a, &x, bar, S(u, 50)), &n, 1, 200, 0.2f, "", 0);
	x = gui_label_at(a, x, bar, "Around:");
	ch |= ui_number(u, uid("vr.a", 0), gui_field_at(a, &x, bar, S(u, 60)), &r->angle, -3600, 3600, 1, "\xC2\xB0", 0);
	x = gui_label_at(a, x, bar, "Each:");
	ch |= ui_number(u, uid("vr.z", 0), gui_field_at(a, &x, bar, S(u, 72)), &z, 50, 150, 0.2f, "%", 1);
	if (ch) { r->n = (int)lroundf(n); r->scale = z * 0.01f; app_vec_repeat(a, 1); }
	if (text_at(a, bar, &x, "Done", 60, 20, true)) app_vec_repeat(a, 2);
	else if (text_at(a, bar, &x, "Cancel", 64, 21, true)) app_vec_repeat(a, 3);
	else draw_text(&u->fb, rect_make(x + S(u, 6), bar.y0, bar.x1, bar.y1), "Drag on the canvas to place the middle", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
}

static bool arrow_bar(App *a, Rect bar, int x) {
	static const struct { const char *icon; PathOp op; } OPS[4] = { { "path-op-combine", PATH_OP_COMBINE }, { "path-op-subtract", PATH_OP_SUBTRACT }, { "path-op-intersect", PATH_OP_INTERSECT }, { "path-op-exclude", PATH_OP_EXCLUDE } };
	Ui *u = &a->ui;
	int idx = app_vec_layer(a), many = app_vec_count(a);
	if (g_vec.repeat) { repeat_bar(a, bar, x); return true; }
	if (icon_at(a, bar, &x, "copy", 0, many > 0)) { float by = (float)(12.0 * u->sc / a->zoom); vec_duplicate(&a->s, idx, &g_vec.pick, by, by); }
	if (icon_at(a, bar, &x, "trash", 1, many > 0)) vec_delete(&a->s, idx, &g_vec.pick);
	x += S(u, 8);
	if (icon_at(a, bar, &x, "chevron-up", 2, many > 0)) vec_order(&a->s, idx, &g_vec.pick, GetKeyState(VK_SHIFT) < 0 ? VEC_TO_TOP : VEC_UP);
	if (icon_at(a, bar, &x, "chevron-down", 3, many > 0)) vec_order(&a->s, idx, &g_vec.pick, GetKeyState(VK_SHIFT) < 0 ? VEC_TO_BOTTOM : VEC_DOWN);
	x += S(u, 8);
	for (int i = 0; i < 4; i++) if (icon_at(a, bar, &x, OPS[i].icon, 4 + i, many > 1)) vec_combine(&a->s, idx, &g_vec.pick, OPS[i].op);
	x += S(u, 8);
	if (text_at(a, bar, &x, "Repeat...", 78, 22, many > 0)) app_vec_repeat(a, 0);
	if (text_at(a, bar, &x, "Select All", 80, 23, idx >= 0)) for (int i = 0; i < shape_count(a->s.doc->layers[idx]->shape); i++) g_vec.pick.on[i] = 1;
	if (text_at(a, bar, &x, "Merge Layers", 100, 24, a->s.doc != NULL)) vec_merge_layers(&a->s);
	return true;
}

bool app_shapes_options_bar(App *a, Rect bar, int x) {
	if (vec_is_draw_tool(a->s.tool)) return draw_bar(a, bar, x);
	if ((a->s.tool == TOOL_PATH_SEL || vec_is_point_tool(a->s.tool)) && (app_vec_layer(a) >= 0 || !a->s.doc || !a->s.doc->npaths)) return arrow_bar(a, bar, x);
	return false;
}

/* The selection becomes a shape, painted as the next one would be, and is selected to go on with. */
void app_shape_from_selection(App *a) {
	ShapeData st = *app_vec_style(a);
	if (st.fill_kind == 1) memcpy(st.fill_rgb, a->s.fg, sizeof st.fill_rgb);
	if (!st.fill_kind && !st.stroke_kind) st.fill_kind = 1;
	int at = selection_to_vec(&a->s, &st, g_vec.smooth, g_vec.new_layer);
	if (at < 0) return;
	session_set_tool(&a->s, TOOL_PATH_SEL);
	app_vec_pick(a, at);
}
