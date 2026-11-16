#define PC_MEM_TAG MEM_CACHE
#include "compose.h"
#include "plat.h"
#include "trace/trace.h"
#include <string.h>

#define COMP_LRU_CAP 512
#define COMP_HASH_CAP 1024

typedef struct {
	uint64_t key;
	uint64_t stamp;
	uint8_t *rgba;
	bool valid;
} CompTile;

typedef struct {
	CompTile pool[COMP_LRU_CAP];
	int16_t slots[COMP_HASH_CAP];
	int used;
	uint64_t clock;
} CompTileCache;

static inline uint64_t tile_key(int level, int tx, int ty) {
	return ((uint64_t)(uint32_t)level << 48) | ((uint64_t)(uint32_t)ty << 24) | (uint64_t)(uint32_t)tx;
}

static inline uint32_t hash_key(uint64_t k) {
	k ^= k >> 33;
	k *= 0xff51afd7ed558ccdULL;
	k ^= k >> 33;
	k *= 0xc4ceb9fe1a85ec53ULL;
	return (uint32_t)(k ^ (k >> 33));
}

size_t cache_budget_bytes(void) {
	return (size_t)COMP_CACHE_MAX_BYTES;
}

static CompTileCache *ensure_tc(CompCache *c) {
	CompTileCache *tc = c->tile_cache;
	if (tc) return tc;
	tc = pc_calloc(1, sizeof *tc, MEM_CACHE);
	for (int i = 0; i < COMP_HASH_CAP; i++) tc->slots[i] = -1;
	c->tile_cache = tc;
	return tc;
}

void comp_tile_cache_free(CompCache *c) {
	CompTileCache *tc = c->tile_cache;
	if (!tc) return;
	for (int i = 0; i < tc->used; i++) xfree(tc->pool[i].rgba);
	xfree(tc);
	c->tile_cache = NULL;
}

void comp_tile_cache_inval_all(CompCache *c) {
	CompTileCache *tc = c->tile_cache;
	if (!tc) return;
	for (int i = 0; i < tc->used; i++) tc->pool[i].valid = false;
}

void comp_tile_cache_inval(CompCache *c, Rect r) {
	CompTileCache *tc = c->tile_cache;
	if (!tc) return;
	for (int i = 0; i < tc->used; i++) {
		if (!tc->pool[i].valid) continue;
		uint64_t k = tc->pool[i].key;
		int L = (int)(k >> 48);
		int ty = (int)((k >> 24) & 0xFFFFFFu);
		int tx = (int)(k & 0xFFFFFFu);
		int x0 = (tx * TILE_SIZE) << L, y0 = (ty * TILE_SIZE) << L;
		int x1 = ((tx + 1) * TILE_SIZE) << L, y1 = ((ty + 1) * TILE_SIZE) << L;
		if (!rect_is_empty(rect_isect(r, rect_make(x0, y0, x1, y1))))
			tc->pool[i].valid = false;
	}
}

/* Linear probing with backward-shift deletion: no tombstones. With tombstones the empty slots ran
 * out under churn and a lookup for a missing tile never returned (the 30K stress run hung). The
 * table holds at most COMP_LRU_CAP entries in COMP_HASH_CAP slots, so a probe always ends. */
static int tc_find_slot(const CompTileCache *tc, uint64_t key) {
	uint32_t m = COMP_HASH_CAP - 1;
	for (uint32_t s = hash_key(key) & m;; s = (s + 1) & m) {
		int idx = tc->slots[s];
		if (idx < 0) return -1;
		if (tc->pool[idx].key == key) return idx;
	}
}

static void tc_hash_remove(CompTileCache *tc, uint64_t key) {
	uint32_t m = COMP_HASH_CAP - 1, i = hash_key(key) & m;
	for (;; i = (i + 1) & m) {
		if (tc->slots[i] < 0) return;
		if (tc->pool[tc->slots[i]].key == key) break;
	}
	for (uint32_t j = i;;) {
		j = (j + 1) & m;
		if (tc->slots[j] < 0) break;
		uint32_t home = hash_key(tc->pool[tc->slots[j]].key) & m;
		bool stays = i <= j ? (home > i && home <= j) : (home > i || home <= j);
		if (stays) continue;
		tc->slots[i] = tc->slots[j];
		i = j;
	}
	tc->slots[i] = -1;
}

static void tc_hash_insert(CompTileCache *tc, uint64_t key, int idx) {
	uint32_t m = COMP_HASH_CAP - 1;
	for (uint32_t s = hash_key(key) & m;; s = (s + 1) & m) {
		if (tc->slots[s] < 0) { tc->slots[s] = (int16_t)idx; return; }
	}
}

uint8_t *comp_tile_cache_put(CompCache *c, int level, int tx, int ty) {
	CompTileCache *tc = ensure_tc(c);
	uint64_t key = tile_key(level, tx, ty);
	int idx = tc_find_slot(tc, key);
	if (idx >= 0) {
		tc->pool[idx].stamp = ++tc->clock;
		tc->pool[idx].valid = true;
		return tc->pool[idx].rgba;
	}
	if (tc->used < COMP_LRU_CAP) {
		idx = tc->used++;
		tc->pool[idx].rgba = pc_alloc((size_t)TILE_SIZE * TILE_SIZE * 4, MEM_CACHE);
	} else {
		idx = 0;
		for (int i = 1; i < COMP_LRU_CAP; i++) {
			if (!tc->pool[i].valid) { idx = i; break; }
			if (tc->pool[i].stamp < tc->pool[idx].stamp) idx = i;
		}
		tc_hash_remove(tc, tc->pool[idx].key);
	}
	tc->pool[idx].key = key;
	tc->pool[idx].stamp = ++tc->clock;
	tc->pool[idx].valid = true;
	tc_hash_insert(tc, key, idx);
	return tc->pool[idx].rgba;
}

const uint8_t *cache_tile_ptr(const CompCache *c, int level, int tx, int ty) {
	const CompTileCache *tc = c->tile_cache;
	if (!tc) return NULL;
	int idx = tc_find_slot(tc, tile_key(level, tx, ty));
	if (idx < 0 || !tc->pool[idx].valid) return NULL;
	return tc->pool[idx].rgba;
}

const uint8_t *cache_px(const CompCache *c, int level, int x, int y) {
	static const uint8_t zero[4] = { 0, 0, 0, 0 };
	if (level < 0 || level >= c->levels) return zero;
	if (x < 0 || y < 0 || x >= c->lw[level] || y >= c->lh[level]) return zero;
	if (c->lvl[level]) return c->lvl[level] + ((size_t)y * c->lw[level] + x) * 4;
	const uint8_t *t = cache_tile_ptr(c, level, x >> 8, y >> 8);
	if (!t) return zero;
	return t + ((((size_t)y & 255) << 8) | ((size_t)x & 255)) * 4;
}

void cache_init(CompCache *c, int w, int h) {
	memset(c, 0, sizeof *c);
	c->w = w;
	c->h = h;
	int lw = w, lh = h;
	for (int k = 0; k < MIP_MAX; k++) {
		c->lw[k] = lw;
		c->lh[k] = lh;
		c->levels = k + 1;
		if (lw <= 1 && lh <= 1) break;
		lw = imax(1, (lw + 1) / 2);
		lh = imax(1, (lh + 1) / 2);
	}
	int dense_from = 0;
	if (cphoto_env_on("CPHOTO_TILED_DISPLAY")) {
		size_t used = 0;
		dense_from = c->levels - 1;
		for (int k = c->levels - 1; k >= 0; k--) {
			size_t need = (size_t)c->lw[k] * c->lh[k] * 4;
			if (k < c->levels - 1 && used + need > COMP_DENSE_BUDGET) break;
			used += need;
			dense_from = k;
		}
	}
	c->dense_from = dense_from;
	for (int k = dense_from; k < c->levels; k++)
		c->lvl[k] = pc_calloc((size_t)c->lw[k] * c->lh[k], 4, MEM_CACHE);
	c->tw = (w + TILE_SIZE - 1) / TILE_SIZE;
	c->th = (h + TILE_SIZE - 1) / TILE_SIZE;
	c->dirty = pc_alloc((size_t)c->tw * c->th, MEM_CACHE);
	c->list = pc_alloc(sizeof(int) * (size_t)c->tw * c->th, MEM_CACHE);
	c->pending = pc_calloc((size_t)c->tw * c->th, 1, MEM_CACHE);
	if (dense_from > 0) c->bg_dirty = pc_calloc((size_t)c->tw * c->th, 1, MEM_CACHE);
	cache_invalidate_all(c);
}

void cache_free(CompCache *c) {
	cache_backdrop_end(c);
	comp_tile_cache_free(c);
	for (int k = 0; k < c->levels; k++) xfree(c->lvl[k]);
	xfree(c->dirty);
	xfree(c->list);
	xfree(c->pending);
	xfree(c->bg_dirty);
	memset(c, 0, sizeof *c);
}

void cache_invalidate(CompCache *c, Rect r) {
	r = rect_isect(r, rect_make(0, 0, c->w, c->h));
	if (rect_is_empty(r)) return;
	comp_tile_cache_inval(c, r);
	for (int ty = tile_of(r.y0); ty <= tile_of(r.y1 - 1); ty++)
		for (int tx = tile_of(r.x0); tx <= tile_of(r.x1 - 1); tx++) {
			int idx = ty * c->tw + tx;
			c->dirty[idx] = 1;
			if (c->bg_dirty) c->bg_dirty[idx] = 1;
		}
}

void cache_invalidate_all(CompCache *c) {
	comp_tile_cache_inval_all(c);
	memset(c->dirty, 1, (size_t)c->tw * c->th);
	if (c->bg_dirty) memset(c->bg_dirty, 1, (size_t)c->tw * c->th);
}

void cache_count_visible(const CompCache *c, Rect r) {
	r = rect_isect(r, rect_make(0, 0, c->w, c->h));
	if (rect_is_empty(r)) return;
	int64_t hit = 0, miss = 0;
	for (int ty = tile_of(r.y0); ty <= tile_of(r.y1 - 1); ty++)
		for (int tx = tile_of(r.x0); tx <= tile_of(r.x1 - 1); tx++) {
			if (c->dirty[ty * c->tw + tx]) miss++;
			else hit++;
		}
	PC_COUNT(C_COMP_CACHE_HIT, hit);
	PC_COUNT(C_COMP_CACHE_MISS, miss);
}

bool cache_bg_pending(const CompCache *c) {
	if (!c->bg_dirty || c->dense_from <= 0) return false;
	for (int i = 0; i < c->tw * c->th; i++) if (c->bg_dirty[i]) return true;
	return false;
}

bool cache_step_bg(CompCache *c, const Document *d, int max_tiles) {
	if (!c->bg_dirty || !d || c->dense_from <= 0 || max_tiles <= 0) return false;
	int L = c->dense_from;
	int total = c->tw * c->th, n = 0;
	Rect vis = rect_isect(c->view_rect, rect_make(0, 0, c->w, c->h));
	if (!rect_is_empty(vis)) {
		int vx0 = tile_of(vis.x0), vx1 = tile_of(vis.x1 - 1);
		int vy0 = tile_of(vis.y0), vy1 = tile_of(vis.y1 - 1);
		for (int ty = vy0; ty <= vy1 && n < max_tiles; ty++)
			for (int tx = vx0; tx <= vx1 && n < max_tiles; tx++) {
				int idx = ty * c->tw + tx;
				if (c->bg_dirty[idx]) { c->list[n++] = idx; c->bg_dirty[idx] = 0; }
			}
	}
	for (int i = 0; i < total && n < max_tiles; i++) {
		if (c->bg_dirty[i]) { c->list[n++] = i; c->bg_dirty[i] = 0; }
	}
	if (!n) return false;
	Rect changed = { 0, 0, 0, 0 };
	for (int i = 0; i < n; i++) {
		int t = c->list[i], tx = t % c->tw, ty = t / c->tw;
		cache_compose_level_tile(c, d, tx, ty, L, NULL, 0);
		changed = rect_union(changed, tile_rect(tx, ty));
	}
	changed = rect_isect(changed, rect_make(0, 0, c->w, c->h));
	if (!rect_is_empty(changed)) cache_refresh_mips(c, L, changed);
	c->refined = rect_union(c->refined, changed);
	c->generation++;
	return true;
}

/* The mips below a level, rebuilt over what changed (moved from compose.c). */
static Rect mip_rect_at_level(Rect r, int L) {
	int m = (1 << L) - 1;
	return rect_make(r.x0 >> L, r.y0 >> L, (r.x1 + m) >> L, (r.y1 + m) >> L);
}

typedef struct { CompCache *c; int k; Rect r; } MipJob;

static void mip_rows(void *ctx, int i) {
	MipJob *j = ctx;
	CompCache *c = j->c;
	int k = j->k;
	int y = j->r.y0 + i;
	const uint8_t *src = c->lvl[k - 1];
	int sw = c->lw[k - 1], sh = c->lh[k - 1];
	uint8_t *o = c->lvl[k] + ((size_t)y * c->lw[k] + j->r.x0) * 4;
	int y0 = imin(2 * y, sh - 1), y1 = imin(2 * y + 1, sh - 1);
	for (int x = j->r.x0; x < j->r.x1; x++, o += 4) {
		int x0 = imin(2 * x, sw - 1), x1 = imin(2 * x + 1, sw - 1);
		const uint8_t *a = src + ((size_t)y0 * sw + x0) * 4, *b = src + ((size_t)y0 * sw + x1) * 4;
		const uint8_t *cc = src + ((size_t)y1 * sw + x0) * 4, *d = src + ((size_t)y1 * sw + x1) * 4;
		for (int ch = 0; ch < 4; ch++) o[ch] = (uint8_t)((a[ch] + b[ch] + cc[ch] + d[ch] + 2) >> 2);
	}
}

/* levels L+1 .. top-1 over what changed at level L */
static void refresh_mips_to(CompCache *c, int L, Rect changed, int top) {
	PC_ZONE_BEGIN_ID(mip, "compose.mip", CAT_CPU);
	Rect r = rect_isect(mip_rect_at_level(changed, L), rect_make(0, 0, c->lw[L], c->lh[L]));
	for (int k = L + 1; k < top && k < c->levels; k++) {
		r = rect_make(r.x0 >> 1, r.y0 >> 1, (r.x1 + 1) >> 1, (r.y1 + 1) >> 1);
		r = rect_isect(r, rect_make(0, 0, c->lw[k], c->lh[k]));
		if (rect_is_empty(r)) break;
		MipJob mj = { c, k, r };
		par_for(rect_h(r), mip_rows, &mj);
		PC_COUNT(C_MIP_TILES, ((int64_t)rect_w(r) * rect_h(r) + TILE_SIZE * TILE_SIZE - 1) / (TILE_SIZE * TILE_SIZE));
	}
	PC_ZONE_END_ID(mip);
}

void cache_refresh_mips(CompCache *c, int L, Rect changed) { refresh_mips_to(c, L, changed, c->levels); }

/* ---- progressive display (CPHOTO_PROGRESSIVE_COMPOSE, set by the canvas each frame) ----
 * Zoomed out, an edit composes its tiles at the level the canvas shows; pending[t] keeps that
 * level. cache_refine_step composes them again at full resolution a few at a time (app_tick), and
 * a pending tile that comes into view at a finer level is composed at once (pending_to_dirty). */

#define PROG_MAX_LEVEL 6 /* a 256 tile keeps 4x4 samples */
#define REFINE_BANDS 16  /* a tile is refined as 16 bands, so one tile spreads over the workers */

typedef struct {
	CompCache *c;
	const Document *d;
	int *list;
	int level; /* pyramid level the tiles are composed at (0 but in a preview) */
} ComposeJob;

static bool tile_in_view(const CompCache *c, int t) {
	Rect vis = rect_isect(c->view_rect, rect_make(0, 0, c->w, c->h));
	if (rect_is_empty(vis)) return true; /* no view (headless): all of it counts */
	return !rect_is_empty(rect_isect(tile_rect(t % c->tw, t / c->tw), vis));
}

static void pending_to_dirty(CompCache *c, int disp_L) {
	for (int t = 0; t < c->tw * c->th; t++)
		if (c->pending[t] > disp_L && tile_in_view(c, t)) c->dirty[t] = 1;
}

bool cache_refine_pending(const CompCache *c) {
	if (!c->pending) return false;
	for (int t = 0; t < c->tw * c->th; t++) if (c->pending[t]) return true;
	return false;
}

/* float straight RGBA of rect r (level 0) into lvl[0] as premultiplied RGBA8: the same rounding as
 * cache_compose_level_tile */
static void store_level0(CompCache *c, Rect r, const float *buf) {
	int w = rect_w(r);
	for (int y = r.y0; y < r.y1; y++) {
		uint8_t *o = c->lvl[0] + ((size_t)y * c->lw[0] + r.x0) * 4;
		const float *s = buf + (size_t)(y - r.y0) * w * 4;
		for (int x = 0; x < w; x++, o += 4, s += 4) {
			float a = fclamp(s[3], 0, 1);
			o[0] = (uint8_t)(fclamp(s[0], 0, 1) * a * 255.0f + 0.5f);
			o[1] = (uint8_t)(fclamp(s[1], 0, 1) * a * 255.0f + 0.5f);
			o[2] = (uint8_t)(fclamp(s[2], 0, 1) * a * 255.0f + 0.5f);
			o[3] = (uint8_t)(a * 255.0f + 0.5f);
		}
	}
}

static void refine_band(void *ctx, int i) {
	ComposeJob *j = ctx;
	CompCache *c = j->c;
	int t = j->list[i / REFINE_BANDS], b = i % REFINE_BANDS, bh = TILE_SIZE / REFINE_BANDS;
	Rect tr = rect_isect(tile_rect(t % c->tw, t / c->tw), rect_make(0, 0, c->w, c->h));
	Rect r = rect_isect(rect_make(tr.x0, tr.y0 + b * bh, tr.x1, tr.y0 + (b + 1) * bh), tr);
	if (rect_is_empty(r)) return;
	PC_ZONE_BEGIN("compose.refine", CAT_WORKER);
	float *buf = compose_scratch((size_t)rect_w(r) * rect_h(r) * 4);
	compose_region(j->d, r, buf);
	store_level0(c, r, buf);
	PC_ZONE_END();
}

/* Composes some pending tiles at full resolution, those in view first: as many as fit budget_ms by
 * the measured cost per tile (at least one). Returns false when there was nothing to do. */
bool cache_refine_step(CompCache *c, const Document *d, double budget_ms) {
	if (!c->pending || !d || c->bd || c->dense_from > 0 || !c->lvl[0]) return false;
	if (c->refine_ms <= 0.0f) c->refine_ms = 8.0f;
	int want = iclamp((int)(budget_ms / c->refine_ms), 1, 64), n = 0, total = c->tw * c->th;
	for (int pass = 0; pass < 2 && n < want; pass++)
		for (int t = 0; t < total && n < want; t++) {
			if (!c->pending[t] || c->dirty[t] || tile_in_view(c, t) != (pass == 0)) continue;
			c->list[n++] = t;
		}
	if (!n) return false;
	PC_ZONE_BEGIN("compose.refine_step", CAT_CPU);
	PC_ZONE_NOTE("%d tiles, %d layers", n, d->nlayers);
	uint64_t t0 = plat_ticks();
	ComposeJob job = { c, d, c->list, 0 };
	par_for(n * REFINE_BANDS, refine_band, &job);
	/* each tile's levels under the one it was previewed at follow level 0 now; that level and the
	 * ones above keep the preview until every pending tile is refined, then all change in one frame
	 * (refreshed tile by tile, the canvas showed a patchwork of preview and refined tiles) */
	for (int i = 0; i < n; i++) {
		int t = c->list[i];
		Rect tr = rect_isect(tile_rect(t % c->tw, t / c->tw), rect_make(0, 0, c->w, c->h));
		refresh_mips_to(c, 0, tr, c->pending[t]);
		c->pending[t] = 0;
		c->refine_area = rect_union(c->refine_area, tr);
	}
	PC_COUNT(C_TILES_COMPOSED, n);
	if (!cache_refine_pending(c)) {
		cache_refresh_mips(c, 0, c->refine_area);
		c->refined = rect_union(c->refined, c->refine_area);
		c->refine_area = rect_make(0, 0, 0, 0);
		c->generation++;
	}
	double ms = (double)(plat_ticks() - t0) * 1000.0 / (double)plat_tick_freq();
	c->refine_ms = (float)(c->refine_ms * 0.5 + ms / n * 0.5);
	PC_ZONE_END();
	return true;
}

/* Everything pending, now (readers that need level 0 exact). */
void cache_refine_all(CompCache *c, const Document *d) {
	while (cache_refine_step(c, d, 1e9)) {}
}

static void compose_tile(void *ctx, int i) {
	ComposeJob *j = ctx;
	CompCache *c = j->c;
	int t = j->list[i];
	cache_compose_level_tile(c, j->d, t % c->tw, t / c->tw, j->level, NULL, 0);
}

static Rect update_tiled_view(CompCache *c, const Document *d, int L) {
	Rect vis = rect_isect(c->view_rect, rect_make(0, 0, c->w, c->h));
	/* nothing on screen (no view yet, headless): compose nothing; a whole giant document at a fine
	 * level would only churn the LRU */
	if (rect_is_empty(vis)) return vis;
	Rect lr = rect_isect(mip_rect_at_level(vis, L), rect_make(0, 0, c->lw[L], c->lh[L]));
	if (rect_is_empty(lr)) return lr;
	int tx0 = tile_of(lr.x0), tx1 = tile_of(lr.x1 - 1);
	int ty0 = tile_of(lr.y0), ty1 = tile_of(lr.y1 - 1);
	Rect changed = { 0, 0, 0, 0 };
	for (int ty = ty0; ty <= ty1; ty++) {
		for (int tx = tx0; tx <= tx1; tx++) {
			if (!cache_tile_ptr(c, L, tx, ty)) {
				uint8_t *buf = comp_tile_cache_put(c, L, tx, ty);
				cache_compose_level_tile(c, d, tx, ty, L, buf, TILE_SIZE);
				changed = rect_union(changed, rect_make((tx * TILE_SIZE) << L, (ty * TILE_SIZE) << L,
					((tx + 1) * TILE_SIZE) << L, ((ty + 1) * TILE_SIZE) << L));
			}
		}
	}
	int vx0 = tile_of(vis.x0), vx1 = tile_of(vis.x1 - 1);
	int vy0 = tile_of(vis.y0), vy1 = tile_of(vis.y1 - 1);
	for (int ty = vy0; ty <= vy1; ty++)
		for (int tx = vx0; tx <= vx1; tx++)
			c->dirty[ty * c->tw + tx] = 0;
	if (!rect_is_empty(changed)) c->generation++;
	return rect_isect(changed, rect_make(0, 0, c->w, c->h));
}

Rect cache_update(CompCache *c, const Document *d) {
	/* tiles cache_refine_step / cache_step_bg recomposed since the last update: the canvas redraws
	 * only what this returns */
	Rect extra = c->refined;
	c->refined = rect_make(0, 0, 0, 0);
	int disp_L = iclamp(c->preview_level, 0, c->levels - 1);
	if (c->dense_from > 0 && disp_L < c->dense_from) return rect_union(update_tiled_view(c, d, disp_L), extra);
	bool prog = c->progressive && c->pending && c->dense_from == 0;
	if (prog) pending_to_dirty(c, disp_L);
	int count = 0;
	for (int i = 0; i < c->tw * c->th; i++) if (c->dirty[i]) count++;
	if (!count) return extra;
	PC_ZONE_BEGIN("compose.update", CAT_CPU);
	int *list = c->list;
	Rect changed = { 0, 0, 0, 0 };
	count = 0;
	for (int i = 0; i < c->tw * c->th; i++) {
		if (!c->dirty[i]) continue;
		list[count++] = i;
		c->dirty[i] = 0;
		changed = rect_union(changed, tile_rect(i % c->tw, i / c->tw));
	}
	int L = c->dense_from;
	if (c->bd && c->bd_layer > 0 && c->bd_layer < d->nlayers && d->layers[c->bd_layer].id == c->bd_id)
		L = imax(c->bd_level, c->dense_from);
	else if (c->dense_from > 0 && disp_L > c->dense_from)
		L = disp_L;
	/* zoomed out, the canvas shows level disp_L only: compose the tiles there (1/4^L of the work)
	 * and leave the full resolution to cache_refine_step */
	bool fast = prog && !c->bd && L == 0 && disp_L >= 1;
	if (fast) L = imin(disp_L, PROG_MAX_LEVEL);
	PC_ZONE_NOTE("%d dirty tiles at level %d, %d layers%s", count, L, d->nlayers,
		c->bd ? ", over a drag backdrop" : fast ? ", preview (refined later)" : "");
	ComposeJob job = { c, d, list, L };
	par_for(count, compose_tile, &job);
	if (prog && !c->bd)
		for (int i = 0; i < count; i++) c->pending[list[i]] = (uint8_t)L; /* 0: exact */
	changed = rect_isect(changed, rect_make(0, 0, c->w, c->h));
	cache_refresh_mips(c, L, changed);
	c->generation++;
	PC_ZONE_END();
	return rect_union(changed, extra);
}
