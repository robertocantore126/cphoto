/* Engine commands whose result is deferred tiles (raster_defer.h): adjustments applied to pixels, and
 * the commands that replace layers by their composite (Flatten, Merge Down, Merge Group). */
#define PC_MEM_TAG MEM_SCRATCH
#include "engine.h"
#include "engine_fx_later.h"
#include "engine_defer.h"
#include "compose.h"
#include "ops_recipe.h"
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
	surface_defer_op(s, r, &(DeferOp){ .fn = adj_op, .sampled = true, .params = &j, .psize = sizeof j, .free_params = adj_op_free,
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

/* The composite as the canvas makes it when zoomed out: from the layers' small copies. */
static bool comp_mini(void *vp, int tx, int ty, uint8_t *t) {
	const CompCtx *c = vp;
	Rect tr = rect_isect(tile_rect(tx, ty), c->r);
	PixelFormat fmt = c->base.fmt;
	if ((rect_w(tr) < TILE_SIZE || rect_h(tr) < TILE_SIZE) && surface_tile_get(&c->base, tx, ty)) return false;
	if ((tr.x0 | tr.y0) & (MINI_STEP - 1)) return false;
	Rect q = rect_make(tr.x0 / MINI_STEP, tr.y0 / MINI_STEP, (tr.x1 + MINI_STEP - 1) / MINI_STEP, (tr.y1 + MINI_STEP - 1) / MINI_STEP);
	int bpp = pf_bpp(fmt), ch = pf_channels(fmt), w = rect_w(q);
	for (int i = 0; i < MINI * MINI; i++) memcpy(t + (size_t)i * (size_t)bpp, c->base.defbytes, (size_t)bpp);
	float *buf = xmalloc((size_t)w * (size_t)rect_h(q) * 4 * sizeof(float));
	ComposeAlone was;
	compose_alone_begin(&was, c->exact);
	compose_region_shift(c->doc, q, 2, buf);
	compose_alone_end(&was);
	for (int y = 0; y < rect_h(q); y++)
		for (int x = 0; x < w; x++) {
			float *p = buf + ((size_t)y * (size_t)w + (size_t)x) * 4, px[MAX_CHANNELS];
			if (c->over_white) {
				float a = fclamp(p[3], 0.0f, 1.0f), ia = 1.0f - a;
				p[0] = p[0] * a + ia; p[1] = p[1] * a + ia; p[2] = p[2] * a + ia; p[3] = 1.0f;
			}
			pf_from_rgba(fmt, p, px);
			size_t at = ((size_t)(q.y0 % MINI + y) * MINI + (size_t)(q.x0 % MINI + x)) * (size_t)ch;
			for (int k = 0; k < ch; k++) write_sample(t, fmt.sample, at + (size_t)k, px[k]);
		}
	xfree(buf);
	return true;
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

/* Per canvas tile, the layer tile that is the whole result there: known opaque, plain, nothing above it.
 * One pass over the layers' tiles from the top, reading no pixels: asking about each canvas tile would go
 * through all the layers every time. NULL: compose it. */
static Tile **whole_tiles(const Document *d) {
	int tw = tile_of(d->w - 1) + 1, th = tile_of(d->h - 1) + 1;
	Tile **top = xcalloc((size_t)tw * (size_t)th, sizeof *top);
	uint8_t *seen = xcalloc((size_t)tw * (size_t)th, 1);
	for (int i = 0; i < d->nlayers; i++) if (d->layers[i]->visible && d->layers[i]->knockout) goto done;
	for (int i = d->nlayers - 1; i >= 0; i--) {
		const Layer *l = d->layers[i];
		if (l->parent_id || !l->visible) continue; /* a visible group stops the pass below */
		if (l->kind != LAYER_RASTER || layer_is_pending(l) || (l->fx && l->fx->on && l->fx_stack)) break;
		const Surface *s = &l->pixels;
		bool cover = can_cover(l) && s->fmt.mode == MODE_RGB && s->fmt.sample == SAMPLE_U8 && s->fmt.alpha;
		for (int k = 0; k < s->cap; k++) {
			if (!s->slots[k].t) continue;
			Rect at = tile_rect(s->slots[k].x, s->slots[k].y);
			at = rect_isect(rect_make(at.x0 + l->ox, at.y0 + l->oy, at.x1 + l->ox, at.y1 + l->oy), doc_bounds(d));
			if (rect_is_empty(at)) continue;
			for (int ty = tile_of(at.y0); ty <= tile_of(at.y1 - 1); ty++)
				for (int tx = tile_of(at.x0); tx <= tile_of(at.x1 - 1); tx++) {
					TileMeta m;
					if (seen[ty * tw + tx]) continue;
					seen[ty * tw + tx] = 1;
					if (cover && !tile_is_deferred(s->slots[k].t) && tile_meta_known(s, s->slots[k].t, &m) && m.opaque) top[ty * tw + tx] = s->slots[k].t;
				}
		}
		if (s->def[3] > 0.0f) break; /* also where it has no tile */
	}
done:
	xfree(seen);
	return top;
}

void engine_defer_composite(Document *own, Surface *dst, Rect r, bool over_white, bool exact) {
	if (rect_is_empty(r)) { doc_free(own); return; }
	settle_composites(own);
	doc_fx_settle(own);
	CompCtx *c = xcalloc(1, sizeof *c);
	c->doc = own; c->r = r; c->over_white = over_white; c->exact = exact;
	surface_clone(&c->base, dst);
	PixelFormat fmt = dst->fmt;
	bool rgba8 = fmt.mode == MODE_RGB && fmt.sample == SAMPLE_U8 && fmt.alpha;
	size_t bytes = surface_tile_bytes(dst);
	TileRecipe *rc = tile_recipe_new(comp_tile, comp_free, c, false);
	if (r.x0 >= 0 && r.y0 >= 0) rc->mini = comp_mini;
	Tile **whole = rgba8 && exact ? whole_tiles(own) : NULL;
	int tw = tile_of(own->w - 1) + 1;
	for (int ty = tile_of(r.y0); ty <= tile_of(r.y1 - 1); ty++)
		for (int tx = tile_of(r.x0); tx <= tile_of(r.x1 - 1); tx++) {
			Rect tr = rect_isect(tile_rect(tx, ty), r);
			Tile *t = NULL;
			if (whole && rect_w(tr) == TILE_SIZE && rect_h(tr) == TILE_SIZE && tx >= 0 && ty >= 0 && tr.x1 <= own->w && tr.y1 <= own->h) t = whole[ty * tw + tx];
			if (t) tile_retain(t);
			else t = tile_new_deferred(bytes, rc, tx, ty);
			surface_put_tile(dst, tx, ty, t);
		}
	xfree(whole);
	tile_recipe_release(rc);
	if (over_white) surface_bounds_set(dst, r);
	dst->may_defer = true;
	defer_fill(dst);
}

/* ---- Narrow-door editable LayerRecipe session API ---- */

int engine_recipe_count(const Session *s, int layer_idx) {
	if (!s || !s->doc || layer_idx < 0 || layer_idx >= s->doc->nlayers) return 0;
	return layer_recipe_count(s->doc->layers[layer_idx]);
}

bool engine_recipe_get(const Session *s, int layer_idx, int node_idx, RecipeNode *out) {
	if (!s || !s->doc || layer_idx < 0 || layer_idx >= s->doc->nlayers || !out) return false;
	const Layer *l = s->doc->layers[layer_idx];
	if (!l->recipe || node_idx < 0 || node_idx >= l->recipe->count) return false;
	*out = l->recipe->nodes[node_idx];
	return true;
}

bool engine_recipe_update(Session *s, int layer_idx, int node_idx, const RecipeNode *node, bool commit, const char *label) {
	if (!s || !s->doc || layer_idx < 0 || layer_idx >= s->doc->nlayers || !node) return false;
	Layer *l = doc_layer_mut(s->doc, layer_idx);
	if (!l->recipe || node_idx < 0 || node_idx >= l->recipe->count) return false;
	Rect old_b = layer_tile_bounds(l);
	if (!layer_recipe_update(l, node_idx, node)) return false;
	Rect u = rect_isect(rect_union(old_b, layer_tile_bounds(l)), doc_bounds(s->doc));
	if (!rect_is_empty(u)) {
		cache_invalidate_layer(&s->cache, s->doc, l, u);
		s->damage = rect_union(s->damage, u);
	}
	session_refresh_layer_fx(s, l);
	if (commit) history_push(s, (label && label[0]) ? label : "Edit Recipe");
	return true;
}

bool engine_recipe_set_enabled(Session *s, int layer_idx, int node_idx, bool enabled) {
	if (!s || !s->doc || layer_idx < 0 || layer_idx >= s->doc->nlayers) return false;
	Layer *l = doc_layer_mut(s->doc, layer_idx);
	if (!l->recipe || node_idx < 0 || node_idx >= l->recipe->count) return false;
	Rect old_b = layer_tile_bounds(l);
	if (!layer_recipe_set_enabled(l, node_idx, enabled)) return false;
	Rect u = rect_isect(rect_union(old_b, layer_tile_bounds(l)), doc_bounds(s->doc));
	if (!rect_is_empty(u)) {
		cache_invalidate_layer(&s->cache, s->doc, l, u);
		s->damage = rect_union(s->damage, u);
	}
	session_refresh_layer_fx(s, l);
	history_push(s, enabled ? "Enable Recipe Step" : "Disable Recipe Step");
	return true;
}

bool engine_recipe_materialize(Session *s, int layer_idx) {
	if (!s || !s->doc || layer_idx < 0 || layer_idx >= s->doc->nlayers) return false;
	Layer *l = doc_layer_mut(s->doc, layer_idx);
	if (!l->recipe) return true;
	ops_recipe_materialize_layer(l);
	session_invalidate_layer(s, l);
	history_push(s, "Rasterize Recipe");
	return true;
}
