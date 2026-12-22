/* Exact full-resolution CPU/deferred materializer for LayerRecipe chains (L2, ops_recipe).
 * Evaluates exact pixels for a single tile (100% zoom, brush paint) or an entire layer
 * (save, export, merge, flatten, auto-checkpointing). */
#ifndef PC_OPS_RECIPE_H
#define PC_OPS_RECIPE_H

#include "doc.h"
#include "doc_recipe.h"
#include <stdbool.h>
#include <stdint.h>

/* Evaluates the exact full-res RGBA float output of r over document rect out_r. */
void ops_recipe_eval_rect(const LayerRecipe *r, Rect out_r, float *out_rgba);

/* Evaluates a single 256x256 document tile (tx, ty) exactly into RGBA8. */
void ops_recipe_eval_tile_rgba8(const LayerRecipe *r, int tx, int ty, uint8_t *out_rgba8);

/* Reads layer-space rect lr at mip shift (0 = exact full-res) into w*h*4 float RGBA. */
void ops_recipe_read_rgba(const LayerRecipe *r, Rect lr, int w, int h, int shift, float *out_rgba);

/* Converts l->recipe into lazy per-tile deferred TileRecipes on l->pixels (O(tiles), 0 pixels
 * computed upfront) and clears l->recipe. Used before painting so only brushed tiles compute. */
void ops_recipe_commit_deferred(Layer *l);

/* Converts every pending recipe layer in d into lazy per-tile deferred TileRecipes. */
void ops_recipe_commit_doc_deferred(Document *d);

/* Materializes all tiles of l->recipe into real pixels on l->pixels in parallel, clearing l->recipe. */
void ops_recipe_materialize_layer(Layer *l);

/* Materializes every layer with a pending recipe in d (used before save/export/flatten). */
void ops_recipe_materialize_doc(Document *d);

/* Appends node to l->recipe; if the chain is at RECIPE_MAX_NODES, checkpoints first so long
 * chains stay fast. Returns node index >= 0 on success. */
int ops_recipe_append(Layer *l, const RecipeNode *node);

#endif
