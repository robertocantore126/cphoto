/* What the canvas shows while many layers are moved or transformed (app_drag_view.c). */
#ifndef PC_APP_DRAG_VIEW_H
#define PC_APP_DRAG_VIEW_H

#include "app.h"
#include "plat.h"

/* Around the Move tool's own handling of the button. */
void app_drag_view_pressed(App *a);
void app_drag_view_released(App *a, uint64_t serial_before);
/* Free Transform on these layers: true when it is shown this way, so it needs no preview of its own. */
bool app_drag_view_transform(App *a, int nlayers_in_set);
void app_drag_view_transform_end(App *a, bool applied);
void app_drag_view_quad(const double rect[4], const double quad[4][2]);

/* Before the document is composed for the frame. DRAG_VIEW_DRAWN: the frame is done. DRAG_VIEW_HOLD: show the last one again. */
enum { DRAG_VIEW_NONE, DRAG_VIEW_HOLD, DRAG_VIEW_DRAWN };
int app_drag_view_before(App *a, const PlatGpuViewParams *vp);
/* After: the view still has tiles to do, so the pictures stay on screen instead. */
void app_drag_view_after(App *a, const PlatGpuViewParams *vp);
bool app_drag_view_pending(void);
void app_drag_view_drop(void);

#endif
