/* Deferred surface operations (see raster_defer.h). */
#define PC_MEM_TAG MEM_MISC
#include "raster_defer.h"
#include "job.h"
#include "plat.h"
#include "trace/trace.h"
#include <string.h>
#include <limits.h>
#include <math.h>

/* ---- computing ---- */

static void realize_worker(void *ctx, int i) {
	Tile *t = ((Tile **)ctx)[i];
	(void)tile_pin(t); /* only its side effect: the bytes are computed */
	tile_unpin(t);
}

void tiles_realize(Tile *const *tiles, int n) {
	Tile *stk[256], **v = n > 256 ? xmalloc(sizeof(Tile *) * (size_t)n) : stk;
	int k = 0;
	for (int i = 0; i < n; i++) if (tiles[i] && tile_is_deferred(tiles[i])) v[k++] = tiles[i];
	if (k > 0) {
		PC_ZONE_BEGIN("defer.realize", CAT_CPU);
		par_for(k, realize_worker, v);
		PC_ZONE_END();
	}
	if (v != stk) xfree(v);
}

void surface_realize(const Surface *s) {
	if (!s || s->count == 0) return;
	Tile **v = xmalloc(sizeof(Tile *) * (size_t)s->count);
	int n = 0;
	for (int i = 0; i < s->cap; i++) if (s->slots[i].t) v[n++] = s->slots[i].t;
	tiles_realize(v, n);
	xfree(v);
}

static void fill_def(const Surface *s, uint8_t *d) {
	size_t bpp = (size_t)pf_bpp(s->fmt), n = (size_t)TILE_SIZE * TILE_SIZE;
	bool same = true;
	for (size_t b = 1; b < bpp; b++) if (s->defbytes[b] != s->defbytes[0]) same = false;
	if (same) memset(d, s->defbytes[0], n * bpp);
	else for (size_t p = 0; p < n; p++) memcpy(d + p * bpp, s->defbytes, bpp);
}

TileRecipe *tile_recipe_new(void (*fn)(void *, int, int, uint8_t *), void (*free_ctx)(void *), void *ctx, bool cheap) {
	TileRecipe *r = xcalloc(1, sizeof *r);
	r->refs = 1; r->fn = fn; r->free_ctx = free_ctx; r->ctx = ctx; r->cheap = cheap;
	return r;
}

void surface_tile_copy(const Surface *s, int tx, int ty, uint8_t *out) {
	Tile *t = surface_tile_get(s, tx, ty);
	if (!t) { fill_def(s, out); return; }
	memcpy(out, tile_pin(t), surface_tile_bytes(s));
	tile_unpin(t);
}

void surface_defer_from(Surface *s, const Surface *src, double scale, double least) {
	bool waits = surface_waits(src);
	double slack = waits ? src->slack : 0.0, left = (waits ? 1.0 - src->shrunk / 255.0 : 1.0) * fmin(least, 1.0);
	s->may_defer = true;
	s->chain = (uint8_t)imin(255, (waits ? src->chain : 0) + 1);
	if (scale != 1.0 || least != 1.0) slack = (slack + 2 * MINI_STEP + 2) * scale + MINI_STEP;
	s->slack = left < 0.4 || !(slack < SLACK_UNKNOWN) ? SLACK_UNKNOWN : (uint8_t)ceil(slack);
	s->shrunk = (uint8_t)(255.0 * (1.0 - fmax(left, 0.0)));
	surface_defer_over(s, src);
}

void surface_chain_cut(const Surface *s) { if (s->chain >= CHAIN_MOST && surface_waits(s)) surface_realize(s); }

/* A cheap recipe is kept with its input. When the input is itself kept that way or not computed yet,
 * keeping this one too would hold a chain of old surfaces: then the bytes are the tile's own. */
static bool input_is_plain(const Surface *s) {
	for (int i = 0; i < s->cap; i++) if (s->slots[i].t && s->slots[i].t->recipe) return false;
	return true;
}

/* ---- an operation applied tile by tile ---- */

typedef struct {
	Surface src;
	Rect area;
	DeferFn fn;
	void (*free_params)(void *);
	void (*rough)(const Surface *, int, int, uint8_t *, const void *);
	void *params;
} OpCtx;

static void op_free(void *p) {
	OpCtx *c = p;
	if (c->free_params) c->free_params(c->params);
	xfree(c->params);
	surface_free(&c->src);
	xfree(c);
}

static void op_tile(void *p, int tx, int ty, uint8_t *out) {
	const OpCtx *c = p;
	Surface one = c->src; /* same format and default, none of its tiles */
	one.slots = NULL; one.slot_refs = NULL; one.pyr = NULL; one.cap = one.count = 0;
	Tile *in = surface_tile_get(&c->src, tx, ty);
	if (in) { tile_retain(in); surface_put_tile(&one, tx, ty, in); }
	c->fn(&one, &c->src, rect_isect(tile_rect(tx, ty), c->area), c->params);
	Tile *t = surface_tile_get(&one, tx, ty);
	if (t) { memcpy(out, tile_pin(t), surface_tile_bytes(&one)); tile_unpin(t); }
	else fill_def(&one, out);
	surface_free(&one);
}

/* One spare tile per thread: thousands of small copies are made at once, and the heap was the slow part. */
static _Thread_local struct { Tile *t; size_t len; } t_spare;

static Tile *spare_take(size_t len) {
	Tile *t = t_spare.t;
	t_spare.t = NULL;
	if (t && t_spare.len == len) return t;
	if (t) tile_release(t);
	return tile_new(len);
}

static void spare_give(Tile *t, size_t len) {
	if (t_spare.t || t->refs != 1 || t->recipe) { tile_release(t); return; }
	t_spare.t = t; t_spare.len = len;
}

/* Every MINI_STEPth row, its pixels repeated from the input's small copy, through the same function. */
static bool op_mini(void *p, int tx, int ty, uint8_t *out) {
	const OpCtx *c = p;
	size_t bpp = (size_t)pf_bpp(c->src.fmt);
	Tile *in = surface_tile_get(&c->src, tx, ty);
	const uint8_t *m = in ? tile_mini(in) : NULL;
	Tile *t = spare_take(surface_tile_bytes(&c->src));
	uint8_t *d = tile_pin_mut(t);
	for (int y = 0; y < MINI; y++) {
		uint8_t *row = d + (size_t)y * MINI_STEP * TILE_SIZE * bpp;
		for (int x = 0; x < TILE_SIZE; x++) memcpy(row + (size_t)x * bpp, m ? m + ((size_t)y * MINI + (size_t)(x / MINI_STEP)) * bpp : c->src.defbytes, bpp);
	}
	tile_unpin_mut(t);
	Surface one = c->src;
	one.slots = NULL; one.slot_refs = NULL; one.pyr = NULL; one.cap = one.count = 0;
	surface_put_tile(&one, tx, ty, t);
	Rect tr = tile_rect(tx, ty), a = rect_isect(tr, c->area);
	for (int y = tr.y0; y < tr.y1; y += MINI_STEP)
		if (y >= a.y0 && y < a.y1) c->fn(&one, &c->src, rect_make(a.x0, y, a.x1, y + 1), c->params);
	t = surface_tile_get(&one, tx, ty);
	const uint8_t *q = tile_pin(t);
	for (int y = 0; y < MINI; y++)
		for (int x = 0; x < MINI; x++, out += bpp) memcpy(out, q + ((size_t)y * TILE_SIZE + (size_t)x) * MINI_STEP * bpp, bpp);
	tile_unpin(t);
	tile_retain(t);
	surface_free(&one);
	spare_give(t, surface_tile_bytes(&c->src));
	return true;
}

static bool op_rough(void *p, int tx, int ty, uint8_t *out) {
	const OpCtx *c = p;
	size_t bpp = (size_t)pf_bpp(c->src.fmt);
	Tile *in = surface_tile_get(&c->src, tx, ty);
	if (in) memcpy(out, tile_mini(in), bpp * MINI * MINI);
	else for (int i = 0; i < MINI * MINI; i++) memcpy(out + (size_t)i * bpp, c->src.defbytes, bpp);
	c->rough(&c->src, tx, ty, out, c->params);
	return true;
}

#define SAME_SLOTS 256
typedef struct { const Tile *in; Tile *out; } SameTile;

void surface_defer_op(Surface *s, Rect area, const DeferOp *op) {
	if (rect_is_empty(area) || (s->count == 0 && !op->all_tiles)) return;
	PC_ZONE_BEGIN("defer.op", CAT_CPU);
	OpCtx *c = xcalloc(1, sizeof *c);
	surface_clone(&c->src, s);
	c->area = area; c->fn = op->fn; c->free_params = op->free_params;
	c->params = xmalloc(op->psize ? op->psize : 1);
	if (op->psize) memcpy(c->params, op->params, op->psize);
	TileRecipe *r = tile_recipe_new(op_tile, op_free, c, op->cheap && input_is_plain(s));
	if (op->sampled) r->mini = op_mini;
	else if (op->rough_mini) { c->rough = op->rough_mini; r->mini = op_rough; r->rough = ROUGH_COUNTED; }
	Surface out;
	surface_init(&out, s->fmt, s->def);
	size_t bytes = surface_tile_bytes(s);
	SameTile same[SAME_SLOTS] = { { 0 } };
	for (int i = 0; i < c->src.cap; i++) {
		TileSlot e = c->src.slots[i];
		if (!e.t) continue;
		Rect tr = tile_rect(e.x, e.y), in = rect_isect(tr, area);
		if (rect_is_empty(in)) { tile_retain(e.t); surface_put_tile(&out, e.x, e.y, e.t); continue; }
		SameTile *sm = NULL;
		if (op->pointwise && rect_w(in) == TILE_SIZE && rect_h(in) == TILE_SIZE) {
			sm = &same[((uintptr_t)e.t / sizeof(Tile)) % SAME_SLOTS];
			if (sm->in == e.t) { tile_retain(sm->out); surface_put_tile(&out, e.x, e.y, sm->out); continue; }
		}
		Tile *t = tile_new_deferred(bytes, r, e.x, e.y);
		surface_put_tile(&out, e.x, e.y, t);
		if (sm) { sm->in = e.t; sm->out = t; }
	}
	if (op->all_tiles)
		for (int ty = tile_of(area.y0); ty <= tile_of(area.y1 - 1); ty++)
			for (int tx = tile_of(area.x0); tx <= tile_of(area.x1 - 1); tx++)
				if (!surface_tile_get(&c->src, tx, ty)) surface_put_tile(&out, tx, ty, tile_new_deferred(bytes, r, tx, ty));
	tile_recipe_release(r);
	surface_defer_from(&out, &c->src, 1.0, 1.0);
	if (op->rough_mini) out.slack = SLACK_UNKNOWN;
	surface_free(s);
	*s = out;
	PC_ZONE_END();
}

/* ---- flips and quarter turns ---- */

typedef struct { Surface src; PixMap m; Rect clip; bool whole; int ntiles; } MapCtx; /* whole: a shift without a clip, that made ntiles */

static void map_free(void *p) { MapCtx *c = p; surface_free(&c->src); xfree(c); }

static Rect map_rect(PixMap m, Rect r) { /* the source pixels of r */
	int ax = m.xx * r.x0 + m.xy * r.y0 + m.x0, bx = m.xx * (r.x1 - 1) + m.xy * (r.y1 - 1) + m.x0;
	int ay = m.yx * r.x0 + m.yy * r.y0 + m.y0, by = m.yx * (r.x1 - 1) + m.yy * (r.y1 - 1) + m.y0;
	return rect_make(imin(ax, bx), imin(ay, by), imax(ax, bx) + 1, imax(ay, by) + 1);
}

/* x = xx*u + xy*v + x0, y = yx*u + yy*v + y0 with a unit signed permutation: its inverse is its transpose. */
static PixMap map_inverse(PixMap m) {
	return (PixMap){ m.xx, m.yx, -(m.xx * m.x0 + m.yx * m.y0), m.xy, m.yy, -(m.xy * m.x0 + m.yy * m.y0) };
}

Rect pixmap_moved(PixMap m, Rect src) { return rect_is_empty(src) ? src : map_rect(map_inverse(m), src); }

static void map_copy(const uint8_t *src, int stx, int sty, uint8_t *out, int tx, int ty, Rect d, PixMap m, int bpp) {
	ptrdiff_t step = (ptrdiff_t)m.xx + (ptrdiff_t)m.yx * TILE_SIZE; /* source pixels per destination column */
	for (int bx = d.x0; bx < d.x1; bx += 16) { /* narrow columns: a quarter turn reads down the source */
		int ex = imin(bx + 16, d.x1);
		for (int y = d.y0; y < d.y1; y++) {
			int sx = m.xx * bx + m.xy * y + m.x0 - stx * TILE_SIZE, sy = m.yx * bx + m.yy * y + m.y0 - sty * TILE_SIZE;
			ptrdiff_t at = (ptrdiff_t)sy * TILE_SIZE + sx;
			uint8_t *o = out + ((size_t)(y - ty * TILE_SIZE) * TILE_SIZE + (size_t)(bx - tx * TILE_SIZE)) * (size_t)bpp;
			if (bpp == 4) for (int x = bx; x < ex; x++, at += step, o += 4) memcpy(o, src + at * 4, 4);
			else if (bpp == 1) for (int x = bx; x < ex; x++, at += step) *o++ = src[at];
			else for (int x = bx; x < ex; x++, at += step, o += bpp) memcpy(o, src + at * bpp, (size_t)bpp);
		}
	}
}

/* RGBA8's small copies are averages: the four around the place, by their distance to it, colours by their alpha. */
static void mini_sample_smooth(const Surface *src, MiniFrom from, const void *ctx, int tx, int ty, uint8_t *out) {
	const uint8_t *near = NULL; /* the small copy of the tile (ltx, lty) */
	int ltx = INT_MIN, lty = 0;
	for (int y = 0; y < MINI; y++)
		for (int x = 0; x < MINI; x++, out += 4) {
			double u, v;
			memcpy(out, src->defbytes, 4);
			if (!from(ctx, tx * TILE_SIZE + (x + 0.5) * MINI_STEP, ty * TILE_SIZE + (y + 0.5) * MINI_STEP, &u, &v)) continue;
			double mu = u / MINI_STEP - 0.5, mv = v / MINI_STEP - 0.5;
			int iu = (int)floor(mu), iv = (int)floor(mv);
			float fu = (float)(mu - iu), fv = (float)(mv - iv), sum[4] = { 0 };
			for (int k = 0; k < 4; k++) {
				int cx = iu + (k & 1), cy = iv + (k >> 1), stx = floor_div(cx, MINI), sty = floor_div(cy, MINI);
				float w = (k & 1 ? fu : 1.0f - fu) * (k >> 1 ? fv : 1.0f - fv);
				if (stx != ltx || sty != lty) {
					ltx = stx; lty = sty;
					Tile *t = surface_tile_get(src, stx, sty);
					near = t ? tile_mini(t) : NULL;
				}
				const uint8_t *p = near ? near + ((size_t)(cy - sty * MINI) * MINI + (size_t)(cx - stx * MINI)) * 4 : src->defbytes;
				float a = w * p[3];
				sum[0] += a * p[0]; sum[1] += a * p[1]; sum[2] += a * p[2]; sum[3] += a;
			}
			if (sum[3] < 0.5f) { memset(out, 0, 4); continue; }
			for (int c = 0; c < 3; c++) out[c] = (uint8_t)(sum[c] / sum[3] + 0.5f);
			out[3] = (uint8_t)(sum[3] + 0.5f);
		}
}

void mini_sample(const Surface *src, MiniFrom from, const void *ctx, int tx, int ty, uint8_t *out) {
	if (src->fmt.mode == MODE_RGB && src->fmt.alpha && src->fmt.sample == SAMPLE_U8) { mini_sample_smooth(src, from, ctx, tx, ty, out); return; }
	size_t bpp = (size_t)pf_bpp(src->fmt);
	const uint8_t *m = NULL;
	int ltx = INT_MIN, lty = 0;
	for (int y = 0; y < MINI; y++)
		for (int x = 0; x < MINI; x++, out += bpp) {
			double u, v;
			memcpy(out, src->defbytes, bpp);
			if (!from(ctx, tx * TILE_SIZE + x * MINI_STEP + 0.5, ty * TILE_SIZE + y * MINI_STEP + 0.5, &u, &v)) continue;
			int sx = (int)floor(u), sy = (int)floor(v);
			if (tile_of(sx) != ltx || tile_of(sy) != lty) {
				ltx = tile_of(sx); lty = tile_of(sy);
				Tile *t = surface_tile_get(src, ltx, lty);
				m = t ? tile_mini(t) : NULL;
			}
			if (m) memcpy(out, m + ((size_t)((sy & (TILE_SIZE - 1)) / MINI_STEP) * MINI + (size_t)((sx & (TILE_SIZE - 1)) / MINI_STEP)) * bpp, bpp);
		}
}

/* The samples of a moved picture fall between the input's: the nearest before is taken. */
static bool map_mini(void *p, int tx, int ty, uint8_t *out) {
	const MapCtx *c = p;
	size_t bpp = (size_t)pf_bpp(c->src.fmt);
	const uint8_t *m = NULL;
	int ltx = 0, lty = 0;
	bool have = false;
	for (int y = 0; y < MINI; y++)
		for (int x = 0; x < MINI; x++, out += bpp) {
			int u = tx * TILE_SIZE + x * MINI_STEP, v = ty * TILE_SIZE + y * MINI_STEP;
			int sx = c->m.xx * u + c->m.xy * v + c->m.x0, sy = c->m.yx * u + c->m.yy * v + c->m.y0;
			if (u < c->clip.x0 || v < c->clip.y0 || u >= c->clip.x1 || v >= c->clip.y1) { memcpy(out, c->src.defbytes, bpp); continue; }
			if (!have || tile_of(sx) != ltx || tile_of(sy) != lty) {
				have = true; ltx = tile_of(sx); lty = tile_of(sy);
				Tile *t = surface_tile_get(&c->src, ltx, lty);
				m = t ? tile_mini(t) : NULL;
			}
			memcpy(out, m ? m + ((size_t)((sy & (TILE_SIZE - 1)) / MINI_STEP) * MINI + (size_t)((sx & (TILE_SIZE - 1)) / MINI_STEP)) * bpp : c->src.defbytes, bpp);
		}
	return true;
}

static void map_tile(void *p, int tx, int ty, uint8_t *out) {
	const MapCtx *c = p;
	int bpp = pf_bpp(c->src.fmt);
	Rect want = rect_isect(tile_rect(tx, ty), c->clip), sr = map_rect(c->m, want);
	PixMap inv = map_inverse(c->m);
	fill_def(&c->src, out);
	for (int sty = tile_of(sr.y0); sty <= tile_of(sr.y1 - 1); sty++) {
		for (int stx = tile_of(sr.x0); stx <= tile_of(sr.x1 - 1); stx++) {
			Tile *t = surface_tile_get(&c->src, stx, sty);
			if (!t) continue;
			Rect d = map_rect(inv, rect_isect(tile_rect(stx, sty), sr));
			const uint8_t *px = tile_pin(t);
			map_copy(px, stx, sty, out, tx, ty, d, c->m, bpp);
			tile_unpin(t);
		}
	}
}

/* The one tile that fills all of sr with a single colour, when that is known without reading pixels. */
static Tile *known_uniform(const Surface *s, Rect sr) {
	Tile *first = NULL;
	TileMeta a, b;
	for (int ty = tile_of(sr.y0); ty <= tile_of(sr.y1 - 1); ty++)
		for (int tx = tile_of(sr.x0); tx <= tile_of(sr.x1 - 1); tx++) {
			Tile *t = surface_tile_get(s, tx, ty);
			if (!t) return NULL;
			if (t == first) continue;
			if (!tile_meta_known(s, t, first ? &b : &a) || !(first ? b : a).uniform) return NULL;
			if (!first) first = t;
			else if (memcmp(a.uniform_px, b.uniform_px, (size_t)pf_bpp(s->fmt)) != 0) return NULL;
		}
	return first;
}

/* When s is still exactly what one cheap whole shift made of another surface: that shift. Shifting s again
 * then reads the first pixels once more, however often a layer is moved, instead of a shift of a shift. */
static const MapCtx *whole_shift(const Surface *s) {
	const TileRecipe *r = NULL;
	for (int i = 0; i < s->cap; i++) {
		const Tile *t = s->slots[i].t;
		if (!t || !t->recipe) continue;
		if (r && t->recipe != r) return NULL;
		r = t->recipe;
		if (r->fn != map_tile || !r->cheap || t->rx != s->slots[i].x || t->ry != s->slots[i].y) return NULL; /* an edited tile has lost its recipe */
	}
	const MapCtx *c = r ? r->ctx : NULL;
	if (!c || !c->whole || c->ntiles != s->count || !pf_eq(c->src.fmt, s->fmt) || memcmp(c->src.defbytes, s->defbytes, (size_t)pf_bpp(s->fmt)) != 0) return NULL;
	for (int i = 0; i < s->cap; i++) {
		const Tile *t = s->slots[i].t;
		if (t && !t->recipe && known_uniform(&c->src, map_rect(c->m, tile_rect(s->slots[i].x, s->slots[i].y))) != t) return NULL;
	}
	return c;
}

void surface_defer_map(Surface *s, PixMap m, const Rect *clip) {
	Surface out;
	surface_init(&out, s->fmt, s->def);
	if (s->count == 0) { surface_free(s); *s = out; return; }
	PC_ZONE_BEGIN("defer.map", CAT_CPU);
	MapCtx *c = xcalloc(1, sizeof *c);
	surface_clone(&c->src, s);
	c->m = m;
	c->clip = clip ? *clip : rect_make(-(1 << 29), -(1 << 29), 1 << 29, 1 << 29);
	TileRecipe *r = tile_recipe_new(map_tile, map_free, c, input_is_plain(s));
	r->mini = map_mini;
	size_t bytes = surface_tile_bytes(s);
	bool small_px = pf_bpp(s->fmt) <= (int)sizeof(((TileMeta *)0)->uniform_px);
	PixMap inv = map_inverse(m);
	for (int i = 0; i < c->src.cap; i++) {
		if (!c->src.slots[i].t) continue;
		Rect d = rect_isect(map_rect(inv, tile_rect(c->src.slots[i].x, c->src.slots[i].y)), c->clip);
		if (rect_is_empty(d)) continue;
		for (int ty = tile_of(d.y0); ty <= tile_of(d.y1 - 1); ty++)
			for (int tx = tile_of(d.x0); tx <= tile_of(d.x1 - 1); tx++) {
				if (surface_tile_get(&out, tx, ty)) continue;
				Rect in = rect_isect(tile_rect(tx, ty), c->clip);
				Tile *u = small_px && rect_w(in) == TILE_SIZE && rect_h(in) == TILE_SIZE ? known_uniform(&c->src, map_rect(m, in)) : NULL;
				if (u) tile_retain(u);
				surface_put_tile(&out, tx, ty, u ? u : tile_new_deferred(bytes, r, tx, ty));
			}
	}
	c->whole = !clip && m.xx == 1 && m.yy == 1;
	c->ntiles = out.count;
	Rect b;
	if (surface_bounds_known(&c->src, &b)) surface_bounds_set(&out, rect_is_empty(b) ? b : rect_isect(map_rect(inv, b), c->clip));
	else if (surface_waits(&c->src) && !rect_is_empty(b = surface_bounds_outer(&c->src))) surface_bounds_outer_set(&out, rect_isect(map_rect(inv, b), c->clip));
	surface_defer_from(&out, &c->src, 1.0, 1.0);
	if (out.slack != SLACK_UNKNOWN) out.slack = (uint8_t)imin(SLACK_UNKNOWN, out.slack + MINI_STEP);
	if (clip && surface_waits(&c->src)) out.slack = SLACK_UNKNOWN; /* what a small copy shows may be cut off */
	tile_recipe_release(r);
	surface_free(s);
	*s = out;
	PC_ZONE_END();
}

/* Tiles of s's first pixels where s is a shift already; false: s is as before, and (*dx, *dy) still to do. */
static bool shift_by_tiles(Surface *s, int *dx, int *dy) {
	const MapCtx *c = whole_shift(s);
	Surface from, moved;
	if (c) {
		*dx -= c->m.x0; *dy -= c->m.y0;
		surface_clone(&from, &c->src);
		from.may_defer |= s->may_defer;
		surface_free(s);
		*s = from;
	}
	if (((*dx | *dy) & (TILE_SIZE - 1)) != 0) return false;
	surface_translated(&moved, s, *dx, *dy);
	moved.may_defer = s->may_defer; moved.chain = s->chain; moved.slack = s->slack; moved.shrunk = s->shrunk;
	surface_free(s);
	*s = moved;
	return true;
}

void surface_defer_move(Surface *s, int dx, int dy) {
	if ((!dx && !dy) || !s->count || shift_by_tiles(s, &dx, &dy)) return;
	bool plain = input_is_plain(s);
	surface_defer_map(s, (PixMap){ 1, 0, -dx, 0, 1, -dy }, NULL);
	if (!plain) defer_fill(s); /* else the bytes would only be a second copy of the ones it reads */
}

void surface_defer_shift(Surface *s, int dx, int dy) {
	if ((!dx && !dy) || shift_by_tiles(s, &dx, &dy)) return;
	if (s->count >= 4) { surface_defer_map(s, (PixMap){ 1, 0, -dx, 0, 1, -dy }, NULL); defer_fill(s); return; }
	Surface moved;
	surface_translated(&moved, s, dx, dy);
	moved.may_defer = s->may_defer; moved.chain = s->chain; moved.slack = s->slack; moved.shrunk = s->shrunk;
	surface_free(s);
	*s = moved;
}

void surface_defer_crop(Surface *s, Rect r) {
	Surface out, edge;
	surface_init(&out, s->fmt, s->def);
	surface_init(&edge, s->fmt, s->def);
	for (int i = 0; i < s->cap; i++) {
		TileSlot e = s->slots[i];
		Rect in = e.t ? rect_isect(tile_rect(e.x, e.y), r) : rect_make(0, 0, 0, 0);
		if (rect_is_empty(in)) continue;
		tile_retain(e.t);
		surface_put_tile(rect_w(in) == TILE_SIZE && rect_h(in) == TILE_SIZE ? &out : &edge, e.x, e.y, e.t);
	}
	surface_defer_map(&edge, (PixMap){ 1, 0, 0, 0, 1, 0 }, &r);
	for (int i = 0; i < edge.cap; i++) {
		if (!edge.slots[i].t) continue;
		tile_retain(edge.slots[i].t);
		surface_put_tile(&out, edge.slots[i].x, edge.slots[i].y, edge.slots[i].t);
	}
	Rect b;
	if (surface_bounds_known(s, &b)) surface_bounds_set(&out, rect_isect(b, r));
	out.may_defer = s->may_defer || edge.may_defer;
	out.chain = (uint8_t)imax(s->chain, edge.chain);
	out.slack = out.may_defer ? SLACK_UNKNOWN : 0;
	surface_free(&edge);
	surface_free(s);
	*s = out;
	defer_fill(s);
}

/* ---- another pixel format ---- */

typedef struct { Surface src; PixelFormat fmt; } ConvCtx;

static void conv_free(void *p) { ConvCtx *c = p; surface_free(&c->src); xfree(c); }

static void conv_run(const Surface *in, PixelFormat fmt, Rect r, uint8_t *out, size_t row_px) {
	float zero[MAX_CHANNELS] = { 0 }, *buf = xmalloc((size_t)rect_w(r) * (size_t)rect_h(r) * 4 * sizeof(float));
	Surface one;
	surface_init(&one, fmt, zero);
	surface_read_rgba_region(in, r, buf);
	surface_write_rgba_region(&one, r, buf);
	Tile *t = surface_tile_get(&one, tile_of(r.x0), tile_of(r.y0));
	size_t bpp = (size_t)pf_bpp(fmt);
	const uint8_t *q = tile_pin(t);
	for (int y = 0; y < rect_h(r); y++) memcpy(out + (size_t)y * row_px * bpp, q + (size_t)y * TILE_SIZE * bpp, (size_t)rect_w(r) * bpp);
	tile_unpin(t);
	surface_free(&one);
	xfree(buf);
}

static void conv_tile(void *p, int tx, int ty, uint8_t *out) {
	const ConvCtx *c = p;
	conv_run(&c->src, c->fmt, tile_rect(tx, ty), out, TILE_SIZE);
}

/* Pixel by pixel, without a tile of its own: thousands are made at once, and the heap was the slow part. */
static bool conv_mini(void *p, int tx, int ty, uint8_t *out) {
	const ConvCtx *c = p;
	PixelFormat from = c->src.fmt, to = c->fmt;
	int n = pf_channels(from), m = pf_channels(to);
	Tile *in = surface_tile_get(&c->src, tx, ty);
	const uint8_t *q = in ? tile_mini(in) : NULL;
	for (int i = 0; i < MINI * MINI; i++) {
		float px[MAX_CHANNELS], rgba[4];
		for (int k = 0; k < n; k++) px[k] = q ? read_sample(q, from.sample, (size_t)i * n + k) : c->src.def[k];
		pf_to_rgba(from, px, rgba);
		pf_from_rgba(to, rgba, px);
		for (int k = 0; k < m; k++) write_sample(out, to.sample, (size_t)i * m + k, px[k]);
	}
	return true;
}

void surface_defer_convert(Surface *s, PixelFormat fmt) {
	if (pf_eq(s->fmt, fmt)) return;
	ConvCtx *c = xcalloc(1, sizeof *c);
	surface_clone(&c->src, s);
	c->fmt = fmt;
	float rgba[4], def[MAX_CHANNELS] = { 0 };
	pf_to_rgba(s->fmt, s->def, rgba);
	pf_from_rgba(fmt, rgba, def);
	Surface out;
	surface_init(&out, fmt, def);
	TileRecipe *r = tile_recipe_new(conv_tile, conv_free, c, input_is_plain(s));
	r->mini = conv_mini;
	SameTile same[SAME_SLOTS] = { { 0 } };
	for (int i = 0; i < c->src.cap; i++) {
		TileSlot e = c->src.slots[i];
		if (!e.t) continue;
		SameTile *sm = &same[((uintptr_t)e.t / sizeof(Tile)) % SAME_SLOTS];
		if (sm->in == e.t) tile_retain(sm->out);
		else { sm->in = e.t; sm->out = tile_new_deferred(surface_tile_bytes(&out), r, e.x, e.y); }
		surface_put_tile(&out, e.x, e.y, sm->out);
	}
	Rect b;
	if (s->fmt.alpha == fmt.alpha && surface_bounds_known(s, &b)) surface_bounds_set(&out, b);
	else if (s->fmt.alpha == fmt.alpha && surface_waits(s)) surface_bounds_outer_set(&out, surface_bounds_outer(s));
	surface_defer_from(&out, s, 1.0, 1.0);
	tile_recipe_release(r);
	surface_free(s);
	*s = out;
	defer_fill(s);
}

/* ---- the filler ---- */

typedef struct FillJob { struct FillJob *next; Tile **v; int n, at, users; bool linked; Surface keep; } FillJob;
static PlatRw g_fill_lock;
static FillJob *g_fill_head, *g_fill_tail;
static int g_fill_workers; /* running or submitted; one leaves only while the list is empty, under the lock */

static void fill_free(FillJob *j) { surface_free(&j->keep); xfree(j->v); xfree(j); }

static void fill_unlink_head_locked(void) {
	g_fill_head->linked = false;
	g_fill_head = g_fill_head->next;
	if (!g_fill_head) g_fill_tail = NULL;
}

/* What the screen waits for goes first (defer_fill_first), and nobody waits for a tile another worker is
 * already computing. All under g_fill_lock. */
enum { FRONT_MAX = 8192, FRONT_LEAST = 512 };
static Tile *g_front[FRONT_MAX], *g_busy[PAR_MAX_THREADS]; /* from g_front_at on: a canvas tile of a document with thousands of layers waits for thousands */
static int g_front_at, g_nfront;

static bool busy_locked(const Tile *t) { for (int i = 0; i < PAR_MAX_THREADS; i++) if (g_busy[i] == t) return true; return false; }

static Tile *front_take_locked(void) {
	while (g_front_at < g_nfront) {
		Tile *t = g_front[g_front_at++];
		if (tile_is_deferred(t) && !busy_locked(t) && !tile_waits_whole(t)) return t; /* its reference goes with it. A pending one: the canvas asks again */
		tile_release(t);
	}
	return NULL;
}

/* Tiles shown from a rough small copy (defer_refine), after everything else. */
enum { REFINE_MAX = 16384 };
static Tile *g_refine[REFINE_MAX];
static int g_nrefine;

static Tile *refine_take_locked(void) {
	while (g_nrefine > 0) {
		Tile *t = g_refine[--g_nrefine];
		if (t->refs > 1 && t->mini && !t->mini_real && tile_is_deferred(t) && !busy_locked(t)) return t;
		tile_release(t);
	}
	return NULL;
}

/* The next tile to compute, with its job held in *job; false when there is nothing left to do. */
typedef enum { FILL_NOW, FILL_KEEP, FILL_COPY_ONLY /* there is no room for its pixels */ } FillKind;
static bool fill_next(FillJob **job, Tile **t, FillKind *kind) {
	*kind = FILL_NOW;
	FillJob *dead = NULL, *prev = *job;
	*t = NULL;
	plat_rw_exclusive(&g_fill_lock);
	if (prev && --prev->users == 0 && !prev->linked) { prev->next = dead; dead = prev; }
	*job = NULL;
	g_busy[par_worker_index()] = NULL;
	if ((*t = front_take_locked())) { g_busy[par_worker_index()] = *t; plat_rw_exclusive_done(&g_fill_lock); if (dead) fill_free(dead); return true; }
	bool room = !spill_active_budget() || spill_room() > spill_active_budget() / 4;
	while (g_fill_head) {
		FillJob *j = g_fill_head;
		if (!room) j->at = j->n;
		/* an edit gives the layer a table of its own that shares the tiles it did not touch: when only this list holds
		 * the old one, skip the tiles that nothing else holds */
		if (j->keep.slot_refs && *j->keep.slot_refs <= 1) while (j->at < j->n && j->v[j->at]->refs <= 1) j->at++;
		if (j->at < j->n && tile_waits_whole(j->v[j->at])) break; /* no thread sits and waits: defer_fill_resume */
		if (j->at < j->n) { *t = j->v[j->at++]; if (busy_locked(*t)) { *t = NULL; continue; } g_busy[par_worker_index()] = *t; j->users++; *job = j; break; }
		fill_unlink_head_locked();
		if (j->users == 0) { j->next = dead; dead = j; }
	}
	*kind = room ? FILL_KEEP : FILL_COPY_ONLY;
	if (!*job && (*t = refine_take_locked())) g_busy[par_worker_index()] = *t;
	if (!*t) g_fill_workers--;
	plat_rw_exclusive_done(&g_fill_lock);
	while (dead) { FillJob *n = dead->next; fill_free(dead); dead = n; }
	return *t != NULL;
}

static void fill_worker(void *ctx, int item) {
	(void)ctx; (void)item;
	FillJob *j = NULL;
	Tile *t;
	FillKind kind;
	while (fill_next(&j, &t, &kind)) {
		PC_ZONE_BEGIN("defer.fill", CAT_WORKER);
		if (tile_is_deferred(t)) { if (kind != FILL_COPY_ONLY) realize_worker(&t, 0); else tile_mini_refine_only(t); }
		PC_ZONE_END();
		if (!j) { tile_release(t); if (kind != FILL_NOW && job_frame_pending()) plat_sleep(1); }
		if (!j || !job_frame_pending()) continue; /* the frame itself waits for the first kind */
		/* a frame wants the cores: go behind it in the queue (still counted in g_fill_workers) */
		plat_rw_exclusive(&g_fill_lock);
		g_busy[par_worker_index()] = NULL;
		bool last = --j->users == 0 && !j->linked; /* a listed one is freed when it leaves the list */
		plat_rw_exclusive_done(&g_fill_lock);
		if (last) fill_free(j);
		plat_sleep(1);
		(void)job_submit(&(JobDesc){ .prio = JOB_PRIO_PREFETCH, .n = 1, .fn = fill_worker }); /* nobody waits for it */
		return;
	}
}

/* Ends the caller's hold of g_fill_lock. */
static void fill_start_unlock(int want) {
	int more = imax(1, want) - g_fill_workers;
	if (more > 0) g_fill_workers += more;
	plat_rw_exclusive_done(&g_fill_lock);
	if (more <= 0) return;
	JobDesc d = { .prio = JOB_PRIO_PREFETCH, .n = more, .fn = fill_worker };
	(void)job_submit(&d); /* nobody waits for it */
}

void defer_refine(Tile *t) {
	if (t->mini_real || !tile_is_deferred(t)) return;
	plat_rw_exclusive(&g_fill_lock);
	if (g_nrefine < REFINE_MAX) { tile_retain(t); g_refine[g_nrefine++] = t; }
	if (g_fill_workers < imin(job_threads() / 2, 1 + g_nrefine / 4)) fill_start_unlock(imin(job_threads() / 2, 1 + g_nrefine / 4));
	else plat_rw_exclusive_done(&g_fill_lock);
}

static volatile long g_ahead_off;
void defer_ahead_pause(bool on) { plat_xchg(&g_ahead_off, on); }
bool defer_ahead_paused(void) { return g_ahead_off != 0; }

void defer_fill(const Surface *s) {
	if (!s || s->count == 0) return;
	int n = 0;
	for (int i = 0; i < s->cap; i++) if (s->slots[i].t && tile_is_deferred(s->slots[i].t)) n++;
	if (n == 0) return;
	FillJob *j = xcalloc(1, sizeof *j);
	surface_clone(&j->keep, s);
	j->v = xmalloc(sizeof(Tile *) * (size_t)n);
	for (int i = 0; i < s->cap && j->n < n; i++) if (s->slots[i].t && tile_is_deferred(s->slots[i].t)) j->v[j->n++] = s->slots[i].t;
	plat_rw_exclusive(&g_fill_lock);
	if (g_fill_tail) g_fill_tail->next = j; else g_fill_head = j;
	g_fill_tail = j;
	j->linked = true;
	fill_start_unlock(job_threads() / 2); /* the other half stays free for frames */
}

void defer_fill_first(Tile *const *tiles, int n) {
	int64_t fit = spill_active_budget() ? spill_active_budget() / 4 / (TILE_SIZE * TILE_SIZE * 4) : FRONT_MAX; /* more would push each other out */
	n = imin(n, imax((int)(fit > FRONT_MAX ? FRONT_MAX : fit), FRONT_LEAST));
	Tile **old = xmalloc(sizeof *old * FRONT_MAX);
	for (int i = 0; i < n; i++) tile_retain(tiles[i]);
	plat_rw_exclusive(&g_fill_lock);
	int nold = g_nfront - g_front_at;
	memcpy(old, g_front + g_front_at, sizeof *old * (size_t)nold);
	if (n) memcpy(g_front, tiles, sizeof *g_front * (size_t)n);
	g_front_at = 0; g_nfront = n;
	if (n) fill_start_unlock(job_threads() - 2); /* leaves the window's thread and one more */
	else plat_rw_exclusive_done(&g_fill_lock);
	for (int i = 0; i < nold; i++) tile_release(old[i]);
	xfree(old);
}

void defer_fill_stop(void) {
	defer_fill_first(NULL, 0);
	plat_rw_exclusive(&g_fill_lock);
	while (g_nrefine > 0) tile_release(g_refine[--g_nrefine]);
	FillJob *dead = NULL;
	while (g_fill_head) {
		FillJob *j = g_fill_head;
		fill_unlink_head_locked();
		j->at = j->n;
		if (j->users == 0) { j->next = dead; dead = j; }
	}
	plat_rw_exclusive_done(&g_fill_lock);
	while (dead) { FillJob *n = dead->next; fill_free(dead); dead = n; }
}

bool defer_fill_busy(void) { return g_fill_workers > 0 || defer_whole_busy(); }

void defer_fill_resume(void) {
	plat_rw_exclusive(&g_fill_lock);
	if (g_fill_head) fill_start_unlock(job_threads() / 2); else plat_rw_exclusive_done(&g_fill_lock);
}
