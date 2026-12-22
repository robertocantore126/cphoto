/* Dedicated background GPU compose worker thread (Plan 2.2, Step 9).
 * Moves layer tile preparation, mip building, upload, and cs_comp dispatch off the
 * window's UI thread so heavy composing can delay the picture but never freeze the pointer. */
#ifndef COMPOSE_GPU_THREAD_H
#define COMPOSE_GPU_THREAD_H

#include "compose.h"
#include "compose_view_tiles.h"
#include <stdbool.h>
#include <stdint.h>

/* Submit (or coalesce) a viewport compose request to the background GPU compose thread.
 * Returns immediately without blocking the window thread. */
bool compose_gpu_thread_submit(CompGpu *cg, const Document *d, ViewTileStore *vt,
                               int tw, int step, int vtx0, int vty0, int vtx1, int vty1,
                               int rtx0, int rty0, int rtx1, int rty1, bool zoom_out);

/* True while the background compose thread is working or has queued work. */
bool compose_gpu_thread_busy(void);

/* False if the last background compose failed (e.g. GPU fell back to CPU route). */
bool compose_gpu_thread_ok(void);

/* Drops any queued request and waits for an in-flight batch to finish (called on doc reset/drop). */
void compose_gpu_thread_wait_idle(void);

#endif
