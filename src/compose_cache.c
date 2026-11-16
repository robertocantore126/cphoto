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
	if (dense_from > 0) c->bg_dirty = pc_calloc((size_t)c->tw * c->th, 1, MEM_CACHE);
	cache_invalidate_all(c);
}

void cache_free(CompCache *c) {
	cache_backdrop_end(c);
	comp_tile_cache_free(c);
	for (int k = 0; k < c->levels; k++) xfree(c->lvl[k]);
	xfree(c->dirty);
	xfree(c->list);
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

void cache_refresh_mips(CompCache *c, int L, Rect changed) {
	PC_ZONE_BEGIN_ID(mip, "compose.mip", CAT_CPU);
	Rect r = rect_isect(mip_rect_at_level(changed, L), rect_make(0, 0, c->lw[L], c->lh[L]));
	for (int k = L + 1; k < c->levels; k++) {
		r = rect_make(r.x0 >> 1, r.y0 >> 1, (r.x1 + 1) >> 1, (r.y1 + 1) >> 1);
		r = rect_isect(r, rect_make(0, 0, c->lw[k], c->lh[k]));
		if (rect_is_empty(r)) break;
		MipJob mj = { c, k, r };
		par_for(rect_h(r), mip_rows, &mj);
		PC_COUNT(C_MIP_TILES, ((int64_t)rect_w(r) * rect_h(r) + TILE_SIZE * TILE_SIZE - 1) / (TILE_SIZE * TILE_SIZE));
	}
	PC_ZONE_END_ID(mip);
}
