/* Single-channel float maps for the layer effects (psd_fx_*.c): the shape's alpha, the distance
 * fields, the tent blur, the contour tables and the gradient sampling PhotoCraft uses
 * (crates/compose/src/effects/{blur,distance,paint}.rs). A map is w x h row-major over one
 * rectangle of the document. */
#ifndef PC_PSD_FX_MAP_H
#define PC_PSD_FX_MAP_H

#include "base.h"
#include "psd_fx.h"

typedef struct { int w, h; float *v; } FxMap;

FxMap fxmap_new(int w, int h, float fill);
void fxmap_free(FxMap *m);
/* Copies into a map of the same size (which must already be allocated). */
void fxmap_copy(FxMap *dst, const FxMap *src);
float fxmap_at(const FxMap *m, int x, int y); /* 0 outside */
/* The same, reading `outside` past the edges (fxmap_shift's sampler). */
float fxmap_at_o(const FxMap *m, int x, int y, float outside);
/* Bilinear shift by (dx, dy), reading `outside` past the edges. */
void fxmap_shift(FxMap *dst, const FxMap *src, float dx, float dy, float outside);
/* Two box passes of `width` along each axis (Photoshop's soft falloff). */
void fxmap_tent(FxMap *m, float width);
/* Signed distance to the nearest pixel of the shape (to_inside) or outside it: positive where the
 * pixel is on the far side, -0.5 on the near one, half a pixel off as PhotoCraft's. */
FxMap fxmap_dist(const FxMap *s, bool to_inside);
/* Grows the shape by r pixels, keeping its soft edge. */
void fxmap_dilate(FxMap *m, float r);

/* A 256-entry table from a contour's points (piecewise linear); 0 when it is the identity. */
int fx_contour_lut(const FxContour *c, float *lut);
float fx_lut(const float *lut, float v);
/* A glow's contour applied over its Range: `contour(min(v / range, 1))`; 0 when the identity. */
int fx_lut_ranged(const FxContour *c, float range, float *lut);
/* Satin's transfer, read from the contour's far end; 0 when the identity. */
int fx_lut_satin(const FxContour *c, float lut[256]);

void fx_gradient_sample(const FxGradient *g, float t, float rgba[4]);
/* Gradient parameter t (0..1) for a pixel of `bounds`. */
float fx_gradient_t(const FxGradient *g, float x, float y, Rect bounds);
/* Deterministic per-pixel noise in 0..1 (paint.rs hash_noise). */
float fx_hash(int x, int y);

#endif
