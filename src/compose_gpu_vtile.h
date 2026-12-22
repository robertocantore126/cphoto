/* Whole-view-tile GPU composing from layer small copies (tile_mini) (Plan 2.2, Step 7).
 * At zoomed-out steps (step >= 16), composes each 256x256 view tile in one layer list
 * and one GPU dispatch instead of 256..4096 separate document tiles. */
#ifndef COMPOSE_GPU_VTILE_H
#define COMPOSE_GPU_VTILE_H

#include "compose.h"
#include "compose_view_tiles.h"
#include <stdbool.h>
#include <stdint.h>

/* Returns true when the document and step can be composed directly as whole view tiles. */
bool compose_gpu_vtile_can_use(const Document *d, int step);

/* Composes the view tiles of a box of canvas tiles that are not ready, within budget ticks of t0 (one at least).
 * VTILE_OTHER: more layers or pictures than one dispatch can hold; compose canvas tiles instead. */
/* Closer in than 1/16 every layer in such a tile was drawn from small copies, not only the waiting one: true when that
 * happened since the last call, and all of the view is to be drawn again once the pixels are there. */
bool compose_gpu_vtile_close_taken(void);
enum { VTILE_FAILED, VTILE_DONE, VTILE_OTHER, VTILE_CANCELLED };
int compose_gpu_vtile_sync(CompGpu *cg, CompCache *c, const Document *d, ViewTileStore *vt,
                           int step, int vtx0, int vty0, int vtx1, int vty1, uint64_t t0, uint64_t budget);

#endif
