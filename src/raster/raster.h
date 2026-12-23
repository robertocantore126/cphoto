/* Sparse, copy-on-write tiled surfaces in any PixelFormat (port of photocraft-raster).
 *
 * A Surface is an infinite plane of 256x256 tiles. Missing tiles read as the surface's default
 * pixel (transparent for layers, 0 for selections). Tiles are reference-counted, so cloning a
 * surface is O(tiles) and mutation copies only the touched tiles: undo snapshots are cheap.
 *
 * Tile bytes may live on the scratch disk (spill.h): code outside this file reads and writes them
 * through the region functions below, or pins a tile (tile_pin / tile_pin_mut) for the time it
 * uses the bytes. A pointer kept after the unpin is invalid. */
#ifndef PC_RASTER_H
#define PC_RASTER_H

#include "color.h"
#include "spill.h"

typedef struct { int32_t x, y; Tile *t; } TileSlot;
typedef struct SurfacePyr SurfacePyr;

typedef struct Surface {
	PixelFormat fmt;
	float def[MAX_CHANNELS];          /* default pixel, native channels */
	uint8_t defbytes[MAX_CHANNELS * 4];
	TileSlot *slots;                  /* open addressing, linear probing; t == NULL is empty */
	volatile long *slot_refs;         /* CoW refcount for slots table (NULL when slots == NULL) */
	SurfacePyr *pyr;                  /* D5: optional 1/4 + 1/16 RGBA8 pyramid (refcounted) */
	uint64_t ver;                     /* C0: bumped on every surface mutation (tile_mut/clear/assign) */
	int cap, count;
	bool may_defer;                   /* some tiles may still be recipes (raster_defer.h); copies keep it */
	/* of those recipes (surface_defer_from): how deep they may stand on each other; their small copies show content at
	 * most slack pixels from where it is (SLACK_UNKNOWN: maybe further); 255 * (1 - the scale they made smaller by) */
	uint8_t chain, slack, shrunk;
} Surface;

SurfacePyr *surface_pyr_retain(SurfacePyr *p);
void surface_pyr_release(SurfacePyr *p);
void surface_pyr_inval_tile(Surface *s, int tx, int ty);
void surface_pyr_ensure(const Surface *s);
bool surface_pyr_read_step(const Surface *s, int x0, int y0, int w, int h, int step, float *out);
void surface_pyr_build_lvl1(const Surface *s, Surface *out_lvl1);
void surface_pyr_set_lvl1(Surface *s, Surface *lvl1_take);
Surface *surface_pyr_alloc_lvl1(Surface *s);
bool surface_pyr_has_lvl1(const Surface *s);

void surface_init(Surface *s, PixelFormat fmt, const float *def);
void surface_free(Surface *s);
void surface_clone(Surface *dst, const Surface *src);   /* dst must be uninitialised or freed */
void surface_assign(Surface *dst, const Surface *src);  /* frees dst, then clones */
void surface_clear(Surface *s);                          /* drop every tile */

static inline size_t surface_tile_bytes(const Surface *s) { return (size_t)TILE_SIZE * TILE_SIZE * pf_bpp(s->fmt); }
static inline Rect tile_rect(int tx, int ty) { return rect_make(tx * TILE_SIZE, ty * TILE_SIZE, (tx + 1) * TILE_SIZE, (ty + 1) * TILE_SIZE); }

Tile *surface_tile_get(const Surface *s, int tx, int ty);  /* NULL = default; pin to read */
static inline bool surface_has_tile(const Surface *s, int tx, int ty) { return surface_tile_get(s, tx, ty) != NULL; }

/* Cached per-tile metadata keyed by Tile->seq (PhotoCraft bounds.rs / K1 / K3 / K6). */
typedef struct {
	uint16_t nz_x0, nz_y0, nz_x1, nz_y1; /* bbox of pixels with alpha/mask > 0 (empty if x1 <= x0) */
	uint16_t nd_x0, nd_y0, nd_x1, nd_y1; /* bbox of pixels != surface default (empty if x1 <= x0) */
	bool opaque;                         /* all pixels have max alpha */
	bool uniform;                        /* all pixels identical */
	uint8_t uniform_px[16];              /* encoded pixel value when uniform == true */
	uint64_t cell_nonempty;              /* X2: 8x8 grid of 32x32 cells, bit=1 if any alpha > 0 */
	uint64_t cell_opaque;                /* X2: 8x8 grid of 32x32 cells, bit=1 if all alpha == 255 */
} TileMeta;

void tile_meta_get(const Surface *s, Tile *t, TileMeta *out);
bool tile_meta_known(const Surface *s, Tile *t, TileMeta *out);
Rect surface_nonzero_bounds_in(const Surface *s, Rect lr);
Tile *surface_tile_mut(Surface *s, int tx, int ty);   /* unique, created from default; pin_mut to write */
/* The same in two halves, for many tiles at once: claim each on the thread that owns the surface, then fill them on any threads.
 * Until it is filled nobody may read the tile. */
typedef struct { Tile *from; bool todo; } TileFill;
Tile *surface_tile_claim(Surface *s, int tx, int ty, TileFill *fill);
void surface_tile_fill(const Surface *s, Tile *t, TileFill *fill);
void surface_drop_tile(Surface *s, int tx, int ty);
void surface_put_tile(Surface *s, int tx, int ty, Tile *t); /* takes the caller's reference */
void surface_put_tile_raw(Surface *s, int tx, int ty, Tile *t); /* initial load: preserves pyr */
bool surface_tile_shared(const Surface *a, const Surface *b, int tx, int ty); /* same tile object */

void surface_read_pixel(const Surface *s, int x, int y, float *px);
void surface_write_pixel(Surface *s, int x, int y, const float *px);
void surface_read_rgba(const Surface *s, int x, int y, float rgba[4]);
float surface_sample0(const Surface *s, int x, int y);  /* first channel (masks) */

/* Region transfer in the surface's native channels, row-major, rect_w*rect_h*pf_channels(s->fmt) floats. */
void surface_read_region(const Surface *s, Rect r, float *out);
void surface_write_region(Surface *s, Rect r, const float *in);
/* True if any tile intersecting r is stored (non-default). */
bool surface_has_tiles_in(const Surface *s, Rect r);
/* Convert src into dst with format fmt (dst must be uninitialised or freed). */
void surface_convert_format(Surface *dst, const Surface *src, PixelFormat fmt);

/* Region transfer as straight RGBA f32, row-major, rect_w*rect_h*4 floats. */
void surface_read_rgba_region(const Surface *s, Rect r, float *out);
void raster_unpack_rgba8_avx2(float *o, const uint8_t *p, int n);
void raster_pack_rgba8_simd(uint8_t *p, const float *in, int n);
void surface_write_rgba_region(Surface *s, Rect r, const float *in);

/* babl-style row-conversion dispatch and single-tile zero-copy read (raster_conv.c). */
typedef void (*RasterRowToRgbaFn)(float *out, const uint8_t *src, int count);
typedef void (*RasterRowFromRgbaFn)(uint8_t *dst, const float *in, int count);
RasterRowToRgbaFn raster_row_to_rgba_fn(PixelFormat f);
RasterRowFromRgbaFn raster_row_from_rgba_fn(PixelFormat f);

typedef struct { Tile *tile; const uint8_t *px; int stride_bytes, bpp; } SurfaceLinearPin;
bool surface_linear_pin_ro(const Surface *s, Rect r, SurfaceLinearPin *out);
void surface_linear_unpin_ro(SurfaceLinearPin *pin);
Tile *raster_pack_rgba8_tile(const float *in, Rect tr);
Tile *raster_pack_ga8_tile(const float *in, Rect tr);
void surface_mark_cold(const Surface *s);
/* First channel of a mask surface as f32, rect_w*rect_h floats. */
void surface_read_mask_region(const Surface *s, Rect r, float *out);
void surface_write_mask_region(Surface *s, Rect r, const float *in);
/* src, a whole straight RGBA8 tile: each 2^level x 2^level pixels averaged by their alpha into one (level 1 to 3). */
void tile_downsample_rgba8(const uint8_t *src, uint8_t *dst, int level);
/* Nearest-pixel reductions for previews: the samples at (x0 + i*step, y0 + j*step), i < w, j < h,
 * as the region reads give them (straight RGBA f32 / first channel f32), one pin per tile. */
void surface_read_rgba_step(const Surface *s, int x0, int y0, int w, int h, int step, float *out);
void surface_read_mask_step(const Surface *s, int x0, int y0, int w, int h, int step, float *out);
void surface_write_rgba_step(Surface *s, int x0, int y0, int w, int h, int step, const float *in);
void surface_write_rgba_step_sparse(Surface *s, int x0, int y0, int w, int h, int step, const float *in);

/* Fully covered tiles share one tile (photocraft-raster fill_rect): a solid fill costs one tile
 * however large r is, and copy-on-write splits a tile off when it is edited. */
void surface_fill_rect(Surface *s, Rect r, const float *px);

/* Uniform tiles: every tile holding one
 * pixel value throughout is replaced by the interner's tile for that value, so a white background,
 * an opaque mask or a solid fill costs one tile across every surface sharing the interner. */
#define INTERN_MAX 64
typedef struct {
	int n;
	uint8_t ht[128]; /* P6.4: open-addressed hash table storing index+1 (0 = empty) */
	struct { uint32_t len; uint8_t px[MAX_CHANNELS * 4]; Tile *t; } e[INTERN_MAX];
} TileInterner;
void interner_free(TileInterner *in);   /* drops the interner's references, not the tiles in use */
/* Returns the tiles that now share an interned tile. */
int surface_share_uniform(Surface *s, TileInterner *in);
/* The same for the tiles that meet r only (after an edit confined to r). */
int surface_share_uniform_in(Surface *s, Rect r, TileInterner *in);
/* One encoded pixel repeated over a whole tile of bpp bytes per pixel. */
bool tile_bytes_uniform(const uint8_t *d, int bpp);
/* The interned tile for one encoded pixel (created full of it on first use); a new reference. */
Tile *interner_tile(TileInterner *in, const Surface *s, const uint8_t *px);
/* Every pixel of r has alpha 1 as the region readers convert it (no alpha channel: true). */
bool surface_region_opaque(const Surface *s, Rect r);
/* The same for a view that reads one pixel in step x step: decided from the pixels it reads when they are in the
 * small copies (step a multiple of MINI_STEP), so no tile is unpacked or computed for it. */
bool surface_step_opaque(const Surface *s, Rect r, int step);
Rect surface_step_nonzero_bounds(const Surface *s, Rect r, int step); /* may be larger than needed, never smaller */
Rect surface_tile_bounds(const Surface *s);    /* union of stored tiles */
Rect surface_content_bounds(const Surface *s);
/* Some tiles are still to be computed, by more than a read of them would cost. */
bool surface_waits(const Surface *s);
enum { SLACK_UNKNOWN = 255 };
/* The next two never compute a tile that waits; without such tiles they are the content bounds.
 * Outer: no content outside it. Seen: what the small copies show, a few pixels off, never empty when there is something. */
Rect surface_bounds_outer(const Surface *s);
void surface_bounds_outer_set(const Surface *s, Rect b);
Rect surface_bounds_seen(const Surface *s);
/* For a recipe that has to know where the content of s ends: outer is there at once, exact is worked out by the first tile
 * that needs it. holds: r lies inside the content's box, whatever that is exactly. Any thread. */
typedef struct SurfaceBox SurfaceBox;
SurfaceBox *surface_box_new(const Surface *s, bool covered); /* covered: clear pixels are no content, whatever their colour */
SurfaceBox *surface_box_known(Rect r);
SurfaceBox *surface_box_retain(SurfaceBox *b);
void surface_box_release(SurfaceBox *b);
Rect surface_box_outer(const SurfaceBox *b);
bool surface_box_holds(SurfaceBox *b, Rect r); /* r is well inside the content, wherever exactly that ends */
Rect surface_box_exact(SurfaceBox *b); /* pixels that differ from the default; kept per version */
void surface_bounds_moved(const Surface *dst, const Surface *src, int dx, int dy);
bool surface_bounds_known(const Surface *s, Rect *b); /* true when they are known without reading pixels */
void surface_bounds_set(const Surface *s, Rect b); /* dst is src moved: its bounds too */
void surface_prune(Surface *s);                /* drop tiles equal to the default pixel */
/* A copy of src moved by (dx, dy). dst must be uninitialised. */
void surface_translated(Surface *dst, const Surface *src, int dx, int dy);
void surface_translated_par(Surface *dst, const Surface *src, int dx, int dy);
void surface_insert_tile_raw(Surface *s, int tx, int ty, Tile *t);

/* Iterate stored tiles: for (int i = 0; i < s->cap; i++) if (s->slots[i].t) ... */

#endif
