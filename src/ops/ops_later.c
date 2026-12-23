/* Fill, gradient and pattern over a large area: a row function applied tile by tile when something reads it. */
#define PC_MEM_TAG MEM_SCRATCH
#include "ops.h"
#include "raster_defer.h"
#include <string.h>

#define LATER_MIN_PX (1 << 20) /* below it all of it is done at once */

typedef struct { RowFn fn; void *ctx; void (*free_ctx)(void *); bool has_sel; Surface sel; } LaterCtx;

static void later_free(void *p) {
	LaterCtx *c = p;
	if (c->free_ctx) c->free_ctx(c->ctx);
	xfree(c->ctx);
	if (c->has_sel) surface_free(&c->sel);
}

static void later_op(Surface *dst, const Surface *src, Rect r, const void *vp) {
	(void)src;
	const LaterCtx *c = vp;
	int w = rect_w(r);
	size_t n = (size_t)w * rect_h(r);
	float *px = xmalloc(n * 4 * sizeof(float)), *sel = c->has_sel ? xmalloc(n * sizeof(float)) : NULL;
	surface_read_rgba_region(dst, r, px);
	if (sel) surface_read_mask_region(&c->sel, r, sel);
	for (int y = r.y0; y < r.y1; y++) {
		size_t at = (size_t)(y - r.y0) * (size_t)w;
		c->fn(c->ctx, r.x0, y, w, px + at * 4, sel ? sel + at : NULL);
	}
	surface_write_rgba_region(dst, r, px);
	xfree(px);
	xfree(sel);
}

void ops_map_pixels_later(Document *d, Layer *l, Rect r, RowFn fn, const void *ctx, size_t size, void (*free_ctx)(void *), bool inside) {
	r = rect_isect(r, doc_bounds(d));
	void *copy = xmalloc(size);
	memcpy(copy, ctx, size);
	if (l->ox || l->oy || (int64_t)rect_w(r) * rect_h(r) < LATER_MIN_PX) {
		ops_map_pixels(d, l, r, fn, copy);
		if (free_ctx) free_ctx(copy);
		xfree(copy);
		return;
	}
	LaterCtx c = { fn, copy, free_ctx, d->has_selection, { 0 } };
	if (c.has_sel) surface_clone(&c.sel, &d->selection);
	int n = pf_channels(l->pixels.fmt);
	bool clear = l->pixels.fmt.alpha && l->pixels.def[n - 1] == 0.0f;
	if (inside && clear && l->pixels.count == 0) { later_free(&c); return; }
	surface_defer_op(&l->pixels, r, &(DeferOp){ .fn = later_op, .params = &c, .psize = sizeof c, .free_params = later_free,
		.all_tiles = !(inside && clear), .cheap = true, .sampled = true });
	defer_fill(&l->pixels);
}
