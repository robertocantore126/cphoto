/* Deferred surface operations (L0): a command replaces a surface by one whose tiles only know how to
 * compute their pixels (TileRecipe, spill.h) and returns at once. Drawing computes the tiles it shows,
 * the filler computes the others when the cores are idle and memory allows, and the rest is computed
 * when something reads it (a save, an export, a later edit). */
#ifndef PC_RASTER_DEFER_H
#define PC_RASTER_DEFER_H

#include "raster.h"

/* Compute the deferred ones of these tiles (NULLs allowed), on every core. */
void tiles_realize(Tile *const *tiles, int n);
void surface_realize(const Surface *s);

/* Writes r (inside one tile) of dst. dst holds only that tile, with src's pixels in it; src is the
 * whole surface as it was before the command. Runs on any thread: reads only src and params. */
typedef void (*DeferFn)(Surface *dst, const Surface *src, Rect r, const void *params);
typedef struct {
	DeferFn fn;
	const void *params;                 /* psize bytes, copied */
	size_t psize;
	void (*free_params)(void *params);  /* releases what the copy owns; may be NULL */
	bool all_tiles;                     /* also the tiles of area that src does not have */
	bool pointwise;                     /* a pixel depends on the same pixel only: equal tiles stay shared */
	bool cheap;                         /* computing again costs less than compressing */
	bool sampled;                       /* a pixel depends on the same pixel only (its place may matter): fn makes the small copy too */
	/* or: something close to the small copy of the tile (tile_mini), from src's; out starts as src's own */
	void (*rough_mini)(const Surface *src, int tx, int ty, uint8_t *out, const void *params);
} DeferOp;
/* s = op applied inside area; pixels outside area stay. */
void surface_defer_op(Surface *s, Rect area, const DeferOp *op);

/* For an operation that needs all of the picture for any pixel (raster_whole.c). fn changes s inside area, once, on
 * any thread, with par_for; it reads only s and params. The tiles have no small copy before that. */
typedef void (*WholeFn)(Surface *s, void *params);
typedef struct {
	WholeFn fn;
	const void *params;                 /* psize bytes, copied */
	size_t psize;
	void (*free_params)(void *params);  /* releases what the copy owns, as soon as fn is done; may be NULL */
	bool all_tiles;                     /* also the tiles of area that s does not have */
} WholeOp;
void surface_defer_whole(Surface *s, Rect area, const WholeOp *op);
bool defer_whole_busy(void);
void defer_whole_failed(void);      /* fn had no memory and left s as it was */
bool defer_whole_take_failure(void); /* since the last call */
void surface_defer_over(Surface *out, const Surface *s); /* surface_defer_from does it */

/* The pixel at (x, y) comes from (xx * x + xy * y + x0, yx * x + yy * y + y0); one of xx, xy and one
 * of yx, yy is 1 or -1, the others 0. */
typedef struct { int xx, xy, x0, yx, yy, y0; } PixMap;
/* s = its own pixels moved by m; clip (may be NULL): default pixels outside it. */
void surface_defer_map(Surface *s, PixMap m, const Rect *clip);
/* The same for a whole number of tiles or a small surface at once, and for a cut: tiles inside r stay shared. */
void surface_defer_shift(Surface *s, int dx, int dy);
/* The same with no tile made at all, for a layer of any size; nothing computes them before they are read. */
void surface_defer_move(Surface *s, int dx, int dy);
void surface_defer_crop(Surface *s, Rect r);
/* s in another pixel format, as surface_convert_format makes it (its empty tiles stay). */
void surface_defer_convert(Surface *s, PixelFormat fmt);
Rect pixmap_moved(PixMap m, Rect src); /* where the pixels of src end up */

/* For a command that makes its deferred tiles itself: a recipe with one reference (spill.h), and the
 * bytes of one tile of s, its default where it has none. */
TileRecipe *tile_recipe_new(void (*fn)(void *, int, int, uint8_t *), void (*free_ctx)(void *), void *ctx, bool cheap);
/* Something close to the small copy of a tile (tile_mini) of a warped or resized src, from src's: from gives the
 * place in src of (x, y), false outside it. For a recipe's mini, with its rough set. */
typedef bool (*MiniFrom)(const void *ctx, double x, double y, double *sx, double *sy);
void mini_sample(const Surface *src, MiniFrom from, const void *ctx, int tx, int ty, uint8_t *out);
/* s's tiles are deferred and read src's, a length there being scale times as long here at most, least at least. */
void surface_defer_from(Surface *s, const Surface *src, double scale, double least);
/* Before one more recipe on s: computes it when too many already stand on each other. */
enum { CHAIN_MOST = 16 };
void surface_chain_cut(const Surface *s);
void surface_tile_copy(const Surface *s, int tx, int ty, uint8_t *out);

/* Compute s's deferred tiles in the background: only while nothing on screen waits for the cores and
 * the memory budget has room, so it never pushes other tiles out. */
void defer_fill(const Surface *s);
/* These tiles before any other, replacing the last such list: what the screen is waiting for. */
void defer_fill_first(Tile *const *tiles, int n);
void defer_refine(Tile *t); /* it is on screen as its rough small copy: make that good some time, whatever the memory */
void defer_fill_stop(void); /* a document closes: drop what is queued */
bool defer_fill_busy(void);
void defer_fill_resume(void); /* a pending result is there: what stood on it can be computed */
/* While a stroke goes on, the tiles around the screen change with every dab: nothing computes them ahead. */
void defer_ahead_pause(bool on);
bool defer_ahead_paused(void);

#endif
