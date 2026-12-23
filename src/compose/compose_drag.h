/* Pictures of parts of a document for a drag preview (compose_drag.c): what lies under the layers
 * being moved, those layers, and what lies over them. The screen draws the three with the moved one
 * where the pointer has it, so a frame of the drag costs the same for one layer and for thousands. */
#ifndef PC_COMPOSE_DRAG_H
#define PC_COMPOSE_DRAG_H

#include "doc.h"

typedef struct {
	uint8_t *px;   /* RGBA8, premultiplied; NULL: nothing there */
	int w, h, shift;
	Rect area;     /* document pixels it covers: pixel (i, j) is (area.x0 + (i << shift), area.y0 + (j << shift)) */
} DragPic;

enum { DRAG_UNDER, DRAG_MOVED, DRAG_OVER, DRAG_PICS };

/* moving: one flag per layer of d. area: grown to whole pixels of the picture. *stop (may be NULL) ends it early. False: stopped,
 * or nothing of that part is in the document (out->px is NULL). */
bool drag_pic_build(const Document *d, const uint8_t *moving, int part, Rect area, int shift, DragPic *out, const volatile long *stop);
void drag_pic_free(DragPic *p);

#endif
