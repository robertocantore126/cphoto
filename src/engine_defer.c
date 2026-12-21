/* Engine commands whose result is deferred tiles (raster_defer.h): adjustments applied to pixels, and
 * the commands that replace layers by their composite (Flatten, Merge Down, Merge Group). */
#define PC_MEM_TAG MEM_SCRATCH
#include "engine.h"
#include "engine_defer.h"
#include "compose.h"
#include "raster_defer.h"
#include <string.h>

/* ---- adjustments ---- */

typedef struct { Adjust a; bool has_sel; Surface sel; } AdjOp;

static void adj_op(Surface *dst, const Surface *src, Rect r, const void *vp) {
	const AdjOp *j = vp;
	(void)src;
	if (rect_is_empty(r)) return;
	size_t n = (size_t)rect_w(r) * (size_t)rect_h(r);
	float *px = xmalloc(n * 4 * sizeof(float)), *cov = j->has_sel ? xmalloc(n * sizeof(float)) : NULL;
	surface_read_rgba_region(dst, r, px);
	if (cov) surface_read_mask_region(&j->sel, r, cov);
	adjust_apply(px, (int)n, &j->a, 1.0f, cov, 8);
	surface_write_rgba_region(dst, r, px);
	xfree(cov);
	xfree(px);
}
static void adj_op_free(void *vp) { AdjOp *j = vp; if (j->has_sel) surface_free(&j->sel); }

bool engine_defer_adjust(const Document *d, Surface *s, const Adjust *a, Rect r, bool use_sel) {
	/* these look at the whole buffer: a histogram, a pattern laid over it, a table chosen by its size */
	if (a->kind == ADJ_EQUALIZE || a->kind == ADJ_PHOTO_LOOK || (a->kind == ADJ_GRADIENT_MAP && a->grad_dither)) return false;
	AdjOp j = { .a = *a, .has_sel = use_sel && d->has_selection };
	if (j.has_sel) surface_clone(&j.sel, &d->selection);
	surface_defer_op(s, r, &(DeferOp){ .fn = adj_op, .params = &j, .psize = sizeof j, .free_params = adj_op_free,
		.all_tiles = pf_channels(s->fmt) < 4 || s->def[3] != 0.0f, .pointwise = !j.has_sel, .cheap = true });
	defer_fill(s);
	return true;
}

/* ---- composites ---- */

typedef struct {
	Document *doc;  /* a snapshot nobody changes */
	Surface base;   /* the destination before the command, for tiles only partly inside r */
	Rect r;
	bool over_white, exact;
} CompCtx;

static void comp_free(void *vp) {
	CompCtx *c = vp;
	doc_free(c->doc);
	surface_free(&c->base);
	xfree(c);
}

static void comp_tile(void *vp, int tx, int ty, uint8_t *t) {
	const CompCtx *c = vp;
	PixelFormat fmt = c->base.fmt;
	Rect tr = rect_isect(tile_rect(tx, ty), c->r);
	int w = rect_w(tr), h = rect_h(tr), ch = pf_channels(fmt);
	size_t n = (size_t)w * (size_t)h;
	if (w < TILE_SIZE || h < TILE_SIZE) surface_tile_copy(&c->base, tx, ty, t);
	float *buf = xmalloc(n * 4 * sizeof(float));
	ComposeAlone was;
	compose_alone_begin(&was, c->exact); /* it can run in the middle of another composite */
	compose_region(c->doc, tr, buf);
	compose_alone_end(&was);
	if (c->over_white)
		for (size_t k = 0; k < n; k++) {
			float *p = buf + k * 4, a = fclamp(p[3], 0.0f, 1.0f), ia = 1.0f - a;
			p[0] = p[0] * a + ia; p[1] = p[1] * a + ia; p[2] = p[2] * a + ia; p[3] = 1.0f;
		}
	bool rgba8 = fmt.mode == MODE_RGB && fmt.sample == SAMPLE_U8 && fmt.alpha;
	for (int y = tr.y0; y < tr.y1; y++) {
		const float *row = buf + (size_t)(y - tr.y0) * (size_t)w * 4;
		size_t at = ((size_t)(y & (TILE_SIZE - 1)) * TILE_SIZE + (size_t)(tr.x0 & (TILE_SIZE - 1))) * (size_t)ch;
		if (rgba8) { raster_pack_rgba8_simd(t + at, row, w); continue; }
		float px[MAX_CHANNELS];
		for (int x = 0; x < w; x++, row += 4, at += (size_t)ch) {
			pf_from_rgba(fmt, row, px);
			for (int k = 0; k < ch; k++) write_sample(t, fmt.sample, at + (size_t)k, px[k]);
		}
	}
	xfree(buf);
}

/* A composite of composites that nobody has computed yet would nest deeper with every command. */
static void settle_composites(const Document *d) {
	for (int i = 0; i < d->nlayers; i++) {
		const Surface *s = &d->layers[i]->pixels;
		for (int k = 0; k < s->cap; k++) {
			const Tile *t = s->slots[k].t;
			if (t && tile_is_deferred(t) && t->recipe && t->recipe->fn == comp_tile) { surface_realize(s); break; }
		}
	}
}

static bool can_cover(const Layer *l) {
	return l->kind == LAYER_RASTER && l->visible && !l->parent_id && !l->clipped && !l->ox && !l->oy && !layer_is_pending(l) &&
		(l->blend == BLEND_NORMAL || l->blend == BLEND_PASS_THROUGH) && l->opacity * l->fill_opacity >= 1.0f &&
		!(l->has_mask && l->mask_enabled) && layer_blend_if_is_default(l);
}

uint8_t *engine_opaque_tiles(const Document *d) {
	int tw = tile_of(d->w - 1) + 1, th = tile_of(d->h - 1) + 1;
	uint8_t *ok = xcalloc((size_t)tw * (size_t)th, 1);
	for (int i = 0; i < d->nlayers; i++) if (d->layers[i]->visible && d->layers[i]->knockout) return ok; /* it can cut through */
	for (int i = 0; i < d->nlayers; i++) {
		const Layer *l = d->layers[i];
		if (!can_cover(l)) continue;
		for (int k = 0; k < l->pixels.cap; k++) {
			TileSlot e = l->pixels.slots[k];
			TileMeta m;
			if (!e.t || e.x < 0 || e.y < 0 || e.x >= tw || e.y >= th || ok[e.y * tw + e.x]) continue;
			if (tile_is_deferred(e.t) || !tile_meta_known(&l->pixels, e.t, &m)) continue; /* asking would read it */
			Rect in = rect_isect(tile_rect(e.x, e.y), doc_bounds(d));
			ok[e.y * tw + e.x] = m.opaque || (rect_w(in) * rect_h(in) < TILE_SIZE * TILE_SIZE && surface_region_opaque(&l->pixels, in));
		}
	}
	return ok;
}

void engine_defer_composite(Document *own, Surface *dst, Rect r, bool over_white, bool exact) {
	if (rect_is_empty(r)) { doc_free(own); return; }
	settle_composites(own);
	CompCtx *c = xcalloc(1, sizeof *c);
	c->doc = own; c->r = r; c->over_white = over_white; c->exact = exact;
	surface_clone(&c->base, dst);
	PixelFormat fmt = dst->fmt;
	bool rgba8 = fmt.mode == MODE_RGB && fmt.sample == SAMPLE_U8 && fmt.alpha;
	size_t bytes = surface_tile_bytes(dst);
	TileRecipe *rc = tile_recipe_new(comp_tile, comp_free, c, false);
	for (int ty = tile_of(r.y0); ty <= tile_of(r.y1 - 1); ty++)
		for (int tx = tile_of(r.x0); tx <= tile_of(r.x1 - 1); tx++) {
			Rect tr = rect_isect(tile_rect(tx, ty), r);
			Tile *t = NULL;
			if (rgba8 && exact && rect_w(tr) == TILE_SIZE && rect_h(tr) == TILE_SIZE) t = compose_find_direct_rgba8_tile(own, tr, NULL, 0);
			if (t) tile_retain(t); /* one opaque tile on top: that is the result */
			else t = tile_new_deferred(bytes, rc, tx, ty);
			surface_put_tile(dst, tx, ty, t);
		}
	tile_recipe_release(rc);
	if (over_white) surface_bounds_set(dst, r);
	dst->may_defer = true;
	defer_fill(dst);
}
