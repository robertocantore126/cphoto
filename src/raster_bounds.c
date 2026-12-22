/* Content bounds of a surface, kept by surface version; split from raster_pyr.c. */
#define PC_MEM_TAG MEM_TILE
#include "raster.h"
#include "job.h"
#include "spill.h"
#include "plat.h"
#include "trace/trace.h"
#include <string.h>

static bool row_has_diff(const uint8_t *row, int bpp, const uint8_t *def, uint32_t def32) {
	if (bpp == 4) { const uint32_t *p = (const uint32_t *)row; for (int x = 0; x < TILE_SIZE; x++) if (p[x] != def32) return true; return false; }
	if (bpp == 1) { uint8_t d0 = def[0]; for (int x = 0; x < TILE_SIZE; x++) if (row[x] != d0) return true; return false; }
	for (int x = 0; x < TILE_SIZE; x++) if (memcmp(row + (size_t)x * bpp, def, bpp) != 0) return true;
	return false;
}

static void scan_tile_bounds(Tile *t, int ox, int oy, int bpp, const uint8_t *def, uint32_t def32, Rect *b) {
	if (!rect_is_empty(*b) && ox >= b->x0 && ox + TILE_SIZE <= b->x1 && oy >= b->y0 && oy + TILE_SIZE <= b->y1) return;
	const uint8_t *d = tile_pin(t);
	int y0 = 0, y1 = TILE_SIZE - 1;
	size_t stride = (size_t)TILE_SIZE * bpp;
	while (y0 <= y1 && !row_has_diff(d + (size_t)y0 * stride, bpp, def, def32)) y0++;
	if (y0 > y1) { tile_unpin(t); return; }
	while (y1 > y0 && !row_has_diff(d + (size_t)y1 * stride, bpp, def, def32)) y1--;
	int x0 = TILE_SIZE, x1 = -1;
	for (int y = y0; y <= y1; y++) {
		const uint8_t *row = d + (size_t)y * stride;
		if (bpp == 4) {
			const uint32_t *p = (const uint32_t *)row;
			for (int x = 0; x < x0; x++) if (p[x] != def32) { x0 = x; break; }
			for (int x = TILE_SIZE - 1; x > x1; x--) if (p[x] != def32) { x1 = x; break; }
		} else if (bpp == 1) {
			uint8_t d0 = def[0];
			for (int x = 0; x < x0; x++) if (row[x] != d0) { x0 = x; break; }
			for (int x = TILE_SIZE - 1; x > x1; x--) if (row[x] != d0) { x1 = x; break; }
		} else {
			for (int x = 0; x < x0; x++) if (memcmp(row + (size_t)x * bpp, def, bpp) != 0) { x0 = x; break; }
			for (int x = TILE_SIZE - 1; x > x1; x--) if (memcmp(row + (size_t)x * bpp, def, bpp) != 0) { x1 = x; break; }
		}
		if (x0 == 0 && x1 == TILE_SIZE - 1) break;
	}
	tile_unpin(t);
	if (x1 >= 0) *b = rect_union(*b, rect_make(ox + x0, oy + y0, ox + x1 + 1, oy + y1 + 1));
}

/* Content bounds already scanned, by surface version: the transform box asks for every selected
 * layer's after each edit, and an unchanged (or only moved) layer must not be read again. */
#define BOUNDS_SLOTS 65536
#define BOUNDS_WAYS 4 /* two layers on one slot read all their pixels again at every question */
static struct { uint64_t ver; int count; uint8_t def[4]; Rect b; } g_bounds[BOUNDS_SLOTS];
static PlatRw g_bounds_lock;

static int bounds_set(uint64_t ver) { return (int)((ver * 0x9E3779B97F4A7C15ull) >> 32) & (BOUNDS_SLOTS - BOUNDS_WAYS); }

static bool bounds_known(const Surface *s, Rect *b) {
	bool hit = false;
	plat_rw_shared(&g_bounds_lock);
	/* only surface_prune (fewer tiles, same pixels) and raw inserts (more tiles) keep the version */
	for (int i = bounds_set(s->ver), e = i + BOUNDS_WAYS; i < e && !hit; i++)
		if (g_bounds[i].ver == s->ver && s->count <= g_bounds[i].count && !memcmp(g_bounds[i].def, s->defbytes, 4)) {
			*b = g_bounds[i].b;
			hit = true;
		}
	plat_rw_shared_done(&g_bounds_lock);
	return hit;
}

static void bounds_keep(const Surface *s, Rect b) {
	plat_rw_exclusive(&g_bounds_lock);
	int i = bounds_set(s->ver), old = i;
	for (int k = i; k < i + BOUNDS_WAYS; k++) { /* its own entry, else the oldest */
		if (g_bounds[k].ver == s->ver) { old = k; break; }
		if (g_bounds[k].ver < g_bounds[old].ver) old = k;
	}
	i = old;
	g_bounds[i].ver = s->ver;
	g_bounds[i].count = s->count;
	memcpy(g_bounds[i].def, s->defbytes, 4);
	g_bounds[i].b = b;
	plat_rw_exclusive_done(&g_bounds_lock);
}

void surface_bounds_moved(const Surface *dst, const Surface *src, int dx, int dy) {
	Rect b;
	if (dst->count == 0 || src->count == 0 || !bounds_known(src, &b)) return;
	if (!rect_is_empty(b)) b = rect_make(b.x0 + dx, b.y0 + dy, b.x1 + dx, b.y1 + dy);
	bounds_keep(dst, b);
}

bool surface_bounds_known(const Surface *s, Rect *b) { return s && s->count > 0 && bounds_known(s, b); }

void surface_bounds_set(const Surface *s, Rect b) {
	if (!s || s->count == 0) return;
	bounds_keep(s, b);
}

static void compute_one(void *vp, int i) { Tile *t = ((Tile **)vp)[i]; (void)tile_pin(t); tile_unpin(t); }

/* The tiles still to be computed that can widen b: some at a time, on every core. The rest is then mostly inside b. */
static void scan_deferred(const Surface *s, int bpp, uint32_t def32, Rect *b) {
	Tile *v[64]; int at[64], i = 0;
	while (i < s->cap) {
		int n = 0;
		for (; i < s->cap && n < 64; i++) {
			Tile *t = s->slots[i].t;
			if (!t || !tile_is_deferred(t)) continue;
			Rect r = rect_make(s->slots[i].x * TILE_SIZE, s->slots[i].y * TILE_SIZE, (s->slots[i].x + 1) * TILE_SIZE, (s->slots[i].y + 1) * TILE_SIZE);
			if (r.x0 >= b->x0 && r.x1 <= b->x1 && r.y0 >= b->y0 && r.y1 <= b->y1) continue;
			at[n] = i; v[n++] = t;
		}
		par_for(n, compute_one, v);
		for (int k = 0; k < n; k++) scan_tile_bounds(v[k], s->slots[at[k]].x * TILE_SIZE, s->slots[at[k]].y * TILE_SIZE, bpp, s->defbytes, def32, b);
	}
}

Rect surface_content_bounds(const Surface *s) {
	Rect b = { 0, 0, 0, 0 };
	if (!s || s->count == 0 || bounds_known(s, &b)) return b;
	PC_COUNT(C_BOUNDS_SCAN, 1);
	int bpp = pf_bpp(s->fmt), ext[4] = { -1, -1, -1, -1 };
	uint32_t def32 = 0;
	if (bpp == 4) memcpy(&def32, s->defbytes, 4);
	for (int i = 0; i < s->cap; i++) {
		if (!s->slots[i].t) continue;
		if (ext[0] < 0 || s->slots[i].x < s->slots[ext[0]].x) ext[0] = i;
		if (ext[1] < 0 || s->slots[i].x > s->slots[ext[1]].x) ext[1] = i;
		if (ext[2] < 0 || s->slots[i].y < s->slots[ext[2]].y) ext[2] = i;
		if (ext[3] < 0 || s->slots[i].y > s->slots[ext[3]].y) ext[3] = i;
	}
	for (int k = 0; k < 4; k++) if (ext[k] >= 0)
		scan_tile_bounds(s->slots[ext[k]].t, s->slots[ext[k]].x * TILE_SIZE, s->slots[ext[k]].y * TILE_SIZE, bpp, s->defbytes, def32, &b);
	if (s->may_defer) scan_deferred(s, bpp, def32, &b);
	for (int i = 0; i < s->cap; i++) if (s->slots[i].t)
		scan_tile_bounds(s->slots[i].t, s->slots[i].x * TILE_SIZE, s->slots[i].y * TILE_SIZE, bpp, s->defbytes, def32, &b);
	bounds_keep(s, b);
	return b;
}
