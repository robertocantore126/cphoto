/* Pixel and selection operations (the photocraft-algo / engine pieces the essential tools need).
 * Every function edits the document in place and returns the damaged rect; the engine records
 * history around them. */
#ifndef PC_OPS_H
#define PC_OPS_H

#include "doc.h"

typedef enum { SEL_NEW, SEL_ADD, SEL_SUB, SEL_INTERSECT } SelOp;

/* Shape coverage over r into mask (rect_w*rect_h floats). */
typedef void (*ShapeFn)(void *ctx, Rect r, float *mask);

Rect sel_apply_shape(Document *d, Rect shape_bounds, ShapeFn fn, void *ctx, SelOp op);
Rect sel_rect(Document *d, Rect r, SelOp op);
Rect sel_ellipse(Document *d, Rect r, SelOp op, bool aa);
Rect sel_polygon(Document *d, const float *xy, int n, SelOp op, bool aa);
Rect sel_all(Document *d);
Rect sel_none(Document *d);
Rect sel_invert(Document *d);
Rect sel_bounds(const Document *d);
void sel_normalize(Document *d); /* drops an empty selection */

/* Paint rgba into the selection (or everywhere) with mode/opacity. */
Rect op_fill(Document *d, Layer *l, const float rgba[4], BlendMode mode, float opacity, bool preserve_alpha);
/* Clear selected pixels (to transparent, or to bg on a Background layer). */
Rect op_clear(Document *d, Layer *l, const float bg[4]);

typedef struct {
	float tolerance;   /* 0..255 */
	bool contiguous;
	bool antialias;
	bool all_layers;
	BlendMode mode;
	float opacity;
} BucketOptions;
Rect op_bucket(Document *d, Layer *l, int x, int y, const float rgba[4], const BucketOptions *o);

typedef enum { GRAD_LINEAR, GRAD_RADIAL, GRAD_ANGLE, GRAD_REFLECTED, GRAD_DIAMOND } GradientType;
typedef struct {
	GradientType type;
	bool reverse;
	bool dither;
	BlendMode mode;
	float opacity;
} GradientOptions;
Rect op_gradient(Document *d, Layer *l, float x0, float y0, float x1, float y1, const float fg[4], const float bg[4], const GradientOptions *o);

/* Move tool: target = pre with the selected pixels (or the whole layer) moved by (dx, dy). */
Rect op_move(Surface *target, const Surface *pre, const Surface *sel_pre, int dx, int dy, Rect doc);

/* Pixel colour as straight RGBA, from the layer or the composite. */
void op_sample(const Document *d, const Layer *l, int x, int y, bool all_layers, float rgba[4]);

#endif
