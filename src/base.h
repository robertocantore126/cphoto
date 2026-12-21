/* Shared basics: integer rects, tile geometry, allocation and a small parallel-for.
 * Mirrors photocraft-geom (Rect, TILE_SIZE, TileCoord). */
#ifndef PC_BASE_H
#define PC_BASE_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#define TILE_SIZE 256
#define TILE_SHIFT 8

typedef struct { int x0, y0, x1, y1; } Rect;

static inline Rect rect_make(int x0, int y0, int x1, int y1) { Rect r = { x0, y0, x1, y1 }; return r; }
static inline Rect rect_xywh(int x, int y, int w, int h) { Rect r = { x, y, x + w, y + h }; return r; }
static inline bool rect_is_empty(Rect r) { return r.x1 <= r.x0 || r.y1 <= r.y0; }
static inline int rect_w(Rect r) { return r.x1 - r.x0; }
static inline int rect_h(Rect r) { return r.y1 - r.y0; }
static inline int imin(int a, int b) { return a < b ? a : b; }
static inline int imax(int a, int b) { return a > b ? a : b; }
static inline int iclamp(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
static inline float fclamp(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }
static inline float fmin2(float a, float b) { return a < b ? a : b; }
static inline float fmax2(float a, float b) { return a > b ? a : b; }
static inline Rect rect_isect(Rect a, Rect b) {
	Rect r = { imax(a.x0, b.x0), imax(a.y0, b.y0), imin(a.x1, b.x1), imin(a.y1, b.y1) };
	if (rect_is_empty(r)) { Rect e = { 0, 0, 0, 0 }; return e; }
	return r;
}
static inline Rect rect_union(Rect a, Rect b) {
	if (rect_is_empty(a)) return b;
	if (rect_is_empty(b)) return a;
	Rect r = { imin(a.x0, b.x0), imin(a.y0, b.y0), imax(a.x1, b.x1), imax(a.y1, b.y1) };
	return r;
}
static inline bool rect_contains(Rect r, int x, int y) { return x >= r.x0 && x < r.x1 && y >= r.y0 && y < r.y1; }
/* Floor division that also works for negative coordinates (Rust's div_euclid for a positive divisor). */
static inline int floor_div(int a, int b) { int q = a / b; if ((a % b != 0) && ((a < 0) != (b < 0))) q--; return q; }
static inline int tile_of(int v) { return v >> TILE_SHIFT; } /* arithmetic shift = floor for 256 */

/* Allocation: xmalloc/xcalloc/xrealloc/xstrdup/xfree with the file's PC_MEM_TAG (trace/alloc.h). */
#include "trace/alloc.h"

/* Runs fn(ctx, i) for i in [0, n) on the worker pool and waits. Falls back to a plain loop for n <= 1.
 * Implemented in plat_win32.c. */
#define PAR_MAX_THREADS 32
typedef void (*ParFn)(void *ctx, int i);
void par_init(void);
void par_for(int n, ParFn fn, void *ctx);
int par_threads(void);
/* 0 for the thread that called par_for (or any thread outside the pool), 1.. for workers:
 * an index into per-worker scratch buffers. */
int par_worker_index(void);

double now_ms(void);
bool cpu_has_avx2(void);

/* Per-pixel noise in [0,1) from a position hash (photocraft-color dither_noise): same bits. */
static inline float dither_noise(int x, int y) {
	uint32_t h = ((uint32_t)x * 0x9E3779B1u) ^ ((uint32_t)y * 0x85EBCA77u);
	h ^= h >> 15;
	h *= 0x2C1B3C6Du;
	h ^= h >> 12;
	return (float)(h & 0xFFFF) / 65535.0f;
}

#include "switches.h"

/* Feature switches: read once at start into g_pc_sw (switches.h). Calling cphoto_env_on /
 * cphoto_env_opt_in with a known literal folds directly to a plain bool field load with no lock. */
bool cphoto_env_on_cached(const char *name);
bool cphoto_env_opt_in_cached(const char *name);
static inline bool cphoto_env_on(const char *name) {
	if (!g_pc_sw_loaded) cphoto_switches_reload();
#define PC_SW_ON(n, def) if ((def) && strcmp(name, #n) == 0) return g_pc_sw.n;
	PC_SWITCH_LIST(PC_SW_ON)
#undef PC_SW_ON
	return cphoto_env_on_cached(name);
}
static inline bool cphoto_env_opt_in(const char *name) {
	if (!g_pc_sw_loaded) cphoto_switches_reload();
#define PC_SW_OPT(n, def) if (!(def) && strcmp(name, #n) == 0) return g_pc_sw.n;
	PC_SWITCH_LIST(PC_SW_OPT)
#undef PC_SW_OPT
	return cphoto_env_opt_in_cached(name);
}

/* Cooperative cancellation and progress sink (L4, PhotoCraft crates/raster/src/interrupt.rs). */
typedef struct Interrupt {
	bool (*cancel)(void *ctx);
	void (*progress)(void *ctx, float frac);
	void *ctx;
} Interrupt;

#define INTERRUPT_NONE ((Interrupt){ NULL, NULL, NULL })

static inline bool interrupt_cancelled(Interrupt it) {
	return it.cancel && it.cancel(it.ctx);
}

static inline void interrupt_progress(Interrupt it, float frac) {
	if (it.progress && isfinite(frac)) {
		if (frac < 0.0f) frac = 0.0f;
		if (frac > 1.0f) frac = 1.0f;
		it.progress(it.ctx, frac);
	}
}

/* Nested progress range (GIMP GimpSubProgress): maps child [0..1] into parent [lo..hi]. */
typedef struct { Interrupt parent; float lo, hi; } SubInterrupt;

static inline bool sub_interrupt_cancel(void *ctx) {
	return interrupt_cancelled(((const SubInterrupt *)ctx)->parent);
}
static inline void sub_interrupt_progress(void *ctx, float frac) {
	const SubInterrupt *s = (const SubInterrupt *)ctx;
	interrupt_progress(s->parent, s->lo + fclamp(frac, 0.0f, 1.0f) * (s->hi - s->lo));
}
static inline Interrupt interrupt_sub_init(SubInterrupt *sub, Interrupt parent, float lo, float hi) {
	sub->parent = parent; sub->lo = lo; sub->hi = hi;
	if (!parent.cancel && !parent.progress) return INTERRUPT_NONE;
	return (Interrupt){ parent.cancel ? sub_interrupt_cancel : NULL, parent.progress ? sub_interrupt_progress : NULL, sub };
}

#endif
