/* Commands that return before their pixels are computed (engine_defer.c). */
#ifndef PC_ENGINE_DEFER_H
#define PC_ENGINE_DEFER_H

#include "doc.h"

/* s = a applied inside r (and inside the selection when use_sel). False: a needs all of its pixels at
 * once, nothing was done. */
bool engine_defer_adjust(const Document *d, Surface *s, const Adjust *a, Rect r, bool use_sel);
/* The same for the adjustments it refuses: made as a whole, in the background when that takes longer than a frame. */
void engine_defer_adjust_whole(const Document *d, Surface *s, const Adjust *a, Rect r);
/* dst = the composite of own inside r, on white when over_white. Takes own over: a snapshot
 * (doc_clone) that nobody changes afterwards. exact: Photo Look without its lookup table. */
void engine_defer_composite(Document *own, Surface *dst, Rect r, bool over_white, bool exact);

/* One byte per canvas tile: 1 where the composite is known to have no see-through pixel. Cheap: a tile
 * whose statistics are not known yet counts as 0. The caller frees it. */
uint8_t *engine_opaque_tiles(const Document *d);

#endif
