/* Vector path flattening, shape geometry, and 4x4 supersampled scanline rasterizer (L2). */
#define PC_MEM_TAG MEM_DOC
#include "ops_vector.h"
#include "raster_defer.h"
#include "spill.h"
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
typedef struct { VPt *pts; int n, cap; bool closed; uint8_t op, rule; } Poly; /* op/rule: PathOp, PathFillRule */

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
		float cplen = hypotf(p1x - p0x, p1y - p0y) + hypotf(p2x - p1x, p2y - p1y) + hypotf(p3x - p2x, p3y - p2y);
		int steps = iclamp((int)(cplen * 0.25f), 8, 64);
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

/* Coverage of one shape component (polys [i0, i1)) at (px, py) under its fill rule. */
static bool component_in(const Poly *polys, int i0, int i1, float px, float py) {
	bool parity = false;
	int wind = 0;
	for (int k = i0; k < i1; k++) {
		const Poly *pl = &polys[k];
		if (!pl->closed || pl->n < 3) continue;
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
static bool point_in_polys(const Poly *polys, int np, float px, float py) {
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
		polys[i].op = pd->subs[i].op;
		polys[i].rule = pd->fill_rule;
	}
}

static void free_polys(Poly *polys, int np) {
	for (int i = 0; i < np; i++) xfree(polys[i].pts);
}

typedef struct { float x0, y0, y1, inv_slope; int comp, dir; } ScanEdge; /* dir: +1 going down, -1 up */
typedef struct { float x; int comp, dir; } ScanCross;
/* The closed subpaths as edges, with the rule and the operation of each shape component. */
typedef struct {
	ScanEdge *edges;
	ScanCross *xs; /* room for one scanline's crossings */
	int ne, ncomp;
	uint8_t op[PATH_MAX_SUBPATHS], rule[PATH_MAX_SUBPATHS];
} ScanPath;

static void scan_path_init(ScanPath *sp, const Poly *polys, int np) {
	memset(sp, 0, sizeof *sp);
	int cap = 0;
	for (int k = 0; k < np; k++)
		if (polys[k].closed && polys[k].n >= 3) cap += polys[k].n;
	sp->edges = xmalloc((size_t)imax(cap, 1) * sizeof *sp->edges);
	sp->xs = xmalloc((size_t)imax(cap, 1) * sizeof *sp->xs);
	for (int k = 0; k < np; k++) {
		const Poly *pl = &polys[k];
		if (k == 0 || pl->op != PATH_OP_JOIN) { /* as point_in_polys: the first component always combines */
			sp->op[sp->ncomp] = k == 0 ? PATH_OP_COMBINE : pl->op;
			sp->rule[sp->ncomp++] = pl->rule;
		}
		if (!pl->closed || pl->n < 3) continue;
		for (int i = 0, j = pl->n - 1; i < pl->n; j = i++) {
			float x0 = pl->pts[j].x, y0 = pl->pts[j].y;
			float x1 = pl->pts[i].x, y1 = pl->pts[i].y;
			int dir = 1;
			if (fabsf(y1 - y0) < 1e-6f) continue;
			if (y0 > y1) { float tx = x0, ty = y0; x0 = x1; y0 = y1; x1 = tx; y1 = ty; dir = -1; }
			sp->edges[sp->ne++] = (ScanEdge){ x0, y0, y1, (x1 - x0) / (y1 - y0), sp->ncomp - 1, dir };
		}
	}
}

static void scan_path_free(ScanPath *sp) { xfree(sp->edges); xfree(sp->xs); }

/* wind: each component's winding number, or its parity in bit 0 (every crossing is +1 or -1) */
static bool scan_inside(const ScanPath *sp, const int *wind) {
	bool acc = false;
	for (int c = 0; c < sp->ncomp; c++) {
		bool in = sp->rule[c] == PATH_FILL_NONZERO ? wind[c] != 0 : (wind[c] & 1) != 0;
		if (sp->op[c] == PATH_OP_SUBTRACT) acc = acc && !in;
		else if (sp->op[c] == PATH_OP_INTERSECT) acc = acc && in;
		else if (sp->op[c] == PATH_OP_EXCLUDE) acc = acc != in;
		else acc = acc || in;
	}
	return acc;
}

static void scanline_row_cov(const ScanPath *sp, int rx0, int rw, float fy, uint8_t *row_cov) {
	ScanCross *xs = sp->xs;
	memset(row_cov, 0, (size_t)rw);
	for (int sy = 0; sy < 4; sy++) {
		float py = fy + (sy + 0.5f) * 0.25f;
		int nx = 0;
		for (int e = 0; e < sp->ne; e++) {
			const ScanEdge *ed = &sp->edges[e];
			if (py >= ed->y0 && py < ed->y1)
				xs[nx++] = (ScanCross){ ed->x0 + (py - ed->y0) * ed->inv_slope, ed->comp, ed->dir };
		}
		for (int i = 1; i < nx; i++) {
			ScanCross v = xs[i]; int j = i - 1;
			while (j >= 0 && xs[j].x > v.x) { xs[j + 1] = xs[j]; j--; }
			xs[j + 1] = v;
		}
		int wind[PATH_MAX_SUBPATHS] = { 0 };
		bool in = false;
		float xa = 0.0f;
		for (int i = 0; i < nx; i++) {
			wind[xs[i].comp] += xs[i].dir;
			bool now = scan_inside(sp, wind);
			if (now == in) continue;
			in = now;
			if (in) { xa = xs[i].x; continue; }
			float xb = xs[i].x;
			if (xb <= (float)rx0 || xa >= (float)(rx0 + rw)) continue;
			int px0 = iclamp((int)floorf(xa) - rx0, 0, rw - 1);
			int px1 = iclamp((int)floorf(xb) - rx0, 0, rw - 1);
			if (px1 - px0 >= 2) {
				for (int px = px0 + 1; px < px1; px++) row_cov[px] += 4;
			}
			for (int sx = 0; sx < 4; sx++) {
				float sxp = (float)(rx0 + px0) + (sx + 0.5f) * 0.25f;
				if (sxp >= xa && sxp < xb) row_cov[px0]++;
			}
			if (px1 > px0) {
				for (int sx = 0; sx < 4; sx++) {
					float sxp = (float)(rx0 + px1) + (sx + 0.5f) * 0.25f;
					if (sxp >= xa && sxp < xb) row_cov[px1]++;
				}
			}
		}
	}
}

static float stroke_cov_at(const Poly *polys, int np, float px, float py, float half_w) {
	float md = 1e9f, lim = half_w + 1.0f;
	for (int k = 0; k < np; k++) {
		const Poly *pl = &polys[k];
		if (pl->n < 2) continue;
		int segs = pl->closed ? pl->n : pl->n - 1;
		for (int i = 0; i < segs; i++) {
			const VPt *a = &pl->pts[i], *b = &pl->pts[(i + 1) % pl->n];
			if (px < fminf(a->x, b->x) - lim || px > fmaxf(a->x, b->x) + lim ||
				py < fminf(a->y, b->y) - lim || py > fmaxf(a->y, b->y) + lim) continue;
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

static float grad_dither_noise(int x, int y) {
	uint32_t h = (uint32_t)(x * 374761393u + y * 668265263u);
	h = (h ^ (h >> 13)) * 1274126177u;
	return ((float)((h ^ (h >> 16)) & 0xFFFFu) / 65535.0f - 0.5f) / 255.0f;
}

static Rect shape_area(const Document *d, const ShapeData *sd, Rect b) {
	int pad = (sd->stroke_kind > 0) ? (int)ceilf(sd->stroke_width) + 2 : 2;
	return rect_isect(rect_make(b.x0 - pad, b.y0 - pad, b.x1 + pad, b.y1 + pad), doc_bounds(d));
}

/* ---- the same, when something reads it ---- */

typedef struct { ShapeData *sd; Document size; PlatRw lock; bool drawn; Surface out; } ShapeLater;

static void later_free(void *p) { ShapeLater *c = p; shape_release(c->sd); surface_free(&c->out); xfree(c); }

/* The first tile asked for draws them all. */
static void later_tile(void *p, int tx, int ty, uint8_t *out) {
	ShapeLater *c = p;
	plat_rw_exclusive(&c->lock);
	if (!c->drawn) { op_rasterize_shape_surface(&c->size, c->sd, &c->out); c->drawn = true; }
	plat_rw_exclusive_done(&c->lock);
	surface_tile_copy(&c->out, tx, ty, out);
}

void op_shape_surface_later(const Document *d, ShapeData *sd, Surface *dst) {
	PathData *pd = xmalloc(sizeof *pd);
	op_shape_to_path(sd, pd);
	Rect r = shape_area(d, sd, op_path_bounds(pd));
	xfree(pd);
	ShapeLater *c = xcalloc(1, sizeof *c);
	c->sd = shape_retain(sd); c->size.w = d->w; c->size.h = d->h;
	surface_init(&c->out, dst->fmt, dst->def);
	Surface s;
	surface_init(&s, dst->fmt, dst->def);
	TileRecipe *rec = tile_recipe_new(later_tile, later_free, c, false);
	if (!rect_is_empty(r))
		for (int ty = tile_of(r.y0); ty <= tile_of(r.y1 - 1); ty++)
			for (int tx = tile_of(r.x0); tx <= tile_of(r.x1 - 1); tx++) surface_put_tile(&s, tx, ty, tile_new_deferred(surface_tile_bytes(&s), rec, tx, ty));
	tile_recipe_release(rec);
	surface_free(dst);
	*dst = s;
	dst->may_defer = true;
	defer_fill(dst);
}

void op_rasterize_shape_surface(const Document *d, const ShapeData *sd, Surface *dst) {
	if (!d || !sd || !dst) return;
	PathData *pd = xmalloc(sizeof *pd);
	op_shape_to_path(sd, pd);
	Rect b = op_path_bounds(pd), r = shape_area(d, sd, b);
	surface_clear(dst);
	if (rect_is_empty(r)) { xfree(pd); return; }
	Poly polys[PATH_MAX_SUBPATHS];
	int np = 0;
	build_polys(pd, polys, &np);
	xfree(pd);
	int rw = rect_w(r), rh = rect_h(r);
	float *buf = xcalloc((size_t)rw * rh * 4, sizeof(float));
	ScanPath sp;
	scan_path_init(&sp, polys, np);
	uint8_t *row_cov = xmalloc((size_t)rw);
	bool do_fill = sd->fill_kind > 0 && sd->kind != SHAPE_LINE;
	bool do_grad = do_fill && sd->fill_kind == 2 && sd->fill_grad.nc >= 2;
	bool do_stroke = sd->stroke_kind > 0 && sd->stroke_width > 0.0f;
	FxGradLut glut;
	Rect gb = rect_make(b.x0 + 2, b.y0 + 2, b.x1 - 2, b.y1 - 2);
	if (rect_is_empty(gb)) gb = b;
	if (do_grad) op_gradient_lut_build(&sd->fill_grad, &glut);
	float hw = sd->stroke_width * 0.5f;
	for (int y = 0; y < rh; y++) {
		float fy = (float)(r.y0 + y);
		if (do_fill || (do_stroke && sd->stroke_align != 0))
			scanline_row_cov(&sp, r.x0, rw, fy, row_cov);
		else
			memset(row_cov, 0, (size_t)rw);
		for (int x = 0; x < rw; x++) {
			float *px = buf + ((size_t)y * rw + x) * 4;
			if (do_fill && row_cov[x] > 0) {
				float fc[4];
				if (do_grad) {
					float t = op_gradient_t(&sd->fill_grad, (float)(r.x0 + x) + 0.5f, fy + 0.5f, gb);
					if (sd->fill_grad.dither) t = fclamp(t + grad_dither_noise(r.x0 + x, r.y0 + y), 0.0f, 1.0f);
					op_gradient_lut_sample(&glut, t, fc);
				} else {
					memcpy(fc, sd->fill_rgb, sizeof fc);
				}
				blend_over_px(px, fc, row_cov[x] / 16.0f);
			}
			if (do_stroke) {
				float sc = stroke_cov_at(polys, np, (float)(r.x0 + x) + 0.5f, fy + 0.5f, sd->stroke_align == 0 ? hw : sd->stroke_width);
				if (sd->stroke_align == 1) sc *= row_cov[x] / 16.0f;
				else if (sd->stroke_align == 2) sc *= 1.0f - row_cov[x] / 16.0f;
				if (sc > 0.0f) blend_over_px(px, sd->stroke_rgb, sc);
			}
		}
	}
	surface_write_rgba_region(dst, r, buf);
	xfree(row_cov);
	scan_path_free(&sp);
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
	ScanPath sp;
	scan_path_init(&sp, polys, np);
	uint8_t *row_cov = xmalloc((size_t)rw);
	for (int y = 0; y < rh; y++) {
		scanline_row_cov(&sp, r.x0, rw, (float)(r.y0 + y), row_cov);
		for (int x = 0; x < rw; x++)
			if (row_cov[x] > 0) blend_over_px(buf + ((size_t)y * rw + x) * 4, rgba, row_cov[x] / 16.0f);
	}
	surface_write_rgba_region(dst, r, buf);
	xfree(row_cov);
	scan_path_free(&sp);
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

static void shape_recompute_bounds(ShapeData *sd, const PathData *pd) {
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

void shape_translate(ShapeData *sd, float dx, float dy) {
	if (!sd || (dx == 0.0f && dy == 0.0f)) return;
	sd->x += dx; sd->y += dy;
	sd->line_x0 += dx; sd->line_y0 += dy;
	sd->line_x1 += dx; sd->line_y1 += dy;
	if (sd->fill_grad.has_vec) {
		sd->fill_grad.x0 += dx; sd->fill_grad.y0 += dy;
		sd->fill_grad.x1 += dx; sd->fill_grad.y1 += dy;
	}
	if (sd->kind == SHAPE_CUSTOM && sd->custom_path) {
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
}

void shape_transform(ShapeData *sd, const Homography *h, bool scale_stroke) {
	if (!sd || !h) return;
	double w = fabs(h->m[8]) > 1e-12 ? h->m[8] : 1.0;
	double h00 = h->m[0] / w, h01 = h->m[1] / w, tx = h->m[2] / w;
	double h10 = h->m[3] / w, h11 = h->m[4] / w, ty = h->m[5] / w;
	double p0 = h->m[6] / w, p1 = h->m[7] / w;
	double cx = sd->kind == SHAPE_LINE ? 0.5 * (sd->line_x0 + sd->line_x1) : (double)sd->x + 0.5 * (double)sd->w;
	double cy = sd->kind == SHAPE_LINE ? 0.5 * (sd->line_y0 + sd->line_y1) : (double)sd->y + 0.5 * (double)sd->h;
	bool axis_pos = fabs(h01) < 1e-6 && fabs(h10) < 1e-6 && fabs(p0) < 1e-7 && fabs(p1) < 1e-7 && h00 > 0.0 && h11 > 0.0;
	if (axis_pos && sd->kind != SHAPE_CUSTOM) {
		if (sd->kind == SHAPE_LINE) {
			sd->line_x0 = (float)(h00 * sd->line_x0 + tx);
			sd->line_y0 = (float)(h11 * sd->line_y0 + ty);
			sd->line_x1 = (float)(h00 * sd->line_x1 + tx);
			sd->line_y1 = (float)(h11 * sd->line_y1 + ty);
			sd->x = fminf(sd->line_x0, sd->line_x1);
			sd->y = fminf(sd->line_y0, sd->line_y1);
			sd->w = fabsf(sd->line_x1 - sd->line_x0);
			sd->h = fabsf(sd->line_y1 - sd->line_y0);
		} else {
			sd->x = (float)(h00 * sd->x + tx);
			sd->y = (float)(h11 * sd->y + ty);
			sd->w = (float)(h00 * sd->w);
			sd->h = (float)(h11 * sd->h);
			sd->corner_r = fclamp(sd->corner_r * (float)sqrt(h00 * h11), 0.0f, 0.5f * fminf(fabsf(sd->w), fabsf(sd->h)));
		}
	} else {
		if (sd->kind != SHAPE_CUSTOM) {
			PathData *np = xmalloc(sizeof *np);
			op_shape_to_path(sd, np);
			np->refs = 1;
			path_release(sd->custom_path);
			sd->custom_path = np;
			sd->kind = SHAPE_CUSTOM;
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
		shape_recompute_bounds(sd, pd);
	}
	if (sd->fill_grad.has_vec) {
		double gx0, gy0, gx1, gy1;
		homography_apply(h, sd->fill_grad.x0, sd->fill_grad.y0, &gx0, &gy0);
		homography_apply(h, sd->fill_grad.x1, sd->fill_grad.y1, &gx1, &gy1);
		sd->fill_grad.x0 = (float)gx0; sd->fill_grad.y0 = (float)gy0;
		sd->fill_grad.x1 = (float)gx1; sd->fill_grad.y1 = (float)gy1;
	}
	if (scale_stroke && sd->stroke_width > 0.0f) {
		double sc = homography_local_scale(h, cx, cy);
		if (isfinite(sc) && sc > 0.0) sd->stroke_width = fmaxf(0.1f, sd->stroke_width * (float)sc);
	}
}
