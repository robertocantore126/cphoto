/* Non-destructive on-canvas interactive Gradient control line (endpoints, stops, midpoints). */
#define PC_MEM_TAG MEM_UI
#include "app.h"
#include <math.h>

enum { GD_NONE = 0, GD_START, GD_END, GD_STOP, GD_MID };

static struct {
	int mode;
	int idx;
	int sel_kind; /* 0=stop, 1=mid */
	int sel_idx;
} g_gd;

static Layer *active_grad_layer(App *a) {
	Document *d = a && a->s.doc ? a->s.doc : NULL;
	if (!d || a->s.tool != TOOL_GRADIENT || !cphoto_env_on("CPHOTO_FILL_LAYERS")) return NULL;
	const Layer *l = doc_active(d);
	if (!l || l->kind != LAYER_FILL || l->fill_kind != FILL_GRADIENT) return NULL;
	return l;
}

static void grad_line_scr(App *a, const FxGradient *g, double *sx0, double *sy0, double *sx1, double *sy1) {
	FxGradient tmp = *g;
	if (!tmp.has_vec) op_gradient_ensure_vec(&tmp, doc_bounds(a->s.doc));
	app_doc_to_scr(a, tmp.x0, tmp.y0, sx0, sy0);
	app_doc_to_scr(a, tmp.x1, tmp.y1, sx1, sy1);
}

static void proj_onto_line(double px, double py, double x0, double y0, double x1, double y1, double *out_u, double *out_perp) {
	double dx = x1 - x0, dy = y1 - y0;
	double len2 = dx * dx + dy * dy;
	if (len2 < 1e-6) { *out_u = 0.0; *out_perp = hypot(px - x0, py - y0); return; }
	double len = sqrt(len2);
	double vx = px - x0, vy = py - y0;
	*out_u = (vx * dx + vy * dy) / len2;
	*out_perp = fabs(vx * dy - vy * dx) / len;
}

bool app_gradient_press(App *a, int sx, int sy, int button, int mods) {
	(void)mods;
	if (button != 0) return false;
	Layer *l = active_grad_layer(a);
	if (!l) return false;

	Layer next = *l;
	if (!next.fill_grad.has_vec) op_gradient_ensure_vec(&next.fill_grad, doc_bounds(a->s.doc));

	double x0, y0, x1, y1;
	app_doc_to_scr(a, next.fill_grad.x0, next.fill_grad.y0, &x0, &y0);
	app_doc_to_scr(a, next.fill_grad.x1, next.fill_grad.y1, &x1, &y1);
	double sc = a->ui.sc;

	if (hypot(sx - x0, sy - y0) <= 10.0 * sc) {
		g_gd.mode = GD_START;
		return true;
	}
	if (hypot(sx - x1, sy - y1) <= 10.0 * sc) {
		g_gd.mode = GD_END;
		return true;
	}

	FxGradient *g = &next.fill_grad;
	for (int i = 0; i < g->nc; i++) {
		double t = g->reverse ? 1.0 - g->cat[i] : g->cat[i];
		double px = x0 + (x1 - x0) * t, py = y0 + (y1 - y0) * t;
		if (hypot(sx - px, sy - py) <= 9.0 * sc) {
			g_gd.mode = GD_STOP;
			g_gd.idx = i;
			g_gd.sel_kind = 0;
			g_gd.sel_idx = i;
			return true;
		}
	}
	for (int i = 0; i < g->nc - 1; i++) {
		float m = g->cmid[i] > 0.0f ? fclamp(g->cmid[i], 0.13f, 0.87f) : 0.5f;
		double mt = g->cat[i] + (g->cat[i + 1] - g->cat[i]) * m;
		if (g->reverse) mt = 1.0 - mt;
		double px = x0 + (x1 - x0) * mt, py = y0 + (y1 - y0) * mt;
		if (hypot(sx - px, sy - py) <= 8.0 * sc) {
			g_gd.mode = GD_MID;
			g_gd.idx = i;
			g_gd.sel_kind = 1;
			g_gd.sel_idx = i;
			return true;
		}
	}

	double u = 0.0, perp = 0.0;
	proj_onto_line(sx, sy, x0, y0, x1, y1, &u, &perp);
	if (perp <= 7.0 * sc && u >= 0.01 && u <= 0.99 && g->nc < FX_MAX_STOPS) {
		float gt = fclamp((float)(g->reverse ? 1.0 - u : u), 0.0f, 1.0f);
		float col[4];
		op_gradient_sample(g, gt, col);
		int ni = op_gradient_add_color_stop(g, gt, col);
		if (ni >= 0) {
			layer_fill_set(&a->s, a->s.doc->active, &next, false);
			a->s.grad.custom = next.fill_grad;
			g_gd.mode = GD_STOP;
			g_gd.idx = ni;
			g_gd.sel_kind = 0;
			g_gd.sel_idx = ni;
			return true;
		}
	}
	return false;
}

bool app_gradient_motion(App *a, double sx, double sy, int mods) {
	if (g_gd.mode == GD_NONE) return false;
	Layer *l = active_grad_layer(a);
	if (!l) { g_gd.mode = GD_NONE; return false; }

	Layer next = *l;
	FxGradient *g = &next.fill_grad;
	if (!g->has_vec) op_gradient_ensure_vec(g, doc_bounds(a->s.doc));

	if (g_gd.mode == GD_START || g_gd.mode == GD_END) {
		double dx, dy;
		app_scr_to_doc(a, sx + 0.5, sy + 0.5, &dx, &dy);
		if (mods & KMOD_SHIFT) {
			double ax = (g_gd.mode == GD_START) ? g->x1 : g->x0;
			double ay = (g_gd.mode == GD_START) ? g->y1 : g->y0;
			double vx = dx - ax, vy = dy - ay;
			double len = hypot(vx, vy);
			double ang = round(atan2(vy, vx) / (3.14159265358979323846 / 4.0)) * (3.14159265358979323846 / 4.0);
			dx = ax + cos(ang) * len;
			dy = ay + sin(ang) * len;
		}
		if (g_gd.mode == GD_START) { g->x0 = (float)dx; g->y0 = (float)dy; }
		else { g->x1 = (float)dx; g->y1 = (float)dy; }
		g->has_vec = true;
		layer_fill_set(&a->s, a->s.doc->active, &next, false);
		a->s.grad.custom = next.fill_grad;
		return true;
	}

	double x0, y0, x1, y1, u = 0.0, perp = 0.0;
	app_doc_to_scr(a, g->x0, g->y0, &x0, &y0);
	app_doc_to_scr(a, g->x1, g->y1, &x1, &y1);
	proj_onto_line(sx, sy, x0, y0, x1, y1, &u, &perp);

	if (g_gd.mode == GD_STOP) {
		if (g->nc > 2 && perp > 28.0 * a->ui.sc) {
			g_gd.sel_idx = op_gradient_del_color_stop(g, g_gd.idx);
			layer_fill_set(&a->s, a->s.doc->active, &next, true);
			a->s.grad.custom = next.fill_grad;
			g_gd.mode = GD_NONE;
			return true;
		}
		float gt = fclamp((float)(g->reverse ? 1.0 - u : u), 0.0f, 1.0f);
		g->cat[g_gd.idx] = gt;
		g_gd.idx = op_gradient_sort_color_stops(g, g_gd.idx);
		g_gd.sel_idx = g_gd.idx;
		layer_fill_set(&a->s, a->s.doc->active, &next, false);
		a->s.grad.custom = next.fill_grad;
		return true;
	}

	if (g_gd.mode == GD_MID && g_gd.idx + 1 < g->nc) {
		float gt = fclamp((float)(g->reverse ? 1.0 - u : u), 0.0f, 1.0f);
		float span = g->cat[g_gd.idx + 1] - g->cat[g_gd.idx];
		if (span > 1e-4f) {
			g->cmid[g_gd.idx] = fclamp((gt - g->cat[g_gd.idx]) / span, 0.13f, 0.87f);
			layer_fill_set(&a->s, a->s.doc->active, &next, false);
			a->s.grad.custom = next.fill_grad;
		}
		return true;
	}
	return false;
}

bool app_gradient_release(App *a, int sx, int sy, int mods) {
	(void)sx; (void)sy; (void)mods;
	if (g_gd.mode == GD_NONE) return false;
	Layer *l = active_grad_layer(a);
	if (l) {
		Layer next = *l;
		layer_fill_set(&a->s, a->s.doc->active, &next, true);
		a->s.grad.custom = next.fill_grad;
	}
	g_gd.mode = GD_NONE;
	return true;
}

void app_gradient_draw_overlay(App *a) {
	Layer *l = active_grad_layer(a);
	if (!l || (a->s.dragging && a->s.drag_tool == TOOL_GRADIENT)) return;
	Fb *fb = &a->ui.fb;
	float sc = a->ui.sc;
	double x0, y0, x1, y1;
	grad_line_scr(a, &l->fill_grad, &x0, &y0, &x1, &y1);

	draw_line(fb, (float)x0, (float)y0, (float)x1, (float)y1, 3.0f * sc, rgba(0, 0, 0, 170));
	draw_line(fb, (float)x0, (float)y0, (float)x1, (float)y1, 1.4f * sc, rgb(255, 255, 255));

	const FxGradient *g = &l->fill_grad;
	/* Midpoint diamonds along line */
	for (int i = 0; i < g->nc - 1; i++) {
		float m = g->cmid[i] > 0.0f ? fclamp(g->cmid[i], 0.13f, 0.87f) : 0.5f;
		double mt = g->cat[i] + (g->cat[i + 1] - g->cat[i]) * m;
		if (g->reverse) mt = 1.0 - mt;
		float mx = (float)(x0 + (x1 - x0) * mt), my = (float)(y0 + (y1 - y0) * mt);
		float r = 4.0f * sc;
		Color dc = (g_gd.sel_kind == 1 && g_gd.sel_idx == i) ? rgb(255, 196, 64) : rgb(240, 240, 240);
		draw_line(fb, mx, my - r, mx + r, my, 2.0f * sc, rgba(0, 0, 0, 180));
		draw_line(fb, mx + r, my, mx, my + r, 2.0f * sc, rgba(0, 0, 0, 180));
		draw_line(fb, mx, my + r, mx - r, my, 2.0f * sc, rgba(0, 0, 0, 180));
		draw_line(fb, mx - r, my, mx, my - r, 2.0f * sc, rgba(0, 0, 0, 180));
		draw_line(fb, mx, my - r, mx + r, my, 1.2f * sc, dc);
		draw_line(fb, mx + r, my, mx, my + r, 1.2f * sc, dc);
		draw_line(fb, mx, my + r, mx - r, my, 1.2f * sc, dc);
		draw_line(fb, mx - r, my, mx, my - r, 1.2f * sc, dc);
	}

	/* Color Stop handles along line */
	for (int i = 0; i < g->nc; i++) {
		double t = g->reverse ? 1.0 - g->cat[i] : g->cat[i];
		float px = (float)(x0 + (x1 - x0) * t), py = (float)(y0 + (y1 - y0) * t);
		bool sel = (g_gd.sel_kind == 0 && g_gd.sel_idx == i);
		float r = (sel ? 6.0f : 5.0f) * sc;
		fill_circle(fb, px, py, r + 1.5f * sc, sel ? rgb(255, 196, 64) : rgba(0, 0, 0, 190));
		fill_circle(fb, px, py, r, color_f(g->crgb[i]));
	}

	/* Endpoints */
	fill_circle(fb, (float)x0, (float)y0, 7.5f * sc, rgba(0, 0, 0, 200));
	fill_circle(fb, (float)x0, (float)y0, 5.5f * sc, rgb(255, 255, 255));
	fill_circle(fb, (float)x0, (float)y0, 2.2f * sc, rgb(40, 40, 40));

	fill_circle(fb, (float)x1, (float)y1, 7.5f * sc, rgba(0, 0, 0, 200));
	fill_circle(fb, (float)x1, (float)y1, 5.5f * sc, rgb(255, 255, 255));
	fill_circle(fb, (float)x1, (float)y1, 2.2f * sc, rgb(255, 255, 255));
}
