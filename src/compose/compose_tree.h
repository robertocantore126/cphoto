/* Cached layer tree (Step 2): premultiplied u16 RGBA tiles (512 KB per 256x256 tile)
 * for group nodes and splitting-point halves (below/above an active edit). */
#ifndef PC_COMPOSE_TREE_H
#define PC_COMPOSE_TREE_H

#include "doc.h"
#include "plat.h"

#define TREE_TILE_FULL  0
#define TREE_TILE_BELOW 1
#define TREE_TILE_ABOVE 2
#define TREE_TILE_CHUNK 3
#define TREE_TILE_RUN   4

#define COMP_TREE_CACHE_MAX_BYTES (256ULL << 20)

typedef struct TreeTile {
	uint64_t node_id;
	int32_t tx, ty;
	uint8_t level;
	uint8_t kind;
	uint16_t w, h;
	uint32_t cost_us, nlayers; /* C1: work saved by this tile for cost-per-byte eviction */
	volatile long refs;
	uint64_t stamp;
	size_t cap_bytes;
	uint16_t *px; /* premultiplied RGBA u16: w * h * 4 uint16_t */
	struct TreeTile *lru_prev, *lru_next;
} TreeTile;

typedef struct TreeCache {
	PlatRw lock;
	TreeTile **slots;
	int cap, count, tombstones;
	size_t bytes, budget;
	uint64_t clock;
	volatile long hits, misses, evictions;
	volatile long below_hits, above_hits, chunk_hits;
	TreeTile *lru_head, *lru_tail;
	TreeTile *free_head;
	int free_count;
} TreeCache;

size_t tree_cache_default_budget(void);
size_t tree_cache_limit(const TreeCache *tc);
void tree_cache_set_floor(size_t bytes); /* test hook; default 64 MB: the evictor never takes the cache below it */ /* cap now: own budget within what the tiles leave over */
void tree_cache_init(TreeCache *tc, size_t budget_bytes);
void tree_cache_free(TreeCache *tc);
void tree_cache_reserve(TreeCache *tc, int count, size_t tile_px_bytes);
void tree_cache_inval_all(TreeCache *tc);
void tree_cache_inval_node_rect(TreeCache *tc, uint64_t node_id, Rect r);
void tree_cache_inval_node_rect_kind(TreeCache *tc, uint64_t node_id, Rect r, uint8_t kind);
void tree_cache_inval_rect(TreeCache *tc, Rect r, uint8_t kind);
void tree_cache_inval_kind(TreeCache *tc, uint8_t kind);
void tree_cache_inval_node_kind(TreeCache *tc, uint64_t node_id, uint8_t kind);
void tree_cache_inval_chunks_above(TreeCache *tc, int ri, Rect r);
TreeTile *tree_cache_get(TreeCache *tc, uint64_t node_id, int tx, int ty, int level, uint8_t kind);
void tree_cache_put_cost(TreeCache *tc, uint64_t node_id, int tx, int ty, int level, uint8_t kind,
	int w, int h, const float *straight_rgba, uint32_t cost_us, uint32_t nlayers);
void tree_cache_put(TreeCache *tc, uint64_t node_id, int tx, int ty, int level, uint8_t kind,
	int w, int h, const float *straight_rgba);
void tree_tile_release(TreeTile *t);

void tree_pack_premul_u16(uint16_t *dst, const float *src, size_t n);
void tree_unpack_premul_u16(float *dst, const uint16_t *src, size_t n);
static inline void tree_unpack_subrect(float *dst, const TreeTile *t, int x0, int y0, int w, int h) {
	if (x0 == 0 && w == t->w) { tree_unpack_premul_u16(dst, t->px + (size_t)y0 * t->w * 4, (size_t)w * h); return; }
	for (int dy = 0; dy < h; dy++)
		tree_unpack_premul_u16(dst + (size_t)dy * w * 4, t->px + ((size_t)(y0 + dy) * t->w + x0) * 4, (size_t)w);
}

#endif
