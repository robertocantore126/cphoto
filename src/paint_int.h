/* Shared by the brush's files: paint.c (strokes and blending), paint_dab.c (the tip), paint_late.c (which tile when). */
#ifndef PC_PAINT_INT_H
#define PC_PAINT_INT_H

#include "paint.h"
#include "spill.h"

typedef struct CovSlab { struct CovSlab *next; float pad[14]; float v[]; } CovSlab;
void paint_slabs_free(CovSlab *s);

typedef struct {
	Rect r; /* the pixels it may reach, not clipped */
	float cx, cy, radius, ceil_, flow, ca, sa, inv_rnd;
	bool ellip;
} PaintDab;
void paint_dab_place(PaintDab *d, const BrushSettings *b, double x, double y); /* radius set: fills cx, cy, r */
bool paint_dab_meets(const PaintDab *d, const BrushSettings *b, Rect r);
/* Adds d to s's coverage inside sub, at most one canvas tile (in s's pixels: see mini). New coverage tiles go to slabs. */
void paint_dab_cover(const StrokeRenderer *s, const PaintDab *d, Rect sub, CovSlab **slabs);

/* dst, a tile holding pre (NULL: the default) outside tr: the stroke's coverage blended over pre inside tr. */
void paint_blend_tile(const StrokeRenderer *s, const uint8_t *pre, uint8_t *dst, Rect tr);
bool paint_cov_any(const StrokeRenderer *s, Rect r); /* some coverage tile of r was made */
bool paint_tiles_direct(const StrokeRenderer *s, const Surface *target); /* paint_blend_tile knows the format */

void paint_late_begin(StrokeRenderer *s, Surface *target); /* before the dabs of a pointer sample */
void paint_late_push(StrokeRenderer *s, const PaintDab *d);
bool paint_late_flush(StrokeRenderer *s, Rect dmg, Surface *target); /* false: only the coverage is done */
void paint_late_end(StrokeRenderer *s);

#endif
