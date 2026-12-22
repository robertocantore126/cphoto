/* Vector path flattening, shape-to-path generation, and rasterization (TO8/TO9). */
#ifndef PC_OPS_VECTOR_H
#define PC_OPS_VECTOR_H

#include "ops.h"

void op_shape_to_path(const ShapeData *sd, PathData *out);
PathData *shape_custom_path_mut(ShapeData *sd);
void shape_translate(ShapeData *sd, float dx, float dy);
void shape_transform(ShapeData *sd, const Homography *h, bool scale_stroke);
Rect op_path_bounds(const PathData *pd);
void op_rasterize_shape_surface(const Document *d, const ShapeData *sd, Surface *dst);
void op_shape_surface_later(const Document *d, ShapeData *sd, Surface *dst); /* deferred tiles, drawn when something reads them */
void op_rasterize_path_fill(const Document *d, const PathData *pd, Surface *dst, const float rgba[4]);
void op_rasterize_path_stroke(const Document *d, const PathData *pd, Surface *dst, float width, const float rgba[4]);
Rect op_path_to_selection(Document *d, const PathData *pd, SelOp op, bool aa);
bool op_selection_to_path(const Document *d, PathData *out, float tolerance);

#endif
