/* Selecting the shapes of a Vector layer on the canvas, and dragging them, their handles, points and gradients. */
#define PC_MEM_TAG MEM_UI
#include "app_vec.h"
#include "gui_dialog.h"
#include "ops_vector.h"
#include "ops_vector_poly.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

#define RAD (3.14159265358979323846 / 180.0)
AppVec g_vec = { .smooth = 1.25f, .rep = { .n = 8, .angle = 360, .scale = 1 } };

bool vec_is_draw_tool(Tool t) { return t >= TOOL_SHAPE_RECT && t <= TOOL_SHAPE_WAVE; }
bool vec_is_point_tool(Tool t) { return t == TOOL_DIRECT_SEL || t == TOOL_PEN_ADD || t == TOOL_PEN_DEL || t == TOOL_PEN_CONVERT; }
bool vec_is_tool(Tool t) { return vec_is_draw_tool(t) || t == TOOL_PATH_SEL || t == TOOL_DIRECT_SEL; }

int app_vec_layer(App *a) {
	Document *d = a->s.doc;
	if (!d || !vec_can_edit(&a->s, d->active)) return -1;
	const Layer *l = d->layers[d->active];
	int n = shape_count(l->shape);
	if (l->id != g_vec.layer || d->id != g_vec.doc) { g_vec.layer = l->id; g_vec.doc = d->id; vec_pick_only(&g_vec.pick, n == 1 ? 0 : -1); g_vec.last = 0; }
	memset(g_vec.pick.on + n, 0, sizeof g_vec.pick.on - (size_t)n); /* an undo took some away */
	if (n == 1 && !g_vec.pick.on[0] && a->s.tool != TOOL_PATH_SEL) g_vec.pick.on[0] = 1;
	if (g_vec.last >= n || !g_vec.pick.on[g_vec.last])
		for (int i = 0; i < n; i++) if (g_vec.pick.on[i]) g_vec.last = i;
	return d->active;
}

int app_vec_count(App *a) {
	int idx = app_vec_layer(a);
	return idx < 0 ? 0 : vec_picked(&g_vec.pick, shape_count(a->s.doc->layers[idx]->shape));
}

const ShapeData *app_vec_shown(App *a) {
	int idx = app_vec_layer(a);
	const ShapeData *all = idx < 0 ? NULL : a->s.doc->layers[idx]->shape;
	return all && g_vec.last < shape_count(all) && g_vec.pick.on[g_vec.last] ? shape_item(all, g_vec.last) : NULL;
}

void app_vec_pick(App *a, int item) {
	app_vec_layer(a);
	vec_pick_only(&g_vec.pick, item);
	g_vec.last = imax(item, 0);
}

ShapeData *app_vec_style(App *a) {
	ShapeData *st = &g_vec.style;
	if (g_vec.styled) return st;
	memset(st, 0, sizeof *st);
	st->refs = 1;
	st->sides = 6;
	st->inner_ratio = 0.5f;
	st->fill_kind = 1;
	st->stroke_width = 2.0f;
	memcpy(st->fill_rgb, a->s.fg, sizeof st->fill_rgb);
	st->stroke_rgb[3] = 1.0f;
	if (a->s.grad.has_custom && a->s.grad.custom.nc >= 2) st->fill_grad = a->s.grad.custom;
	else op_gradient_init_preset(&st->fill_grad, a->s.grad.preset, a->s.fg, a->s.bg);
	st->fill_grad.has_vec = false;
	st->stroke_grad = st->fill_grad;
	g_vec.styled = true;
	return st;
}

void app_vec_drop(void) {
	shape_release(g_vec.base);
	g_vec.base = NULL;
	g_vec.hold = VH_NONE;
	g_vec.moved = g_vec.began = g_vec.repeat = false;
}

void app_vec_forget(void) { app_vec_drop(); g_vec.layer = 0; }

/* The layer shows all; the caller's reference is given back. */
static void show(App *a, ShapeData *all, const char *step) {
	int idx = app_vec_layer(a);
	if (all && idx >= 0) layer_shape_put(&a->s, idx, all, step);
	shape_release(all);
}

/* ---- the box and its handles ---- */

bool vec_frame_of(const ShapeData *all, const VecPick *p, VecFrame *f) {
	int n = shape_count(all), many = vec_picked(p, n);
	float b[4] = { 1e30f, 1e30f, -1e30f, -1e30f };
	if (!many) return false;
	for (int i = 0; i < n; i++) {
		if (!p->on[i]) continue;
		const ShapeData *it = shape_item(all, i);
		if (many == 1 && it->kind != SHAPE_CUSTOM && it->kind != SHAPE_LINE) {
			*f = (VecFrame){ it->x + it->w * 0.5, it->y + it->h * 0.5, fabs(it->w) * 0.5, fabs(it->h) * 0.5, it->rot };
			return true;
		}
		float q[4];
		op_shape_box(it, q);
		b[0] = fminf(b[0], q[0]); b[1] = fminf(b[1], q[1]); b[2] = fmaxf(b[2], q[2]); b[3] = fmaxf(b[3], q[3]);
	}
	*f = (VecFrame){ (b[0] + b[2]) * 0.5, (b[1] + b[3]) * 0.5, (b[2] - b[0]) * 0.5, (b[3] - b[1]) * 0.5, 0 };
	return true;
}

static const int8_t AT[8][2] = { { -1, -1 }, { 0, -1 }, { 1, -1 }, { 1, 0 }, { 1, 1 }, { 0, 1 }, { -1, 1 }, { -1, 0 } };

void vec_handle_at(const App *a, const VecFrame *f, int h, double *sx, double *sy) {
	double c = cos(f->ang), s = sin(f->ang), x, y;
	if (h == VEC_TURN) { x = 0; y = -f->hh - 24.0 * a->ui.sc / a->zoom; }
	else { x = AT[h][0] * f->hw; y = AT[h][1] * f->hh; }
	app_doc_to_scr(a, f->cx + x * c - y * s, f->cy + x * s + y * c, sx, sy);
}

static int handle_under(App *a, const VecFrame *f, int sx, int sy) {
	double reach = 7.0 * a->ui.sc, x0, y0, x1, y1;
	vec_handle_at(a, f, 0, &x0, &y0);
	vec_handle_at(a, f, 4, &x1, &y1);
	bool small = hypot(x1 - x0, y1 - y0) < 30.0 * a->ui.sc; /* there the sides' handles would cover the shape */
	for (int h = VEC_TURN; h >= 0; h--) {
		if (small && h < VEC_TURN && (h & 1)) continue;
		double x, y;
		vec_handle_at(a, f, h, &x, &y);
		if (fabs(sx - x) <= reach && fabs(sy - y) <= reach) return h;
	}
	return -1;
}

static Homography about(double x, double y, double m00, double m01, double m10, double m11) { /* a turn or a stretch that leaves (x, y) */
	return (Homography){ { m00, m01, x - m00 * x - m01 * y, m10, m11, y - m10 * x - m11 * y, 0, 0, 1 } };
}

static Homography stretch(const VecFrame *f, int h, double dx, double dy, int mods) {
	double c = cos(f->ang), s = sin(f->ang), lx = dx * c + dy * s, ly = dy * c - dx * s; /* the drag along the box's own sides */
	bool mid = (mods & KMOD_ALT) != 0;
	double kx = AT[h][0], ky = AT[h][1], part = mid ? 1.0 : 2.0;
	double sx = kx && f->hw > 1e-3 ? 1.0 + kx * lx / (f->hw * part) : 1.0, sy = ky && f->hh > 1e-3 ? 1.0 + ky * ly / (f->hh * part) : 1.0;
	if (mods & KMOD_SHIFT) {
		if (!kx) sx = fabs(sy);
		else if (!ky) sy = fabs(sx);
		else { double z = fmax(fabs(sx), fabs(sy)); sx = copysign(z, sx); sy = copysign(z, sy); }
	}
	if (fabs(sx) < 1e-3) sx = copysign(1e-3, sx);
	if (fabs(sy) < 1e-3) sy = copysign(1e-3, sy);
	double px = mid ? 0 : -kx * f->hw, py = mid ? 0 : -ky * f->hh; /* the side across stays */
	return about(f->cx + px * c - py * s, f->cy + px * s + py * c, sx * c * c + sy * s * s, (sx - sy) * c * s, (sx - sy) * c * s, sx * s * s + sy * c * c);
}

static Homography turn(const VecFrame *f, double x0, double y0, double x, double y, int mods) {
	double by = atan2(y - f->cy, x - f->cx) - atan2(y0 - f->cy, x0 - f->cx);
	if (mods & KMOD_SHIFT) by = round((by + f->ang) / (15.0 * RAD)) * (15.0 * RAD) - f->ang;
	return about(f->cx, f->cy, cos(by), -sin(by), sin(by), cos(by));
}

/* ---- the points of one shape ---- */

/* The shape as a path of its own, to change; its place in all. */
static PathData *points_mut(ShapeData *all, int item) {
	ShapeData *it = item ? shape_own(&all->more[item - 1]) : all;
	if (it->kind != SHAPE_CUSTOM) {
		PathData *pd = xmalloc(sizeof *pd);
		op_shape_to_path(it, pd);
		path_release(it->custom_path);
		it->custom_path = pd;
		it->kind = SHAPE_CUSTOM;
		it->rot = 0.0f;
	}
	return shape_custom_path_mut(it);
}

static void points_done(ShapeData *all, int item) {
	ShapeData *it = item ? all->more[item - 1] : all;
	shape_bounds_from_path(it, it->custom_path);
}

static bool point_under(App *a, const ShapeData *it, double dx, double dy) {
	PathData *pd = xmalloc(sizeof *pd);
	op_shape_to_path(it, pd);
	double best = 8.0 * a->ui.sc / a->zoom;
	bool found = false;
	for (int part = 0; part < 3 && !found; part++) /* the point before its handles, which may lie on it */
		for (int k = 0; k < pd->nsub; k++)
			for (int i = 0; i < pd->subs[k].n; i++) {
				const PathAnchor *p = &pd->subs[k].pts[i];
				if ((part == 1 && !p->has_in) || (part == 2 && !p->has_out)) continue;
				double r = hypot(dx - (part == 0 ? p->ax : part == 1 ? p->ix : p->ox), dy - (part == 0 ? p->ay : part == 1 ? p->iy : p->oy));
				if (r > best) continue;
				best = r; found = true;
				g_vec.sub = k; g_vec.at = i; g_vec.part = part;
			}
	xfree(pd);
	return found;
}

static void drop_handles(PathAnchor *p) {
	p->has_in = p->has_out = p->smooth = false;
	p->ix = p->ox = p->ax; p->iy = p->oy = p->ay;
}

static void corner_or_smooth(PathSubpath *sp, int i) {
	PathAnchor *p = &sp->pts[i];
	if (p->has_in || p->has_out) { drop_handles(p); return; }
	const PathAnchor *b = &sp->pts[(i + sp->n - 1) % sp->n], *c = &sp->pts[(i + 1) % sp->n];
	float tx = c->ax - b->ax, ty = c->ay - b->ay, len = hypotf(tx, ty);
	if (len < 1e-3f) return;
	float in = hypotf(p->ax - b->ax, p->ay - b->ay) / (3.0f * len), out = hypotf(c->ax - p->ax, c->ay - p->ay) / (3.0f * len);
	p->ix = p->ax - tx * in; p->iy = p->ay - ty * in;
	p->ox = p->ax + tx * out; p->oy = p->ay + ty * out;
	p->has_in = p->has_out = p->smooth = true;
}

static VPt piece_at(const PathAnchor *p, const PathAnchor *q, float t) {
	float u = 1 - t, x1 = p->has_out ? p->ox : p->ax, y1 = p->has_out ? p->oy : p->ay, x2 = q->has_in ? q->ix : q->ax, y2 = q->has_in ? q->iy : q->ay;
	return (VPt){ u * u * u * p->ax + 3 * u * u * t * x1 + 3 * u * t * t * x2 + t * t * t * q->ax, u * u * u * p->ay + 3 * u * u * t * y1 + 3 * u * t * t * y2 + t * t * t * q->ay };
}

/* The place on the outline nearest to the pointer: sub, at (the point before it) and how far on. */
static bool outline_under(App *a, const ShapeData *it, double dx, double dy, float *t) {
	PathData *pd = xmalloc(sizeof *pd);
	op_shape_to_path(it, pd);
	double best = 8.0 * a->ui.sc / a->zoom;
	bool found = false;
	for (int k = 0; k < pd->nsub; k++) {
		const PathSubpath *sp = &pd->subs[k];
		for (int i = 0; i < (sp->closed ? sp->n : sp->n - 1); i++)
			for (int j = 1; j < 64; j++) {
				VPt q = piece_at(&sp->pts[i], &sp->pts[(i + 1) % sp->n], (float)j / 64);
				double r = hypot(dx - q.x, dy - q.y);
				if (r < best && sp->n < PATH_MAX_ANCHORS) { best = r; found = true; g_vec.sub = k; g_vec.at = i; *t = (float)j / 64; }
			}
	}
	xfree(pd);
	return found;
}

/* A new point at t after point i; the outline stays as it is. */
static void split_piece(PathSubpath *sp, int i, float t) {
	PathAnchor *p = &sp->pts[i], *q = &sp->pts[(i + 1) % sp->n], m = { 0 };
	VPt at = piece_at(p, q, t);
	m.ax = m.ix = m.ox = at.x; m.ay = m.iy = m.oy = at.y;
	if (p->has_out || q->has_in) {
		float x1 = p->has_out ? p->ox : p->ax, y1 = p->has_out ? p->oy : p->ay, x2 = q->has_in ? q->ix : q->ax, y2 = q->has_in ? q->iy : q->ay;
		float hx = x1 + (x2 - x1) * t, hy = y1 + (y2 - y1) * t, ax = p->ax + (x1 - p->ax) * t, ay = p->ay + (y1 - p->ay) * t, bx = x2 + (q->ax - x2) * t, by = y2 + (q->ay - y2) * t;
		m.ix = ax + (hx - ax) * t; m.iy = ay + (hy - ay) * t;
		m.ox = hx + (bx - hx) * t; m.oy = hy + (by - hy) * t;
		m.has_in = m.has_out = m.smooth = true;
		p->ox = ax; p->oy = ay; p->has_out = true;
		q->ix = bx; q->iy = by; q->has_in = true;
	}
	memmove(&sp->pts[i + 2], &sp->pts[i + 1], (size_t)(sp->n - i - 1) * sizeof sp->pts[0]);
	sp->pts[i + 1] = m;
	sp->n++;
}

/* The points of the selected shape, changed at once: a tool's click, or a key. */
static void point_edit(App *a, Tool t, float at) {
	static const char *const STEP[3] = { "Add Point", "Delete Point", "Convert Point" };
	int k = t == TOOL_PEN_ADD ? 0 : t == TOOL_PEN_DEL ? 1 : 2, idx = app_vec_layer(a);
	ShapeData *all = xcalloc(1, sizeof *all);
	all->refs = 1;
	shape_copy(all, a->s.doc->layers[idx]->shape);
	PathSubpath *sp = &points_mut(all, g_vec.last)->subs[g_vec.sub];
	if (k == 0) { split_piece(sp, g_vec.at, at); g_vec.at++; }
	else if (k == 2) corner_or_smooth(sp, g_vec.at);
	else if (sp->n > 2) {
		memmove(&sp->pts[g_vec.at], &sp->pts[g_vec.at + 1], (size_t)(sp->n - g_vec.at - 1) * sizeof sp->pts[0]);
		sp->n--;
	}
	points_done(all, g_vec.last);
	show(a, all, STEP[k]);
}

static void drag_point(App *a, double dx, double dy, int mods) {
	ShapeData *all = xcalloc(1, sizeof *all);
	all->refs = 1;
	shape_copy(all, g_vec.base);
	PathAnchor *p = &points_mut(all, g_vec.last)->subs[g_vec.sub].pts[g_vec.at];
	float x = (float)(dx - g_vec.x0), y = (float)(dy - g_vec.y0);
	if (g_vec.part == 0) { p->ax += x; p->ay += y; p->ix += x; p->iy += y; p->ox += x; p->oy += y; }
	else {
		float *h[2][2] = { { &p->ix, &p->iy }, { &p->ox, &p->oy } };
		int k = g_vec.part - 1;
		*h[k][0] += x; *h[k][1] += y;
		if (mods & KMOD_ALT) p->smooth = false;
		else if (p->smooth) { *h[!k][0] = 2 * p->ax - *h[k][0]; *h[!k][1] = 2 * p->ay - *h[k][1]; }
	}
	points_done(all, g_vec.last);
	show(a, all, NULL);
}

/* ---- gradients ---- */

bool app_vec_grad_on_line(const ShapeData *it) { return !it->fill_kind || SHAPE_IS_OPEN(it->kind) || g_vec.line_grad; }

bool app_vec_grad(App *a, FxGradient *g, Rect *box) {
	const ShapeData *it = app_vec_shown(a);
	if (!it) return false;
	bool line = app_vec_grad_on_line(it);
	*g = line ? it->stroke_grad : it->fill_grad;
	if (g->nc < 2) *g = app_vec_style(a)->fill_grad;
	if (box) *box = op_shape_grad_box(it);
	return a->dialog == DLG_GRADIENT_EDITOR || (line ? it->stroke_kind == 2 && !it->stroke_along : it->fill_kind == 2);
}

void app_vec_grad_put(App *a, const FxGradient *g, bool commit) {
	const ShapeData *it = app_vec_shown(a);
	if (!it) return;
	ShapeData now = *it;
	if (app_vec_grad_on_line(it)) { now.stroke_grad = *g; now.stroke_kind = 2; if (a->dialog != DLG_GRADIENT_EDITOR) now.stroke_along = false; }
	else { now.fill_grad = *g; now.fill_kind = 2; }
	app_vec_paint(a, it, &now, commit);
}

static void paint_grad(FxGradient *to, const FxGradient *g, bool same) {
	FxGradient keep = *to;
	*to = *g;
	if (same) return;
	to->has_vec = keep.has_vec; /* each shape keeps the place of its own */
	to->x0 = keep.x0; to->y0 = keep.y0; to->x1 = keep.x1; to->y1 = keep.y1;
}

static void paint_one(ShapeData *it, const ShapeData *was, const ShapeData *now, bool same) {
	if (was->fill_kind != now->fill_kind) it->fill_kind = now->fill_kind;
	if (memcmp(was->fill_rgb, now->fill_rgb, sizeof was->fill_rgb)) memcpy(it->fill_rgb, now->fill_rgb, sizeof it->fill_rgb);
	if (memcmp(&was->fill_grad, &now->fill_grad, sizeof was->fill_grad) || (now->fill_kind == 2 && it->fill_grad.nc < 2)) paint_grad(&it->fill_grad, &now->fill_grad, same);
	if (was->stroke_kind != now->stroke_kind) it->stroke_kind = now->stroke_kind;
	if (memcmp(was->stroke_rgb, now->stroke_rgb, sizeof was->stroke_rgb)) memcpy(it->stroke_rgb, now->stroke_rgb, sizeof it->stroke_rgb);
	if (memcmp(&was->stroke_grad, &now->stroke_grad, sizeof was->stroke_grad) || (now->stroke_kind == 2 && it->stroke_grad.nc < 2)) paint_grad(&it->stroke_grad, &now->stroke_grad, same);
	if (was->stroke_width != now->stroke_width) it->stroke_width = now->stroke_width;
	if (was->stroke_align != now->stroke_align) it->stroke_align = now->stroke_align;
	if (was->stroke_along != now->stroke_along) it->stroke_along = now->stroke_along;
	if (it->kind != now->kind) return;
	if (was->sides != now->sides) it->sides = now->sides;
	if (was->corner_r != now->corner_r) it->corner_r = now->corner_r;
	if (was->inner_ratio != now->inner_ratio) it->inner_ratio = now->inner_ratio;
}

void app_vec_paint(App *a, const ShapeData *was, const ShapeData *now, bool commit) {
	int idx = app_vec_layer(a);
	if (idx < 0) return;
	ShapeData *v[VEC_MAX_ITEMS], old = *was, fresh = *now; /* was may be one of them */
	int n = shape_to_list(a->s.doc->layers[idx]->shape, v);
	for (int i = 0; i < n; i++) if (g_vec.pick.on[i]) paint_one(shape_own(&v[i]), &old, &fresh, i == g_vec.last || g_vec.hold == VH_GRAD); /* one line drawn over several: one gradient across them */
	ShapeData *st = app_vec_style(a); /* the next shape looks like this one */
	int sides = st->sides; float radius = st->corner_r, inner = st->inner_ratio;
	paint_one(st, &old, &fresh, false);
	if (vec_is_draw_tool(a->s.tool) && (int)fresh.kind != (int)(a->s.tool - TOOL_SHAPE_RECT)) { st->sides = sides; st->corner_r = radius; st->inner_ratio = inner; }
	st->fill_grad.has_vec = st->stroke_grad.has_vec = false;
	show(a, shape_from_list(v, n), commit ? "Edit Shape" : NULL);
	shape_list_free(v, n);
}

/* ---- repeat ---- */

void app_vec_repeat(App *a, int how) {
	int idx = app_vec_layer(a);
	if (idx < 0) { app_vec_drop(); return; }
	if (how == 0) {
		VecFrame f;
		const ShapeData *all = a->s.doc->layers[idx]->shape;
		if (!vec_frame_of(all, &g_vec.pick, &f)) return;
		app_vec_drop();
		g_vec.base = shape_retain((ShapeData *)all);
		g_vec.base_pick = g_vec.pick;
		g_vec.repeat = true;
		g_vec.repeat_layer = g_vec.layer;
		g_vec.rep.x = (float)f.cx; g_vec.rep.y = (float)(f.cy + f.hh * 1.25); /* under it: petals */
	}
	if (!g_vec.repeat) return;
	if (how == 3) {
		g_vec.pick = g_vec.base_pick;
		show(a, shape_retain(g_vec.base), NULL);
		app_vec_drop();
		return;
	}
	VecPick made;
	int many = vec_picked(&g_vec.base_pick, shape_count(g_vec.base)), room = VEC_MAX_ITEMS - shape_count(g_vec.base);
	g_vec.rep.n = iclamp(g_vec.rep.n, 1, 1 + room / imax(many, 1));
	ShapeData *all = vec_repeated(g_vec.base, &g_vec.base_pick, &g_vec.rep, &made);
	if (!all) return;
	show(a, all, how == 2 ? "Repeat Shape" : NULL);
	if (how == 2) { g_vec.pick = made; app_vec_drop(); }
}

void app_vec_repeat_sync(App *a) {
	if (!g_vec.repeat) return;
	int idx = app_vec_layer(a);
	if (idx >= 0 && g_vec.layer == g_vec.repeat_layer) { if (!vec_is_tool(a->s.tool)) app_vec_repeat(a, 2); return; }
	if (a->s.doc) history_push(&a->s, "Repeat Shape");
	app_vec_drop();
}

/* ---- press, drag, let go ---- */

static void hold(App *a, VecHold h, double dx, double dy) {
	int idx = app_vec_layer(a);
	shape_release(g_vec.base);
	g_vec.base = idx < 0 ? NULL : shape_retain(a->s.doc->layers[idx]->shape);
	g_vec.base_pick = g_vec.pick;
	g_vec.hold = h;
	g_vec.moved = g_vec.began = false;
	g_vec.x0 = dx; g_vec.y0 = dy;
	if (g_vec.base) vec_frame_of(g_vec.base, &g_vec.pick, &g_vec.frame);
}

/* The topmost shape under the pointer, in any Vector layer that can be edited; only: just the active layer. */
static int shape_under(App *a, double dx, double dy, bool only, int *layer) {
	Document *d = a->s.doc;
	float slack = (float)(5.0 * a->ui.sc / a->zoom);
	for (int i = d->nlayers - 1; i >= 0; i--) {
		const Layer *l = d->layers[i];
		if ((only && i != d->active) || !l->visible || !vec_can_edit(&a->s, i) || !doc_layer_ancestors_visible(d, i)) continue;
		for (int k = shape_count(l->shape) - 1; k >= 0; k--)
			if (op_shape_hit(shape_item(l->shape, k), (float)dx - l->ox, (float)dy - l->oy, slack)) { *layer = i; return k; }
	}
	return -1;
}

static bool press_select(App *a, double dx, double dy, int mods) {
	int layer = -1, k = shape_under(a, dx, dy, false, &layer);
	if (k < 0) {
		if (!(mods & KMOD_SHIFT) && app_vec_layer(a) >= 0) vec_pick_only(&g_vec.pick, -1);
		return false;
	}
	if (layer != a->s.doc->active) layer_select(&a->s, layer);
	app_vec_layer(a);
	if (mods & KMOD_SHIFT) g_vec.pick.on[k] = !g_vec.pick.on[k];
	else if (!g_vec.pick.on[k]) vec_pick_only(&g_vec.pick, k);
	if (!g_vec.pick.on[k]) return true;
	g_vec.last = k;
	if (a->s.tool == TOOL_PATH_SEL || vec_is_draw_tool(a->s.tool)) hold(a, VH_MOVE, dx, dy);
	return true;
}

static bool press_gradient(App *a, double dx, double dy) {
	int layer = -1, k = shape_under(a, dx, dy, true, &layer);
	if (app_vec_layer(a) < 0) return false;
	if (k >= 0 && !g_vec.pick.on[k]) app_vec_pick(a, k);
	if (!app_vec_count(a)) { snprintf(a->s.status, sizeof a->s.status, "Press on a shape to give it a gradient"); return true; }
	hold(a, VH_GRAD, dx, dy);
	return true;
}

bool app_vec_press(App *a, double dx, double dy, int sx, int sy, int mods) {
	Tool t = a->s.tool;
	if (t == TOOL_GRADIENT) return press_gradient(a, dx, dy);
	if (!vec_is_tool(t) && !vec_is_point_tool(t)) return false;
	int idx = app_vec_layer(a);
	VecFrame f;
	if (g_vec.repeat) {
		g_vec.hold = VH_PIVOT;
		g_vec.rep.x = (float)dx; g_vec.rep.y = (float)dy;
		app_vec_repeat(a, 1);
		return true;
	}
	if (idx >= 0 && vec_is_point_tool(t) && app_vec_shown(a)) {
		float at = 0;
		if (point_under(a, app_vec_shown(a), dx, dy)) {
			if (t == TOOL_DIRECT_SEL && (g_vec.part || !(mods & KMOD_ALT))) hold(a, VH_POINT, dx, dy);
			else if (t != TOOL_PEN_ADD) point_edit(a, t == TOOL_PEN_DEL ? t : TOOL_PEN_CONVERT, 0);
			return true;
		}
		if (t == TOOL_PEN_ADD && outline_under(a, app_vec_shown(a), dx, dy, &at)) { point_edit(a, t, at); return true; }
	}
	if (idx >= 0 && !vec_is_point_tool(t) && vec_frame_of(a->s.doc->layers[idx]->shape, &g_vec.pick, &f)) {
		int h = handle_under(a, &f, sx, sy);
		if (h >= 0) { hold(a, h == VEC_TURN ? VH_TURN : VH_SCALE, dx, dy); g_vec.handle = h; return true; }
	}
	if (vec_is_draw_tool(t) && !(mods & KMOD_CTRL)) { hold(a, VH_NEW, dx, dy); return true; }
	return press_select(a, dx, dy, mods);
}

/* line: only its outline can be seen. */
static ShapeData styled(App *a, bool line) {
	ShapeData sd = *app_vec_style(a);
	if (sd.fill_kind == 1) memcpy(sd.fill_rgb, a->s.fg, sizeof sd.fill_rgb);
	if (!line && !sd.fill_kind && !sd.stroke_kind) sd.fill_kind = 1; /* something of it has to be there */
	if (line && !sd.stroke_kind) { /* it takes the paint */
		sd.stroke_kind = sd.fill_kind == 2 ? 2 : 1;
		memcpy(sd.stroke_rgb, a->s.fg, sizeof sd.stroke_rgb);
		sd.stroke_grad = sd.fill_grad;
	}
	if (line) sd.fill_kind = 0;
	return sd;
}

int app_vec_put_path(App *a, const PathData *pd, int li, int item, bool line, const char *step) {
	PathData *copy = xmalloc(sizeof *copy);
	*copy = *pd;
	copy->refs = 1;
	if (li >= 0) {
		ShapeData *v[VEC_MAX_ITEMS];
		int n = shape_to_list(a->s.doc->layers[li]->shape, v);
		ShapeData *it = shape_own(&v[item]);
		path_release(it->custom_path);
		it->custom_path = copy;
		shape_bounds_from_path(it, copy);
		ShapeData *all = shape_from_list(v, n);
		layer_shape_put(&a->s, li, all, step);
		shape_release(all);
		shape_list_free(v, n);
		return item;
	}
	ShapeData sd = styled(a, line);
	sd.kind = SHAPE_CUSTOM;
	sd.custom_path = copy;
	shape_bounds_from_path(&sd, copy);
	int at = vec_add(&a->s, &sd, g_vec.new_layer, step);
	path_release(copy);
	if (at >= 0) app_vec_pick(a, at);
	return at;
}

static void new_shape(App *a, double x1, double y1, int mods) {
	double x0 = g_vec.x0, y0 = g_vec.y0, w = x1 - x0, h = y1 - y0;
	ShapeKind kind = (ShapeKind)(a->s.tool - TOOL_SHAPE_RECT);
	if (mods & KMOD_SHIFT) {
		double z = fmax(fabs(w), fabs(h));
		if (kind == SHAPE_LINE) { double at = round(atan2(h, w) / (45.0 * RAD)) * (45.0 * RAD); z = hypot(w, h); w = cos(at) * z; h = sin(at) * z; }
		else { w = copysign(z, w); h = copysign(z, h); }
	}
	if ((mods & KMOD_ALT) && kind != SHAPE_LINE) { x0 -= w; y0 -= h; w *= 2; h *= 2; } /* from the middle */
	ShapeData sd = styled(a, SHAPE_IS_OPEN(kind));
	sd.kind = kind;
	sd.x = (float)fmin(x0, x0 + w); sd.y = (float)fmin(y0, y0 + h); sd.w = (float)fabs(w); sd.h = (float)fabs(h);
	sd.line_x0 = (float)x0; sd.line_y0 = (float)y0; sd.line_x1 = (float)(x0 + w); sd.line_y1 = (float)(y0 + h);
	int n = g_vec.base ? shape_count(g_vec.base) : 0;
	if (g_vec.new_layer || !n || n >= VEC_MAX_ITEMS || g_vec.began) {
		if (g_vec.began) { layer_shape_put(&a->s, a->s.doc->active, &sd, NULL); return; }
		g_vec.began = layer_shape_begin(&a->s, &sd, NULL);
		app_vec_pick(a, 0);
		return;
	}
	ShapeData *v[VEC_MAX_ITEMS], *one = xcalloc(1, sizeof *one);
	one->refs = 1;
	shape_copy(one, &sd);
	shape_to_list(g_vec.base, v);
	v[n] = one;
	ShapeData *all = shape_from_list(v, n + 1);
	shape_list_free(v, n + 1);
	show(a, all, NULL);
	app_vec_pick(a, n);
}

bool app_vec_motion(App *a, double dx, double dy, int mods) {
	if (g_vec.hold == VH_NONE) return false;
	if (g_vec.hold == VH_PIVOT) { g_vec.rep.x = (float)dx; g_vec.rep.y = (float)dy; app_vec_repeat(a, 1); return true; }
	double x = dx - g_vec.x0, y = dy - g_vec.y0;
	if (!g_vec.moved && hypot(x, y) * a->zoom < 3.0) return true; /* a click */
	if (!g_vec.moved && g_vec.hold == VH_MOVE && (mods & KMOD_ALT)) { /* Alt: a copy goes, the shape stays */
		VecPick made = g_vec.pick;
		ShapeData *all = vec_with_copies(g_vec.base, &made);
		if (all) {
			show(a, shape_retain(all), NULL);
			g_vec.pick = made; /* only now has the layer that many shapes */
			shape_release(g_vec.base);
			g_vec.base = all;
		}
	}
	g_vec.moved = true;
	if (g_vec.hold == VH_NEW) { new_shape(a, dx, dy, mods); return true; }
	if (g_vec.hold == VH_POINT) { drag_point(a, dx, dy, mods); return true; }
	if (g_vec.hold == VH_GRAD) {
		FxGradient g;
		if (mods & KMOD_SHIFT) { double at = round(atan2(y, x) / (45.0 * RAD)) * (45.0 * RAD), z = hypot(x, y); x = cos(at) * z; y = sin(at) * z; }
		app_vec_grad(a, &g, NULL);
		g.has_vec = true;
		g.x0 = (float)g_vec.x0; g.y0 = (float)g_vec.y0; g.x1 = (float)(g_vec.x0 + x); g.y1 = (float)(g_vec.y0 + y);
		app_vec_grad_put(a, &g, false);
		return true;
	}
	Homography h = { { 1, 0, x, 0, 1, y, 0, 0, 1 } };
	if (g_vec.hold == VH_MOVE && (mods & KMOD_SHIFT)) { if (fabs(x) > fabs(y)) h.m[5] = 0; else h.m[2] = 0; }
	if (g_vec.hold == VH_SCALE) h = stretch(&g_vec.frame, g_vec.handle, x, y, mods);
	else if (g_vec.hold == VH_TURN) h = turn(&g_vec.frame, g_vec.x0, g_vec.y0, dx, dy, mods);
	show(a, vec_transformed(g_vec.base, &g_vec.pick, &h, false), NULL);
	return true;
}

bool app_vec_release(App *a) {
	static const char *const STEP[] = { "", "Move Shape", "Scale Shape", "Rotate Shape", "New Shape", "Shape Gradient", "Move Point", "" };
	if (g_vec.hold == VH_NONE) return false;
	if (g_vec.hold == VH_PIVOT) { g_vec.hold = VH_NONE; return true; }
	if (g_vec.moved && app_vec_layer(a) >= 0) history_push(&a->s, STEP[g_vec.hold]);
	else if (g_vec.hold == VH_NEW) press_select(a, g_vec.x0, g_vec.y0, 0); /* a click with a shape tool picks what is there */
	app_vec_drop();
	return true;
}

/* ---- keys ---- */

static bool delete_picked(App *a, int idx) {
	const ShapeData *it = app_vec_shown(a);
	if (a->s.tool == TOOL_DIRECT_SEL && it && it->kind == SHAPE_CUSTOM && it->custom_path && g_vec.sub < it->custom_path->nsub && g_vec.at < it->custom_path->subs[g_vec.sub].n && it->custom_path->subs[g_vec.sub].n > 2) {
		point_edit(a, TOOL_PEN_DEL, 0);
		return true;
	}
	return vec_delete(&a->s, idx, &g_vec.pick);
}

/* Escape in the middle of a drag: as it was before. */
static void cancel(App *a) {
	if (g_vec.began && app_vec_layer(a) >= 0) { layer_text_discard(&a->s, g_vec.layer); layer_select(&a->s, a->s.doc->active); }
	else if (g_vec.base && app_vec_layer(a) >= 0) { g_vec.pick = g_vec.base_pick; show(a, shape_retain(g_vec.base), NULL); }
	app_vec_drop();
}

bool app_vec_key(App *a, int vk, int mods) {
	if (!a->s.doc || (!vec_is_tool(a->s.tool) && !(a->s.tool == TOOL_GRADIENT && g_vec.hold != VH_NONE))) return false;
	if (g_vec.repeat && (vk == VK_RETURN || vk == VK_ESCAPE)) { app_vec_repeat(a, vk == VK_RETURN ? 2 : 3); return true; }
	if (vk == VK_ESCAPE && g_vec.hold != VH_NONE) { cancel(a); return true; }
	if (g_vec.hold == VH_NONE && !g_vec.repeat && app_vec_count(a) && !(mods & (KMOD_CTRL | KMOD_ALT))) {
		int idx = app_vec_layer(a);
		if (vk == VK_ESCAPE) { vec_pick_only(&g_vec.pick, -1); return true; }
		if (a->s.doc->has_selection) return false; /* Delete and the arrows are about the selection */
		if (vk == VK_DELETE || vk == VK_BACK) return delete_picked(a, idx);
		int by = mods & KMOD_SHIFT ? 10 : 1, x = (vk == VK_RIGHT) - (vk == VK_LEFT), y = (vk == VK_DOWN) - (vk == VK_UP);
		if ((x || y) && !vec_is_draw_tool(a->s.tool)) {
			Homography h = { { 1, 0, x * by, 0, 1, y * by, 0, 0, 1 } };
			show(a, vec_transformed(a->s.doc->layers[idx]->shape, &g_vec.pick, &h, false), "Move Shape");
			return true;
		}
	}
	return false;
}

LPCWSTR app_vec_cursor(App *a) {
	int idx = vec_is_tool(a->s.tool) && a->s.tool != TOOL_DIRECT_SEL ? app_vec_layer(a) : -1;
	VecFrame f;
	if (idx < 0 || g_vec.repeat || g_vec.hold == VH_NEW || !vec_frame_of(a->s.doc->layers[idx]->shape, &g_vec.pick, &f)) return NULL;
	int h = g_vec.hold == VH_SCALE ? g_vec.handle : g_vec.hold == VH_TURN ? VEC_TURN : g_vec.hold == VH_NONE ? handle_under(a, &f, a->ui.mx, a->ui.my) : -1;
	if (h < 0) return g_vec.hold == VH_MOVE ? (LPCWSTR)IDC_SIZEALL : NULL;
	if (h == VEC_TURN) return (LPCWSTR)IDC_HAND;
	static const LPCWSTR SIZES[4] = { (LPCWSTR)IDC_SIZENWSE, (LPCWSTR)IDC_SIZENS, (LPCWSTR)IDC_SIZENESW, (LPCWSTR)IDC_SIZEWE };
	return SIZES[(h + (int)lround((f.ang + a->view_angle) / (45.0 * RAD)) + 16) % 4];
}
