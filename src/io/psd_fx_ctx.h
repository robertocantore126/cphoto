/* What one layer's effects are painted from (psd_fx_paint.c, psd_fx_fill.c). */
#ifndef PC_PSD_FX_CTX_H
#define PC_PSD_FX_CTX_H

#include "psd_fx.h"
#include "psd_fx_map.h"

typedef struct {
	const Layer *src;
	const Document *d;
	Rect r;      /* document rect the maps cover */
	Rect sb;     /* the layer's own bounds: the frame an overlay's gradient runs in */
	int w, h;
	FxMap shape;
	FxMap dist_in, dist_out;
	bool has_dist_in, has_dist_out;
	const FxMap *stroke_d;
	bool stroke_in;
	double ax, ay; /* where linked patterns tile from: fxrp, else the shape's top-left */
	uint64_t shape_key;
} Ctx;

/* How far a stroke reaches inside and outside the edge. */
static inline void stroke_widths(const FxEffect *e, float *in_w, float *out_w) {
	*in_w = e->stroke_pos == FX_STROKE_OUTSIDE ? 0.0f : e->stroke_pos == FX_STROKE_CENTER ? e->size * 0.5f : e->size;
	*out_w = e->stroke_pos == FX_STROKE_INSIDE ? 0.0f : e->stroke_pos == FX_STROKE_CENTER ? e->size * 0.5f : e->size;
}

/* Writes colour x coverage over the rect; tiles with no coverage are not created. */
void fx_fill_plane(FxPlane *p, const Ctx *c, const FxMap *m, const float rgb[3], const FxGradient *grad, const FxEffect *pat_fx);

#endif
