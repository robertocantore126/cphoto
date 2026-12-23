/* The distance fields the layer effects need, the ones PhotoCraft's effects/distance.rs computes:
 * the 5x5 chamfer (Photoshop's stroke corners measure 3.236 = sqrt(5) + 1 at offset (1, 3), not the
 * Euclidean 3.162, so a stroke drawn with the exact transform has rounder corners than Photoshop's),
 * and the chiselled bevel's fields, whose edge is placed by the anti-aliased coverage of the pixels
 * it crosses, at any angle, instead of following the pixel staircase. */
#ifndef PC_PSD_FX_DIST_H
#define PC_PSD_FX_DIST_H

#include "psd_fx_map.h"

/* Local coverage: the pixel's alpha over its 3x3 maximum, which separates an anti-aliased edge
 * from the fill's own opacity. */
FxMap fxmap_local_coverage(const FxMap *s);

/* Chamfer distance, seeded at the sub-pixel edge the coverage implies: positive inside the shape
 * (to_inside) or outside it, -0.5 on the near side. Exact up to `reach`; what is further away is
 * only known to be further, which lets the rows run in independent bands. */
FxMap fxmap_chamfer(const FxMap *s, bool to_inside, float reach);

/* The exact Euclidean distance, with the outside one seeded by the edge pixel's coverage as
 * PhotoCraft's dist_outside is (`d - 1/2 + (1 - alpha of the nearest covered pixel)`), so a soft
 * edge shifts the field by what its alpha says. */
FxMap fxmap_dist_exact(const FxMap *s, bool to_inside);

/* A sharp, anti-aliased edge pixel: where the straight edge crossing it sits and which way it
 * faces. Photographs and soft ramps have none. */
typedef struct {
	int w, h, n;
	uint32_t *slot;  /* w * h: 0, or the edge's index + 1 */
	uint32_t *px, *py;
	float *cov;
	float *off, *nx, *ny; /* signed offset from the pixel's centre, positive inside; unit normal */
} FxSharp;

FxSharp fxsharp_find(const FxMap *s);
void fxsharp_free(FxSharp *e);

/* The inside (to_inside) or outside distance of a chiselled bevel: refined to the edge's real
 * place within `reach` pixels of it, the plain transform further out. */
FxMap fxmap_bevel_dist(const FxMap *s, const FxSharp *e, bool to_inside, float reach);

#endif
