/* CPU compositor (port of photocraft-compose's reference path for pixel layers) and the
 * display cache: the composite kept as premultiplied RGBA8 per 256-tile, plus a mip pyramid
 * so a zoomed-out view samples a few pixels per screen pixel, not hundreds. */
#ifndef PC_COMPOSE_H
#define PC_COMPOSE_H

#include "doc.h"

/* Straight RGBA f32 of the visible layer stack over transparency, rect_w*rect_h*4 floats. */
void compose_region(const Document *d, Rect r, float *out);
/* A fill layer's straight RGBA over lr (layer space), before its mask and blend. */
void compose_fill_layer(const Layer *l, const Document *d, Rect lr, float *src);
/* A per-worker buffer of at least nfloats floats for compose_region's output, reused across calls:
 * valid until the same thread asks for it again. */
float *compose_scratch(size_t nfloats);
/* Skipping layers hidden under an opaque Normal layer at 100% (on by default). Off only for the
 * differential gate that compares both paths. */
void compose_set_cover_skip(bool on);

#define MIP_MAX 16

typedef struct {
	int w, h;          /* document size */
	int levels;
	uint8_t *lvl[MIP_MAX]; /* premultiplied RGBA8, row-major */
	int lw[MIP_MAX], lh[MIP_MAX];
	int tw, th;
	uint8_t *dirty;    /* per tile of level 0 */
	int *list;         /* cache_update's work list, one slot per tile */
	Rect mip_dirty;    /* level-0 region whose mips are stale */
	int generation;    /* bumps on every update that changed pixels */
} CompCache;

void cache_init(CompCache *c, int w, int h);
void cache_free(CompCache *c);
void cache_invalidate(CompCache *c, Rect r);
void cache_invalidate_all(CompCache *c);
/* Recompose the dirty tiles (in parallel) and refresh their mips. Returns the document rect that
 * changed (empty if nothing did). */
Rect cache_update(CompCache *c, const Document *d);
/* Counts the tiles of doc rect r that are clean (hit) or still dirty (miss), before an update. */
void cache_count_visible(const CompCache *c, Rect r);

#endif
