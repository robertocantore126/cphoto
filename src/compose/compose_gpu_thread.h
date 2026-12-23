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
                               int rtx0, int rty0, int rtx1, int rty1, bool zoom_out, bool whole); /* whole: all of what is on screen, however long it takes */

/* For the jobs of work that is not on screen: they stop when something is asked for. 0: work that is, it goes on. */
uint64_t compose_gpu_thread_ticket(void);
bool compose_gpu_thread_late(uint64_t ticket);
/* A request would get the tiles on screen ready for changes of the selected layer (compose_gpu_warm). */
bool compose_gpu_thread_warm_due(CompGpu *cg, const Document *d, int step, int vtx0, int vty0, int vtx1, int vty1);

/* True while the background compose thread is working or has queued work. */
bool compose_gpu_thread_busy(void);

/* True on the GPU compose worker thread when a newer request has superseded the current one. */
bool compose_gpu_thread_cancelled(void);

/* False if the last background compose failed (e.g. GPU fell back to CPU route). */
bool compose_gpu_thread_ok(void);

/* Gives the worker this long to finish: most views are ready within a frame, and then no frame shows the tiles before. */
void compose_gpu_thread_wait(double ms);

/* The tiles on screen of the last request are not all there yet, and it is still being worked on. */
bool compose_gpu_thread_drawing(void);

/* Another document or device: waits, and how the last compose went no longer counts. */
void compose_gpu_thread_forget(void);

/* While a request runs or waits, the compositor (CompGpu, the render thread's lists) is the worker's: the UI thread
 * touches it only when compose_gpu_thread_busy() is false, or after this. Only the UI thread submits.
 * Drops any queued request and waits for an in-flight batch to finish (called on doc reset/drop). */
void compose_gpu_thread_wait_idle(void);

#endif
