/* Single door in front of the GPU canvas tile storage (Plan 2.2, Step 3).
 * All GPU canvas callers ask ViewTileStore where a tile lives and whether it is ready,
 * decoupling tile identity from output buffer slot indexing. */
#ifndef COMPOSE_VIEW_TILES_H
#define COMPOSE_VIEW_TILES_H

#include "base.h"
#include <stdint.h>
#include <stdbool.h>

#define VIEW_TILE_NONE 0xFFFFFFFFu

typedef struct ViewTileStore ViewTileStore;

ViewTileStore *view_tiles_create(void);
void view_tiles_destroy(ViewTileStore *vt);

/* Ensures storage matches (doc_id, doc_w, doc_h). Returns true if reset occurred. */
bool view_tiles_ensure_doc(ViewTileStore *vt, uint64_t doc_id, int doc_w, int doc_h);
void view_tiles_reset(ViewTileStore *vt);

/* Resolves a document tile index to its output buffer slot (or VIEW_TILE_NONE). */
uint32_t view_tiles_slot_doc(const ViewTileStore *vt, uint32_t doc_tidx);

/* Per-tile readiness step (0 = never drawn, bit 0x80 = coarse zoom-out placeholder). */
uint8_t view_tiles_get_step(const ViewTileStore *vt, uint32_t doc_tidx);
void view_tiles_set_step(ViewTileStore *vt, uint32_t doc_tidx, uint8_t step_flag);
uint8_t *view_tiles_ever_step_raw(ViewTileStore *vt);
int view_tiles_doc_nt(const ViewTileStore *vt);

#endif
