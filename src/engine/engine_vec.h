/* The shapes inside a Vector layer: a shape layer that holds one or more of them (engine_vec.c). */
#ifndef PC_ENGINE_VEC_H
#define PC_ENGINE_VEC_H

#include "engine.h"

typedef struct { uint8_t on[VEC_MAX_ITEMS]; } VecPick; /* some of a layer's shapes, 0 at the bottom */
int vec_picked(const VecPick *p, int n);  /* how many of the first n */
void vec_pick_only(VecPick *p, int i);    /* -1: none */

bool vec_can_edit(const Session *s, int idx); /* a shape layer that is not locked */
/* Over the shapes of the active layer if that is a Vector layer, else (or new_layer) as a layer of its own. Its place in
 * the layer, or -1. name: the step in History; NULL: none, it is still being drawn. */
int vec_add(Session *s, const ShapeData *sd, bool new_layer, const char *name);
bool vec_delete(Session *s, int idx, const VecPick *p); /* all of them: the layer goes too */
bool vec_duplicate(Session *s, int idx, VecPick *p, float dx, float dy); /* p: the copies after it */
typedef enum { VEC_TO_BOTTOM, VEC_DOWN, VEC_UP, VEC_TO_TOP } VecOrder;
bool vec_order(Session *s, int idx, VecPick *p, VecOrder how);
bool vec_combine(Session *s, int idx, VecPick *p, PathOp op); /* one shape, painted as the lowest of them */
bool vec_merge_layers(Session *s); /* the selected shape layers become one Vector layer */

/* A layer's shapes, changed: a new one the caller releases, for layer_shape_put while a drag goes on. */
ShapeData *vec_with_copies(const ShapeData *all, VecPick *p); /* a copy of each over all of them; p: the copies after it. NULL: too many */
ShapeData *vec_transformed(const ShapeData *all, const VecPick *p, const Homography *h, bool scale_stroke);
typedef struct { int n; float x, y, angle, scale; } VecRepeat; /* n with the first; angle: all of it, in degrees; scale: from one to the next */
ShapeData *vec_repeated(const ShapeData *all, const VecPick *p, const VecRepeat *r, VecPick *made); /* NULL: too many */

void shape_init_from_session(const Session *s, ShapeData *sd, const PathData *pd, int fill_kind);
/* style: the paint of the new shape; NULL: the foreground color. smooth: how far the curve may be from the selection, in
 * pixels. The selection goes away. */
int selection_to_vec(Session *s, const ShapeData *style, float smooth, bool new_layer);

#endif
