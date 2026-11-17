/* CPU compositor (port of photocraft-compose's reference path for pixel layers) and the
 * display cache: the composite kept as premultiplied RGBA8 per 256-tile, plus a mip pyramid
 * so a zoomed-out view samples a few pixels per screen pixel, not hundreds. */
#ifndef PC_COMPOSE_H
#define PC_COMPOSE_H

#include "doc.h"

/* Straight RGBA f32 of the visible layer stack over transparency, rect_w*rect_h*4 floats. */
void compose_region(const Document *d, Rect r, float *out);
void compose_region_bits(const Document *d, Rect r, float *out, const uint64_t *bits, int words);
void compose_range_bits(const Document *d, int start_li, int end_li, Rect r, float *out, float *base_alpha, const uint64_t *bits, int words);
int compose_first_layer_bits(const Document *d, Rect r, const uint64_t *bits, int words);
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
void compose_blend_normal_sse(float *out, const float *src, int w, int h, float opacity);
void compose_store_premul_rgba8(uint8_t *base, int stride, int ox, int oy, int w, int h, const float *buf);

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
	size_t bd_tile_floats;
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
	/* D1: tiled display cache for giant documents (>512 MB mip pyramid). */
	int dense_from;    /* finest level kept densely in lvl[] (0 when doc fits) */
	Rect view_rect;    /* last visible doc rect (for progressive priority) */
	uint8_t *bg_dirty; /* per level-0 tile: 1 if dense_from needs background recompose */
	void *tile_cache;  /* CompTileCache* for LRU tiles at levels 0..dense_from-1 */
	/* progressive display: per tile, the level its pixels were composed at when coarser than 0
	 * (refined later by cache_refine_step); the canvas turns it on each frame */
	uint8_t *pending;
	bool progressive;
	float refine_ms;   /* measured wall time per refined tile */
	Rect refined;      /* recomposed outside cache_update; the next update reports it */
	Rect refine_area;  /* refined at level 0, its shown levels still the preview until all are done */
	int idx_nlayers, idx_tw, idx_th, idx_words;
	uint64_t *idx_tiles;
	bool idx_dirty;
	bool idx_bd_dirty;
	int bd_lo, bd_hi;
	float slice_ms;    /* if > 0, cache_update yields after this many ms and sets slice_pending */
	bool slice_pending;
	void *async;       /* CompAsync*: off-UI-thread background refinement worker */
} CompCache;

#define COMP_CACHE_MAX_BYTES (512ULL << 20)
#define COMP_DENSE_BUDGET    (384ULL << 20)
size_t cache_budget_bytes(void);
const uint8_t *cache_tile_ptr(const CompCache *c, int level, int tx, int ty);
const uint8_t *cache_px(const CompCache *c, int level, int x, int y);
bool cache_step_bg(CompCache *c, const Document *d, int max_tiles);
bool cache_bg_pending(const CompCache *c); /* refinement left: the app keeps its timer running */
bool cache_refine_pending(const CompCache *c);
bool cache_refine_step(CompCache *c, const Document *d, double budget_ms);
void cache_refine_all(CompCache *c, const Document *d);
void cache_async_kick(CompCache *c, const Document *d);
void cache_async_wait(CompCache *c);
void cache_async_stop(CompCache *c);
bool cache_async_poll(CompCache *c);
bool cache_async_busy(const CompCache *c);
bool cache_async_cancelled(const CompCache *c);
void comp_tile_cache_free(CompCache *c);
void comp_tile_cache_inval(CompCache *c, Rect r);
void comp_tile_cache_inval_all(CompCache *c);
uint8_t *comp_tile_cache_put(CompCache *c, int level, int tx, int ty);
void cache_compose_level_tile(CompCache *c, const Document *d, int tx, int ty, int L, uint8_t *dst, int dst_stride);
const uint64_t *cache_tile_bits(const CompCache *c, const Document *d, int tx, int ty, int L, uint64_t *tmp, int tmp_words);
void cache_refresh_mips(CompCache *c, int L, Rect changed);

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
