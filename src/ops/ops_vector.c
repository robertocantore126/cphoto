/* Shapes as paths, paths as straight pieces, and shapes moved or transformed (L2). ops_vector_draw.c draws them. */
#define PC_MEM_TAG MEM_DOC
#include "ops_vector_poly.h"
#include <math.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

void op_shape_to_path(const ShapeData *sd, PathData *out) {
	if (!sd || !out) return;
	memset(out, 0, sizeof *out);
	out->refs = 1;
	out->nsub = 1;
	PathSubpath *sp = &out->subs[0];
	float x0 = sd->x, y0 = sd->y, w = sd->w, h = sd->h;
	if (w < 0) { x0 += w; w = -w; }
	if (h < 0) { y0 += h; h = -h; }
	float cx = x0 + w * 0.5f, cy = y0 + h * 0.5f, rx = w * 0.5f, ry = h * 0.5f;
	if (sd->kind == SHAPE_RECT) {
		sp->closed = true;
		float cr = fclamp(sd->corner_r, 0.0f, fminf(rx, ry));
		if (cr <= 0.5f) {
			sp->n = 4;
			vec_anchor(&sp->pts[0], x0, y0, x0, y0, x0, y0, false, false, false);
			vec_anchor(&sp->pts[1], x0 + w, y0, x0 + w, y0, x0 + w, y0, false, false, false);
			vec_anchor(&sp->pts[2], x0 + w, y0 + h, x0 + w, y0 + h, x0 + w, y0 + h, false, false, false);
			vec_anchor(&sp->pts[3], x0, y0 + h, x0, y0 + h, x0, y0 + h, false, false, false);
		} else {
			float k = 0.55228475f * cr;
			sp->n = 8;
			vec_anchor(&sp->pts[0], x0 + cr, y0, x0 + cr - k, y0, x0 + cr, y0, true, false, true);
			vec_anchor(&sp->pts[1], x0 + w - cr, y0, x0 + w - cr, y0, x0 + w - cr + k, y0, false, true, true);
			vec_anchor(&sp->pts[2], x0 + w, y0 + cr, x0 + w, y0 + cr - k, x0 + w, y0 + cr, true, false, true);
			vec_anchor(&sp->pts[3], x0 + w, y0 + h - cr, x0 + w, y0 + h - cr, x0 + w, y0 + h - cr + k, false, true, true);
			vec_anchor(&sp->pts[4], x0 + w - cr, y0 + h, x0 + w - cr + k, y0 + h, x0 + w - cr, y0 + h, true, false, true);
			vec_anchor(&sp->pts[5], x0 + cr, y0 + h, x0 + cr, y0 + h, x0 + cr - k, y0 + h, false, true, true);
			vec_anchor(&sp->pts[6], x0, y0 + h - cr, x0, y0 + h - cr + k, x0, y0 + h - cr, true, false, true);
			vec_anchor(&sp->pts[7], x0, y0 + cr, x0, y0 + cr, x0, y0 + cr - k, false, true, true);
		}
	} else if (sd->kind == SHAPE_ELLIPSE) {
		float kx = 0.55228475f * rx, ky = 0.55228475f * ry;
		sp->closed = true;
		sp->n = 4;
		vec_anchor(&sp->pts[0], cx, y0, cx - kx, y0, cx + kx, y0, true, true, true);
		vec_anchor(&sp->pts[1], x0 + w, cy, x0 + w, cy - ky, x0 + w, cy + ky, true, true, true);
		vec_anchor(&sp->pts[2], cx, y0 + h, cx + kx, y0 + h, cx - kx, y0 + h, true, true, true);
		vec_anchor(&sp->pts[3], x0, cy, x0, cy + ky, x0, cy - ky, true, true, true);
	} else if (sd->kind == SHAPE_TRIANGLE) {
		sp->closed = true;
		sp->n = 3;
		vec_anchor(&sp->pts[0], cx, y0, cx, y0, cx, y0, false, false, false);
		vec_anchor(&sp->pts[1], x0 + w, y0 + h, x0 + w, y0 + h, x0 + w, y0 + h, false, false, false);
		vec_anchor(&sp->pts[2], x0, y0 + h, x0, y0 + h, x0, y0 + h, false, false, false);
	} else if (sd->kind == SHAPE_POLYGON || sd->kind == SHAPE_STAR) {
		int sides = iclamp(sd->sides, 3, 24);
		int pts = (sd->kind == SHAPE_STAR) ? sides * 2 : sides;
		float ir = fclamp(sd->inner_ratio, 0.1f, 0.95f);
		sp->closed = true;
		sp->n = imin(pts, PATH_MAX_ANCHORS);
		for (int i = 0; i < sp->n; i++) {
			double a = -M_PI * 0.5 + (2.0 * M_PI * i) / sp->n;
			float sc = (sd->kind == SHAPE_STAR && (i & 1)) ? ir : 1.0f;
			float px = cx + (float)cos(a) * rx * sc, py = cy + (float)sin(a) * ry * sc;
			vec_anchor(&sp->pts[i], px, py, px, py, px, py, false, false, false);
		}
	} else if (sd->kind == SHAPE_LINE) {
		sp->closed = false;
		sp->n = 2;
		vec_anchor(&sp->pts[0], sd->line_x0, sd->line_y0, sd->line_x0, sd->line_y0, sd->line_x0, sd->line_y0, false, false, false);
		vec_anchor(&sp->pts[1], sd->line_x1, sd->line_y1, sd->line_x1, sd->line_y1, sd->line_x1, sd->line_y1, false, false, false);
	} else if (!vec_kind_path(sd, cx, cy, rx, ry, out)) {
		if (sd->custom_path && sd->custom_path->nsub > 0) {
			*out = *sd->custom_path;
			out->refs = 1;
		} else {
			ShapeData fallback = *sd;
			fallback.kind = SHAPE_STAR; fallback.sides = 5; fallback.inner_ratio = 0.45f;
			op_shape_to_path(&fallback, out);
		}
	}
	if (sd->rot != 0.0f && sd->kind != SHAPE_LINE && sd->kind != SHAPE_CUSTOM) vec_path_turn(out, cx, cy, sd->rot);
}

static void poly_push(Poly *pl, float x, float y) {
	if (pl->n == pl->cap) {
		pl->cap = pl->cap ? pl->cap * 2 : 64;
		pl->pts = xrealloc(pl->pts, (size_t)pl->cap * sizeof *pl->pts);
	}
	pl->pts[pl->n++] = (VPt){ x, y };
}

void vec_flatten(const PathSubpath *sp, Poly *pl) {
	pl->n = 0;
	pl->closed = sp->closed;
	if (sp->n <= 0) return;
	poly_push(pl, sp->pts[0].ax, sp->pts[0].ay);
	int segs = sp->closed ? sp->n : sp->n - 1;
	for (int i = 0; i < segs; i++) {
		const PathAnchor *a = &sp->pts[i];
		const PathAnchor *b = &sp->pts[(i + 1) % sp->n];
		if (!a->has_out && !b->has_in) {
			poly_push(pl, b->ax, b->ay);
			continue;
		}
		float p0x = a->ax, p0y = a->ay;
		float p1x = a->has_out ? a->ox : a->ax, p1y = a->has_out ? a->oy : a->ay;
		float p2x = b->has_in ? b->ix : b->ax, p2y = b->has_in ? b->iy : b->ay;
		float p3x = b->ax, p3y = b->ay;
		float cplen = hypotf(p1x - p0x, p1y - p0y) + hypotf(p2x - p1x, p2y - p1y) + hypotf(p3x - p2x, p3y - p2y);
		int steps = iclamp((int)ceilf(sqrtf(cplen) * 1.6f), 8, 512); /* less than a tenth of a pixel from the curve, at any size */
		for (int s = 1; s <= steps; s++) {
			float t = (float)s / (float)steps, u = 1.0f - t;
			float x = u*u*u*p0x + 3*u*u*t*p1x + 3*u*t*t*p2x + t*t*t*p3x;
			float y = u*u*u*p0y + 3*u*u*t*p1y + 3*u*t*t*p2y + t*t*t*p3y;
			poly_push(pl, x, y);
		}
	}
}

Rect op_path_bounds(const PathData *pd) {
	if (!pd || pd->nsub <= 0) return rect_make(0, 0, 0, 0);
	float minx = 1e9f, miny = 1e9f, maxx = -1e9f, maxy = -1e9f;
	bool any = false;
	Poly pl = { 0 };
	for (int s = 0; s < pd->nsub; s++) {
		vec_flatten(&pd->subs[s], &pl);
		for (int i = 0; i < pl.n; i++) {
			if (pl.pts[i].x < minx) minx = pl.pts[i].x;
			if (pl.pts[i].y < miny) miny = pl.pts[i].y;
			if (pl.pts[i].x > maxx) maxx = pl.pts[i].x;
			if (pl.pts[i].y > maxy) maxy = pl.pts[i].y;
			any = true;
		}
	}
	xfree(pl.pts);
	if (!any) return rect_make(0, 0, 0, 0);
	return rect_make((int)floorf(minx) - 2, (int)floorf(miny) - 2, (int)ceilf(maxx) + 2, (int)ceilf(maxy) + 2);
}

/* Coverage of one shape component (polys [i0, i1)) at (px, py) under its fill rule. */
static bool component_in(const Poly *polys, int i0, int i1, float px, float py) {
	bool parity = false;
	int wind = 0;
	for (int k = i0; k < i1; k++) {
		const Poly *pl = &polys[k];
		if (pl->n < 3) continue; /* an open one is filled as if a line closed it */
		for (int i = 0, j = pl->n - 1; i < pl->n; j = i++) {
			float xi = pl->pts[i].x, yi = pl->pts[i].y;
			float xj = pl->pts[j].x, yj = pl->pts[j].y;
			if (((yi > py) != (yj > py)) && (px < (xj - xi) * (py - yi) / (yj - yi + 1e-12f) + xi)) {
				parity = !parity;
				wind += yi > yj ? 1 : -1;
			}
		}
	}
	return polys[i0].rule == PATH_FILL_NONZERO ? wind != 0 : parity;
}

/* Every shape component (a subpath plus the JOIN subpaths after it) is filled on its own and
 * folded in order with its operation; the first one always combines. Port of PhotoCraft
 * vector/src (Path::components + effective_op, doc/src/vector.rs). */
bool vec_polys_in(const Poly *polys, int np, float px, float py) {
	bool acc = false;
	for (int i = 0; i < np;) {
		int j = i + 1;
		while (j < np && polys[j].op == PATH_OP_JOIN) j++;
		bool in = component_in(polys, i, j, px, py);
		int op = i == 0 ? PATH_OP_COMBINE : polys[i].op;
		if (op == PATH_OP_SUBTRACT) acc = acc && !in;
		else if (op == PATH_OP_INTERSECT) acc = acc && in;
		else if (op == PATH_OP_EXCLUDE) acc = acc != in;
		else acc = acc || in;
		i = j;
	}
	return acc;
}

float vec_seg_dist(float px, float py, float x0, float y0, float x1, float y1, float *along) {
	float dx = x1 - x0, dy = y1 - y0;
	float l2 = dx * dx + dy * dy;
	float t = l2 > 1e-8f ? fclamp(((px - x0) * dx + (py - y0) * dy) / l2, 0.0f, 1.0f) : 0.0f;
	float vx = px - (x0 + t * dx), vy = py - (y0 + t * dy);
	*along = t;
	return sqrtf(vx * vx + vy * vy);
}

void vec_polys_build(const PathData *pd, Poly *polys, int *np) {
	*np = imin(pd->nsub, PATH_MAX_SUBPATHS);
	for (int i = 0; i < *np; i++) {
		memset(&polys[i], 0, sizeof polys[i]);
		vec_flatten(&pd->subs[i], &polys[i]);
		polys[i].op = pd->subs[i].op;
		polys[i].rule = pd->fill_rule;
	}
}

void vec_polys_free(Poly *polys, int np) {
	for (int i = 0; i < np; i++) xfree(polys[i].pts);
}

PathData *shape_custom_path_mut(ShapeData *sd) {
	if (!sd) return NULL;
	if (!sd->custom_path) {
		sd->custom_path = xcalloc(1, sizeof *sd->custom_path);
		sd->custom_path->refs = 1;
		return sd->custom_path;
	}
	if (sd->custom_path->refs <= 1) return sd->custom_path;
	PathData *n = xmalloc(sizeof *n);
	*n = *sd->custom_path;
	n->refs = 1;
	path_release(sd->custom_path);
	sd->custom_path = n;
	return n;
}

void shape_bounds_from_path(ShapeData *sd, const PathData *pd) {
	if (!pd || pd->nsub <= 0) return;
	float minx = 1e30f, miny = 1e30f, maxx = -1e30f, maxy = -1e30f;
	bool any = false;
	for (int s = 0; s < pd->nsub; s++) {
		const PathSubpath *sp = &pd->subs[s];
		for (int i = 0; i < sp->n; i++) {
			const PathAnchor *a = &sp->pts[i];
			float xs[3] = { a->ax, a->has_in ? a->ix : a->ax, a->has_out ? a->ox : a->ax };
			float ys[3] = { a->ay, a->has_in ? a->iy : a->ay, a->has_out ? a->oy : a->ay };
			for (int k = 0; k < 3; k++) {
				if (xs[k] < minx) minx = xs[k];
				if (ys[k] < miny) miny = ys[k];
				if (xs[k] > maxx) maxx = xs[k];
				if (ys[k] > maxy) maxy = ys[k];
				any = true;
			}
		}
	}
	if (any) {
		sd->x = minx; sd->y = miny;
		sd->w = maxx - minx; sd->h = maxy - miny;
	}
}

static void translate_one(ShapeData *sd, float dx, float dy) {
	sd->x += dx; sd->y += dy;
	sd->line_x0 += dx; sd->line_y0 += dy;
	sd->line_x1 += dx; sd->line_y1 += dy;
	FxGradient *g[2] = { &sd->fill_grad, &sd->stroke_grad };
	for (int i = 0; i < 2; i++)
		if (g[i]->has_vec) { g[i]->x0 += dx; g[i]->y0 += dy; g[i]->x1 += dx; g[i]->y1 += dy; }
	if (sd->kind != SHAPE_CUSTOM || !sd->custom_path) return;
	PathData *pd = shape_custom_path_mut(sd);
	for (int s = 0; s < pd->nsub; s++) {
		for (int i = 0; i < pd->subs[s].n; i++) {
			PathAnchor *a = &pd->subs[s].pts[i];
			a->ax += dx; a->ay += dy;
			a->ix += dx; a->iy += dy;
			a->ox += dx; a->oy += dy;
		}
	}
}

void shape_translate(ShapeData *sd, float dx, float dy) {
	if (!sd || (dx == 0.0f && dy == 0.0f)) return;
	translate_one(sd, dx, dy);
	for (int i = 0; i < sd->nmore; i++) translate_one(shape_own(&sd->more[i]), dx, dy);
}

/* The rectangle, ellipse, flower... stays one where the transform only moves, turns and stretches it along its own
 * sides: its radius, points and petals can still be changed after. False: it has to become a path. */
static bool keep_kind(ShapeData *sd, const double m[6], double cx, double cy) {
	if (sd->kind == SHAPE_LINE) {
		float *p[2][2] = { { &sd->line_x0, &sd->line_y0 }, { &sd->line_x1, &sd->line_y1 } };
		for (int i = 0; i < 2; i++) {
			double x = *p[i][0], y = *p[i][1];
			*p[i][0] = (float)(m[0] * x + m[1] * y + m[2]);
			*p[i][1] = (float)(m[3] * x + m[4] * y + m[5]);
		}
		sd->x = fminf(sd->line_x0, sd->line_x1); sd->y = fminf(sd->line_y0, sd->line_y1);
		sd->w = fabsf(sd->line_x1 - sd->line_x0); sd->h = fabsf(sd->line_y1 - sd->line_y0);
		return true;
	}
	if (sd->kind == SHAPE_CUSTOM) return false;
	double c = cos(sd->rot), s = sin(sd->rot);
	double ux = m[0] * c + m[1] * s, uy = m[3] * c + m[4] * s, vx = m[1] * c - m[0] * s, vy = m[4] * c - m[3] * s;
	double sx = hypot(ux, uy), sy = hypot(vx, vy);
	if (sx < 1e-9 || sy < 1e-9 || fabs(ux * vx + uy * vy) > 1e-6 * sx * sy || ux * vy - uy * vx <= 0.0) return false;
	double w = sd->w * sx, h = sd->h * sy, nx = m[0] * cx + m[1] * cy + m[2], ny = m[3] * cx + m[4] * cy + m[5];
	sd->x = (float)(nx - w * 0.5); sd->y = (float)(ny - h * 0.5);
	sd->w = (float)w; sd->h = (float)h;
	double turn = atan2(uy, ux);
	sd->rot = fabs(turn) < 1e-7 ? 0.0f : (float)turn;
	sd->corner_r = fclamp(sd->corner_r * (float)sqrt(sx * sy), 0.0f, 0.5f * fminf(fabsf(sd->w), fabsf(sd->h)));
	return true;
}

static void transform_path(ShapeData *sd, const Homography *h) {
	if (sd->kind != SHAPE_CUSTOM) {
		PathData *np = xmalloc(sizeof *np);
		op_shape_to_path(sd, np);
		path_release(sd->custom_path);
		sd->custom_path = np;
		sd->kind = SHAPE_CUSTOM;
		sd->rot = 0.0f;
	}
	PathData *pd = shape_custom_path_mut(sd);
	for (int s = 0; s < pd->nsub; s++) {
		for (int i = 0; i < pd->subs[s].n; i++) {
			PathAnchor *a = &pd->subs[s].pts[i];
			double ox, oy;
			homography_apply(h, a->ax, a->ay, &ox, &oy); a->ax = (float)ox; a->ay = (float)oy;
			homography_apply(h, a->ix, a->iy, &ox, &oy); a->ix = (float)ox; a->iy = (float)oy;
			homography_apply(h, a->ox, a->oy, &ox, &oy); a->ox = (float)ox; a->oy = (float)oy;
		}
	}
	shape_bounds_from_path(sd, pd);
}

Rect op_shape_grad_box(const ShapeData *sd) {
	PathData *pd = xmalloc(sizeof *pd);
	op_shape_to_path(sd, pd);
	Rect b = op_path_bounds(pd), in = rect_make(b.x0 + 2, b.y0 + 2, b.x1 - 2, b.y1 - 2);
	xfree(pd);
	return rect_is_empty(in) ? b : in;
}

static void transform_one(ShapeData *sd, const Homography *h, bool scale_stroke) {
	double w = fabs(h->m[8]) > 1e-12 ? h->m[8] : 1.0, m[6];
	for (int i = 0; i < 6; i++) m[i] = h->m[i] / w;
	double cx = sd->kind == SHAPE_LINE ? 0.5 * (sd->line_x0 + sd->line_x1) : (double)sd->x + 0.5 * (double)sd->w;
	double cy = sd->kind == SHAPE_LINE ? 0.5 * (sd->line_y0 + sd->line_y1) : (double)sd->y + 0.5 * (double)sd->h;
	bool flat = fabs(h->m[6] / w) < 1e-7 && fabs(h->m[7] / w) < 1e-7;
	FxGradient *g[2] = { sd->fill_kind == 2 ? &sd->fill_grad : NULL, sd->stroke_kind == 2 ? &sd->stroke_grad : NULL };
	if (!flat || fabs(m[1]) > 1e-6 || fabs(m[3]) > 1e-6 || m[0] <= 0.0 || m[4] <= 0.0) /* a gradient fitted to the shape turns with it */
		for (int i = 0; i < 2; i++) if (g[i] && !g[i]->has_vec && g[i]->style != FX_GRAD_SHAPE_BURST) op_gradient_ensure_vec(g[i], op_shape_grad_box(sd));
	if (!flat || !keep_kind(sd, m, cx, cy)) transform_path(sd, h);
	for (int i = 0; i < 2; i++) {
		if (!g[i] || !g[i]->has_vec) continue;
		double x0, y0, x1, y1;
		homography_apply(h, g[i]->x0, g[i]->y0, &x0, &y0);
		homography_apply(h, g[i]->x1, g[i]->y1, &x1, &y1);
		g[i]->x0 = (float)x0; g[i]->y0 = (float)y0;
		g[i]->x1 = (float)x1; g[i]->y1 = (float)y1;
	}
	if (scale_stroke && sd->stroke_width > 0.0f) {
		double sc = homography_local_scale(h, cx, cy);
		if (isfinite(sc) && sc > 0.0) sd->stroke_width = fmaxf(0.1f, sd->stroke_width * (float)sc);
	}
}

void shape_transform(ShapeData *sd, const Homography *h, bool scale_stroke) {
	if (!sd || !h) return;
	transform_one(sd, h, scale_stroke);
	for (int i = 0; i < sd->nmore; i++) transform_one(shape_own(&sd->more[i]), h, scale_stroke);
}

void op_shape_box(const ShapeData *sd, float b[4]) {
	PathData *pd = xmalloc(sizeof *pd);
	op_shape_to_path(sd, pd);
	Poly pl = { 0 };
	b[0] = b[1] = 1e30f; b[2] = b[3] = -1e30f;
	for (int k = 0; k < pd->nsub; k++) {
		vec_flatten(&pd->subs[k], &pl);
		for (int i = 0; i < pl.n; i++) {
			b[0] = fminf(b[0], pl.pts[i].x); b[1] = fminf(b[1], pl.pts[i].y);
			b[2] = fmaxf(b[2], pl.pts[i].x); b[3] = fmaxf(b[3], pl.pts[i].y);
		}
	}
	if (b[0] > b[2]) { b[0] = b[2] = sd->x; b[1] = b[3] = sd->y; }
	xfree(pl.pts);
	xfree(pd);
}

static float outline_reach(const ShapeData *sd) {
	return sd->stroke_kind > 0 ? sd->stroke_align ? sd->stroke_width : sd->stroke_width * 0.5f : 0.0f;
}

/* A box around the outline that is quick to have: not always the smallest. */
static void hull(const ShapeData *sd, float b[4]) {
	if (sd->kind == SHAPE_CUSTOM && sd->custom_path) {
		ShapeData at = { .x = sd->x, .y = sd->y };
		shape_bounds_from_path(&at, sd->custom_path);
		b[0] = at.x; b[1] = at.y; b[2] = at.x + at.w; b[3] = at.y + at.h;
		return;
	}
	float x0 = fminf(sd->x, sd->x + sd->w), y0 = fminf(sd->y, sd->y + sd->h), x1 = fmaxf(sd->x, sd->x + sd->w), y1 = fmaxf(sd->y, sd->y + sd->h);
	if (sd->kind == SHAPE_LINE) {
		x0 = fminf(sd->line_x0, sd->line_x1); x1 = fmaxf(sd->line_x0, sd->line_x1);
		y0 = fminf(sd->line_y0, sd->line_y1); y1 = fmaxf(sd->line_y0, sd->line_y1);
	} else if (sd->rot != 0.0f || sd->kind == SHAPE_FLOWER) {
		float cx = (x0 + x1) * 0.5f, cy = (y0 + y1) * 0.5f, w = (x1 - x0) * 0.5f, h = (y1 - y0) * 0.5f, over = sd->kind == SHAPE_FLOWER ? 1.1f : 1.0f; /* petals bulge */
		float c = fabsf(cosf(sd->rot)), s = fabsf(sinf(sd->rot)), rx = (w * c + h * s) * over, ry = (w * s + h * c) * over;
		x0 = cx - rx; x1 = cx + rx; y0 = cy - ry; y1 = cy + ry;
	}
	b[0] = x0; b[1] = y0; b[2] = x1; b[3] = y1;
}

Rect op_shape_area(const ShapeData *sd) {
	Rect all = rect_make(0, 0, 0, 0);
	for (int i = 0; i < shape_count(sd); i++) {
		const ShapeData *it = shape_item(sd, i);
		float b[4], pad = outline_reach(it) + 2.0f;
		hull(it, b);
		all = rect_union(all, rect_make((int)floorf(b[0] - pad), (int)floorf(b[1] - pad), (int)ceilf(b[2] + pad), (int)ceilf(b[3] + pad)));
	}
	return all;
}

bool op_shape_hit(const ShapeData *sd, float x, float y, float slack) {
	PathData *pd = xmalloc(sizeof *pd);
	op_shape_to_path(sd, pd);
	Poly polys[PATH_MAX_SUBPATHS];
	int np = 0;
	vec_polys_build(pd, polys, &np);
	xfree(pd);
	bool in = sd->fill_kind > 0 && !SHAPE_IS_OPEN(sd->kind) && vec_polys_in(polys, np, x, y);
	float reach = fmaxf(slack, outline_reach(sd)), at;
	for (int k = 0; k < np && !in; k++)
		for (int i = 0; i + (polys[k].closed ? 0 : 1) < polys[k].n && !in; i++) {
			const VPt *a = &polys[k].pts[i], *b = &polys[k].pts[(i + 1) % polys[k].n];
			in = vec_seg_dist(x, y, a->x, a->y, b->x, b->y, &at) <= reach;
		}
	vec_polys_free(polys, np);
	return in;
}
