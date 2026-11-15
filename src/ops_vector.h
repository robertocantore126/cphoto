/* Vector path flattening, shape-to-path generation, and rasterization (TO8/TO9). */
#ifndef PC_OPS_VECTOR_H
#define PC_OPS_VECTOR_H

#include "ops.h"

void op_shape_to_path(const ShapeData *sd, PathData *out);
Rect op_path_bounds(const PathData *pd);
void op_rasterize_shape_surface(const Document *d, const ShapeData *sd, Surface *dst);
void op_rasterize_path_fill(const Document *d, const PathData *pd, Surface *dst, const float rgba[4]);
void op_rasterize_path_stroke(const Document *d, const PathData *pd, Surface *dst, float width, const float rgba[4]);
Rect op_path_to_selection(Document *d, const PathData *pd, SelOp op, bool aa);

#endif
