/* M5: Content-Aware Fill. The masked pixels are rebuilt from the pixels around them by diffusion
 * (filters_m45.c, filter_inpaint_mask). It removes an object smoothly; it does not invent new
 * texture, so the status line and the report call it an approximation. */
#define PC_MEM_TAG MEM_DOC
#include "engine.h"
#include "filters.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

int m5_content_aware_fill(Session *s) {
	if (!s || !s->doc) return 0;
	Document *d = s->doc;
	int idx = d->active;
	if (idx < 0 || idx >= d->nlayers) return 0;
	if (!d->has_selection) { snprintf(s->status, sizeof s->status, "Content-Aware Fill: make a selection first"); return 0; }
	session_auto_rasterize(s); /* a placed image becomes pixels first */
	if (!doc_layer_can(d, idx, LOCK_ACT_PAINT, false)) { session_auto_raster_settle(s, false); return 0; }
	Layer *l = doc_layer_mut(d, idx);
	if (l->kind != LAYER_RASTER) {
		snprintf(s->status, sizeof s->status, "Content-Aware Fill: rasterize the layer first");
		session_auto_raster_settle(s, false);
		return 0;
	}
	Rect b = rect_isect(surface_content_bounds(&l->pixels), doc_bounds(d));
	if (rect_is_empty(b)) { session_auto_raster_settle(s, false); return 0; }
	int w = rect_w(b), h = rect_h(b);
	float *src = xmalloc((size_t)w * h * 4 * sizeof(float));
	surface_read_rgba_region(&l->pixels, b, src);
	float *sel = xmalloc((size_t)w * h * sizeof(float));
	surface_read_mask_region(&d->selection, b, sel);
	uint8_t *mask = xmalloc((size_t)w * h);
	int inside = 0;
	for (size_t i = 0; i < (size_t)w * h; i++) { mask[i] = sel[i] >= 0.5f; inside += mask[i] != 0; }
	xfree(sel);
	if (inside == 0) {
		xfree(mask); xfree(src);
		snprintf(s->status, sizeof s->status, "Content-Aware Fill: the selection is empty here");
		session_auto_raster_settle(s, false);
		return 0;
	}
	float *dst = xmalloc((size_t)w * h * 4 * sizeof(float));
	filter_inpaint_mask(src, dst, w, h, mask, 240);
	surface_write_rgba_region(&l->pixels, b, dst);
	xfree(mask); xfree(dst); xfree(src);
	session_invalidate_layer(s, l);
	history_push(s, "Content-Aware Fill");
	session_auto_raster_settle(s, false);
	snprintf(s->status, sizeof s->status,
		"Content-Aware Fill: %d pixels rebuilt by diffusion (approximation: no new texture)", inside);
	return inside;
}
