/* Sparse, copy-on-write tiled surfaces in any PixelFormat (port of photocraft-raster).
 *
 * A Surface is an infinite plane of 256x256 tiles. Missing tiles read as the surface's default
 * pixel (transparent for layers, 0 for selections). Tiles are reference-counted, so cloning a
 * surface is O(tiles) and mutation copies only the touched tiles: undo snapshots are cheap. */
#ifndef PC_RASTER_H
#define PC_RASTER_H

#include "color.h"

typedef struct Tile {
	volatile long refs;
	long pad;
	uint8_t data[];
} Tile;

typedef struct { int32_t x, y; Tile *t; } TileSlot;

typedef struct Surface {
	PixelFormat fmt;
	float def[MAX_CHANNELS];          /* default pixel, native channels */
	uint8_t defbytes[MAX_CHANNELS * 4];
	TileSlot *slots;                  /* open addressing, linear probing; t == NULL is empty */
	int cap, count;
} Surface;

void surface_init(Surface *s, PixelFormat fmt, const float *def);
void surface_free(Surface *s);
void surface_clone(Surface *dst, const Surface *src);   /* dst must be uninitialised or freed */
void surface_assign(Surface *dst, const Surface *src);  /* frees dst, then clones */
void surface_clear(Surface *s);                          /* drop every tile */

static inline size_t surface_tile_bytes(const Surface *s) { return (size_t)TILE_SIZE * TILE_SIZE * pf_bpp(s->fmt); }
static inline Rect tile_rect(int tx, int ty) { return rect_make(tx * TILE_SIZE, ty * TILE_SIZE, (tx + 1) * TILE_SIZE, (ty + 1) * TILE_SIZE); }

const uint8_t *surface_tile(const Surface *s, int tx, int ty);  /* NULL = default */
uint8_t *surface_tile_mut(Surface *s, int tx, int ty);           /* unique, created from default */
void surface_drop_tile(Surface *s, int tx, int ty);
bool surface_tile_shared(const Surface *a, const Surface *b, int tx, int ty); /* same tile object */

void surface_read_pixel(const Surface *s, int x, int y, float *px);
void surface_write_pixel(Surface *s, int x, int y, const float *px);
void surface_read_rgba(const Surface *s, int x, int y, float rgba[4]);
float surface_sample0(const Surface *s, int x, int y);  /* first channel (masks) */

/* Region transfer as straight RGBA f32, row-major, rect_w*rect_h*4 floats. */
void surface_read_rgba_region(const Surface *s, Rect r, float *out);
void surface_write_rgba_region(Surface *s, Rect r, const float *in);
/* First channel of a mask surface as f32, rect_w*rect_h floats. */
void surface_read_mask_region(const Surface *s, Rect r, float *out);
void surface_write_mask_region(Surface *s, Rect r, const float *in);

void surface_fill_rect(Surface *s, Rect r, const float *px);
Rect surface_tile_bounds(const Surface *s);    /* union of stored tiles */
Rect surface_content_bounds(const Surface *s); /* pixels that differ from the default */
void surface_prune(Surface *s);                /* drop tiles equal to the default pixel */
/* A copy of src moved by (dx, dy). dst must be uninitialised. */
void surface_translated(Surface *dst, const Surface *src, int dx, int dy);

/* Iterate stored tiles: for (int i = 0; i < s->cap; i++) if (s->slots[i].t) ... */

#endif
