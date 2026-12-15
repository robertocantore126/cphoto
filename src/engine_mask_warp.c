/* A layer mask through a homography, fast enough for every step of a Free Transform drag: nearest
 * pixel, output tiles in parallel, and the mask's default wherever no stored tile maps (the
 * commit's engine_warp_mask_preserve keeps the default the same way, with filtered edges). The
 * preview of a fill, adjustment or group layer moves only its mask, as the commit does. */
#define PC_MEM_TAG MEM_TILE
#include "engine.h"
#include "job.h"
#include <math.h>
#include <string.h>

typedef struct {
	const Surface *src;
	Rect scb;              /* the source's stored content, layer space */
	Homography h, inv;     /* document space */
	int ox, oy, tx0, ty0, ntx;
	uint8_t def8;
	Tile **out;
} MaskWarpJob;

static void mask_warp_tile(void *ctx, int i) {
	MaskWarpJob *j = ctx;
	int tx = j->tx0 + i % j->ntx, ty = j->ty0 + i / j->ntx;
	/* the source footprint of this output tile: none of it stored -> the default, no tile */
	double u0 = 1e30, v0 = 1e30, u1 = -1e30, v1 = -1e30;
	for (int c = 0; c < 4; c++) {
		double x = (double)(tx + (c & 1)) * TILE_SIZE + j->ox, y = (double)(ty + (c >> 1)) * TILE_SIZE + j->oy, u, v;
		homography_apply(&j->inv, x, y, &u, &v);
		u0 = fmin(u0, u); v0 = fmin(v0, v); u1 = fmax(u1, u); v1 = fmax(v1, v);
	}
	j->out[i] = NULL;
	if (!(u1 >= u0) || !(v1 >= v0)) return;
	Rect fp = rect_make((int)fmax(-1e9, floor(u0)) - 1 - j->ox, (int)fmax(-1e9, floor(v0)) - 1 - j->oy,
		(int)fmin(1e9, ceil(u1)) + 1 - j->ox, (int)fmin(1e9, ceil(v1)) + 1 - j->oy);
	if (rect_is_empty(rect_isect(fp, j->scb))) return;
	Tile *t = tile_new((size_t)TILE_SIZE * TILE_SIZE);
	uint8_t *o = tile_pin_mut_discard(t);
	const double *m = j->inv.m;
	int cx = INT32_MIN, cy = INT32_MIN;
	Tile *ct = NULL;
	const uint8_t *cp = NULL;
	bool all_def = true;
	for (int y = 0; y < TILE_SIZE; y++) {
		double Y = (double)ty * TILE_SIZE + y + 0.5 + j->oy;
		for (int x = 0; x < TILE_SIZE; x++) {
			double X = (double)tx * TILE_SIZE + x + 0.5 + j->ox;
			double w = m[6] * X + m[7] * Y + m[8];
			uint8_t val = j->def8;
			if (fabs(w) > 1e-12) {
				double u = (m[0] * X + m[1] * Y + m[2]) / w - j->ox, v = (m[3] * X + m[4] * Y + m[5]) / w - j->oy;
				if (u >= j->scb.x0 && v >= j->scb.y0 && u < j->scb.x1 && v < j->scb.y1) {
					int sx = (int)floor(u), sy = (int)floor(v), stx = floor_div(sx, TILE_SIZE), sty = floor_div(sy, TILE_SIZE);
					if (stx != cx || sty != cy) {
						if (ct) tile_unpin(ct);
						cx = stx; cy = sty;
						ct = surface_tile_get(j->src, stx, sty);
						cp = ct ? tile_pin(ct) : NULL;
					}
					if (cp) val = cp[(size_t)(sy & (TILE_SIZE - 1)) * TILE_SIZE + (size_t)(sx & (TILE_SIZE - 1))];
				}
			}
			o[(size_t)y * TILE_SIZE + x] = val;
			if (val != j->def8) all_def = false;
		}
	}
	if (ct) tile_unpin(ct);
	tile_unpin_mut(t);
	if (all_def) { tile_release(t); return; }
	j->out[i] = t;
}

void engine_warp_mask_fast(const Surface *src, const Homography *h, int ox, int oy, Rect clip, Surface *out) {
	surface_init(out, src->fmt, src->def);
	Rect scb = surface_content_bounds(src);
	Homography inv;
	if (rect_is_empty(scb) || !homography_inverse(h, &inv)) return;
	if (src->fmt.mode != MODE_GRAYSCALE || src->fmt.sample != SAMPLE_U8 || src->fmt.alpha) { /* masks are G8; anything else: the commit's warp */
		surface_free(out);
		surface_clone(out, src);
		engine_warp_mask_preserve(out, h, INTERP_NEAREST);
		return;
	}
	/* where the stored content lands, in layer space, within clip */
	double x0 = 1e30, y0 = 1e30, x1 = -1e30, y1 = -1e30;
	double cs[4][2] = { { scb.x0, scb.y0 }, { scb.x1, scb.y0 }, { scb.x1, scb.y1 }, { scb.x0, scb.y1 } };
	for (int c = 0; c < 4; c++) {
		double x, y;
		homography_apply(h, cs[c][0] + ox, cs[c][1] + oy, &x, &y);
		x0 = fmin(x0, x); y0 = fmin(y0, y); x1 = fmax(x1, x); y1 = fmax(y1, y);
	}
	Rect dst = rect_isect(rect_make((int)fmax(-1e9, floor(x0)) - 1, (int)fmax(-1e9, floor(y0)) - 1, (int)fmin(1e9, ceil(x1)) + 1, (int)fmin(1e9, ceil(y1)) + 1), clip);
	dst = rect_make(dst.x0 - ox, dst.y0 - oy, dst.x1 - ox, dst.y1 - oy);
	if (rect_is_empty(dst)) return;
	int tx0 = floor_div(dst.x0, TILE_SIZE), ty0 = floor_div(dst.y0, TILE_SIZE);
	int ntx = floor_div(dst.x1 - 1, TILE_SIZE) - tx0 + 1, nty = floor_div(dst.y1 - 1, TILE_SIZE) - ty0 + 1;
	float d = src->def[0] < 0.0f ? 0.0f : src->def[0] > 1.0f ? 1.0f : src->def[0];
	MaskWarpJob j = { src, scb, *h, inv, ox, oy, tx0, ty0, ntx, (uint8_t)(d * 255.0f + 0.5f), NULL };
	j.out = xcalloc((size_t)ntx * nty, sizeof(Tile *));
	par_for(ntx * nty, mask_warp_tile, &j);
	for (int i = 0; i < ntx * nty; i++)
		if (j.out[i]) surface_put_tile(out, tx0 + i % ntx, ty0 + i / ntx, j.out[i]);
	xfree(j.out);
}
