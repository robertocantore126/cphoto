/* Screen-sized GPU canvas view tile pool (Plan 2.2, Step 4).
 * Keys tiles by (shift, vx, vy) in a fixed 512 MB pool (2048 x 256 KB slots).
 * Drops least-recently-used non-visible slots; never evicts a tile pinned by the current frame. */
#ifndef COMPOSE_VIEW_TILES_H
#define COMPOSE_VIEW_TILES_H

#include "base.h"
#include "plat.h"
#include <stdint.h>
#include <stdbool.h>

#define VIEW_TILE_NONE 0xFFFFFFFFu
#define VIEW_TILE_LEVELS 7
#define VIEW_TILE_MAX_SLOTS 2048u /* 2048 * 256 KB = 512 MB */

typedef struct ViewTileStore ViewTileStore;

static inline int view_step_to_shift(int step) {
	int sh = 0;
	while (step > 1 && sh < VIEW_TILE_LEVELS - 1) { step >>= 1; sh++; }
	return sh;
}

ViewTileStore *view_tiles_create(void);
void view_tiles_destroy(ViewTileStore *vt);

/* Ensures storage matches (doc_id, doc_w, doc_h). Returns true if reset occurred. */
bool view_tiles_ensure_doc(ViewTileStore *vt, uint64_t doc_id, int doc_w, int doc_h);
void view_tiles_reset(ViewTileStore *vt);

/* Pins all allocated tiles overlapping the viewport for this frame so LRU never evicts them. */
void view_tiles_begin_frame(ViewTileStore *vt, const PlatGpuViewParams *vp, int cur_step);

/* Lookup / acquire by (shift, vx, vy). Acquire evicts LRU unpinned slot when full. */
uint32_t view_tiles_lookup(const ViewTileStore *vt, int shift, int vx, int vy);
uint32_t view_tiles_acquire(ViewTileStore *vt, int shift, int vx, int vy);
void view_tiles_mark_ready(ViewTileStore *vt, int shift, int vx, int vy);
void view_tiles_mark_vtile_ready(ViewTileStore *vt, int shift, int vx, int vy, uint8_t *gpu_dirty);
bool view_tiles_is_ready(const ViewTileStore *vt, int shift, int vx, int vy);

/* Convenience: resolve/acquire the view tile containing document tile doc_tidx at step. */
uint32_t view_tiles_slot_for_doc(const ViewTileStore *vt, int step, uint32_t doc_tidx);
uint32_t view_tiles_acquire_for_doc(ViewTileStore *vt, int step, uint32_t doc_tidx);
uint32_t view_tiles_slot_doc(const ViewTileStore *vt, uint32_t doc_tidx); /* step=1 lookup */

/* Upload a CPU-rendered document tile (256x256 RGBA8) into its view tile slot at step. */
void view_tiles_upload_cpu_doc(ViewTileStore *vt, PlatGpuRes *res, uint32_t doc_tidx, int step, const uint8_t *rgba8_256);

/* Build the small shader slot table for cs_view covering the visible region across all 7 shifts. */
void view_tiles_build_table(ViewTileStore *vt, const PlatGpuViewParams *vp, int cur_step, PlatGpuViewTable *out_vt);

/* Pool capacity / stats. */
uint32_t view_tiles_need_slots(const ViewTileStore *vt);
uint32_t view_tiles_used_slots(const ViewTileStore *vt);
uint32_t view_tiles_evict_unpinned(ViewTileStore *vt, uint32_t target);

/* Per-doc-tile per-level readiness bitmask (bit sh = clean at step 1<<sh). */
bool view_tiles_doc_is_ready(const ViewTileStore *vt, int step, uint32_t doc_tidx);
bool view_tiles_all_vis_ready(const ViewTileStore *vt, const uint8_t *gpu_dirty, int tw, int vtx0, int vty0, int vtx1, int vty1, int step);
void view_tiles_doc_mark_ready(ViewTileStore *vt, int step, uint32_t doc_tidx);
void view_tiles_doc_invalidate(ViewTileStore *vt, uint32_t doc_tidx);
void view_tiles_sync_dirty(ViewTileStore *vt, const uint8_t *gpu_dirty, int nt);
/* A composer works from the document as it was at some edit count (view_tiles_edits); a tile edited later stays
 * dirty when it is done. UINT32_MAX: the document as it is now. */
uint32_t view_tiles_edits(ViewTileStore *vt);
void view_tiles_composing(ViewTileStore *vt, uint32_t edits);
bool view_tiles_holds(const ViewTileStore *vt, uint64_t doc_id, int doc_w, int doc_h);
int view_tiles_doc_nt(const ViewTileStore *vt);

#endif
