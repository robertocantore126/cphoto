/* Bounded-memory multiresolution GPU recipe view-tile cache (L3).
 * Evaluates LayerRecipe chains on the GPU at view resolution (step >= 4) and caches
 * the resulting 256x256 RGBA8 view tiles in PlatGpuRes pool slots under an LRU budget. */
#ifndef PC_COMPOSE_GPU_RECIPE_H
#define PC_COMPOSE_GPU_RECIPE_H

#include "doc.h"
#include "compose.h"
#include <stdint.h>
#include <stdbool.h>

typedef struct GpuRecipeCache GpuRecipeCache;

#define GPU_RECIPE_MAX_SLOTS 512 /* 512 x 256 KB = 128 MB hard VRAM cap */

GpuRecipeCache *gpu_recipe_cache_create(int max_slots);
void gpu_recipe_cache_destroy(GpuRecipeCache *rc, struct PlatGpuRes *res);
void gpu_recipe_cache_clear(GpuRecipeCache *rc, struct PlatGpuRes *res);
int gpu_recipe_cache_used(const GpuRecipeCache *rc);

/* Evaluate or fetch cached GPU pool slot (out_buf, out_slot) for layer `l`'s recipe at view tile
 * (vx, vy) and scale `step`. Returns false if the view tile is outside the recipe bounds or GPU fails. */
bool gpu_recipe_eval_vtile(GpuRecipeCache *rc, struct PlatGpuRes *res, GpuLutSlot *luts, uint64_t gen,
                           const Document *d, const Layer *l, int vx, int vy, int step,
                           uint32_t *out_buf, uint32_t *out_slot);

/* Evaluate or fetch cached exact 100% doc tile (tx, ty) for layer `l`'s recipe into a GPU pool slot. */
bool gpu_recipe_eval_doc_tile(GpuRecipeCache *rc, struct PlatGpuRes *res, const Layer *l, int tx, int ty,
                              uint32_t *out_buf, uint32_t *out_slot);

#endif
