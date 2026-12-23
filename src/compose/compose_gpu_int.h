/* Inside of the resident-tile GPU compositor: shared by compose_gpu.c and compose_gpu_split.c only. */
#ifndef COMPOSE_GPU_INT_H
#define COMPOSE_GPU_INT_H

#include "compose.h"
#include "compose_gpu_cp.h"
#include "compose_gpu_recipe.h"
#include "compose_view_tiles.h"
#include <string.h>

enum { CG_HASH_CAP = 65536u, CG_MAX_CPS = 8, CG_CP_DYN = 8, CG_CP_PART = 9, CG_CP_SLOTS = 10 };
typedef struct { const Tile *t; uint64_t seq; uint32_t tag, buf, slot; uint64_t last_gen; uint8_t used, is_g8; } TileSlotEntry;
typedef struct { uint32_t buf, slot; } TempSlot;
typedef struct { uint32_t buf, slot; int cur_li; bool has_seed, done; } TileSyncState;
typedef struct { int hi, cp_row; uint64_t fp; } SyncMilestone;

enum { SPLIT_MAX_TILES = 512 };
/* Where the card takes over from the processor in tiles whose lower layers are not on it (compose_gpu_split.c). */
typedef struct {
	int edit_hi;         /* the layers below the last change end here; -1: not known */
	int hi; uint64_t fp; /* the split that follows the edited layer, and what is below it; hi -1: none */
	bool on, now;        /* there is one; use it for tiles that are only drawn again and again, too */
	int plan_from, todo, paid_hi, warm_li; /* warm_li >= 0: a tile is being prepared for changes of this layer */
	double paid_ms;      /* what redrawing below the split has cost since the edits moved there */
	uint32_t tile[SPLIT_MAX_TILES]; uint8_t step[SPLIT_MAX_TILES], ready[SPLIT_MAX_TILES]; int ntile; /* drawn the old way since the edits moved there, or prepared (ready) */
} GpuSplit;
/* Where the stack is cut into sections: layers, by id, so that the cuts stay when others come and go (compose_below.c). */
typedef struct { uint64_t id[BELOW_CUTS]; int at[BELOW_CUTS + 1], n, nlayers; uint8_t *use; int use_cap; /* of each root, 0: not looked at yet */ } BelowCuts;
struct CompGpu {
	PlatGpu *gpu; PlatGpuRes *res; PlatGpuLook *look; uint8_t *look_pre_step; int look_pre_nt, last_look_li;
	uint64_t vram_bytes, gen, doc_id, route_doc_id, route_vram, evict_gen; int64_t acct_gpu_bytes;
	GpuPlanCache *plan_cache; GpuMipCache *mip_cache; GpuGraph *graph; CompCache *cur_cache; ViewTileStore *vpool; GpuRecipeCache *recipe_cache;
	GpuRoute route;
	int doc_w, doc_h, prefix_end, route_nlayers, route_raw_tiles, route_step, cur_step;
	TileSlotEntry *slots;
	uint32_t slot_cap, slot_count, tomb_count, pool_id;
	GpuLutSlot *luts;
	GpuTreeState tree;
	GpuResEntry *entries; int entries_cap;
	GpuResRange *ranges; int ranges_cap;
	uint32_t *tlist_tmp; int tlist_cap;
	TempSlot *temps; int temps_cap, ntemps;
	uint8_t *tile_scratch, *rough_scratch; float *fbuf_scratch;
	GpuCpCache *cp_cache; int cp_tw, ncps, cp_hi[CG_MAX_CPS], dyn_hi, last_changed_k;
	GpuSplit split; BelowCuts cuts;
	uint64_t cp_fp[CG_MAX_CPS], dyn_fp, part_fp;
	uint64_t *prefix_fp, *prev_root_fp; int prefix_fp_cap, prev_root_cap, prev_nroots;
	TileSyncState *tstate; uint8_t *late_cpu; int sync_cap;
	GpuCpuJob *cpu_jobs;
	uint64_t batch_dirty_gen; int batch_nlayers;
	uint64_t *lut_id, *lut_gen; uint32_t *lut_idx; uint8_t *lut_3d; int lut_cap;
	uint64_t frame_key; /* what a caller without a CompCache composes: the same as last time, the same document */
	bool miss, cur_need_base, in_sync, plan_once; /* plan_once: the entry list names slots that do not last */
};
static inline void *grow_cache_buf(void *old_ptr, int *cap, int need, int min_cap, size_t elem_sz, int keep_n) {
	if (need <= *cap) return old_ptr;
	int nc = *cap < min_cap ? min_cap : *cap * 2;
	while (nc < need) nc *= 2;
	void *nb = pc_alloc((size_t)nc * elem_sz, MEM_CACHE);
	if (keep_n > 0 && old_ptr) memcpy(nb, old_ptr, (size_t)keep_n * elem_sz);
	pc_free(old_ptr); *cap = nc; return nb;
}

void compose_below_cuts(CompGpu *cg, const Document *d);
void compose_below_parts(CompGpu *cg, const Document *d, GpuCpuJob *job, uint64_t bit);
void compose_below_drop(void); /* another document */
void gpu_split_reset(GpuSplit *s);
void gpu_track_changes(CompGpu *cg, const Document *d, int tw);
int gpu_split_at(CompGpu *cg, const Document *d, const uint32_t *tiles, int nt, int step, bool changed);
void gpu_split_paid(CompGpu *cg, const uint32_t *tiles, int nt, int step, double ms);
void gpu_plan_checkpoints(CompGpu *cg, const Document *d, int from);
void gpu_prefetch_tiles(CompGpu *cg, const Document *d, const uint32_t *dirty_tiles, int ndirty, int tw, int step, int hi, bool final_pass);

#endif
