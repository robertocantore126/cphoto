/* Shared by ops_transform.c (the samplers) and ops_transform_warp.c (whole surfaces). */
#ifndef PC_OPS_WARP_H
#define PC_OPS_WARP_H
#include "ops.h"

typedef struct { Rect r, cb; float *buf; Tile *tile; } WarpTileOut;

typedef struct {
	const Surface *src;
	Rect src_rect;
	Homography inv;
	InterpMode interp;
	bool has_side, has_front, crop_bilinear;
	double side, w_lo, front;
	int n, a, b0;
	const Rect *tiles;
	WarpTileOut *out;
	Interrupt intr;
} WarpJob;

double ops_front_side(const Homography *h, double x0, double y0, double x1, double y1);
bool ops_corner_bounds(const double corners[4][2], Rect *out);
Rect ops_warp_tile_footprint(const WarpJob *j, Rect t);
void ops_warp_tile_worker(void *ctx, int idx); /* tiles[b0 + idx] into out[idx] */
bool ops_warp_prereduce(const Surface **cur, Rect *src_rect, Homography *h, InterpMode interp, const Rect *clip, const Rect *canvas, Surface *reduced);

#endif
