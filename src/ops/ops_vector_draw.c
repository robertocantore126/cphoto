/* Vector shapes as pixels (L2): fills by scanline, outlines by distance. Every tile is drawn on its own, from pieces
 * that are ready before, so a layer of many shapes is drawn on all cores and only where something looks at it. */
#define PC_MEM_TAG MEM_DOC
#include "ops_vector_poly.h"
#include "raster_defer.h"
#include "spill.h"
#include <math.h>
#include <string.h>

typedef struct { float x0, y0, y1, inv_slope; int comp, dir; } ScanEdge; /* dir: +1 going down, -1 up */
typedef struct { float x; int comp, dir; } ScanCross;
/* The subpaths as edges, the open ones as if a line closed them, with the rule and the operation of each shape component. */
typedef struct {
	ScanEdge *edges;
	int ne, ncomp;
	uint8_t op[PATH_MAX_SUBPATHS], rule[PATH_MAX_SUBPATHS];
} ScanPath;

static void scan_path_init(ScanPath *sp, const Poly *polys, int np) {
	memset(sp, 0, sizeof *sp);
	int cap = 0;
	for (int k = 0; k < np; k++)
		if (polys[k].n >= 3) cap += polys[k].n;
	sp->edges = xmalloc((size_t)imax(cap, 1) * sizeof *sp->edges);
	for (int k = 0; k < np; k++) {
		const Poly *pl = &polys[k];
		if (k == 0 || pl->op != PATH_OP_JOIN) { /* as vec_polys_in: the first component always combines */
			sp->op[sp->ncomp] = k == 0 ? PATH_OP_COMBINE : pl->op;
			sp->rule[sp->ncomp++] = pl->rule;
		}
		if (pl->n < 3) continue;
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

static void scan_path_free(ScanPath *sp) { xfree(sp->edges); }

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
enum { SUB_ROWS = 16 };

/* How much of each pixel of a row the shape covers: exact along the row, SUB_ROWS lines down. act and xs have room for
 * all the edges. */
static void row_cover(const ScanPath *sp, const ScanEdge **act, ScanCross *xs, int rx0, int rw, float fy, float *cov) {
	int na = 0;
	memset(cov, 0, (size_t)rw * sizeof *cov);
	for (int e = 0; e < sp->ne; e++) if (sp->edges[e].y0 < fy + 1.0f && sp->edges[e].y1 > fy) act[na++] = &sp->edges[e];
	if (!na) return;
	for (int sy = 0; sy < SUB_ROWS; sy++) {
		float py = fy + (sy + 0.5f) / SUB_ROWS;
		int nx = 0;
		for (int e = 0; e < na; e++)
			if (py >= act[e]->y0 && py < act[e]->y1) xs[nx++] = (ScanCross){ act[e]->x0 + (py - act[e]->y0) * act[e]->inv_slope, act[e]->comp, act[e]->dir };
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
			float a = fmaxf(xa - rx0, 0.0f), b = fminf(xs[i].x - rx0, (float)rw);
			if (b <= a) continue;
			int p0 = (int)a, p1 = imin((int)b, rw - 1);
			if (p0 == p1) { cov[p0] += b - a; continue; }
			cov[p0] += p0 + 1 - a;
			for (int p = p0 + 1; p < p1; p++) cov[p] += 1.0f;
			cov[p1] += b - p1;
		}
	}
	for (int x = 0; x < rw; x++) cov[x] = fminf(cov[x] / SUB_ROWS, 1.0f);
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

/* ---- one shape, ready to be drawn ---- */

typedef struct { float ax, ay, bx, by, at, per; } LineSeg; /* at, per: 0..1 along the whole line, where it starts and how much of it it is */
typedef struct { const FxGradient *g; FxGradLut *lut; float rgb[4]; bool along; } Paint;
typedef struct {
	const ShapeData *sd;
	Rect area, gb;              /* what it can touch; what its gradients are fitted to */
	Poly polys[PATH_MAX_SUBPATHS];
	int np, nseg;
	ScanPath scan;
	LineSeg *seg;
	float half, thin;           /* half the width of the line; what a line under a pixel wide is dimmed by */
	bool fill, line, cover;     /* cover: the fill's coverage is needed */
	Paint fill_p, line_p;
} Ready;

static void paint_init(Paint *p, const float rgb[4], const FxGradient *g, bool on, bool along) {
	memcpy(p->rgb, rgb, sizeof p->rgb);
	p->along = along;
	if (!on || g->nc < 2) return;
	p->g = g;
	p->lut = xmalloc(sizeof *p->lut);
	op_gradient_lut_build(g, p->lut);
}

static const float *paint_at(const Paint *p, int x, int y, float along, Rect gb, float out[4]) {
	if (!p->g) return p->rgb;
	float t = p->along ? p->g->reverse ? 1.0f - along : along : op_gradient_t(p->g, (float)x + 0.5f, (float)y + 0.5f, gb);
	if (p->g->dither) t = fclamp(t + grad_dither_noise(x, y), 0.0f, 1.0f);
	op_gradient_lut_sample(p->lut, t, out);
	return out;
}

static void ready_segs(Ready *r) {
	int cap = 0;
	for (int k = 0; k < r->np; k++) cap += r->polys[k].n;
	r->seg = xmalloc((size_t)imax(cap, 1) * sizeof *r->seg);
	for (int k = 0; k < r->np; k++) {
		const Poly *pl = &r->polys[k];
		int from = r->nseg, n = pl->n < 2 ? 0 : pl->closed ? pl->n : pl->n - 1;
		double sum = 0.0;
		for (int i = 0; i < n; i++) {
			VPt a = pl->pts[i], b = pl->pts[(i + 1) % pl->n];
			float len = hypotf(b.x - a.x, b.y - a.y);
			r->seg[r->nseg++] = (LineSeg){ a.x, a.y, b.x, b.y, (float)sum, len };
			sum += len;
		}
		for (int i = from; i < r->nseg && sum > 0.0; i++) { r->seg[i].at /= (float)sum; r->seg[i].per /= (float)sum; }
	}
}

static void ready_init(Ready *r, const ShapeData *sd) {
	memset(r, 0, sizeof *r);
	r->sd = sd;
	PathData *pd = xmalloc(sizeof *pd);
	op_shape_to_path(sd, pd);
	Rect b = op_path_bounds(pd);
	vec_polys_build(pd, r->polys, &r->np);
	xfree(pd);
	r->gb = rect_make(b.x0 + 2, b.y0 + 2, b.x1 - 2, b.y1 - 2);
	if (rect_is_empty(r->gb)) r->gb = b;
	r->fill = sd->fill_kind > 0 && !SHAPE_IS_OPEN(sd->kind);
	r->line = sd->stroke_kind > 0 && sd->stroke_width > 0.0f;
	r->cover = r->fill || (r->line && sd->stroke_align != 0);
	int pad = r->line ? (int)ceilf(sd->stroke_width) + 2 : 2;
	r->area = rect_make(b.x0 - pad, b.y0 - pad, b.x1 + pad, b.y1 + pad);
	if (r->cover) scan_path_init(&r->scan, r->polys, r->np);
	float width = sd->stroke_align == 0 ? sd->stroke_width : sd->stroke_width * 2.0f;
	r->half = fmaxf(width, 1.0f) * 0.5f;
	r->thin = fminf(width, 1.0f);
	if (r->line) ready_segs(r);
	paint_init(&r->fill_p, sd->fill_rgb, &sd->fill_grad, r->fill && sd->fill_kind == 2, false);
	paint_init(&r->line_p, sd->stroke_rgb, &sd->stroke_grad, r->line && sd->stroke_kind == 2, sd->stroke_along);
}

static void ready_free(Ready *r) {
	vec_polys_free(r->polys, r->np);
	if (r->cover) scan_path_free(&r->scan);
	xfree(r->seg);
	xfree(r->fill_p.lut);
	xfree(r->line_p.lut);
}

/* Anything of it inside t? Never no where there is. */
static bool ready_touches(const Ready *r, Rect t) {
	if (rect_is_empty(rect_isect(r->area, t))) return false;
	float cx = (t.x0 + t.x1) * 0.5f, cy = (t.y0 + t.y1) * 0.5f, at;
	float reach = hypotf((float)rect_w(t), (float)rect_h(t)) * 0.5f + (r->line ? r->half : 0.0f) + 2.0f;
	for (int k = 0; k < r->np; k++) {
		const Poly *pl = &r->polys[k];
		for (int i = 0; i < pl->n; i++) {
			const VPt *a = &pl->pts[i], *b = &pl->pts[(i + 1) % pl->n];
			if (vec_seg_dist(cx, cy, a->x, a->y, b->x, b->y, &at) <= reach) return true;
		}
	}
	return r->fill && vec_polys_in(r->polys, r->np, cx, cy);
}

typedef struct { const ScanEdge **act; ScanCross *xs; const LineSeg **near_; float *cov, *dist, *along; int nnear; ScanPath scan; } Work;

static void work_init(Work *w, const Ready *r, Rect in) {
	int rw = rect_w(in);
	memset(w, 0, sizeof *w);
	w->cov = xmalloc((size_t)rw * 3 * sizeof *w->cov);
	w->dist = w->cov + rw; w->along = w->dist + rw;
	if (r->cover) { /* only the edges these rows can meet */
		w->scan = r->scan;
		w->scan.ne = 0;
		w->scan.edges = xmalloc((size_t)imax(r->scan.ne, 1) * sizeof *w->scan.edges);
		for (int e = 0; e < r->scan.ne; e++)
			if (r->scan.edges[e].y0 < in.y1 && r->scan.edges[e].y1 > in.y0) w->scan.edges[w->scan.ne++] = r->scan.edges[e];
		w->act = xmalloc((size_t)imax(w->scan.ne, 1) * sizeof *w->act);
		w->xs = xmalloc((size_t)imax(w->scan.ne, 1) * sizeof *w->xs);
	}
	if (!r->line) return;
	w->near_ = xmalloc((size_t)imax(r->nseg, 1) * sizeof *w->near_);
	float lim = r->half + 1.0f;
	for (int i = 0; i < r->nseg; i++) {
		const LineSeg *g = &r->seg[i];
		if (fminf(g->ax, g->bx) - lim < in.x1 && fmaxf(g->ax, g->bx) + lim > in.x0 && fminf(g->ay, g->by) - lim < in.y1 && fmaxf(g->ay, g->by) + lim > in.y0)
			w->near_[w->nnear++] = g;
	}
}

static void work_free(Work *w) { xfree(w->cov); xfree(w->scan.edges); xfree((void *)w->act); xfree(w->xs); xfree((void *)w->near_); }

/* For each pixel of the row, how far the line is and which place along it is the closest. False: too far everywhere. */
static bool row_line(const Ready *r, Work *w, int rx0, int rw, float py) {
	float lim = r->half + 1.0f;
	bool any = false;
	for (int x = 0; x < rw; x++) w->dist[x] = 1e9f;
	for (int i = 0; i < w->nnear; i++) {
		const LineSeg *g = w->near_[i];
		if (py < fminf(g->ay, g->by) - lim || py > fmaxf(g->ay, g->by) + lim) continue;
		int x0 = imax((int)floorf(fminf(g->ax, g->bx) - lim) - rx0, 0), x1 = imin((int)ceilf(fmaxf(g->ax, g->bx) + lim) - rx0, rw);
		for (int x = x0; x < x1; x++) {
			float t, d = vec_seg_dist((float)(rx0 + x) + 0.5f, py, g->ax, g->ay, g->bx, g->by, &t);
			if (d < w->dist[x]) { w->dist[x] = d; w->along[x] = g->at + g->per * t; any = true; }
		}
	}
	return any;
}

/* Over what buf has. to: buf's rectangle, straight colors. */
static void ready_draw(const Ready *r, Rect to, float *buf) {
	Rect in = rect_isect(r->area, to);
	if (rect_is_empty(in)) return;
	int rw = rect_w(in), stride = rect_w(to);
	Work w;
	work_init(&w, r, in);
	float c[4];
	for (int y = in.y0; y < in.y1; y++) {
		float *row = buf + ((size_t)(y - to.y0) * stride + (in.x0 - to.x0)) * 4;
		if (r->cover) row_cover(&w.scan, w.act, w.xs, in.x0, rw, (float)y, w.cov);
		if (r->fill)
			for (int x = 0; x < rw; x++)
				if (w.cov[x] > 0.0f) blend_over_px(row + x * 4, paint_at(&r->fill_p, in.x0 + x, y, 0.0f, r->gb, c), w.cov[x]);
		if (!r->line || !row_line(r, &w, in.x0, rw, (float)y + 0.5f)) continue;
		for (int x = 0; x < rw; x++) {
			float a = fclamp(r->half + 0.5f - w.dist[x], 0.0f, 1.0f) * r->thin;
			if (r->sd->stroke_align == 1) a *= w.cov[x];
			else if (r->sd->stroke_align == 2) a *= 1.0f - w.cov[x];
			if (a > 0.0f) blend_over_px(row + x * 4, paint_at(&r->line_p, in.x0 + x, y, w.along[x], r->gb, c), a);
		}
	}
	work_free(&w);
}

/* ---- a layer of them, drawn when something reads it ---- */

typedef struct { ShapeData *sd; Ready *v; int n; Rect clip; Surface like; } ShapeLater;

static void later_free(void *p) {
	ShapeLater *c = p;
	for (int i = 0; i < c->n; i++) ready_free(&c->v[i]);
	xfree(c->v);
	shape_release(c->sd);
	surface_free(&c->like);
	xfree(c);
}

static void later_tile(void *p, int tx, int ty, uint8_t *out) {
	const ShapeLater *c = p;
	Rect t = rect_isect(tile_rect(tx, ty), c->clip);
	float *buf = xcalloc((size_t)rect_w(t) * rect_h(t) * 4, sizeof *buf);
	for (int i = 0; i < c->n; i++) ready_draw(&c->v[i], t, buf);
	Surface one;
	surface_init(&one, c->like.fmt, c->like.def);
	surface_write_rgba_region(&one, t, buf);
	surface_tile_copy(&one, tx, ty, out);
	surface_free(&one);
	xfree(buf);
}

/* The tiles of dst inside dirty, new; none where no shape comes. */
static void put_tiles(const Document *d, ShapeData *sd, Surface *dst, Rect dirty) {
	ShapeLater *c = xcalloc(1, sizeof *c);
	c->sd = shape_retain(sd);
	c->clip = doc_bounds(d);
	c->v = xmalloc((size_t)shape_count(sd) * sizeof *c->v);
	surface_init(&c->like, dst->fmt, dst->def);
	Rect tiles = rect_make(tile_of(dirty.x0) * TILE_SIZE, tile_of(dirty.y0) * TILE_SIZE, (tile_of(dirty.x1 - 1) + 1) * TILE_SIZE, (tile_of(dirty.y1 - 1) + 1) * TILE_SIZE);
	for (int i = 0; i < shape_count(sd); i++) {
		ShapeData one = *shape_item(sd, i);
		one.nmore = 0;
		if (!rect_is_empty(rect_isect(op_shape_area(&one), tiles))) ready_init(&c->v[c->n++], shape_item(sd, i));
	}
	TileRecipe *rec = tile_recipe_new(later_tile, later_free, c, false);
	for (int ty = tile_of(tiles.y0); ty <= tile_of(tiles.y1 - 1); ty++)
		for (int tx = tile_of(tiles.x0); tx <= tile_of(tiles.x1 - 1); tx++) {
			Rect t = rect_isect(tile_rect(tx, ty), c->clip);
			bool any = false;
			for (int i = 0; i < c->n && !any && !rect_is_empty(t); i++) any = ready_touches(&c->v[i], t);
			if (any) surface_put_tile(dst, tx, ty, tile_new_deferred(surface_tile_bytes(dst), rec, tx, ty));
			else if (surface_has_tile(dst, tx, ty)) surface_drop_tile(dst, tx, ty);
		}
	tile_recipe_release(rec);
	dst->may_defer = true;
	defer_fill(dst);
}

void op_shape_surface_later(const Document *d, ShapeData *sd, Surface *dst) {
	Surface s;
	surface_init(&s, dst->fmt, dst->def);
	surface_free(dst);
	*dst = s;
	Rect r = rect_isect(op_shape_area(sd), doc_bounds(d));
	if (!rect_is_empty(r)) put_tiles(d, sd, dst, r);
}

void op_shape_surface_patch(const Document *d, ShapeData *sd, Surface *dst, Rect dirty) {
	Rect r = rect_isect(dirty, rect_union(surface_tile_bounds(dst), doc_bounds(d))); /* what a move left past the canvas goes too */
	if (!rect_is_empty(r)) put_tiles(d, sd, dst, r);
}

void op_rasterize_shape_surface(const Document *d, const ShapeData *sd, Surface *dst) {
	if (!d || !sd || !dst) return;
	ShapeData *own = xcalloc(1, sizeof *own); /* sd may be on the caller's stack */
	own->refs = 1;
	shape_copy(own, sd);
	op_shape_surface_later(d, own, dst);
	surface_realize(dst);
	shape_release(own);
}

Rect op_shape_changed(const ShapeData *was, const ShapeData *now) {
	int n0 = shape_count(was), n1 = shape_count(now), lo = 0, hi0 = n0, hi1 = n1;
	Rect r = rect_make(0, 0, 0, 0);
	if (n0 != n1) { /* one more or fewer: only the ones between those that stay */
		while (lo < imin(n0, n1) && shape_same(shape_item(was, lo), shape_item(now, lo))) lo++;
		while (hi0 > lo && hi1 > lo && shape_same(shape_item(was, hi0 - 1), shape_item(now, hi1 - 1))) { hi0--; hi1--; }
	}
	for (int k = 0; k < 2; k++)
		for (int i = lo; i < (k ? hi1 : hi0); i++) {
			const ShapeData *it = shape_item(k ? now : was, i);
			if (n0 == n1 && shape_same(it, shape_item(k ? was : now, i))) continue;
			ShapeData one = *it;
			one.nmore = 0;
			r = rect_union(r, op_shape_area(&one));
		}
	return r;
}

/* ---- a document path ---- */

/* sd drawn into the pixels dst has. */
static void path_paint(const Document *d, const ShapeData *sd, Surface *dst) {
	Ready one;
	ready_init(&one, sd);
	Rect r = rect_isect(one.area, doc_bounds(d));
	if (!rect_is_empty(r)) {
		float *buf = xmalloc((size_t)rect_w(r) * rect_h(r) * 4 * sizeof *buf);
		surface_read_rgba_region(dst, r, buf);
		ready_draw(&one, r, buf);
		surface_write_rgba_region(dst, r, buf);
		xfree(buf);
	}
	ready_free(&one);
}

void op_rasterize_path_fill(const Document *d, const PathData *pd, Surface *dst, const float rgba[4]) {
	if (!d || !pd || !dst) return;
	ShapeData sd = { .refs = 1, .kind = SHAPE_CUSTOM, .fill_kind = 1, .custom_path = (PathData *)pd };
	memcpy(sd.fill_rgb, rgba, sizeof sd.fill_rgb);
	path_paint(d, &sd, dst);
}

void op_rasterize_path_stroke(const Document *d, const PathData *pd, Surface *dst, float width, const float rgba[4]) {
	if (!d || !pd || !dst || width <= 0.0f) return;
	ShapeData sd = { .refs = 1, .kind = SHAPE_CUSTOM, .stroke_kind = 1, .stroke_width = width, .custom_path = (PathData *)pd };
	memcpy(sd.stroke_rgb, rgba, sizeof sd.stroke_rgb);
	path_paint(d, &sd, dst);
}

typedef struct { const Poly *polys; int np; bool aa; } PathSelCtx;

static void path_sel_fn(void *ctx, Rect r, float *mask) {
	const PathSelCtx *sc = (const PathSelCtx *)ctx;
	int rw = rect_w(r), rh = rect_h(r);
	for (int y = 0; y < rh; y++) {
		for (int x = 0; x < rw; x++) {
			float fx = (float)(r.x0 + x), fy = (float)(r.y0 + y);
			if (!sc->aa) {
				mask[(size_t)y * rw + x] = vec_polys_in(sc->polys, sc->np, fx + 0.5f, fy + 0.5f) ? 1.0f : 0.0f;
			} else {
				int hits = 0;
				for (int sy = 0; sy < 4; sy++)
					for (int sx = 0; sx < 4; sx++)
						if (vec_polys_in(sc->polys, sc->np, fx + (sx + 0.5f) * 0.25f, fy + (sy + 0.5f) * 0.25f)) hits++;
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
	vec_polys_build(pd, polys, &np);
	PathSelCtx ctx = { polys, np, aa };
	Rect dmg = sel_apply_shape(d, b, path_sel_fn, &ctx, op);
	vec_polys_free(polys, np);
	return dmg;
}
