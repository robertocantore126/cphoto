/* Vector path flattening, shape geometry, and 4x4 supersampled scanline rasterizer (L2). */
#define PC_MEM_TAG MEM_DOC
#include "ops_vector.h"
#include <math.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static void set_anchor(PathAnchor *a, float x, float y, float ix, float iy, float ox, float oy, bool hi, bool ho, bool sm) {
	a->ax = x; a->ay = y; a->ix = ix; a->iy = iy; a->ox = ox; a->oy = oy;
	a->has_in = hi; a->has_out = ho; a->smooth = sm;
}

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
			set_anchor(&sp->pts[0], x0, y0, x0, y0, x0, y0, false, false, false);
			set_anchor(&sp->pts[1], x0 + w, y0, x0 + w, y0, x0 + w, y0, false, false, false);
			set_anchor(&sp->pts[2], x0 + w, y0 + h, x0 + w, y0 + h, x0 + w, y0 + h, false, false, false);
			set_anchor(&sp->pts[3], x0, y0 + h, x0, y0 + h, x0, y0 + h, false, false, false);
		} else {
			float k = 0.55228475f * cr;
			sp->n = 8;
			set_anchor(&sp->pts[0], x0 + cr, y0, x0 + cr - k, y0, x0 + cr, y0, true, false, true);
			set_anchor(&sp->pts[1], x0 + w - cr, y0, x0 + w - cr, y0, x0 + w - cr + k, y0, false, true, true);
			set_anchor(&sp->pts[2], x0 + w, y0 + cr, x0 + w, y0 + cr - k, x0 + w, y0 + cr, true, false, true);
			set_anchor(&sp->pts[3], x0 + w, y0 + h - cr, x0 + w, y0 + h - cr, x0 + w, y0 + h - cr + k, false, true, true);
			set_anchor(&sp->pts[4], x0 + w - cr, y0 + h, x0 + w - cr + k, y0 + h, x0 + w - cr, y0 + h, true, false, true);
			set_anchor(&sp->pts[5], x0 + cr, y0 + h, x0 + cr, y0 + h, x0 + cr - k, y0 + h, false, true, true);
			set_anchor(&sp->pts[6], x0, y0 + h - cr, x0, y0 + h - cr + k, x0, y0 + h - cr, true, false, true);
			set_anchor(&sp->pts[7], x0, y0 + cr, x0, y0 + cr, x0, y0 + cr - k, false, true, true);
		}
	} else if (sd->kind == SHAPE_ELLIPSE) {
		float kx = 0.55228475f * rx, ky = 0.55228475f * ry;
		sp->closed = true;
		sp->n = 4;
		set_anchor(&sp->pts[0], cx, y0, cx - kx, y0, cx + kx, y0, true, true, true);
		set_anchor(&sp->pts[1], x0 + w, cy, x0 + w, cy - ky, x0 + w, cy + ky, true, true, true);
		set_anchor(&sp->pts[2], cx, y0 + h, cx + kx, y0 + h, cx - kx, y0 + h, true, true, true);
		set_anchor(&sp->pts[3], x0, cy, x0, cy + ky, x0, cy - ky, true, true, true);
	} else if (sd->kind == SHAPE_TRIANGLE) {
		sp->closed = true;
		sp->n = 3;
		set_anchor(&sp->pts[0], cx, y0, cx, y0, cx, y0, false, false, false);
		set_anchor(&sp->pts[1], x0 + w, y0 + h, x0 + w, y0 + h, x0 + w, y0 + h, false, false, false);
		set_anchor(&sp->pts[2], x0, y0 + h, x0, y0 + h, x0, y0 + h, false, false, false);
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
			set_anchor(&sp->pts[i], px, py, px, py, px, py, false, false, false);
		}
	} else if (sd->kind == SHAPE_LINE) {
		sp->closed = false;
		sp->n = 2;
		set_anchor(&sp->pts[0], sd->line_x0, sd->line_y0, sd->line_x0, sd->line_y0, sd->line_x0, sd->line_y0, false, false, false);
		set_anchor(&sp->pts[1], sd->line_x1, sd->line_y1, sd->line_x1, sd->line_y1, sd->line_x1, sd->line_y1, false, false, false);
	} else {
		if (sd->custom_path && sd->custom_path->nsub > 0) {
			*out = *sd->custom_path;
			out->refs = 1;
		} else {
			ShapeData fallback = *sd;
			fallback.kind = SHAPE_STAR; fallback.sides = 5; fallback.inner_ratio = 0.45f;
			op_shape_to_path(&fallback, out);
		}
	}
}

typedef struct { float x, y; } VPt;
typedef struct { VPt *pts; int n, cap; bool closed; } Poly;

static void poly_push(Poly *pl, float x, float y) {
	if (pl->n == pl->cap) {
		pl->cap = pl->cap ? pl->cap * 2 : 64;
		pl->pts = xrealloc(pl->pts, (size_t)pl->cap * sizeof *pl->pts);
	}
	pl->pts[pl->n++] = (VPt){ x, y };
}

static void flatten_subpath(const PathSubpath *sp, Poly *pl) {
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
		for (int s = 1; s <= 16; s++) {
			float t = (float)s / 16.0f, u = 1.0f - t;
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
		flatten_subpath(&pd->subs[s], &pl);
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

static bool point_in_polys(const Poly *polys, int np, float px, float py) {
	bool inside = false;
	for (int k = 0; k < np; k++) {
		const Poly *pl = &polys[k];
		if (!pl->closed || pl->n < 3) continue;
		for (int i = 0, j = pl->n - 1; i < pl->n; j = i++) {
			float xi = pl->pts[i].x, yi = pl->pts[i].y;
			float xj = pl->pts[j].x, yj = pl->pts[j].y;
			if (((yi > py) != (yj > py)) && (px < (xj - xi) * (py - yi) / (yj - yi + 1e-12f) + xi))
				inside = !inside;
		}
	}
	return inside;
}

static float dist_seg(float px, float py, float x0, float y0, float x1, float y1) {
	float dx = x1 - x0, dy = y1 - y0;
	float l2 = dx * dx + dy * dy;
	float t = l2 > 1e-8f ? fclamp(((px - x0) * dx + (py - y0) * dy) / l2, 0.0f, 1.0f) : 0.0f;
	float vx = px - (x0 + t * dx), vy = py - (y0 + t * dy);
	return sqrtf(vx * vx + vy * vy);
}

static void build_polys(const PathData *pd, Poly *polys, int *np) {
	*np = imin(pd->nsub, PATH_MAX_SUBPATHS);
	for (int i = 0; i < *np; i++) {
		memset(&polys[i], 0, sizeof polys[i]);
		flatten_subpath(&pd->subs[i], &polys[i]);
	}
}

static void free_polys(Poly *polys, int np) {
	for (int i = 0; i < np; i++) xfree(polys[i].pts);
}

static float stroke_cov_at(const Poly *polys, int np, float px, float py, float half_w) {
	float md = 1e9f;
	for (int k = 0; k < np; k++) {
		const Poly *pl = &polys[k];
		if (pl->n < 2) continue;
		int segs = pl->closed ? pl->n : pl->n - 1;
		for (int i = 0; i < segs; i++) {
			const VPt *a = &pl->pts[i], *b = &pl->pts[(i + 1) % pl->n];
			float d = dist_seg(px, py, a->x, a->y, b->x, b->y);
			if (d < md) md = d;
		}
	}
	return fclamp(half_w + 0.5f - md, 0.0f, 1.0f);
}

static void blend_over_px(float dst[4], const float src[4], float cov) {
	float sa = src[3] * cov;
	if (sa <= 0.0f) return;
	float da = dst[3], oa = sa + da * (1.0f - sa);
	if (oa > 1e-6f) {
		for (int c = 0; c < 3; c++) dst[c] = (src[c] * sa + dst[c] * da * (1.0f - sa)) / oa;
	}
	dst[3] = oa;
}

void op_rasterize_shape_surface(const Document *d, const ShapeData *sd, Surface *dst) {
	if (!d || !sd || !dst) return;
	PathData pd;
	op_shape_to_path(sd, &pd);
	Rect b = op_path_bounds(&pd);
	int pad = (sd->stroke_kind > 0) ? (int)ceilf(sd->stroke_width) + 2 : 2;
	Rect r = rect_isect(rect_make(b.x0 - pad, b.y0 - pad, b.x1 + pad, b.y1 + pad), doc_bounds(d));
	surface_clear(dst);
	if (rect_is_empty(r)) return;
	Poly polys[PATH_MAX_SUBPATHS];
	int np = 0;
	build_polys(&pd, polys, &np);
	int rw = rect_w(r), rh = rect_h(r);
	float *buf = xcalloc((size_t)rw * rh * 4, sizeof(float));
	float hw = sd->stroke_width * 0.5f;
	for (int y = 0; y < rh; y++) {
		for (int x = 0; x < rw; x++) {
			float fx = (float)(r.x0 + x), fy = (float)(r.y0 + y);
			float *px = buf + ((size_t)y * rw + x) * 4;
			if (sd->fill_kind > 0 && sd->kind != SHAPE_LINE) {
				int hits = 0;
				for (int sy = 0; sy < 4; sy++)
					for (int sx = 0; sx < 4; sx++)
						if (point_in_polys(polys, np, fx + (sx + 0.5f) * 0.25f, fy + (sy + 0.5f) * 0.25f)) hits++;
				if (hits > 0) {
					float fc[4] = { sd->fill_rgb[0], sd->fill_rgb[1], sd->fill_rgb[2], sd->fill_rgb[3] };
					blend_over_px(px, fc, hits / 16.0f);
				}
			}
			if (sd->stroke_kind > 0 && sd->stroke_width > 0.0f) {
				float sc = stroke_cov_at(polys, np, fx + 0.5f, fy + 0.5f, hw);
				if (sc > 0.0f) blend_over_px(px, sd->stroke_rgb, sc);
			}
		}
	}
	surface_write_rgba_region(dst, r, buf);
	xfree(buf);
	free_polys(polys, np);
}

void op_rasterize_path_fill(const Document *d, const PathData *pd, Surface *dst, const float rgba[4]) {
	if (!d || !pd || !dst) return;
	Rect r = rect_isect(op_path_bounds(pd), doc_bounds(d));
	if (rect_is_empty(r)) return;
	Poly polys[PATH_MAX_SUBPATHS];
	int np = 0;
	build_polys(pd, polys, &np);
	int rw = rect_w(r), rh = rect_h(r);
	float *buf = xmalloc((size_t)rw * rh * 4 * sizeof(float));
	surface_read_rgba_region(dst, r, buf);
	for (int y = 0; y < rh; y++) {
		for (int x = 0; x < rw; x++) {
			float fx = (float)(r.x0 + x), fy = (float)(r.y0 + y);
			int hits = 0;
			for (int sy = 0; sy < 4; sy++)
				for (int sx = 0; sx < 4; sx++)
					if (point_in_polys(polys, np, fx + (sx + 0.5f) * 0.25f, fy + (sy + 0.5f) * 0.25f)) hits++;
			if (hits > 0) blend_over_px(buf + ((size_t)y * rw + x) * 4, rgba, hits / 16.0f);
		}
	}
	surface_write_rgba_region(dst, r, buf);
	xfree(buf);
	free_polys(polys, np);
}

void op_rasterize_path_stroke(const Document *d, const PathData *pd, Surface *dst, float width, const float rgba[4]) {
	if (!d || !pd || !dst || width <= 0.0f) return;
	Rect b = op_path_bounds(pd);
	int pad = (int)ceilf(width) + 2;
	Rect r = rect_isect(rect_make(b.x0 - pad, b.y0 - pad, b.x1 + pad, b.y1 + pad), doc_bounds(d));
	if (rect_is_empty(r)) return;
	Poly polys[PATH_MAX_SUBPATHS];
	int np = 0;
	build_polys(pd, polys, &np);
	int rw = rect_w(r), rh = rect_h(r);
	float *buf = xmalloc((size_t)rw * rh * 4 * sizeof(float));
	surface_read_rgba_region(dst, r, buf);
	float hw = width * 0.5f;
	for (int y = 0; y < rh; y++) {
		for (int x = 0; x < rw; x++) {
			float sc = stroke_cov_at(polys, np, (float)(r.x0 + x) + 0.5f, (float)(r.y0 + y) + 0.5f, hw);
			if (sc > 0.0f) blend_over_px(buf + ((size_t)y * rw + x) * 4, rgba, sc);
		}
	}
	surface_write_rgba_region(dst, r, buf);
	xfree(buf);
	free_polys(polys, np);
}

typedef struct { const Poly *polys; int np; bool aa; } PathSelCtx;

static void path_sel_fn(void *ctx, Rect r, float *mask) {
	const PathSelCtx *sc = (const PathSelCtx *)ctx;
	int rw = rect_w(r), rh = rect_h(r);
	for (int y = 0; y < rh; y++) {
		for (int x = 0; x < rw; x++) {
			float fx = (float)(r.x0 + x), fy = (float)(r.y0 + y);
			if (!sc->aa) {
				mask[(size_t)y * rw + x] = point_in_polys(sc->polys, sc->np, fx + 0.5f, fy + 0.5f) ? 1.0f : 0.0f;
			} else {
				int hits = 0;
				for (int sy = 0; sy < 4; sy++)
					for (int sx = 0; sx < 4; sx++)
						if (point_in_polys(sc->polys, sc->np, fx + (sx + 0.5f) * 0.25f, fy + (sy + 0.5f) * 0.25f)) hits++;
				mask[(size_t)y * rw + x] = hits / 16.0f;
			}
		}
	}
}

Rect op_path_to_selection(Document *d, const PathData *pd, SelOp op, bool aa) {
	if (!d || !pd) return rect_make(0, 0, 0, 0);
	Rect b = rect_isect(op_path_bounds(pd), doc_bounds(d));
	Poly polys[PATH_MAX_SUBPATHS];
	int np = 0;
	build_polys(pd, polys, &np);
	PathSelCtx ctx = { polys, np, aa };
	Rect dmg = sel_apply_shape(d, b, path_sel_fn, &ctx, op);
	free_polys(polys, np);
	return dmg;
}
