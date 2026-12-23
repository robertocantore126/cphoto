/* The shapes inside Vector layers, on the canvas: which are selected and what a drag does to them (app_vec.c), how that
 * looks (app_vec_draw.c), their properties (app_vec_panel.c), and the shape tools (app_shapes.c). */
#ifndef PC_APP_VEC_H
#define PC_APP_VEC_H

#include "app.h"
#include "engine_vec.h"

typedef enum { VH_NONE, VH_MOVE, VH_SCALE, VH_TURN, VH_NEW, VH_GRAD, VH_POINT, VH_PIVOT } VecHold;
typedef struct { double cx, cy, hw, hh, ang; } VecFrame; /* the box around the selected shapes, turned with a single one */
enum { VEC_TURN = 8 };   /* handles: 0..7 clockwise from the upper left, then the one that turns */

typedef struct {
	uint64_t doc, layer; /* the layer pick is about */
	VecPick pick;
	int last;            /* the shape picked last: the panel shows its properties */
	ShapeData style;     /* the paint and the numbers of the next shape */
	bool styled, new_layer;
	float smooth;        /* of a shape made from a selection: pixels its outline may be off */
	/* the drag going on */
	VecHold hold;
	ShapeData *base;     /* the layer's shapes before it */
	VecPick base_pick;
	VecFrame frame;
	int handle, sub, at, part; /* part of a point: 0 itself, 1 and 2 its handles */
	double x0, y0;
	bool moved, began;   /* began: the layer itself is new */
	/* Repeat, until Done or Cancel: base stays the layer without the copies */
	bool repeat;
	uint64_t repeat_layer;
	VecRepeat rep;
	bool line_grad;      /* the Gradient tool and the gradient editor are for the outline, not the fill */
} AppVec;
extern AppVec g_vec;

bool vec_is_draw_tool(Tool t);
bool vec_is_tool(Tool t);            /* those, and the two arrows */
bool vec_is_point_tool(Tool t);      /* the white arrow and the pens that add, delete and convert points */
int app_vec_layer(App *a);           /* the active layer if it is a shape layer that can be edited, and g_vec.pick is about it; else -1 */
const ShapeData *app_vec_shown(App *a); /* the shape whose properties count, or NULL */
int app_vec_count(App *a);           /* how many are selected */
ShapeData *app_vec_style(App *a);    /* set up from the colors on first use */
void app_vec_pick(App *a, int item);
bool vec_frame_of(const ShapeData *all, const VecPick *p, VecFrame *f);
void vec_handle_at(const App *a, const VecFrame *f, int h, double *sx, double *sy); /* on the screen */
/* The path as a shape painted like the next one: over the shapes of the active Vector layer, or item of layer li (>= 0)
 * takes it. step NULL: still being drawn. Its place in the layer, or -1. */
int app_vec_put_path(App *a, const PathData *pd, int li, int item, bool line, const char *step);
bool app_vec_paint_bar(App *a, Rect bar, int *x); /* Fill, Outline, its width, New Layer */
void app_vec_paint(App *a, const ShapeData *was, const ShapeData *now, bool commit); /* what differs, on every selected shape */
void app_vec_repeat(App *a, int how); /* 0 begins, 1 shows the numbers of g_vec.rep, 2 done, 3 cancel */
void app_vec_repeat_sync(App *a);     /* another tool or layer: what is shown stays */
void app_vec_drop(void);             /* the drag's own data, when it ends */
bool app_vec_grad_on_line(const ShapeData *it); /* the outline's: chosen, or the only one there is */
bool app_vec_grad(App *a, FxGradient *g, Rect *box); /* the gradient the Gradient tool and its editor work on */
void app_vec_grad_put(App *a, const FxGradient *g, bool commit);
void app_vec_draw(App *a);
bool app_vec_press(App *a, double dx, double dy, int sx, int sy, int mods);
bool app_vec_motion(App *a, double dx, double dy, int mods);
bool app_vec_release(App *a);
bool app_vec_grad_bar(App *a, Rect bar, int x); /* the Gradient tool's options while a shape is selected; false: none is */

#endif
