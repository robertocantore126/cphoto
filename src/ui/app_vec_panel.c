/* Properties of the selected shapes of a Vector layer. A change goes to all of them. */
#define PC_MEM_TAG MEM_UI
#include "app_vec.h"
#include "gui_dialog.h"
#include "gui_dlg_gradient.h"
#include "gui_grad_presets.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

typedef struct { App *a; Ui *u; int x0, x1, y, fh, lw; bool ch, commit; ShapeData now; } Form;
static struct { float rgb[3]; int which; uint64_t layer; int item; } g_pick; /* the color dialog: 1 the fill's, 2 the outline's */

static Rect row(Form *f, const char *label) {
	draw_text(&f->u->fb, rect_make(f->x0, f->y, f->x0 + f->lw, f->y + f->fh), label, FONT_BODY, f->u->t.text_dim, ALIGN_LEFT);
	Rect r = rect_make(f->x0 + f->lw, f->y, f->x1, f->y + f->fh);
	f->y += f->fh + S(f->u, 6);
	return r;
}
static void number(Form *f, int r) { if (r) f->ch = true; if (r == 2) f->commit = true; }
static void done(Form *f, bool hit) { if (hit) f->ch = f->commit = true; }

static void color_row(Form *f, float rgb[4], int which) {
	Ui *u = f->u;
	Rect r = row(f, "Color"), sw = rect_make(r.x0, r.y0 + S(u, 2), r.x0 + S(u, 48), r.y1 - S(u, 2));
	fill_rrect(&u->fb, sw, u->t.radius_sm, color_f(rgb));
	stroke_rrect(&u->fb, sw, u->t.radius_sm, fmax2(1, u->sc), u->t.field_border);
	if (ui_clicked(u, uid("vp.col", which), sw)) {
		memcpy(g_pick.rgb, rgb, sizeof g_pick.rgb);
		g_pick.which = which; g_pick.layer = g_vec.layer; g_pick.item = g_vec.last;
		app_open_color_for(f->a, g_pick.rgb, DLG_NONE);
	}
	if (ui_text_button(u, uid("vp.fg", which), rect_make(sw.x1 + S(u, 6), r.y0, r.x1, r.y1), "Use Foreground", false, true)) {
		memcpy(rgb, f->a->s.fg, 12);
		rgb[3] = 1.0f;
		done(f, true);
	}
}

/* The gradients that suit clean shapes, one click each. */
static void swatches(Form *f, FxGradient *g, int which) {
	static const char *const GROUPS[] = { "Chrome", "Iridescent", "Pastels" };
	Ui *u = f->u;
	int gap = S(u, 4), per = 7, w = (f->x1 - f->x0 - gap * (per - 1)) / per, h = S(u, 20), k = 0;
	for (int q = 0; q < 3; q++)
		for (int i = 0; i < grad_presets_count() && k < per * 3; i++) {
			const GradPreset *p = grad_presets_get(i);
			if (strcmp(p->group, GROUPS[q])) continue;
			Rect r = rect_xywh(f->x0 + (k % per) * (w + gap), f->y + (k / per) * (h + gap), w, h);
			grad_draw_ramp_rect(u, r, &p->grad, false);
			if (ui_clicked(u, uid("vp.sw", which * 1000 + i), r)) {
				FxGradient keep = *g;
				*g = p->grad;
				g->style = keep.style; g->angle = keep.angle; g->scale = keep.scale > 0 ? keep.scale : 1.0f; g->reverse = keep.reverse; g->dither = keep.dither;
				g->has_vec = keep.has_vec; g->x0 = keep.x0; g->y0 = keep.y0; g->x1 = keep.x1; g->y1 = keep.y1;
				done(f, true);
			}
			k++;
		}
	f->y += ((k + per - 1) / per) * (h + gap) + S(u, 4);
}

static void gradient(Form *f, FxGradient *g, bool line) {
	static const char *styles[] = { "Linear", "Radial", "Angle", "Reflected", "Diamond" };
	Ui *u = f->u;
	App *a = f->a;
	int id = line ? 1 : 0;
	if (g->nc < 2) *g = app_vec_style(a)->fill_grad;
	Rect ramp = rect_make(f->x0, f->y, f->x1, f->y + S(u, 22));
	grad_draw_ramp_rect(u, ramp, g, false);
	if (ui_clicked(u, uid("vp.ramp", id), ramp)) {
		g_vec.line_grad = line;
		gui_open_gradient_editor(a, GRAD_TARGET_SHAPE, NULL, a->s.doc->active, -1, DLG_NONE, false);
	}
	f->y += S(u, 28);
	swatches(f, g, id);
	if (line) {
		Rect r = rect_make(f->x0, f->y, f->x1, f->y + f->fh);
		done(f, ui_checkbox(u, uid("vp.along", 0), r, "Follow the line", &f->now.stroke_along));
		f->y += f->fh + S(u, 6);
	}
	if (!line || !f->now.stroke_along) {
		Rect r = row(f, "Style"), half = rect_make(r.x0, r.y0, (r.x0 + r.x1) / 2 - S(u, 3), r.y1);
		int st = iclamp(g->style, 0, 4);
		if (ui_dropdown(u, uid("vp.gst", id), half, styles, 5, &st, NULL) && st != g->style) { g->style = st; done(f, true); }
		int c = ui_number(u, uid("vp.gang", id), rect_make(half.x1 + S(u, 6), r.y0, r.x1, r.y1), &g->angle, -180, 180, 1, "\xC2\xB0", 0);
		if (c) g->has_vec = false; /* the line drawn on the canvas goes: the gradient fits the shape again */
		number(f, c);
	}
	Rect r = rect_make(f->x0, f->y, f->x1, f->y + f->fh);
	done(f, ui_checkbox(u, uid("vp.grev", id), rect_make(r.x0, r.y0, r.x0 + S(u, 84), r.y1), "Reverse", &g->reverse));
	if (!line || !f->now.stroke_along)
		if (ui_text_button(u, uid("vp.canvas", id), rect_make(r.x0 + S(u, 90), r.y0, r.x1, r.y1), "Draw on Canvas", false, true)) { g_vec.line_grad = line; session_set_tool(&a->s, TOOL_GRADIENT); }
	f->y += f->fh + S(u, 10);
}

static void paint(Form *f, bool line) {
	static const char *kinds[] = { "None", "Color", "Gradient" };
	int *kind = line ? &f->now.stroke_kind : &f->now.fill_kind, k = iclamp(*kind, 0, 2);
	if (ui_dropdown(f->u, uid("vp.kind", line), row(f, line ? "Outline" : "Fill"), kinds, 3, &k, NULL) && k != *kind) { *kind = k; done(f, true); }
	if (*kind == 1) color_row(f, line ? f->now.stroke_rgb : f->now.fill_rgb, line ? 2 : 1);
	else if (*kind == 2) gradient(f, line ? &f->now.stroke_grad : &f->now.fill_grad, line);
	if (!line || !*kind) return;
	static const char *sides[] = { "Center", "Inside", "Outside" };
	Rect r = row(f, "Width"), half = rect_make(r.x0, r.y0, (r.x0 + r.x1) / 2 - S(f->u, 3), r.y1);
	number(f, ui_number(f->u, uid("vp.w", 0), half, &f->now.stroke_width, 0.1f, 500, 0.1f, "px", 1));
	k = iclamp(f->now.stroke_align, 0, 2);
	if (ui_dropdown(f->u, uid("vp.al", 0), rect_make(half.x1 + S(f->u, 6), r.y0, r.x1, r.y1), sides, 3, &k, NULL) && k != f->now.stroke_align) { f->now.stroke_align = k; done(f, true); }
}

static void color_picked(Form *f) {
	if (!g_pick.which) return;
	if (g_pick.layer != g_vec.layer || g_pick.item != g_vec.last) { g_pick.which = 0; return; }
	float *to = g_pick.which == 1 ? f->now.fill_rgb : f->now.stroke_rgb;
	if (memcmp(to, g_pick.rgb, 12)) { memcpy(to, g_pick.rgb, 12); to[3] = 1.0f; f->ch = true; }
	if (f->a->dialog != DLG_COLOR) { g_pick.which = 0; f->commit = true; }
}

void app_shapes_properties(App *a, Rect body, Layer *l) {
	if (!l || l->kind != LAYER_SHAPE || !l->shape) return;
	Ui *u = &a->ui;
	int pad = S(u, 12);
	Form f = { .a = a, .u = u, .x0 = body.x0 + pad, .x1 = body.x1 - pad, .y = body.y0 + pad, .fh = S(u, 24), .lw = S(u, 52) };
	const ShapeData *it = app_vec_shown(a);
	int n = shape_count(l->shape), many = app_vec_count(a);
	char title[64];
	if (n == 1) snprintf(title, sizeof title, "Vector Shape");
	else snprintf(title, sizeof title, "Vector Layer: %d of %d shapes", many, n);
	draw_text(&u->fb, rect_make(f.x0, f.y, f.x1, f.y + f.fh), title, FONT_MEDIUM, u->t.text, ALIGN_LEFT);
	f.y += f.fh + S(u, 8);
	if (!it) {
		draw_text(&u->fb, rect_make(f.x0, f.y, f.x1, f.y + f.fh), "Click a shape with the black arrow (A)", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
		return;
	}
	f.now = *it;
	ShapeData was = *it;
	color_picked(&f);
	Rect view = rect_make(body.x0, f.y, body.x1, body.y1);
	int mx = u->mx, my = u->my, top = f.y;
	if (ui_hover(u, view) && u->wheel != 0) { a->props_scroll -= (int)(u->wheel * S(u, 40)); u->wheel = 0; }
	if (!rect_contains(view, mx, my) && !u->active) u->mx = u->my = -10000; /* what is scrolled away lies under the panels around this one */
	fb_set_clip(&u->fb, view);
	f.y -= a->props_scroll;
	if (!SHAPE_IS_OPEN(it->kind)) paint(&f, false);
	paint(&f, true);
	int all = f.y + a->props_scroll - top, room = rect_h(view);
	a->props_scroll = iclamp(a->props_scroll, 0, imax(0, all - room));
	if (all > room) { /* more than fits: where this is */
		int h = imax(room * room / all, S(u, 16)), y = top + (room - h) * a->props_scroll / (all - room);
		fill_rect(&u->fb, rect_make(body.x1 - S(u, 5), y, body.x1 - S(u, 2), y + h), u->t.text_dim);
	}
	u->mx = mx; u->my = my;
	if (f.ch || f.commit) app_vec_paint(a, &was, &f.now, f.commit);
}
