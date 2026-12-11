/* M5: Edit > Content-Aware Fill, as PhotoCraft's content_aware.rs fill with its defaults: the
 * selection is completed patch by patch (inpaint.c, PatchMatch + voting, coarse to fine) from
 * Photoshop's sampling window around it, with the Default colour adaptation; a membrane where
 * nothing in the window can be copied. Not ported: the Auto sampling area (the whole window is
 * the source) and the rotation / scale / mirror variants, which have no options here. */
#define PC_MEM_TAG MEM_DOC
#include "engine.h"
#include "filters.h"
#include "inpaint.h"
#include "paint.h"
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
	Rect canvas = doc_bounds(d);
	Rect hole = rect_isect(surface_content_bounds(&d->selection), canvas);
	Rect b = inpaint_sampling_window(hole, canvas);
	int w = rect_w(b), h = rect_h(b), inside = 0;
	size_t n = (size_t)w * h;
	float *sel = rect_is_empty(b) ? NULL : xmalloc(n * sizeof(float));
	uint8_t *px = sel ? xmalloc(n) : NULL;
	if (sel) {
		surface_read_mask_region(&d->selection, b, sel);
		for (size_t i = 0; i < n; i++) { bool in = sel[i] >= 0.5f; px[i] = in ? IPX_HOLE : IPX_SOURCE; inside += in; }
	}
	xfree(sel);
	if (inside == 0) {
		xfree(px);
		snprintf(s->status, sizeof s->status, "Content-Aware Fill: the selection is empty here");
		session_auto_raster_settle(s, false);
		return 0;
	}
	float *img = xmalloc(n * 4 * sizeof(float));
	surface_read_rgba_region(&l->pixels, b, img);
	InpaintParams p;
	inpaint_params_default(&p);
	p.adapt = inpaint_color_level(1);   /* FillOptions::default: colour adaptation "default" */
	bool copied = inpaint_complete(w, h, 4, img, px, &p);
	if (!copied) {   /* nothing to copy from in the window: the membrane */
		uint8_t *mask = xmalloc(n);
		for (size_t i = 0; i < n; i++) mask[i] = px[i] == IPX_HOLE;
		float *m = xmalloc(n * 4 * sizeof(float));
		poisson_membrane_fill(w, h, 4, img, mask, m);
		for (size_t i = 0; i < n; i++) if (mask[i]) memcpy(img + i * 4, m + i * 4, 4 * sizeof(float));
		xfree(m); xfree(mask);
	}
	for (size_t i = 0; i < n * 4; i++) img[i] = img[i] < 0.0f ? 0.0f : img[i] > 1.0f ? 1.0f : img[i];
	surface_write_rgba_region(&l->pixels, b, img);
	xfree(px); xfree(img);
	session_invalidate_layer(s, l);
	history_push(s, "Content-Aware Fill");
	session_auto_raster_settle(s, false);
	snprintf(s->status, sizeof s->status, copied ? "Content-Aware Fill: %d pixels filled from the surroundings"
		: "Content-Aware Fill: %d pixels filled by a membrane (nothing to copy from)", inside);
	return inside;
}
