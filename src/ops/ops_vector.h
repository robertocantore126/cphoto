/* Vector path flattening, shape-to-path generation, and rasterization (TO8/TO9). */
#ifndef PC_OPS_VECTOR_H
#define PC_OPS_VECTOR_H

#include "ops.h"

void op_shape_to_path(const ShapeData *sd, PathData *out);
PathData *shape_custom_path_mut(ShapeData *sd);
void shape_translate(ShapeData *sd, float dx, float dy);
void shape_transform(ShapeData *sd, const Homography *h, bool scale_stroke);
void shape_bounds_from_path(ShapeData *sd, const PathData *pd);
void op_shape_box(const ShapeData *sd, float b[4]);   /* one shape's outline: x0, y0, x1, y1 */
Rect op_shape_area(const ShapeData *sd);              /* all the pixels it and the shapes over it can touch */
Rect op_shape_grad_box(const ShapeData *sd);          /* what a gradient without its own line is fitted to */
bool op_shape_hit(const ShapeData *sd, float x, float y, float slack); /* one shape: on its fill, or this close to its outline */
Rect op_path_bounds(const PathData *pd);
void op_rasterize_shape_surface(const Document *d, const ShapeData *sd, Surface *dst);
void op_shape_surface_later(const Document *d, ShapeData *sd, Surface *dst); /* deferred tiles, drawn when something reads them */
/* The same where dst shows the shapes as they were before and they changed only inside dirty: the other tiles stay. */
void op_shape_surface_patch(const Document *d, ShapeData *sd, Surface *dst, Rect dirty);
Rect op_shape_changed(const ShapeData *was, const ShapeData *now); /* where the two are not drawn the same */
void op_rasterize_path_fill(const Document *d, const PathData *pd, Surface *dst, const float rgba[4]);
void op_rasterize_path_stroke(const Document *d, const PathData *pd, Surface *dst, float width, const float rgba[4]);
Rect op_path_to_selection(Document *d, const PathData *pd, SelOp op, bool aa);
/* n points (x, y) of a line drawn by hand, or closed, as few smooth curves that stay within tol of them. */
bool op_points_to_subpath(const float *xy, int n, bool closed, float tol, PathSubpath *sp);
bool op_selection_to_path(const Document *d, PathData *out, float tolerance);

#endif
