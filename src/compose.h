/* CPU compositor (port of photocraft-compose's reference path for pixel layers) and the
 * display cache: the composite kept as premultiplied RGBA8 per 256-tile, plus a mip pyramid
 * so a zoomed-out view samples a few pixels per screen pixel, not hundreds. */
#ifndef PC_COMPOSE_H
#define PC_COMPOSE_H

#include "doc.h"

/* Straight RGBA f32 of the visible layer stack over transparency, rect_w*rect_h*4 floats. */
void compose_region(const Document *d, Rect r, float *out);
/* D3D11 GPU compositor (E5): composites r on GPU if eligible, else falls back to CPU. */
bool compose_region_gpu(const Document *d, Rect r, float *out);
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
	/* The backdrop of an interactive move (cache_backdrop_begin): per tile, the composite of the
	 * layers below the moving one, kept in float so continuing from it gives the same bytes. */
	int bd_layer;      /* index of the moving top-level layer; 0: off */
	uint64_t bd_id;
	float **bd;        /* per tile, NULL until that tile is first composed */
	float *bd_slab;    /* room for bd_cap tiles, allocated once when the drag begins */
	int bd_cap;
	volatile long bd_used;
	/* the layers from ab_from to the top flattened once per tile (same slots as bd_slab), when they
	 * all blend with Normal; NULL when not. Within a level of exact: recomposed at the end. */
	int ab_from;
	float *ab_slab;
	volatile long ab_tiles; /* tile composes that used it (for the gate) */
	/* The pyramid level the canvas shows (the app sets it every frame). A drag composes at it,
	 * sampling each document pixel nearest, straight into lvl[bd_level]; those tiles are marked in
	 * lowres and composed again at full resolution when the drag ends. */
	int preview_level;
	int bd_level;
	uint8_t *lowres;
} CompCache;

void cache_init(CompCache *c, int w, int h);
void cache_free(CompCache *c);
void cache_invalidate(CompCache *c, Rect r);
void cache_invalidate_all(CompCache *c);
/* Recompose the dirty tiles (in parallel) and refresh their mips. Returns the document rect that
 * changed (empty if nothing did). */
Rect cache_update(CompCache *c, const Document *d);
/* While only layer li changes (a Move drag), compose each tile from li up over a kept composite of
 * the layers below it. Off when li is in a group, clipped, or 0. End it before anything else edits
 * the document; cache_free ends it too. */
void cache_backdrop_begin(CompCache *c, const Document *d, int li);
void cache_backdrop_end(CompCache *c);
/* The same when the layers at indices lo..hi may change: a group with its contents, several
 * selected layers, a layer inside a group. */
void cache_backdrop_begin_range(CompCache *c, const Document *d, int lo, int hi);
/* Counts the tiles of doc rect r that are clean (hit) or still dirty (miss), before an update. */
void cache_count_visible(const CompCache *c, Rect r);

#endif
