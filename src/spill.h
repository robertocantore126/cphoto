/* Scratch disk: tile pixels beyond a memory budget move to a file and come back on access
 * (port of photocraft-raster spill.rs and scratch_file.rs).
 *
 * Every Tile keeps its bytes in a cell: resident (data != NULL) or on disk (data == NULL, with its
 * extent in the scratch file, LZ4 + CRC-32). Whoever uses the bytes pins the tile: tile_pin for
 * reading (shared, many readers), tile_pin_mut for writing (exclusive). A pinned tile is never
 * evicted; a spilled tile is read back by whoever pins it first.
 *
 * - Two tiers. A cold tile is first packed in memory (LZ4, kept
 *   only if it shrinks to 3/4 or less); a packed tile still cold on the hand's next pass goes to
 *   disk as it is, without compressing again. Pinning unpacks it, with no I/O.
 * - Accounting. spill_stats counts the bytes of every live resident tile (raw and packed),
 *   spilling on or off.
 * - Eviction is the clock ("second chance") algorithm over a registry of every live tile: a tile
 *   touched since the hand last passed keeps its place once. A background thread evicts down to
 *   90% of the budget once it is exceeded; a thread that pushes memory past 125% helps.
 * - Clean tiles are free to drop. A tile written to disk and not changed since keeps its extent,
 *   so evicting it again only frees memory; pinning it for writing frees the extent.
 * - Idle and mostly empty. While memory is not short either, the background thread leaves a tile that nobody
 *   read for a second or two with only its used cells (spill_cells.c), when they are three quarters of it or less.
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

/* How to compute the bytes of a tile that nobody has read yet (a deferred tile). A command makes a
 * surface of deferred tiles and returns; tile_pin runs fn the first time something reads one.
 * fn reads only ctx, which never changes (clones of surfaces, copies of parameters): never the
 * Session or the live document. It can run on any thread, the UI's included, in the middle of a
 * compose, with the tile's lock held: no job waits, and par_for runs inline. It may read other
 * deferred tiles, never its own. cheap: kept after the first run, so memory pressure drops the bytes
 * and computes them again instead of compressing them. */
enum { ROUGH_NO, ROUGH_COUNTED /* tile_mini_refined tells it */, ROUGH_OWN /* whoever made the tile draws the view again */ };
typedef struct TileRecipe {
	volatile long refs;
	void (*fn)(void *ctx, int tx, int ty, uint8_t *out); /* out: the whole tile, contents undefined */
	void (*free_ctx)(void *ctx);
	void *ctx;
	bool cheap;
	/* the tile's small copy (tile_mini) without computing the tile; false: compute it. NULL: always compute it */
	bool (*mini)(void *ctx, int tx, int ty, uint8_t *out);
	uint8_t rough; /* ROUGH_*: that copy is only close, and made again when the tile is computed */
	bool fn_self;  /* fn gets the recipe in place of ctx */
	volatile uint8_t pending;   /* all its tiles come from one result that is not there yet (raster_whole.c) */
	struct TileRecipe *over;    /* a pending one its input stands on, held; NULL: none */
} TileRecipe;

enum { PACK_LZ4, PACK_PLANES /* RGBA8 as 4 planes, then LZ4 */, PACK_CELLS /* spill_cells.c */ };
typedef struct Tile {
	volatile long refs;
	volatile long referenced;  /* clock bit: touched since the hand passed */
	volatile long pin_state;   /* B7: low 30 bits = fast reader pins; bit 30 = exclusive/evicting */
	PlatRw lock;               /* exclusive = writing, loading, evicting */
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
	uint32_t idle_gen;         /* frame_gen + 1 on the thinner's last round, 0 after a look (tile_peek_ro): the same again, nobody read the tile since */
	uint32_t dense_seq;        /* the content (seq) it found used all over */
	uint8_t cost;              /* rebuild cost tier: 0 = default layer, 1 = cheap mip, 2+ = high */
	uint8_t packed_fmt;        /* PACK_* */
	uint8_t is_uniform;        /* S4: 1 = tile is a single RGBA32 value stored in uniform_px (0 heap bytes) */
	uint32_t uniform_px;
	uint32_t gpu_pool_id;      /* resident GPU pool epoch owning (gpu_buf, gpu_slot); 0 = not resident */
	uint32_t gpu_tag;          /* tag for inline resident slot (0 = RGBA, 2 = G8 mask) */
	uint16_t gpu_buf, gpu_slot, gpu_hidx; /* direct O(1) resident VRAM slot + hash table index for LRU */
	uint64_t gpu_seq;          /* Tile->seq last uploaded to (gpu_buf, gpu_slot) */
	TileRecipe *volatile recipe; /* deferred: runs for (rx, ry) when the tile has no bytes; NULL for most tiles */
	int32_t rx, ry;
	uint8_t *volatile mini;    /* tile_mini; stays when the bytes leave memory */
	uint8_t mini_how;          /* MINI_*: what mini is made of; the surface that takes the tile tells it */
	volatile uint8_t mini_real; /* made from the tile's own pixels, not by its recipe */
} Tile;

Tile *tile_new(size_t len);   /* resident, contents undefined */
Tile *tile_new_packed(size_t len, const uint8_t *lz4_bytes, uint32_t lz4_len); /* cold LZ4-compressed tile; unpacks on first pin */
Tile *tile_new_deferred(size_t len, TileRecipe *r, int tx, int ty); /* retains r; no pixel memory until read */
bool tile_recipe_is_cheap(Tile *t); /* computing it costs about as much as reading it */
bool tile_is_deferred(const Tile *t); /* reading it would compute it (a hint: another thread may be doing so) */
/* The small copy, MINI x MINI pixels: each the average of MINI_STEP x MINI_STEP of the tile (8-bit RGB with transparency,
 * exactly the graphics card's copy: tile_downsample_rgba8), or the first of them (anything else). A zoomed-out view reads just
 * these, so it needs neither the bytes of a packed tile nor a deferred one's (when the recipe can make
 * them). Valid as long as the tile's bytes would be; never NULL for a TILE_SIZE tile. */
enum { MINI_STEP = 4, MINI = 64 };
enum { MINI_UNKNOWN, MINI_FIRST, MINI_AVERAGE };
const uint8_t *tile_mini(Tile *t);
bool tile_mini_waits(Tile *t);     /* it would take computing the whole tile */
TileRecipe *tile_recipe_pending(Tile *t); /* the one t has to wait for (see over), held; NULL: none */
bool tile_waits_whole(Tile *t);    /* the same as a question */
void tile_mini_keep(Tile *t, const uint8_t *data); /* the bytes are about to leave memory */
void tile_mini_give(Tile *t, uint8_t *b); /* takes b (MEM_TILE), what a recipe's mini would have made */
void tile_mini_refine(Tile *t, const uint8_t *data, bool count); /* a recipe's copy becomes the real one, in place: a reader sees the old or the new pixel */
/* The rough copy of a tile that waits made real, and the tile left waiting: for when there is no memory for its pixels. */
void tile_mini_refine_only(Tile *t);
uint8_t *tile_recipe_bytes(TileRecipe *r, const Tile *t); /* what the recipe makes for t, given back with the next */
void tile_recipe_bytes_free(uint8_t *d, const Tile *t);
int64_t tile_mini_refined(void);   /* how many copies changed when they were made good so far: a view drawn before is out of date */
void tile_mini_drop(Tile *t);      /* the caller holds the tile exclusively */
void tile_recipe_release(TileRecipe *r);
void tile_retain(Tile *t);
void tile_release(Tile *t);
void tile_set_cost(Tile *t, uint8_t cost);
const uint8_t *tile_pin(Tile *t);  /* until tile_unpin; never NULL */
void tile_unpin(Tile *t);
enum { PEEKS = 5 };
/* The same into buffer 0 to 4 of this thread, when there is no room to keep the tile unpacked; 0 is tile_peek_ro's. */
const uint8_t *tile_look(Tile *t, int buf, bool *out_pinned);
const uint8_t *tile_peek_ro(Tile *t, bool *out_pinned); /* zero-promotion RAM-tier read; unpin iff *out_pinned */
void spill_shuffle_rgba8(const uint8_t *src, uint8_t *dst);
void spill_unshuffle_rgba8(const uint8_t *src, uint8_t *dst);
/* spill_alloc.c, for spill.c: room in the scratch file. */
uint64_t spill_extent_take(uint32_t bytes);
bool spill_extent_give(PlatFile *f, uint64_t off, uint32_t bytes); /* false: the file could not be made shorter */
bool spill_extent_check_due(void); /* it has grown enough to look at the volume's free space again */
int64_t spill_extents_used(void);
/* spill_cells.c, for spill.c: a tile of len bytes as its cells that are not one common colour. */
size_t cells_most(size_t len);
size_t cells_pack(const uint8_t *px, size_t len, uint8_t *out); /* out: cells_most; 0: it is used nearly all over */
bool cells_unpack(const uint8_t *in, size_t n, uint8_t *out, size_t len);
bool cells_uniform(const uint8_t *in, uint32_t *px); /* no cell was kept: a 32-bit tile that is all px */
uint8_t *tile_pin_mut(Tile *t);    /* the caller must hold the only reference; until tile_unpin_mut */
uint8_t *tile_pin_mut_discard(Tile *t); /* P6.5: exclusive, discards old pixels (no spill/LZ4 load) */
void tile_unpin_mut(Tile *t);
void tile_mark_cold(Tile *t);      /* only the history holds it now */

typedef struct {
	int64_t resident, peak_resident; /* bytes of tile data in memory */
	int64_t live;                    /* tiles alive */
	int64_t budget;                  /* configured budget; 0 = off */
	bool active, paused;
	int64_t evictions, reloads, written_bytes, read_bytes, waits;
	int64_t packed_bytes, packs, unpacks; /* the in-memory tier: bytes held, tiles packed, unpacked */
	int64_t thinned;                 /* idle tiles left with only their used cells */
	int64_t deferred, recipe_runs, recipe_drops; /* tiles not computed yet; computed; dropped to compute again */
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
/* spill_pool.c, for spill.c: keep: there is room for it. */
uint8_t *spill_pool_take(size_t len);
void spill_pool_give(uint8_t *p, size_t len, bool keep);
int64_t spill_pooled(void); /* RAM the budget must see */
void spill_pool_drain(void); /* frees the recycled tile buffers (a closed document returns its RAM) */
/* Evict down to target bytes now, on this thread (tests, and before a big allocation). */
void spill_evict_to(int64_t target);
void spill_thin_round(void); /* one round of the thinner over every tile, now (the background thread, tests) */
void spill_set_ui_thread(void);
void spill_frame_begin(void); /* L7: advance frame epoch so clock evictor holds current-frame tiles */

/* Unified memory budget (Step 5 + M1): display cache, tree cache & scratch under one budget. */
typedef int64_t (*SpillEvictCb)(int64_t need_bytes, void *ctx);
void spill_account_external(int64_t delta_bytes);
/* Bytes left under the active budget (budget - resident, may be negative); INT64_MAX when no budget
 * is active. Lets a cache that is accounted here stay inside what the tiles leave over. */
int64_t spill_follow(int64_t active, int64_t budget, int64_t resident, uint64_t avail, uint64_t total); /* the limit for now, from the free memory */
int64_t spill_room(void);
int64_t spill_active_budget(void); /* 0 when eviction is off */
int64_t spill_configured_budget(void);
int64_t spill_ram_resident(void); /* tile bytes in RAM, raw and packed */
void spill_register_evictor(SpillEvictCb cb, void *ctx);
void spill_unregister_evictor(SpillEvictCb cb, void *ctx);
/* For spill.c: until (plat_ticks, 0: none) and at most `most` bytes from each; wait: for another thread that does the same. */
int64_t spill_evictors_run(int64_t target, bool wait, uint64_t until, int64_t most);
int64_t spill_budgeted(void); /* the bytes the limit is compared with */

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
bool spill_op_fits(int64_t bytes, char *err, size_t err_cap); /* the same question without reserving: would it fit alone? */
void spill_release(int64_t bytes);

#endif
