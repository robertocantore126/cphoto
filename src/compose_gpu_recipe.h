/* A layer whose last commands are not computed yet, drawn zoomed out by the graphics card (doc_recipe.h).
 * One slot of the pool holds a view tile of it: 256 x 256 samples, one every step pixels of the canvas. */
#ifndef PC_COMPOSE_GPU_RECIPE_H
#define PC_COMPOSE_GPU_RECIPE_H

#include "doc.h"
#include "doc_recipe.h"
#include "compose.h"
#include <stdint.h>
#include <stdbool.h>

typedef struct GpuRecipeCache GpuRecipeCache;

#define GPU_RECIPE_MAX_SLOTS 512 /* 128 MB */
#define GPU_RECIPE_MIN_STEP 4    /* its source is the layer's small copies (tile_mini) */

GpuRecipeCache *gpu_recipe_cache_create(int max_slots);
void gpu_recipe_cache_destroy(GpuRecipeCache *rc, struct PlatGpuRes *res);
void gpu_recipe_cache_clear(GpuRecipeCache *rc, struct PlatGpuRes *res);
int gpu_recipe_cache_used(const GpuRecipeCache *rc);

/* A dispatch is about to be planned: until the next call no slot handed out is used again. */
void gpu_recipe_batch(GpuRecipeCache *rc);

/* View tile (vx, vy) at step of a layer moved by (ox, oy). blocks: each canvas tile's samples lie together, as a
 * mip page has them (fetch_mip); otherwise in rows of 256. False: the card cannot, draw the layer another way. */
bool gpu_recipe_view_tile(GpuRecipeCache *rc, struct PlatGpuRes *res, GpuLutSlot *luts, uint64_t gen,
                          const LayerRecipe *r, int ox, int oy, int vx, int vy, int step, bool blocks,
                          uint32_t *out_buf, uint32_t *out_slot);

/* The source of a layer's pixels for canvas tile (tx, ty) while those are still to be computed: its recipe, or its
 * small copy. False: they are there, or have to be computed. The entry is good for one dispatch. */
bool gpu_recipe_entry(GpuRecipeCache *rc, GpuMipCache *mc, struct PlatGpuRes *res, GpuLutSlot *luts, uint32_t pool_id, uint64_t gen,
                      const Layer *l, int tx, int ty, int step, GpuResEntry *e);

/* Make the small copies of s's tiles in r (layer pixels) that are not there yet, on every core. */
void surface_minis_make(const Surface *s, Rect r);

#endif
