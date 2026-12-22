#define PC_MEM_TAG MEM_CACHE
#include "compose.h"
#include "trace/trace.h"
#include <math.h>
#include <string.h>

void tree_pack_premul_u16(uint16_t *dst, const float *src, size_t n) {
	for (size_t i = 0; i < n; i++) {
		const float *s = src + i * 4;
		uint16_t *d = dst + i * 4;
		float a = fclamp(s[3], 0.0f, 1.0f);
		float a65 = a * 65535.0f;
		d[0] = (uint16_t)(fclamp(s[0], 0.0f, 1.0f) * a65 + 0.5f);
		d[1] = (uint16_t)(fclamp(s[1], 0.0f, 1.0f) * a65 + 0.5f);
		d[2] = (uint16_t)(fclamp(s[2], 0.0f, 1.0f) * a65 + 0.5f);
		d[3] = (uint16_t)(a65 + 0.5f);
	}
}

void tree_unpack_premul_u16(float *dst, const uint16_t *src, size_t n) {
	const float inv65 = 1.0f / 65535.0f;
	for (size_t i = 0; i < n; i++) {
		const uint16_t *s = src + i * 4;
		float *d = dst + i * 4;
		uint16_t au = s[3];
		if (au == 0) {
			d[0] = d[1] = d[2] = d[3] = 0.0f;
		} else {
			float inv_a = 1.0f / (float)au;
			d[0] = fclamp((float)s[0] * inv_a, 0.0f, 1.0f);
			d[1] = fclamp((float)s[1] * inv_a, 0.0f, 1.0f);
			d[2] = fclamp((float)s[2] * inv_a, 0.0f, 1.0f);
			d[3] = (float)au * inv65;
		}
	}
}

static uint64_t hash_key(uint64_t node_id, int tx, int ty, int level, uint8_t kind) {
	uint64_t h = node_id ^ 0x9E3779B97F4A7C15ULL;
	h = (h ^ (uint64_t)(uint32_t)tx) * 0xBF58476D1CE4E5B9ULL;
	h = (h ^ (uint64_t)(uint32_t)ty) * 0x94D049BB133111EBULL;
	h = (h ^ ((uint64_t)(uint8_t)level | ((uint64_t)kind << 8))) * 0x9E3779B97F4A7C15ULL;
	return h ^ (h >> 30);
}

static void lru_unlink(TreeCache *tc, TreeTile *t) {
	if (t->lru_prev) t->lru_prev->lru_next = t->lru_next;
	else tc->lru_head = t->lru_next;
	if (t->lru_next) t->lru_next->lru_prev = t->lru_prev;
	else tc->lru_tail = t->lru_prev;
	t->lru_prev = t->lru_next = NULL;
}

static void lru_push_front(TreeCache *tc, TreeTile *t) {
	t->lru_prev = NULL;
	t->lru_next = tc->lru_head;
	if (tc->lru_head) tc->lru_head->lru_prev = t;
	else tc->lru_tail = t;
	tc->lru_head = t;
}

void tree_tile_release(TreeTile *t) {
	if (!t || plat_dec(&t->refs) > 0) return;
	xfree(t->px);
	xfree(t);
}

static size_t tile_bytes(const TreeTile *t) {
	size_t px_bytes = t->cap_bytes > 0 ? t->cap_bytes : (size_t)t->w * (size_t)t->h * 4 * sizeof(uint16_t);
	return px_bytes + sizeof(TreeTile);
}

static void rehash(TreeCache *tc, int new_cap) {
	TreeTile **ns = xcalloc((size_t)new_cap, sizeof(TreeTile *));
	int mask = new_cap - 1;
	for (int i = 0; i < tc->cap; i++) {
		TreeTile *t = tc->slots[i];
		if (!t || t == (TreeTile *)(uintptr_t)1) continue;
		int idx = (int)(hash_key(t->node_id, t->tx, t->ty, t->level, t->kind) & (uint64_t)mask);
		while (ns[idx]) idx = (idx + 1) & mask;
		ns[idx] = t;
	}
	xfree(tc->slots);
	tc->slots = ns;
	tc->cap = new_cap;
	tc->tombstones = 0;
}

static int find_slot(const TreeCache *tc, uint64_t node_id, int tx, int ty, int level, uint8_t kind, int *first_tomb) {
	int mask = tc->cap - 1;
	int idx = (int)(hash_key(node_id, tx, ty, level, kind) & (uint64_t)mask);
	int tomb = -1;
	for (;;) {
		TreeTile *t = tc->slots[idx];
		if (!t) {
			if (first_tomb) *first_tomb = tomb >= 0 ? tomb : idx;
			return -1;
		}
		if (t == (TreeTile *)(uintptr_t)1) {
			if (tomb < 0) tomb = idx;
		} else if (t->node_id == node_id && t->tx == tx && t->ty == ty && t->level == level && t->kind == kind) {
			return idx;
		}
		idx = (idx + 1) & mask;
	}
}

static void evict_one(TreeCache *tc, TreeTile *t) {
	int idx = find_slot(tc, t->node_id, t->tx, t->ty, t->level, t->kind, NULL);
	if (idx >= 0) {
		tc->slots[idx] = (TreeTile *)(uintptr_t)1;
		tc->count--;
		tc->tombstones++;
	}
	lru_unlink(tc, t);
	size_t tb = tile_bytes(t);
	tc->bytes -= tb;
	spill_account_external(-(int64_t)tb);
	uint8_t kind = t->kind;
	if (plat_dec(&t->refs) <= 0) {
		if (tc->free_count < 64) {
			t->lru_next = tc->free_head;
			tc->free_head = t;
			tc->free_count++;
		} else {
			xfree(t->px);
			xfree(t);
		}
	}
	plat_inc(&tc->evictions);
	CounterId ec = kind == TREE_TILE_BELOW ? C_TREE_EVICT_BELOW
		: kind == TREE_TILE_ABOVE ? C_TREE_EVICT_ABOVE
		: kind == TREE_TILE_CHUNK ? C_TREE_EVICT_CHUNK : C_TREE_EVICT_FULL;
	PC_COUNT(ec, 1);
	trace_gauge(G_TREE_CACHE_BYTES, (double)tc->bytes);
}

static TreeTile *tree_cache_pick_victim(TreeCache *tc, const TreeTile *exclude) {
	TreeTile *best = NULL; size_t best_b = 1; uint64_t best_c = UINT64_MAX;
	bool protect_chunks = !CPHOTO_SW(CPHOTO_TREE_NO_CHUNK_FLOOR);
	for (int pass = 0; pass < (protect_chunks ? 2 : 1); pass++) {
		int seen = 0;
		for (TreeTile *t = tc->lru_tail; t && seen < 64; t = t->lru_prev) {
			if (t == exclude) continue;
			if (protect_chunks && pass == 0 && t->kind == TREE_TILE_CHUNK) continue;
			seen++;
			size_t tb = tile_bytes(t); uint64_t c = (uint64_t)t->cost_us;
			if (!best || c * best_b < best_c * tb) { best = t; best_c = c; best_b = tb; if (c == 0) break; }
		}
		if (best) break;
	}
	return best;
}

/* What the cache may hold now: its own cap, but no more than the tile budget leaves over (less a
 * tenth, so the cache alone never wakes the evictor), and never under TREE_CACHE_FLOOR. A document
 * whose tiles fill the budget keeps a small cache instead of a large one the evictor throws away
 * (the 4K x 4096 stress doc: 970 -> 233 MB in one 291 ms sweep, tiles never spilled). */
static size_t g_tree_floor = 64ULL << 20;
#define TREE_CACHE_FLOOR g_tree_floor
void tree_cache_set_floor(size_t bytes) { g_tree_floor = bytes; }
size_t tree_cache_limit(const TreeCache *tc) {
	if (!CPHOTO_SW(CPHOTO_TREE_FIT_BUDGET)) return tc->budget;
	int64_t b = spill_active_budget();
	if (b <= 0) return tc->budget;
	int64_t allowed = (int64_t)tc->bytes + spill_room() - b / 10;
	if (allowed < (int64_t)TREE_CACHE_FLOOR) allowed = (int64_t)TREE_CACHE_FLOOR;
	return (size_t)allowed < tc->budget ? (size_t)allowed : tc->budget;
}

/* The spill evictor's call: frees up to need_bytes in batches of 16, dropping the lock between
 * batches (the UI thread composes through this cache), and stops at TREE_CACHE_FLOOR: past it the
 * tiles go to disk instead of the checkpoints that make every edit cheap. */
static int64_t tree_cache_spill_cb(int64_t need_bytes, void *ctx) {
	TreeCache *tc = (TreeCache *)ctx;
	if (!tc || !tc->slots || need_bytes <= 0) return 0;
	bool bounded = CPHOTO_SW(CPHOTO_TREE_FIT_BUDGET);
	int64_t freed = 0;
	for (;;) {
		int n = 0;
		plat_rw_exclusive(&tc->lock);
		bool keep_floor = bounded || !CPHOTO_SW(CPHOTO_TREE_NO_CHUNK_FLOOR);
		while (freed < need_bytes && (!bounded || n < 16) && (!keep_floor || tc->bytes > TREE_CACHE_FLOOR)) {
			TreeTile *v = tree_cache_pick_victim(tc, NULL);
			if (!v) break;
			size_t tb = tile_bytes(v); evict_one(tc, v); freed += (int64_t)tb; n++;
		}
		plat_rw_exclusive_done(&tc->lock);
		if (!n || freed >= need_bytes || !bounded) break;
	}
	return freed;
}

size_t tree_cache_default_budget(void) {
	SpillStats ss; spill_stats(&ss);
	if (ss.budget <= 0) return COMP_TREE_CACHE_MAX_BYTES;
	size_t q = (size_t)(ss.budget / 4), cap = (size_t)(2ULL << 30);
	if (q > cap) q = cap;
	return q < (64ULL << 20) ? (64ULL << 20) : q;
}

void tree_cache_init(TreeCache *tc, size_t budget_bytes) {
	memset(tc, 0, sizeof *tc);
	tc->cap = 256;
	tc->slots = xcalloc((size_t)tc->cap, sizeof(TreeTile *));
	tc->budget = budget_bytes > 0 ? budget_bytes : COMP_TREE_CACHE_MAX_BYTES;
	spill_register_evictor(tree_cache_spill_cb, tc);
}

void tree_cache_free(TreeCache *tc) {
	if (!tc) return;
	spill_unregister_evictor(tree_cache_spill_cb, tc);
	tree_cache_inval_all(tc);
	plat_rw_exclusive(&tc->lock);
	TreeTile *f = tc->free_head; tc->free_head = NULL; tc->free_count = 0;
	while (f) { TreeTile *next = f->lru_next; xfree(f->px); xfree(f); f = next; }
	plat_rw_exclusive_done(&tc->lock);
	xfree(tc->slots); tc->slots = NULL; tc->cap = 0;
}

void tree_cache_reserve(TreeCache *tc, int count, size_t tile_px_bytes) {
	if (!tc || count <= 0 || tile_px_bytes == 0) return;
	if (tile_px_bytes < 256) tile_px_bytes = 256;
	plat_rw_exclusive(&tc->lock);
	int have = 0;
	for (TreeTile *f = tc->free_head; f; f = f->lru_next)
		if (f->cap_bytes >= tile_px_bytes) have++;
	while (have < count) {
		TreeTile *t = xcalloc(1, sizeof *t);
		t->cap_bytes = tile_px_bytes;
		t->px = pc_alloc(tile_px_bytes, MEM_CACHE);
		t->lru_next = tc->free_head;
		tc->free_head = t;
		tc->free_count++;
		have++;
	}
	plat_rw_exclusive_done(&tc->lock);
}

void tree_cache_inval_all(TreeCache *tc) {
	if (!tc || !tc->slots) return;
	plat_rw_exclusive(&tc->lock);
	for (int i = 0; i < tc->cap; i++) {
		TreeTile *t = tc->slots[i];
		if (t && t != (TreeTile *)(uintptr_t)1) tree_tile_release(t);
		tc->slots[i] = NULL;
	}
	tc->count = 0; tc->tombstones = 0;
	if (tc->bytes > 0) spill_account_external(-(int64_t)tc->bytes);
	tc->bytes = 0; tc->lru_head = tc->lru_tail = NULL;
	trace_gauge(G_TREE_CACHE_BYTES, 0.0);
	plat_rw_exclusive_done(&tc->lock);
}

void tree_cache_inval_node_rect(TreeCache *tc, uint64_t node_id, Rect r) {
	if (!tc || !tc->slots || tc->count == 0 || rect_is_empty(r)) return;
	int tx0 = tile_of(r.x0), tx1 = tile_of(r.x1 - 1);
	int ty0 = tile_of(r.y0), ty1 = tile_of(r.y1 - 1);
	plat_rw_exclusive(&tc->lock);
	TreeTile *t = tc->lru_head;
	while (t) {
		TreeTile *next = t->lru_next;
		if (t->node_id == node_id) {
			if (t->tx >= tx0 && t->tx <= tx1 && t->ty >= ty0 && t->ty <= ty1)
				evict_one(tc, t);
		}
		t = next;
	}
	plat_rw_exclusive_done(&tc->lock);
}

void tree_cache_inval_node_rect_kind(TreeCache *tc, uint64_t node_id, Rect r, uint8_t kind) {
	if (!tc || !tc->slots || tc->count == 0 || rect_is_empty(r)) return;
	int tx0 = tile_of(r.x0), tx1 = tile_of(r.x1 - 1);
	int ty0 = tile_of(r.y0), ty1 = tile_of(r.y1 - 1);
	plat_rw_exclusive(&tc->lock);
	TreeTile *t = tc->lru_head;
	while (t) {
		TreeTile *next = t->lru_next;
		if (t->node_id == node_id && t->kind == kind) {
			if (t->tx >= tx0 && t->tx <= tx1 && t->ty >= ty0 && t->ty <= ty1)
				evict_one(tc, t);
		}
		t = next;
	}
	plat_rw_exclusive_done(&tc->lock);
}

void tree_cache_inval_rect(TreeCache *tc, Rect r, uint8_t kind) {
	if (!tc || !tc->slots || tc->count == 0 || rect_is_empty(r)) return;
	int tx0 = tile_of(r.x0), tx1 = tile_of(r.x1 - 1);
	int ty0 = tile_of(r.y0), ty1 = tile_of(r.y1 - 1);
	plat_rw_exclusive(&tc->lock);
	TreeTile *t = tc->lru_head;
	while (t) {
		TreeTile *next = t->lru_next;
		if (t->kind == kind) {
			if (t->tx >= tx0 && t->tx <= tx1 && t->ty >= ty0 && t->ty <= ty1)
				evict_one(tc, t);
		}
		t = next;
	}
	plat_rw_exclusive_done(&tc->lock);
}

void tree_cache_inval_kind(TreeCache *tc, uint8_t kind) {
	if (!tc || !tc->slots || tc->count == 0) return;
	plat_rw_exclusive(&tc->lock);
	TreeTile *t = tc->lru_head;
	while (t) {
		TreeTile *next = t->lru_next;
		if (t->kind == kind) evict_one(tc, t);
		t = next;
	}
	plat_rw_exclusive_done(&tc->lock);
}

void tree_cache_inval_node_kind(TreeCache *tc, uint64_t node_id, uint8_t kind) {
	if (!tc || !tc->slots || tc->count == 0) return;
	plat_rw_exclusive(&tc->lock);
	TreeTile *t = tc->lru_head;
	while (t) {
		TreeTile *next = t->lru_next;
		if (t->node_id == node_id && t->kind == kind) evict_one(tc, t);
		t = next;
	}
	plat_rw_exclusive_done(&tc->lock);
}

void tree_cache_inval_chunks_above(TreeCache *tc, int ri, Rect r) {
	if (!tc || !tc->slots || tc->count == 0 || rect_is_empty(r)) return;
	int tx0 = tile_of(r.x0), tx1 = tile_of(r.x1 - 1);
	int ty0 = tile_of(r.y0), ty1 = tile_of(r.y1 - 1);
	plat_rw_exclusive(&tc->lock);
	TreeTile *t = tc->lru_head;
	while (t) {
		TreeTile *next = t->lru_next;
		if (t->kind == TREE_TILE_CHUNK && (int)(t->node_id & 0xFFFFFFFFULL) > ri &&
			t->tx >= tx0 && t->tx <= tx1 && t->ty >= ty0 && t->ty <= ty1)
			evict_one(tc, t);
		t = next;
	}
	plat_rw_exclusive_done(&tc->lock);
}

TreeTile *tree_cache_get(TreeCache *tc, uint64_t node_id, int tx, int ty, int level, uint8_t kind) {
	if (!tc || !tc->slots) return NULL;
	plat_rw_shared(&tc->lock);
	int idx = find_slot(tc, node_id, tx, ty, level, kind, NULL);
	if (idx < 0) {
		plat_rw_shared_done(&tc->lock);
		plat_inc(&tc->misses);
		return NULL;
	}
	TreeTile *t = tc->slots[idx];
	plat_inc(&t->refs);
	plat_inc(&tc->hits);
	if (kind == TREE_TILE_BELOW) plat_inc(&tc->below_hits);
	else if (kind == TREE_TILE_ABOVE) plat_inc(&tc->above_hits);
	else if (kind == TREE_TILE_CHUNK) plat_inc(&tc->chunk_hits);
	plat_rw_shared_done(&tc->lock);
	return t;
}

void tree_cache_put_cost(TreeCache *tc, uint64_t node_id, int tx, int ty, int level, uint8_t kind,
	int w, int h, const float *straight_rgba, uint32_t cost_us, uint32_t nlayers) {
	if (!tc || !tc->slots || w <= 0 || h <= 0) return;
	size_t npix = (size_t)w * (size_t)h;
	size_t need = npix * 4 * sizeof(uint16_t);

	plat_rw_exclusive(&tc->lock);
	TreeTile *nt = NULL, *prev = NULL;
	for (TreeTile *f = tc->free_head; f; prev = f, f = f->lru_next) {
		if (f->cap_bytes >= need) {
			if (prev) prev->lru_next = f->lru_next;
			else tc->free_head = f->lru_next;
			tc->free_count--;
			nt = f;
			break;
		}
	}
	plat_rw_exclusive_done(&tc->lock);

	if (!nt) {
		nt = xcalloc(1, sizeof *nt);
		nt->cap_bytes = need;
		nt->px = pc_alloc(need, MEM_CACHE);
	}
	nt->node_id = node_id; nt->tx = tx; nt->ty = ty;
	nt->level = (uint8_t)level; nt->kind = kind;
	nt->w = (uint16_t)w; nt->h = (uint16_t)h;
	nt->cost_us = cost_us; nt->nlayers = nlayers;
	nt->refs = 1; nt->lru_prev = nt->lru_next = NULL;
	tree_pack_premul_u16(nt->px, straight_rgba, npix);

	plat_rw_exclusive(&tc->lock);
	int ins = -1;
	int idx = find_slot(tc, node_id, tx, ty, level, kind, &ins);
	if (idx >= 0) {
		evict_one(tc, tc->slots[idx]);
		idx = find_slot(tc, node_id, tx, ty, level, kind, &ins);
	}
	if ((tc->count + tc->tombstones) * 2 >= tc->cap) {
		int new_cap = (tc->count * 4 < tc->cap) ? tc->cap : tc->cap * 2;
		rehash(tc, new_cap);
		find_slot(tc, node_id, tx, ty, level, kind, &ins);
	}
	if (tc->slots[ins] == (TreeTile *)(uintptr_t)1) tc->tombstones--;
	nt->stamp = ++tc->clock;
	tc->slots[ins] = nt; tc->count++;
	size_t tb = tile_bytes(nt);
	tc->bytes += tb;
	spill_account_external((int64_t)tb);
	lru_push_front(tc, nt);
	size_t limit = tree_cache_limit(tc);
	while (tc->bytes > limit) {
		TreeTile *v = tree_cache_pick_victim(tc, nt);
		if (!v) break;
		evict_one(tc, v);
	}
	trace_gauge(G_TREE_CACHE_BYTES, (double)tc->bytes);
	plat_rw_exclusive_done(&tc->lock);
}

void tree_cache_put(TreeCache *tc, uint64_t node_id, int tx, int ty, int level, uint8_t kind,
	int w, int h, const float *straight_rgba) {
	tree_cache_put_cost(tc, node_id, tx, ty, level, kind, w, h, straight_rgba, 0, 0);
}

#define COMP_LRU_CAP 512
#define COMP_HASH_CAP 1024

typedef struct {
	uint64_t key;
	uint64_t stamp;
	uint8_t *rgba;
	uint32_t cost;
	int pins;
	bool valid;
	bool stale; /* what it shows has changed: still the best picture there until it is composed again */
} CompTile;

typedef struct {
	PlatRw lock;
	CompTile pool[COMP_LRU_CAP];
	int16_t slots[COMP_HASH_CAP];
	int used;
	uint64_t clock;
} CompTileCache;

static inline uint64_t tile_key(int level, int tx, int ty) {
	return ((uint64_t)(uint32_t)level << 48) | ((uint64_t)(uint32_t)ty << 24) | (uint64_t)(uint32_t)tx;
}

static inline uint32_t comp_hash_key(uint64_t k) {
	k ^= k >> 33;
	k *= 0xff51afd7ed558ccdULL;
	k ^= k >> 33;
	k *= 0xc4ceb9fe1a85ec53ULL;
	return (uint32_t)(k ^ (k >> 33));
}

size_t cache_budget_bytes(void) {
	return (size_t)COMP_CACHE_MAX_BYTES;
}

static int tc_find_slot(const CompTileCache *tc, uint64_t key);
static void tc_hash_remove(CompTileCache *tc, uint64_t key);

static int64_t comp_tile_spill_cb(int64_t need_bytes, void *ctx) {
	CompTileCache *tc = (CompTileCache *)ctx;
	if (!tc || need_bytes <= 0) return 0;
	int64_t freed = 0;
	size_t tile_bytes = (size_t)TILE_SIZE * TILE_SIZE * 4;
	plat_rw_exclusive(&tc->lock);
	while (freed < need_bytes) {
		int victim = -1;
		uint64_t best_score = UINT64_MAX;
		for (int i = 0; i < tc->used; i++) {
			if (!tc->pool[i].rgba || tc->pool[i].pins > 0) continue;
			uint64_t score = tc->pool[i].valid && !tc->pool[i].stale ? (tc->pool[i].stamp + (uint64_t)tc->pool[i].cost * 32ULL) : 0ULL;
			if (score < best_score) { best_score = score; victim = i; }
		}
		if (victim < 0) break;
		if (tc->pool[victim].valid) tc_hash_remove(tc, tc->pool[victim].key);
		xfree(tc->pool[victim].rgba);
		tc->pool[victim].rgba = NULL;
		tc->pool[victim].valid = false;
		spill_account_external(-(int64_t)tile_bytes);
		freed += (int64_t)tile_bytes;
	}
	plat_rw_exclusive_done(&tc->lock);
	return freed;
}

static CompTileCache *ensure_tc(CompCache *c) {
	CompTileCache *tc = c->tile_cache;
	if (tc) return tc;
	tc = pc_calloc(1, sizeof *tc, MEM_CACHE);
	for (int i = 0; i < COMP_HASH_CAP; i++) tc->slots[i] = -1;
	spill_register_evictor(comp_tile_spill_cb, tc);
	c->tile_cache = tc;
	return tc;
}

void comp_tile_cache_free(CompCache *c) {
	CompTileCache *tc = c->tile_cache;
	if (!tc) return;
	spill_unregister_evictor(comp_tile_spill_cb, tc);
	size_t tile_bytes = (size_t)TILE_SIZE * TILE_SIZE * 4;
	for (int i = 0; i < tc->used; i++) {
		if (tc->pool[i].rgba) {
			xfree(tc->pool[i].rgba);
			spill_account_external(-(int64_t)tile_bytes);
		}
	}
	xfree(tc);
	c->tile_cache = NULL;
}

void comp_tile_cache_inval_all(CompCache *c) {
	CompTileCache *tc = c->tile_cache;
	if (!tc) return;
	plat_rw_exclusive(&tc->lock);
	for (int i = 0; i < tc->used; i++) tc->pool[i].stale = true;
	plat_rw_exclusive_done(&tc->lock);
}

void comp_tile_cache_inval(CompCache *c, Rect r) {
	CompTileCache *tc = c->tile_cache;
	if (!tc) return;
	plat_rw_exclusive(&tc->lock);
	for (int i = 0; i < tc->used; i++) {
		if (!tc->pool[i].valid) continue;
		uint64_t k = tc->pool[i].key;
		int L = (int)(k >> 48);
		int ty = (int)((k >> 24) & 0xFFFFFFu);
		int tx = (int)(k & 0xFFFFFFu);
		int x0 = (tx * TILE_SIZE) << L, y0 = (ty * TILE_SIZE) << L;
		int x1 = ((tx + 1) * TILE_SIZE) << L, y1 = ((ty + 1) * TILE_SIZE) << L;
		if (!rect_is_empty(rect_isect(r, rect_make(x0, y0, x1, y1)))) tc->pool[i].stale = true;
	}
	plat_rw_exclusive_done(&tc->lock);
}

static int tc_find_slot(const CompTileCache *tc, uint64_t key) {
	uint32_t m = COMP_HASH_CAP - 1;
	for (uint32_t s = comp_hash_key(key) & m;; s = (s + 1) & m) {
		int idx = tc->slots[s];
		if (idx < 0) return -1;
		if (tc->pool[idx].key == key) return idx;
	}
}

static void tc_hash_remove(CompTileCache *tc, uint64_t key) {
	uint32_t m = COMP_HASH_CAP - 1, i = comp_hash_key(key) & m;
	for (;; i = (i + 1) & m) {
		if (tc->slots[i] < 0) return;
		if (tc->pool[tc->slots[i]].key == key) break;
	}
	for (uint32_t j = i;;) {
		j = (j + 1) & m;
		if (tc->slots[j] < 0) break;
		uint32_t home = comp_hash_key(tc->pool[tc->slots[j]].key) & m;
		bool stays = i <= j ? (home > i && home <= j) : (home > i || home <= j);
		if (stays) continue;
		tc->slots[i] = tc->slots[j];
		i = j;
	}
	tc->slots[i] = -1;
}

static void tc_hash_insert(CompTileCache *tc, uint64_t key, int idx) {
	uint32_t m = COMP_HASH_CAP - 1;
	for (uint32_t s = comp_hash_key(key) & m;; s = (s + 1) & m) {
		if (tc->slots[s] < 0) { tc->slots[s] = (int16_t)idx; return; }
	}
}

uint8_t *comp_tile_cache_put_pin(CompCache *c, int level, int tx, int ty, int *slot_out) {
	CompTileCache *tc = ensure_tc(c);
	uint64_t key = tile_key(level, tx, ty);
	size_t tile_bytes = (size_t)TILE_SIZE * TILE_SIZE * 4;
	plat_rw_exclusive(&tc->lock);
	int idx = tc_find_slot(tc, key);
	if (idx >= 0) {
		if (!tc->pool[idx].rgba) {
			tc->pool[idx].rgba = pc_alloc(tile_bytes, MEM_CACHE);
			spill_account_external((int64_t)tile_bytes);
		}
		tc->pool[idx].stamp = ++tc->clock;
		tc->pool[idx].cost = level == 0 ? 4u : 1u;
		tc->pool[idx].valid = true; tc->pool[idx].stale = false;
		tc->pool[idx].pins++;
		if (slot_out) *slot_out = idx;
		uint8_t *rgba = tc->pool[idx].rgba;
		plat_rw_exclusive_done(&tc->lock);
		return rgba;
	}
	idx = -1;
	for (int i = 0; i < tc->used; i++) {
		if (!tc->pool[i].rgba && tc->pool[i].pins == 0) { idx = i; break; }
	}
	if (idx >= 0) {
		if (tc->pool[idx].valid) {
			tc_hash_remove(tc, tc->pool[idx].key);
			tc->pool[idx].valid = false;
		}
		tc->pool[idx].rgba = pc_alloc(tile_bytes, MEM_CACHE);
		spill_account_external((int64_t)tile_bytes);
	} else if (tc->used < COMP_LRU_CAP) {
		idx = tc->used++;
		tc->pool[idx].rgba = pc_alloc(tile_bytes, MEM_CACHE);
		spill_account_external((int64_t)tile_bytes);
	} else {
		idx = -1;
		uint64_t best_score = UINT64_MAX;
		for (int i = 0; i < COMP_LRU_CAP; i++) {
			if (tc->pool[i].pins > 0) continue;
			if (!tc->pool[i].valid) { idx = i; break; }
			uint64_t score = tc->pool[i].stale ? tc->pool[i].stamp / 2 : tc->pool[i].stamp + (uint64_t)tc->pool[i].cost * 32ULL;
			if (score < best_score) { best_score = score; idx = i; }
		}
		if (idx < 0) {
			plat_rw_exclusive_done(&tc->lock);
			if (slot_out) *slot_out = -1;
			return NULL;
		}
		if (tc->pool[idx].valid) tc_hash_remove(tc, tc->pool[idx].key);
		if (!tc->pool[idx].rgba) {
			tc->pool[idx].rgba = pc_alloc(tile_bytes, MEM_CACHE);
			spill_account_external((int64_t)tile_bytes);
		}
	}
	tc->pool[idx].key = key;
	tc->pool[idx].stamp = ++tc->clock;
	tc->pool[idx].cost = level == 0 ? 4u : 1u;
	tc->pool[idx].valid = true; tc->pool[idx].stale = false;
	tc->pool[idx].pins++;
	tc_hash_insert(tc, key, idx);
	if (slot_out) *slot_out = idx;
	uint8_t *rgba = tc->pool[idx].rgba;
	plat_rw_exclusive_done(&tc->lock);
	return rgba;
}

void comp_tile_cache_unpin(CompCache *c, int slot) {
	CompTileCache *tc = c ? (CompTileCache *)c->tile_cache : NULL;
	if (!tc || slot < 0 || slot >= COMP_LRU_CAP) return;
	plat_rw_exclusive(&tc->lock);
	if (tc->pool[slot].pins > 0) tc->pool[slot].pins--;
	plat_rw_exclusive_done(&tc->lock);
}

bool cache_has_tile(const CompCache *c, int level, int tx, int ty) {
	CompTileCache *tc = (CompTileCache *)c->tile_cache;
	if (!tc) return false;
	plat_rw_shared(&tc->lock);
	int idx = tc_find_slot(tc, tile_key(level, tx, ty));
	bool ok = (idx >= 0 && tc->pool[idx].valid && !tc->pool[idx].stale && tc->pool[idx].rgba != NULL);
	plat_rw_shared_done(&tc->lock);
	return ok;
}

void cache_px_copy(const CompCache *c, int level, int x, int y, uint8_t out[4]) {
	memset(out, 0, 4);
	if (!c || level < 0 || level >= c->levels) return;
	if (x < 0 || y < 0 || x >= c->lw[level] || y >= c->lh[level]) return;
	if (c->lvl[level]) {
		memcpy(out, c->lvl[level] + ((size_t)y * c->lw[level] + x) * 4, 4);
		return;
	}
	CompTileCache *tc = (CompTileCache *)c->tile_cache;
	if (!tc) return;
	plat_rw_shared(&tc->lock);
	int idx = tc_find_slot(tc, tile_key(level, x >> 8, y >> 8));
	if (idx >= 0 && tc->pool[idx].valid && tc->pool[idx].rgba) {
		const uint8_t *p = tc->pool[idx].rgba + ((((size_t)y & 255) << 8) | ((size_t)x & 255)) * 4;
		memcpy(out, p, 4);
	}
	plat_rw_shared_done(&tc->lock);
}

/* compose.h edit_anc: the groups the edit of raw_lo..raw_hi changes, their tiles dropped now */
void cache_edit_mark_groups(CompCache *c, const Document *d, int raw_lo, int raw_hi) {
	c->edit_raw_lo = raw_lo;
	c->edit_raw_hi = raw_hi;
	c->edit_nanc = 0;
	for (int i = raw_lo; i <= raw_hi && i < d->nlayers; i++)
		if (d->layers[i]->kind == LAYER_GROUP) tree_cache_inval_node_kind(&c->tree, d->layers[i]->id, TREE_TILE_FULL);
	int ends[2] = { raw_lo, raw_hi };
	for (int e = 0; e < 2; e++) {
		uint64_t pid = d->layers[ends[e]]->parent_id;
		for (int guard = 0; pid != 0 && guard < 32; guard++) {
			bool have = false;
			for (int k = 0; k < c->edit_nanc; k++) have |= c->edit_anc[k] == pid;
			if (!have && c->edit_nanc < 64) {
				c->edit_anc[c->edit_nanc++] = pid;
				tree_cache_inval_node_kind(&c->tree, pid, TREE_TILE_FULL);
			}
			int p = doc_find_layer_by_id(d, pid);
			if (p < 0) break;
			pid = d->layers[p]->parent_id;
		}
	}
}

/* What layers lo..hi cover: a drag's first frame composes under all of it. */
Rect cache_edit_area(const Document *d, int lo, int hi) {
	Rect area = rect_make(0, 0, 0, 0);
	for (int i = lo; i <= hi && i < d->nlayers; i++) {
		const Layer *l = d->layers[i];
		if (l->kind == LAYER_GROUP) continue;
		bool everywhere = l->kind == LAYER_ADJUSTMENT || l->kind == LAYER_FILL || l->pixels.def[3] > 0.0f;
		area = rect_union(area, everywhere ? rect_make(0, 0, d->w, d->h) : layer_tile_bounds(l));
	}
	return area;
}

/* Black on Multiply, what a drop shadow starts as, and white on Screen come out as on Normal, whatever is below. */
static bool planes_normal(const FxPlane *p, int n) {
	for (int i = 0; i < n; i++) {
		const float *c = p[i].solid_rgb;
		bool black = p[i].is_solid && c[0] == 0.0f && c[1] == 0.0f && c[2] == 0.0f, white = p[i].is_solid && c[0] == 1.0f && c[1] == 1.0f && c[2] == 1.0f;
		if (p[i].blend != BLEND_NORMAL && !(black && p[i].blend == BLEND_MULTIPLY) && !(white && p[i].blend == BLEND_SCREEN)) return false;
	}
	return true;
}

bool compose_layer_flat_ok(const Document *d, const Layer *l, int depth) {
	if (!l->visible) return true;
	if (l->kind == LAYER_ADJUSTMENT || l->knockout != 0 || !layer_blend_if_is_default(l)) return false;
	if (l->fx_stack && (!planes_normal(l->fx_stack->ext, l->fx_stack->next) || !planes_normal(l->fx_stack->over, l->fx_stack->nover)))
		return false;
	bool has_fx = l->fx && l->fx->on && l->fx_stack && (l->fx_stack->next + l->fx_stack->nover > 0);
	if (l->kind == LAYER_GROUP && l->blend == BLEND_PASS_THROUGH && !has_fx) {
		if (depth > 8 || l->opacity * l->fill_opacity < 1.0f || (l->has_mask && l->mask_enabled)) return false;
		for (int i = 0; i < d->nlayers; i++)
			if (d->layers[i]->parent_id == l->id && !compose_layer_flat_ok(d, d->layers[i], depth + 1)) return false;
		return true;
	}
	return l->blend == BLEND_NORMAL || l->blend == BLEND_PASS_THROUGH;
}

/* The lowest unclipped sibling in gid above li from which everything up to the end of gid is flat_ok;
 * d->nlayers when there is none. Clipped layers above it clip to it or to a layer above it. */
int compose_flat_from_in(const Document *d, uint64_t gid, int li) {
	int m = d->nlayers;
	for (int i = d->nlayers - 1; i > li; i--) {
		const Layer *l = d->layers[i];
		if (l->parent_id != gid) continue;
		if (!compose_layer_flat_ok(d, l, 0)) break;
		if (!l->clipped) m = i;
	}
	return m;
}

bool chunk_has_bits(const uint64_t *bits, int lo, int hi) {
	if (!bits) return true;
	if (lo >= hi) return false;
	int w0 = lo >> 6, w1 = (hi - 1) >> 6;
	uint64_t m0 = ~0ULL << (lo & 63);
	uint64_t m1 = ((hi & 63) == 0) ? ~0ULL : ((1ULL << (hi & 63)) - 1ULL);
	if (w0 == w1) return (bits[w0] & m0 & m1) != 0;
	if (bits[w0] & m0) return true;
	for (int w = w0 + 1; w < w1; w++) if (bits[w]) return true;
	return (bits[w1] & m1) != 0;
}

/* cache_chunks_build moved to compose_fast.c (C2: two-level coarse + active-block fine checkpoints). */

void cache_chunks_inval_layer(CompCache *c, const Document *d, const Layer *l, Rect r) {
	if (!c || !d || !l || c->nchunks <= 0) return;
	int ri = doc_find_layer_by_id(d, l->id);
	for (int guard = 0; ri >= 0 && d->layers[ri]->parent_id != 0 && guard < 32; guard++)
		ri = doc_find_layer_by_id(d, d->layers[ri]->parent_id);
	if (ri < 0) { tree_cache_inval_rect(&c->tree, r, TREE_TILE_CHUNK); return; }
	tree_cache_inval_chunks_above(&c->tree, ri, r);
}

/* The level a drag is previewed at: the canvas level, or up to two coarser when the measured cost of
 * composing the view at it (about half a level coarser, measured: 1979, 1098, 541 ms at levels 1-3
 * on 7900 layers) would make the first frame a hitch. */
int cache_edit_level(const CompCache *c, Rect area) {
	int L = iclamp(c->preview_level, 0, imin(c->levels - 1, 6));
	if (c->tile_ms <= 0.0f) return L;
	Rect doc = rect_make(0, 0, c->w, c->h), vis = rect_isect(c->view_rect, doc);
	if (rect_is_empty(vis)) vis = doc;
	Rect r = rect_is_empty(area) ? vis : rect_isect(area, vis);
	if (rect_is_empty(r)) return L;
	int n = (tile_of(r.x1 - 1) - tile_of(r.x0) + 1) * (tile_of(r.y1 - 1) - tile_of(r.y0) + 1);
	double ms = c->tile_ms * n * pow(0.5, L - c->tile_ms_level);
	int cap = imin(imin(c->levels - 1, 6), L + 2);
	while (ms > 250.0 && L < cap) { L++; ms *= 0.5; }
	return L;
}
