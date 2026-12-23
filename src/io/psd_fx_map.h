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
/* fn(ctx, y0, y1) over bands of the rows [0, h), on every core: each writes only its own rows. */
typedef void (*FxRowsFn)(void *ctx, int y0, int y1);
void fx_rows(int w, int h, FxRowsFn fn, void *ctx);
/* Copies into a map of the same size (which must already be allocated). */
void fxmap_copy(FxMap *dst, const FxMap *src);
float fxmap_at(const FxMap *m, int x, int y); /* 0 outside */
/* The same, reading `outside` past the edges (fxmap_shift's sampler). */
float fxmap_at_o(const FxMap *m, int x, int y, float outside);
/* Bilinear shift by (dx, dy), reading `outside` past the edges. */
void fxmap_shift(FxMap *dst, const FxMap *src, float dx, float dy, float outside);
/* Two box passes of `width` along each axis (Photoshop's soft falloff). */
void fxmap_tent(FxMap *m, float width);
/* Dedicated 3-tap [0.25, 0.5, 0.25] kernel for Size = 1 soft effects. */
void fxmap_size_one_blur(FxMap *m);
/* Signed distance to the nearest pixel of the shape (to_inside) or outside it: positive where the
 * pixel is on the far side, -0.5 on the near one, half a pixel off as PhotoCraft's. */
FxMap fxmap_dist(const FxMap *s, bool to_inside);
/* Grows the shape by r pixels, keeping its soft edge. */
void fxmap_dilate(FxMap *m, float r);
/* Photoshop-measured coverage noise (dropout + boost on falloffs, multiplicative on solid). */
void fxmap_noise(FxMap *m, float amount, int x0, int y0);

#define FX_LUT_LEN 4096

/* A 4096-entry table from a contour's points (natural cubic spline with sharp corners); 0 when identity. */
int fx_contour_lut(const FxContour *c, float *lut);
float fx_lut(const float *lut, float v);
void fxmap_apply_lut(FxMap *m, int has, const float *lut);
void fxmap_knockout(FxMap *m, const FxMap *shape, float see_through);
/* A glow's contour applied over its Range: `contour(min(v / range, 1))`; 0 when the identity. */
int fx_lut_ranged(const FxContour *c, float range, float *lut);
/* Complete glow coverage transfer LUT (softer_edge / high-contour reach cap); 0 when identity. */
int fx_lut_glow(const FxEffect *e, bool inner, float lut[FX_LUT_LEN]);
/* Satin's transfer, read from the contour's far end; 0 when the identity. */
int fx_lut_satin(const FxContour *c, float lut[FX_LUT_LEN]);

/* Sub-pixel offset (-1/3 px) for Anti-aliased Shadows, Glows, and Satin on measured presets. */
float fx_aa_shift(bool on, const FxContour *c, float size, float spread);
float fx_satin_aa_shift(bool on, const FxContour *c, float size);
/* Shape Burst gradient position t in 0..1 at distance e from a stroke's outer border. */
float fx_shape_burst_t(float e, float width, bool center);

void fx_gradient_sample(const FxGradient *g, float t, float rgba[4]);
/* Gradient parameter t (0..1) for a pixel of `bounds`. */
float fx_gradient_t(const FxGradient *g, float x, float y, Rect bounds);
/* Deterministic per-pixel noise in 0..1 (paint.rs hash_noise). */
float fx_hash(int x, int y);

/* Pattern placement & antialiased bilinear sampling (photocraft-compose pattern.rs). */
typedef struct { double ox, oy, c, s, inv; int taps; } FxPatPlace;
FxPatPlace fx_pat_place(double ax, double ay, bool link, const float phase[2], float scale, float angle);
void fx_pat_sample(const DocPattern *t, const FxPatPlace *p, int x, int y, float out[4]);

#endif
