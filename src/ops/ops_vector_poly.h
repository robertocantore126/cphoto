/* A path as straight pieces: shared by the files that draw, measure and hit vector shapes (ops_vector*.c). */
#ifndef PC_OPS_VECTOR_POLY_H
#define PC_OPS_VECTOR_POLY_H

#include "ops_vector.h"

typedef struct { float x, y; } VPt;
typedef struct { VPt *pts; int n, cap; bool closed; uint8_t op, rule; } Poly; /* op/rule: PathOp, PathFillRule */

void vec_flatten(const PathSubpath *sp, Poly *pl); /* reuses pl's memory */
void vec_polys_build(const PathData *pd, Poly *polys, int *np); /* PATH_MAX_SUBPATHS places */
void vec_polys_free(Poly *polys, int np);
bool vec_polys_in(const Poly *polys, int np, float px, float py);
float vec_seg_dist(float px, float py, float x0, float y0, float x1, float y1, float *along); /* along: 0..1, where on it */

/* The paths of the shapes that have more to say than a rectangle (ops_vector_kinds.c). */
bool vec_kind_path(const ShapeData *sd, float cx, float cy, float rx, float ry, PathData *out);
void vec_path_turn(PathData *pd, float cx, float cy, float rad);
static inline void vec_anchor(PathAnchor *a, float x, float y, float ix, float iy, float ox, float oy, bool hi, bool ho, bool sm) {
	a->ax = x; a->ay = y; a->ix = ix; a->iy = iy; a->ox = ox; a->oy = oy;
	a->has_in = hi; a->has_out = ho; a->smooth = sm;
}

#endif
