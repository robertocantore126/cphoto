/* Engine-side filter application on the active layer's pixels or mask (honouring the selection). */
#define PC_MEM_TAG MEM_SCRATCH
#include "engine.h"
#include "engine_smart.h"
#include "raster_defer.h"
#include "doc_recipe.h"
#include "job.h"
#include "spill.h"
#include "trace/trace.h"
#include <stdio.h>
#include <string.h>

static const char FILTER_NO_TARGET[] =
	"Could not apply the filter because the target is hidden, locked or empty.";

bool engine_filter_target_rect(const Session *s, FilterKind k, Rect *out_r, bool *out_masked) {
	if (!s || !s->doc) return false;
	const Document *d = s->doc;
	const Layer *l = doc_active(d);
	if (!l) return false;
	bool masked = session_paints_mask(s, l);
	bool is_smart = !masked && l->kind == LAYER_SMART;
	if (!l->visible || !doc_layer_ancestors_visible(d, d->active) ||
		!doc_layer_can(d, d->active, is_smart ? LOCK_ACT_STYLE : LOCK_ACT_PAINT, masked))
		return false;
	if (!masked && l->kind != LAYER_RASTER && !is_smart) return false;
	const Surface *sf = masked ? &l->mask : &l->pixels;
	bool gen = k == FILTER_CLOUDS || k == FILTER_DIFF_CLOUDS || k == FILTER_FIBERS;
	Rect db = doc_bounds(d);
	Rect o = surface_bounds_outer(sf); /* all on the canvas: no need to know where exactly */
	Rect extent = (masked || gen) ? db : rect_isect(surface_tile_bounds(sf), o.x0 >= db.x0 && o.y0 >= db.y0 && o.x1 <= db.x1 && o.y1 <= db.y1 ? db : rect_union(db, surface_content_bounds(sf)));
	if (rect_is_empty(extent) && !masked && !gen && sf->def[3] > 0.0f) extent = db;
	Rect r = d->has_selection ? rect_isect(sel_bounds(d), rect_isect(extent, db)) : extent;
	if (rect_is_empty(r)) return false;
	if (out_r) *out_r = r;
	if (out_masked) *out_masked = masked;
	return true;
}

static void blend_filter_chunk(const FilterPass *fp, const float *sel, FilterKind k, Rect cr, float *wb) {
	size_t rw = (size_t)rect_w(cr);
	bool keep_a = (k != FILTER_CLOUDS && k != FILTER_FIBERS);
	for (int y = 0; y < rect_h(cr); y++) {
		for (int x = 0; x < rect_w(cr); x++) {
			size_t si = ((size_t)(fp->ry + y) * (size_t)fp->w + (size_t)(fp->rx + x)) * 4;
			size_t di = ((size_t)y * rw + (size_t)x) * 4;
			float cov = sel ? sel[(size_t)y * rw + (size_t)x] : 1.0f;
			for (int c = 0; c < 3; c++) wb[di + c] = fp->in[si + c] + (fp->out[si + c] - fp->in[si + c]) * cov;
			float a = keep_a ? fp->in[si + 3] : fp->out[si + 3];
			wb[di + 3] = sel ? fp->in[si + 3] + (a - fp->in[si + 3]) * cov : a;
		}
	}
}

/* ---- deferred ---- */

typedef struct { FilterExParams p; Rect dom, area; int grow; bool position, has_sel, direct; int step; Surface sel; float *whole; int64_t reserved; } FilterOp;

static void filter_op_free(void *vp) {
	FilterOp *o = vp;
	if (o->has_sel) surface_free(&o->sel);
	if (o->whole) { xfree(o->whole); spill_release(o->reserved); }
}

/* Up to FILTER_NOW_AREA (part by part) or FILTER_NOW_WHOLE (in one buffer) a filter is done at once: some ms. */
enum { FILTER_NOW_AREA = 256 * 256, FILTER_NOW_WHOLE = 512 * 512, FILTER_WINDOW_MAX = 4000000, FILTER_WHOLE_MAX = 32000000, FILTER_PART_MIN = 16,
	FILTER_ONE_BUFFER = 512 << 20 /* bytes */ };


/* g of the picture; at step 4 dom, g and all else are in pixels of the small copies. */
static void read_at(const Surface *src, int step, Rect g, float *in) {
	if (step <= 1) surface_read_rgba_region(src, g, in);
	else surface_read_rgba_step(src, g.x0 * step, g.y0 * step, rect_w(g), rect_h(g), step, in);
}

/* The same, repeated past the edges of dom. */
static void read_repeated(const Surface *src, int step, Rect dom, Rect g, float *in) {
	int w = rect_w(dom), h = rect_h(dom), gw = rect_w(g);
	for (int y = g.y0, ny; y < g.y1; y = ny) {
		int py = ((y - dom.y0) % h + h) % h;
		ny = imin(g.y1, y + h - py);
		for (int x = g.x0, nx; x < g.x1; x = nx) {
			int px = ((x - dom.x0) % w + w) % w;
			nx = imin(g.x1, x + w - px);
			Rect q = rect_xywh(dom.x0 + px, dom.y0 + py, nx - x, ny - y);
			float *b = xmalloc((size_t)rect_w(q) * (size_t)rect_h(q) * 4 * sizeof(float));
			read_at(src, step, q, b);
			for (int k = 0; k < rect_h(q); k++) memcpy(in + ((size_t)(y - g.y0 + k) * (size_t)gw + (size_t)(x - g.x0)) * 4, b + (size_t)k * (size_t)rect_w(q) * 4, (size_t)rect_w(q) * 4 * sizeof(float));
			xfree(b);
		}
	}
}

enum { RADIAL_PARTS = 64 };

/* Radial Blur far from its centre: the arc in pieces short enough to read. */
static void filter_radial_far(const FilterOp *o, const Surface *src, Rect r, float *out, int stride) {
	int parts = 2;
	for (; parts < RADIAL_PARTS; parts *= 2) {
		int64_t most = 0;
		for (int k = 0; k < parts; k++) { int64_t a = rect_area(filter_radial_reach(&o->p, o->dom, r, (float)k / (float)parts, (float)(k + 1) / (float)parts)); if (a > most) most = a; }
		if (most <= FILTER_WINDOW_MAX / 8) break;
	}
	float *acc = xcalloc((size_t)rect_area(r) * 4, sizeof(float));
	for (int k = 0; k < parts; k++) {
		float u0 = (float)k / (float)parts, u1 = (float)(k + 1) / (float)parts; /* exact: parts is a power of two */
		Rect g = filter_radial_reach(&o->p, o->dom, r, u0, u1);
		float *in = xmalloc((size_t)rect_area(g) * 4 * sizeof(float));
		read_at(src, o->step, g, in);
		filter_radial_add(&o->p, o->dom, r, in, g, acc, u0, u1);
		xfree(in);
	}
	filter_radial_finish(&o->p, o->dom, r, acc, out, stride);
	xfree(acc);
}

/* r of the result from the part of the picture it reads; a part that is spread out is done in quarters. */
static void filter_by_position(const FilterOp *o, const Surface *src, Rect r, float *out, int stride) {
	Rect g = o->whole ? o->dom : filter_ex_reach(&o->p, o->dom, r, 1);
	if (o->whole) { filter_ex_tile(&o->p, o->dom, r, o->whole, g, out, stride); return; }
	if (o->p.base.kind == FILTER_RADIAL_BLUR && rect_area(g) > FILTER_WINDOW_MAX / 4) { filter_radial_far(o, src, r, out, stride); return; }
	if (rect_area(g) > FILTER_WINDOW_MAX / 4 && rect_w(r) > FILTER_PART_MIN && rect_h(r) > FILTER_PART_MIN) {
		int mx = r.x0 + rect_w(r) / 2, my = r.y0 + rect_h(r) / 2;
		for (int k = 0; k < 4; k++) {
			Rect q = rect_make(k & 1 ? mx : r.x0, k & 2 ? my : r.y0, k & 1 ? r.x1 : mx, k & 2 ? r.y1 : my);
			filter_by_position(o, src, q, out + ((size_t)(q.y0 - r.y0) * (size_t)stride + (size_t)(q.x0 - r.x0)) * 4, stride);
		}
		return;
	}
	float *in = xmalloc((size_t)rect_area(g) * 4 * sizeof(float));
	if (filter_ex_wraps(&o->p) && (g.x0 < o->dom.x0 || g.y0 < o->dom.y0 || g.x1 > o->dom.x1 || g.y1 > o->dom.y1)) read_repeated(src, o->step, o->dom, g, in);
	else read_at(src, o->step, g, in);
	filter_ex_tile(&o->p, o->dom, r, in, g, out, stride);
	xfree(in);
}

static void filter_op(Surface *dst, const Surface *src, Rect r, const void *vp) {
	const FilterOp *o = vp;
	if (rect_is_empty(r)) return;
	Rect g = o->position ? r : rect_isect(rect_make(r.x0 - o->grow, r.y0 - o->grow, r.x1 + o->grow, r.y1 + o->grow), o->dom);
	size_t n = (size_t)rect_area(g), m = (size_t)rect_area(r);
	float *in = xmalloc(n * 4 * sizeof(float)), *out = xmalloc(n * 4 * sizeof(float)), *wb = xmalloc(m * 4 * sizeof(float));
	float *sel = o->has_sel ? xmalloc(m * sizeof(float)) : NULL;
	surface_read_rgba_region(src, g, in);
	if (sel) surface_read_mask_region(&o->sel, r, sel);
	FilterPass fp = { in, out, rect_w(g), rect_h(g), g.x0, g.y0, r.x0 - g.x0, r.y0 - g.y0, rect_w(r), rect_h(r) };
	if (o->position) filter_by_position(o, src, r, out, rect_w(r));
	else filter_ex_apply(&o->p, &fp, rect_w(o->dom), rect_h(o->dom), o->dom.x0, o->dom.y0);
	if (!o->direct) blend_filter_chunk(&fp, sel, o->p.base.kind, r, wb);
	else for (size_t i = 0; i < m; i++) { memcpy(wb + i * 4, out + i * 4, 3 * sizeof(float)); wb[i * 4 + 3] = in[i * 4 + 3]; } /* as the one-buffer route: no rounding through the blend */
	surface_write_rgba_region(dst, r, wb);
	xfree(in); xfree(sel); xfree(wb); xfree(out);
}

/* The filter for a picture 1/4 the size. False: its effect is too fine to see there. */
static bool filter_quarter(FilterExParams *p) {
	const float q = 1.0f / MINI_STEP;
	switch (p->base.kind) {
	case FILTER_REDUCE_NOISE: case FILTER_DESPECKLE: case FILTER_BLUR: case FILTER_BLUR_MORE: case FILTER_SHARPEN: case FILTER_SHARPEN_MORE:
	case FILTER_SHARPEN_EDGES: case FILTER_FACET: case FILTER_FRAGMENT: case FILTER_CUSTOM: case FILTER_RIPPLE: case FILTER_DEINTERLACE: return false;
	default: break;
	}
	p->base.radius *= q; p->distance *= q; p->cell *= q;
	p->wl_min *= q; p->wl_max *= q; p->amp_min *= q; p->amp_max *= q;
	return true;
}

static void filter_rough_mini(const Surface *src, int tx, int ty, uint8_t *out, const void *vp) {
	FilterOp o = *(const FilterOp *)vp;
	Rect tr = tile_rect(tx, ty);
	if (!filter_quarter(&o.p)) return;
	o.dom = rect_make(tile_of(o.dom.x0 * MINI), tile_of(o.dom.y0 * MINI), tile_of((o.dom.x1 + MINI_STEP - 1) * MINI), tile_of((o.dom.y1 + MINI_STEP - 1) * MINI)); /* / 4, downwards */
	o.step = MINI_STEP; o.whole = NULL;
	Rect r = rect_isect(rect_make(tr.x0 / MINI_STEP, tr.y0 / MINI_STEP, tr.x1 / MINI_STEP, tr.y1 / MINI_STEP), o.dom);
	if (rect_is_empty(r)) return;
	int grow = o.position ? 0 : filter_ex_halo(&o.p);
	Rect g = rect_isect(rect_make(r.x0 - grow, r.y0 - grow, r.x1 + grow, r.y1 + grow), o.dom);
	size_t n = (size_t)rect_area(g), m = (size_t)rect_area(r);
	float *in = xmalloc(n * 4 * sizeof(float)), *res = xmalloc(n * 4 * sizeof(float)), *wb = xmalloc(m * 4 * sizeof(float)), *sel = o.has_sel ? xmalloc(m * sizeof(float)) : NULL;
	read_at(src, MINI_STEP, g, in);
	if (sel) surface_read_mask_step(&o.sel, r.x0 * MINI_STEP, r.y0 * MINI_STEP, rect_w(r), rect_h(r), MINI_STEP, sel);
	FilterPass fp = { in, res, rect_w(g), rect_h(g), g.x0, g.y0, r.x0 - g.x0, r.y0 - g.y0, rect_w(r), rect_h(r) };
	if (o.position) filter_by_position(&o, src, r, res, rect_w(r));
	else filter_ex_apply(&o.p, &fp, rect_w(o.dom), rect_h(o.dom), o.dom.x0, o.dom.y0);
	blend_filter_chunk(&fp, sel, o.p.base.kind, r, wb);
	int ch = pf_channels(src->fmt);
	for (int y = r.y0; y < r.y1; y++)
		for (int x = r.x0; x < r.x1; x++) {
			if (!rect_contains(o.area, x * MINI_STEP, y * MINI_STEP)) continue;
			float px[MAX_CHANNELS];
			pf_from_rgba(src->fmt, wb + ((size_t)(y - r.y0) * (size_t)rect_w(r) + (size_t)(x - r.x0)) * 4, px);
			size_t at = ((size_t)(y - tr.y0 / MINI_STEP) * MINI + (size_t)(x - tr.x0 / MINI_STEP)) * (size_t)ch;
			for (int c = 0; c < ch; c++) write_sample(out, src->fmt.sample, at + (size_t)c, px[c]);
		}
	xfree(in); xfree(res); xfree(wb); xfree(sel);
}

void engine_filter_mini(const FilterExParams *p, Rect dom, Rect area, int grow, const Surface *src, int tx, int ty, uint8_t *out) {
	FilterOp o = { .p = *p, .dom = dom, .area = area, .step = 1, .grow = grow };
	filter_rough_mini(src, tx, ty, out, &o);
}

typedef struct { const Surface *s; Rect g; float *px; } ReadJob;
static void read_rows(void *vp, int i) {
	const ReadJob *j = vp;
	Rect b = rect_make(j->g.x0, j->g.y0 + i * TILE_SIZE, j->g.x1, imin(j->g.y0 + (i + 1) * TILE_SIZE, j->g.y1));
	surface_read_rgba_region(j->s, b, j->px + (size_t)(b.y0 - j->g.y0) * rect_w(j->g) * 4);
}

/* The most any part x part piece of r reads, tried on one piece in the middle of some of the tiles. */
static int64_t worst_reach(const FilterExParams *p, Rect dom, Rect r, int part) {
	int64_t most = 0, nt = (int64_t)(rect_w(r) / TILE_SIZE + 1) * (rect_h(r) / TILE_SIZE + 1);
	int every = nt > 1024 ? TILE_SIZE * 4 : TILE_SIZE;
	for (int y = r.y0; y < r.y1; y += every)
		for (int x = r.x0; x < r.x1; x += every) {
			int in = (TILE_SIZE - part) / 2;
			Rect q = rect_isect(rect_make(x + in, y + in, x + in + part, y + in + part), r);
			if (rect_is_empty(q)) continue;
			int64_t a = rect_area(filter_ex_reach(p, dom, q, part / 8));
			if (a > most) most = a;
		}
	return most;
}

/* True: the layer now holds the result as deferred tiles. */
static bool filter_defer(const Document *d, Surface *sf, const FilterExParams *p, Rect r, Rect dom, int grow, bool gen, Rect view_rect) {
	int64_t area = rect_area(r);
	FilterOp o = { .p = *p, .dom = dom, .area = r, .step = 1, .grow = grow, .position = filter_ex_by_position(p) };
	if (area <= (o.position ? FILTER_NOW_WHOLE : FILTER_NOW_AREA)) return false;
	if (o.position) {
		int64_t whole = rect_area(dom);
		if (whole > FILTER_WHOLE_MAX) {
			if (p->base.kind != FILTER_RADIAL_BLUR && worst_reach(p, dom, r, FILTER_PART_MIN) > FILTER_WINDOW_MAX) return false; /* even small pieces read too much at once */
		} else if (worst_reach(p, dom, r, TILE_SIZE) > FILTER_WINDOW_MAX) { /* one buffer for all: small enough, and quicker */
			o.reserved = whole * 4 * (int64_t)sizeof(float);
			if (!spill_reserve_op(o.reserved, NULL, 0)) return false;
			if (!(o.whole = xmalloc_try((size_t)o.reserved))) { spill_release(o.reserved); return false; }
			ReadJob j = { sf, dom, o.whole };
			par_for((rect_h(dom) + TILE_SIZE - 1) / TILE_SIZE, read_rows, &j);
		}
	} else if (filter_ex_needs_full(p->base.kind) || grow > TILE_SIZE) return false; /* a tile would read more than it makes: in larger parts */
	o.has_sel = d->has_selection;
	o.direct = o.position && !o.has_sel && rect_w(r) == rect_w(dom) && rect_h(r) == rect_h(dom);
	if (o.has_sel) surface_clone(&o.sel, &d->selection);
	surface_defer_op(sf, r, &(DeferOp){ .fn = filter_op, .rough_mini = gen ? NULL : filter_rough_mini, /* noise has no smaller version of itself */
		 .params = &o, .psize = sizeof o, .free_params = filter_op_free,
		.all_tiles = gen || pf_channels(sf->fmt) < 4 || sf->def[pf_channels(sf->fmt) - 1] > 0.0f });
	/* Compute the visible part first (Gaussian Blur r=60 at 100%, Radial Blur zoomed out). */
	Rect vr = rect_isect(r, view_rect);
	if (!rect_is_empty(vr)) {
		Tile *vis[256];
		int nvis = 0;
		for (int ty = tile_of(vr.y0); ty <= tile_of(vr.y1 - 1) && nvis < 256; ty++)
			for (int tx = tile_of(vr.x0); tx <= tile_of(vr.x1 - 1) && nvis < 256; tx++) {
				Tile *t = surface_tile_get(sf, tx, ty);
				if (t && tile_is_deferred(t)) vis[nvis++] = t;
			}
		if (nvis > 0) defer_fill_first(vis, nvis);
	}
	defer_fill(sf);
	return true;
}

/* ---- all in one buffer ---- */

typedef struct {
	FilterExParams p;
	GalleryStack *gallery; /* instead of p; owned */
	float *map;            /* Displace's own copy of its map */
	Rect r, g, dom;        /* what changes, what is read, the picture */
	bool direct, has_sel, failed;
	int part, grow;        /* side of the parts r is made in, one after the other, each with what it reads around it; 0: all in one */
	Surface sel;
	float *in, *out, *wb, *cov;
	int64_t need;
} FilterWhole;

static void filter_whole_free(void *vp) {
	FilterWhole *w = vp;
	xfree(w->in); xfree(w->out); xfree(w->wb); xfree(w->cov); xfree(w->gallery); xfree(w->map);
	if (w->has_sel) surface_free(&w->sel);
}

/* The working memory, so that nothing can fail once the command has returned. */
static bool filter_whole_init(FilterWhole *w, const Document *d, char *err, size_t cap) {
	size_t n = (size_t)rect_area(w->g), m = (size_t)rect_area(w->r);
	if (w->part) {
		int pw = imin(w->part, rect_w(w->r)), ph = imin(w->part, rect_h(w->r));
		n = (size_t)(pw + 2 * w->grow) * (size_t)(ph + 2 * w->grow); m = (size_t)pw * (size_t)ph;
	}
	w->direct = !w->part && !w->gallery && !d->has_selection && !memcmp(&w->g, &w->r, sizeof w->g);
	w->need = (int64_t)((n * 8 + (w->direct ? 0 : m * (d->has_selection ? 5 : 4))) * sizeof(float));
	if (!spill_op_fits(w->need, err, cap)) return false;
	w->in = xmalloc_try(n * 4 * sizeof(float));
	w->out = xmalloc_try(n * 4 * sizeof(float));
	if (!w->direct) w->wb = xmalloc_try(m * 4 * sizeof(float));
	if (d->has_selection) w->cov = xmalloc_try(m * sizeof(float));
	if (!w->in || !w->out || (!w->direct && !w->wb) || (d->has_selection && !w->cov)) {
		if (err && cap > 0) snprintf(err, cap, "Not enough memory to apply the filter to an area this large.");
		return false;
	}
	if ((w->has_sel = d->has_selection)) surface_clone(&w->sel, &d->selection);
	return true;
}

static void filter_parts_run(Surface *sf, FilterWhole *w) {
	Surface src;
	surface_clone(&src, sf);
	for (int y = w->r.y0; y < w->r.y1; y += w->part)
		for (int x = w->r.x0; x < w->r.x1; x += w->part) {
			Rect c = rect_isect(rect_make(x, y, x + w->part, y + w->part), w->r);
			Rect g = rect_isect(rect_make(c.x0 - w->grow, c.y0 - w->grow, c.x1 + w->grow, c.y1 + w->grow), w->dom);
			surface_read_rgba_region(&src, g, w->in);
			if (w->has_sel) surface_read_mask_region(&w->sel, c, w->cov);
			FilterPass fp = { w->in, w->out, rect_w(g), rect_h(g), g.x0, g.y0, c.x0 - g.x0, c.y0 - g.y0, rect_w(c), rect_h(c) };
			filter_ex_apply(&w->p, &fp, rect_w(w->dom), rect_h(w->dom), w->dom.x0, w->dom.y0);
			blend_filter_chunk(&fp, w->has_sel ? w->cov : NULL, w->p.base.kind, c, w->wb);
			surface_write_rgba_region(sf, c, w->wb);
		}
	surface_free(&src);
	surface_prune(sf);
}

static void filter_whole_run(Surface *sf, void *vp) {
	FilterWhole *w = vp;
	if (w->part) { filter_parts_run(sf, w); return; }
	bool held = spill_reserve_op(w->need, NULL, 0); /* only so that others wait: the memory is there */
	FilterKind k = w->gallery ? FILTER_GALLERY : w->p.base.kind;
	Rect r = w->r, g = w->g, dom = w->dom;
	surface_read_rgba_region(sf, g, w->in);
	if (w->has_sel) surface_read_mask_region(&w->sel, r, w->cov);
	FilterPass fp = { w->in, w->out, rect_w(g), rect_h(g), g.x0, g.y0, r.x0 - g.x0, r.y0 - g.y0, rect_w(r), rect_h(r) };
	if (w->gallery) w->failed = !fg_apply_stack(w->gallery, &fp, dom.x0, dom.y0, rect_w(dom), rect_h(dom));
	else filter_ex_apply(&w->p, &fp, rect_w(dom), rect_h(dom), dom.x0, dom.y0);
	if (w->failed) defer_whole_failed();
	else if (w->direct) {
		if (k != FILTER_CLOUDS && k != FILTER_FIBERS)
			for (size_t i = 0, n = (size_t)rect_area(g); i < n; i++) w->out[i * 4 + 3] = w->in[i * 4 + 3];
		surface_write_rgba_region(sf, r, w->out);
	} else {
		blend_filter_chunk(&fp, w->has_sel ? w->cov : NULL, k, r, w->wb);
		surface_write_rgba_region(sf, r, w->wb);
	}
	surface_prune(sf);
	if (held) spill_release(w->need);
}

/* Changes sf now when that takes ms, else leaves it as tiles a job is working on. Takes w. */
static bool filter_whole(const Document *d, Surface *sf, FilterWhole *w, bool all_tiles, char *err, size_t cap) {
	bool ok = filter_whole_init(w, d, err, cap);
	if (!ok) { filter_whole_free(w); return false; }
	if (rect_area(w->g) <= FILTER_NOW_WHOLE) {
		filter_whole_run(sf, w);
		ok = !w->failed;
		if (!ok) (void)defer_whole_take_failure(); /* said below */
		if (!ok && err && cap > 0) snprintf(err, cap, "Not enough memory to apply Filter Gallery.");
		filter_whole_free(w);
		return ok;
	}
	surface_defer_whole(sf, w->r, &(WholeOp){ .fn = filter_whole_run, .params = w, .psize = sizeof *w, .free_params = filter_whole_free, .all_tiles = all_tiles });
	return true;
}

bool engine_filter_apply(Session *s, const FilterExParams *pin, bool push_hist, char *err, size_t err_cap) {
	engine_xf_bake_wait(s);
	if (err && err_cap > 0) err[0] = 0;
	if (!s || !s->doc || !pin) return false;
	Layer *l = doc_active_mut(s->doc);
	if (!l) return false;
	engine_bake_offset(s->doc, l); /* the filter rect and the selection are in document coordinates */
	Rect r;
	bool masked = false;
	FilterKind k = pin->base.kind;
	if (!engine_filter_target_rect(s, k, &r, &masked)) {
		if (err && err_cap > 0) snprintf(err, err_cap, "%s", FILTER_NO_TARGET);
		return false;
	}
	Document *d = s->doc;
	l = doc_active_mut(d);
	if (!l) return false;
	FilterExParams p = *pin;
	memcpy(p.fg, s->fg, 16);
	memcpy(p.bg, s->bg, 16);
	if (!masked && l->kind == LAYER_SMART) {
		if (push_hist) layer_smart_add_filter(s, d->active, (int)k, filter_ex_name(k), &p, sizeof p);
		return true;
	}
	Surface *sf = masked ? &l->mask : &l->pixels;
	bool full = filter_ex_needs_full(k);
	if (!push_hist && !full && !rect_is_empty(s->cache.view_rect)) {
		Rect vr = rect_isect(r, s->cache.view_rect);
		if (!rect_is_empty(vr)) r = vr;
	}
	int grow = filter_ex_halo(&p);
	bool gen = k == FILTER_CLOUDS || k == FILTER_DIFF_CLOUDS || k == FILTER_FIBERS;
	Rect dom = (masked || gen) ? doc_bounds(d) : rect_union(doc_bounds(d), r);
	int dsub = k == FILTER_TWIRL ? 0 : k == FILTER_PINCH ? 1 : k == FILTER_SPHERIZE ? 2 : k == FILTER_RIPPLE ? 3 : k == FILTER_POLAR ? 4 :
		k == FILTER_SHEAR ? 5 : k == FILTER_WAVE ? 6 : k == FILTER_ZIGZAG ? 7 : (k == FILTER_DISPLACE && !p.map_rgba) ? 8 : -1;
	bool rec_ok = push_hist && !masked && !d->has_selection && (dsub >= 0 || k == FILTER_CAMERA_RAW || k == FILTER_GAUSSIAN_BLUR || k == FILTER_BOX_BLUR || k == FILTER_MOTION_BLUR || k == FILTER_UNSHARP_MASK || k == FILTER_SURFACE_BLUR || k == FILTER_RADIAL_BLUR);
	LayerRecipe *draft = rec_ok ? layer_recipe_draft(l) : NULL;
	bool later = filter_defer(d, sf, &p, r, dom, grow, gen, s->cache.view_rect);
	if (draft) {
		RecipeKind rk = dsub >= 0 ? RECIPE_DISTORT : k == FILTER_CAMERA_RAW ? RECIPE_CAMERA_RAW : k == FILTER_BOX_BLUR ? RECIPE_BOX_BLUR : k == FILTER_MOTION_BLUR ? RECIPE_MOTION_BLUR : k == FILTER_UNSHARP_MASK ? RECIPE_UNSHARP_MASK : k == FILTER_SURFACE_BLUR ? RECIPE_SURFACE_BLUR : k == FILTER_RADIAL_BLUR ? RECIPE_RADIAL_BLUR : RECIPE_GAUSSIAN_BLUR;
		RecipeNode rn = { .kind = rk, .area = r, .radius = p.base.radius, .amount = p.base.amount, .threshold = p.base.threshold,
			.angle = p.angle, .distance = p.distance, .cx = p.cx, .cy = p.cy, .mode = p.mode, .quality = p.quality, .sub_kind = dsub,
			.waves = p.waves, .edge = p.edge, .seed = p.base.seed, .wl_min = p.wl_min, .wl_max = p.wl_max, .amp_min = p.amp_min, .amp_max = p.amp_max,
			.dx = p.dx, .dy = p.dy, .stretch = p.stretch, .dom = dom,
			.raw = { p.dx, p.dy, p.base.amount, p.base.threshold, p.wl_min, p.wl_max, p.amp_min, p.amp_max, p.noise, p.sharpen } };
		memcpy(rn.shear_y, p.shear_y, sizeof rn.shear_y);
		layer_recipe_note(l, draft, later ? &rn : NULL);
	}
	if (later) {
		session_invalidate(s, rect_isect(r, doc_bounds(d)));
		session_refresh_layer_fx(s, l);
		if (push_hist) history_push(s, filter_ex_name(k));
		return true;
	}
	FilterWhole w = { .p = p, .r = r, .dom = dom,
		.g = full ? dom : rect_isect(rect_make(r.x0 - grow, r.y0 - grow, r.x1 + grow, r.y1 + grow), dom) };
	if (!full && rect_area(w.g) * 32 > FILTER_ONE_BUFFER) { w.grow = grow; w.part = iclamp(2 * grow, 512, 1024); }
	if (k == FILTER_DISPLACE && p.map_rgba && p.map_w > 0 && p.map_h > 0) { /* the dialog may load another before it is read */
		size_t bytes = (size_t)p.map_w * (size_t)p.map_h * 4 * sizeof(float);
		w.p.map_rgba = w.map = memcpy(xmalloc(bytes), p.map_rgba, bytes);
	}
	if (!filter_whole(d, sf, &w, gen || (sf->fmt.alpha ? sf->def[pf_channels(sf->fmt) - 1] > 0.0f : true), err, err_cap)) return false;
	session_invalidate(s, rect_isect(r, doc_bounds(d)));
	session_refresh_layer_fx(s, l);
	if (push_hist) history_push(s, filter_ex_name(k));
	return true;
}

bool engine_filter_apply_gallery(Session *s, const GalleryStack *st, bool push_hist, char *err, size_t err_cap) {
	engine_xf_bake_wait(s);
	if (err && err_cap > 0) err[0] = 0;
	if (!s || !s->doc || !st) return false;
	Layer *l = doc_active_mut(s->doc);
	if (!l) return false;
	engine_bake_offset(s->doc, l);
	Rect r;
	bool masked = false;
	if (!engine_filter_target_rect(s, FILTER_GALLERY, &r, &masked)) {
		if (err && err_cap > 0) snprintf(err, err_cap, "%s", FILTER_NO_TARGET);
		return false;
	}
	Document *d = s->doc;
	l = doc_active_mut(d);
	if (!l) return false;
	if (!masked && l->kind == LAYER_SMART) {
		SmartGalleryBlob blob;
		fg_smart_pack(st, &blob);
		if (push_hist) layer_smart_add_filter(s, d->active, (int)FILTER_GALLERY, "Filter Gallery", &blob, sizeof blob);
		return true;
	}
	Surface *sf = masked ? &l->mask : &l->pixels;
	bool full = fg_stack_is_global(st);
	int grow = fg_stack_reach(st);
	Rect dom = masked ? doc_bounds(d) : rect_union(doc_bounds(d), r);
	FilterWhole w = { .gallery = xmalloc(sizeof *st), .r = r, .dom = dom,
		.g = full ? dom : rect_isect(rect_make(r.x0 - grow, r.y0 - grow, r.x1 + grow, r.y1 + grow), dom) };
	*w.gallery = *st;
	if (!filter_whole(d, sf, &w, sf->fmt.alpha ? sf->def[pf_channels(sf->fmt) - 1] > 0.0f : true, err, err_cap)) return false;
	session_invalidate(s, rect_isect(r, doc_bounds(d)));
	session_refresh_layer_fx(s, l);
	if (push_hist) history_push(s, "Filter Gallery");
	return true;
}
