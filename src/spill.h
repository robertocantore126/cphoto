/* Scratch disk: tile pixels beyond a memory budget move to a file and come back on access
 * (port of photocraft-raster spill.rs and scratch_file.rs).
 *
 * Every Tile keeps its bytes in a cell: resident (data != NULL) or on disk (data == NULL, with its
 * extent in the scratch file, LZ4 + CRC-32). Whoever uses the bytes pins the tile: tile_pin for
 * reading (shared, many readers), tile_pin_mut for writing (exclusive). A pinned tile is never
 * evicted; a spilled tile is read back by whoever pins it first.
 *
 * - Two tiers (docs/ENGINE-LARGE-DOCS.md E2). A cold tile is first packed in memory (LZ4, kept
 *   only if it shrinks to 3/4 or less); a packed tile still cold on the hand's next pass goes to
 *   disk as it is, without compressing again. Pinning unpacks it, with no I/O.
 * - Accounting. spill_stats counts the bytes of every live resident tile (raw and packed),
 *   spilling on or off.
 * - Eviction is the clock ("second chance") algorithm over a registry of every live tile: a tile
 *   touched since the hand last passed keeps its place once. A background thread evicts down to
 *   90% of the budget once it is exceeded; a thread that pushes memory past 125% helps.
 * - Clean tiles are free to drop. A tile written to disk and not changed since keeps its extent,
 *   so evicting it again only frees memory; pinning it for writing frees the extent.
 * - History first. A tile a write replaced (copy-on-write) is left only to the undo history: it
 *   loses its reference bit, so the hand takes it on its first pass.
 * - Off by default. Until spill_configure sets a directory and a budget nothing is evicted.
 *
 * Failures never crash and are never silent (docs/RULES.md 5.1): a write or create that fails, or
 * a volume running low, keeps the tile in memory and pauses spilling (spill_stats.last_error),
 * retried with backoff. A read that fails keeps the extent, marks the tile failed and pins a
 * zeroed placeholder; spill_stats.failed counts such tiles and saving refuses while it is not 0. */
#ifndef PC_SPILL_H
#define PC_SPILL_H

#include "base.h"
#include "plat.h"

typedef struct Tile {
	volatile long refs;
	volatile long referenced;  /* clock bit: touched since the hand passed */
	PlatRw lock;               /* shared = pinned for reading; exclusive = writing, loading, evicting */
	uint8_t *volatile data;    /* NULL while packed or spilled */
	uint8_t *packed;           /* LZ4 copy kept in memory while data is NULL (E2); NULL otherwise */
	uint32_t packed_len;
	uint32_t len;
	int32_t reg;               /* index in the clock registry */
	uint64_t ext_off;          /* disk copy matching data; ext_alloc == 0: none */
	uint32_t ext_len, ext_alloc, ext_crc;
	volatile long failed;      /* the disk copy could not be read back */
	uint64_t seq;              /* unique content version (bumped on create and tile_pin_mut) */
	uint32_t frame_gen;        /* L7: frame epoch when tile was last pinned (held by clock evictor) */
	uint8_t cost;              /* rebuild cost tier: 0 = default layer, 1 = cheap mip, 2+ = high */
	uint8_t nz_x0, nz_y0, nz_x1_m1, nz_y1_m1; /* A5: inclusive content rect in [0..255] when nz_valid */
	uint8_t nz_valid;
} Tile;

static inline void tile_expand_nz(Tile *t, int x0, int y0, int x1, int y1) {
	if (!t || x0 >= x1 || y0 >= y1) return;
	uint8_t ax0 = (uint8_t)(x0 < 0 ? 0 : x0), ay0 = (uint8_t)(y0 < 0 ? 0 : y0);
	uint8_t ax1 = (uint8_t)(x1 > 256 ? 255 : x1 - 1), ay1 = (uint8_t)(y1 > 256 ? 255 : y1 - 1);
	if (!t->nz_valid) {
		t->nz_x0 = ax0; t->nz_y0 = ay0; t->nz_x1_m1 = ax1; t->nz_y1_m1 = ay1;
		t->nz_valid = 1;
	} else {
		if (ax0 < t->nz_x0) t->nz_x0 = ax0;
		if (ay0 < t->nz_y0) t->nz_y0 = ay0;
		if (ax1 > t->nz_x1_m1) t->nz_x1_m1 = ax1;
		if (ay1 > t->nz_y1_m1) t->nz_y1_m1 = ay1;
	}
}

static inline void tile_expand_rect_nz(Tile *t, Rect tr) {
	tile_expand_nz(t, tr.x0 & 255, tr.y0 & 255, ((tr.x1 - 1) & 255) + 1, ((tr.y1 - 1) & 255) + 1);
}

Tile *tile_new(size_t len);   /* resident, contents undefined */
Tile *tile_new_packed(size_t len, const uint8_t *lz4_bytes, uint32_t lz4_len); /* cold LZ4-compressed tile; unpacks on first pin */
void tile_retain(Tile *t);
void tile_release(Tile *t);
void tile_set_cost(Tile *t, uint8_t cost);
const uint8_t *tile_pin(Tile *t);  /* until tile_unpin; never NULL */
void tile_unpin(Tile *t);
uint8_t *tile_pin_mut(Tile *t);    /* the caller must hold the only reference; until tile_unpin_mut */
void tile_unpin_mut(Tile *t);
void tile_mark_cold(Tile *t);      /* only the history holds it now */

typedef struct {
	int64_t resident, peak_resident; /* bytes of tile data in memory */
	int64_t live;                    /* tiles alive */
	int64_t budget;                  /* configured budget; 0 = off */
	bool active, paused;
	int64_t evictions, reloads, written_bytes, read_bytes, waits;
	int64_t packed_bytes, packs, unpacks; /* the in-memory tier: bytes held, tiles packed, unpacked */
	int64_t scratch_used;            /* bytes of the scratch file in use */
	int64_t failed;                  /* tiles whose disk copy could not be read */
	char last_error[256];
} SpillStats;

/* Opens a scratch file in dir and keeps resident tile bytes near budget. Returns false (with the
 * reason in spill_stats.last_error) if the file cannot be created; nothing spills then. */
bool spill_configure(const wchar_t *dir, int64_t budget);
void spill_set_budget(int64_t budget);  /* 0 turns eviction off; spilled tiles still come back */
void spill_stats(SpillStats *out);
void spill_reset_peak(void);
/* Evict down to target bytes now, on this thread (tests, and before a big allocation). */
void spill_evict_to(int64_t target);
void spill_frame_begin(void); /* L7: advance frame epoch so clock evictor holds current-frame tiles */

/* Unified memory budget (Step 5 + M1): display cache, tree cache & scratch under one budget. */
typedef int64_t (*SpillEvictCb)(int64_t need_bytes, void *ctx);
void spill_account_external(int64_t delta_bytes);
/* Bytes left under the active budget (budget - resident, may be negative); INT64_MAX when no budget
 * is active. Lets a cache that is accounted here stay inside what the tiles leave over. */
int64_t spill_room(void);
int64_t spill_active_budget(void); /* 0 when eviction is off */
void spill_register_evictor(SpillEvictCb cb, void *ctx);
void spill_unregister_evictor(SpillEvictCb cb, void *ctx);

/* M1 (CPHOTO_UNIFIED_BUDGET2): process-wide memory budgets and working-set admission control
 * (ported from PhotoCraft crates/raster/src/memory.rs). */
typedef struct {
	int64_t ceiling;          /* configured unified budget (or default half RAM - 512 MB) */
	int64_t effective;        /* min(ceiling, rss + avail - headroom) */
	int64_t tile_budget;      /* effective - untiled_rss - transient_budget */
	int64_t transient_budget; /* clamp(effective / 8, 1 MB, 2 GB) for streaming workers */
	int64_t reserved;         /* working-set bytes currently reserved by in-flight ops */
} MemoryBudgets;

int64_t spill_default_budget(void);
void spill_memory_budgets(MemoryBudgets *out);
bool spill_reserve(int64_t bytes, char *err, size_t err_cap);
bool spill_reserve_op(int64_t bytes, char *err, size_t err_cap);
void spill_release(int64_t bytes);

#endif
