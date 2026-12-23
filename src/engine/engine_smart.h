/* Inside the Smart Objects: their stages (engine_smart.c) and one Smart Filter (engine_smart_tiles.c). */
#ifndef PC_ENGINE_SMART_H
#define PC_ENGINE_SMART_H

#include "engine.h"
#include "filters.h"

/* s = the filter fe of sd over s, computed later. only (may be NULL): tiles outside it stay as they are.
 * cut: set when the canvas took something off, so that a move changes the result. */
void smart_filter_defer(const Document *d, const SmartData *sd, Surface *s, const SmartFilterEntry *fe, const Rect *only, bool *cut);
/* How far a pixel of fe reads; full: over the whole picture. */
int smart_filter_reach(const SmartFilterEntry *fe, bool *full);
/* Something close to the small copy of a tile (tile_mini) after a filter that reads grow pixels around (engine_filter.c). */
void engine_filter_mini(const FilterExParams *p, Rect dom, Rect area, int grow, const Surface *src, int tx, int ty, uint8_t *out);
void smart_stages_clear(void); /* the kept results of every Smart Object: a document closes */

#endif
