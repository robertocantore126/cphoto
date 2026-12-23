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
/* EXACT; OUTER: nothing lies outside it; SEEN: what the small copies show. The last two while tiles are still to be computed. */
enum { EXACT, OUTER, SEEN, BOUNDS_KINDS };
static struct { uint64_t ver; int count; uint8_t def[4]; Rect b; } g_tables[BOUNDS_KINDS][BOUNDS_SLOTS];
static PlatRw g_bounds_lock;

static int bounds_set(uint64_t ver) { return (int)((ver * 0x9E3779B97F4A7C15ull) >> 32) & (BOUNDS_SLOTS - BOUNDS_WAYS); }

static bool known(int kind, const Surface *s, Rect *b) {
	bool hit = false;
	plat_rw_shared(&g_bounds_lock);
	/* only surface_prune (fewer tiles, same pixels) and raw inserts (more tiles) keep the version */
	for (int i = bounds_set(s->ver), e = i + BOUNDS_WAYS; i < e && !hit; i++)
		if (g_tables[kind][i].ver == s->ver && s->count <= g_tables[kind][i].count && !memcmp(g_tables[kind][i].def, s->defbytes, 4)) {
			*b = g_tables[kind][i].b;
			hit = true;
		}
	plat_rw_shared_done(&g_bounds_lock);
	return hit;
}

static bool bounds_known(const Surface *s, Rect *b) { return known(EXACT, s, b); }

static void keep(int kind, const Surface *s, Rect b) {
	plat_rw_exclusive(&g_bounds_lock);
	int i = bounds_set(s->ver), old = i;
	for (int k = i; k < i + BOUNDS_WAYS; k++) { /* its own entry, else the oldest */
		if (g_tables[kind][k].ver == s->ver) { old = k; break; }
		if (g_tables[kind][k].ver < g_tables[kind][old].ver) old = k;
	}
	i = old;
	g_tables[kind][i].ver = s->ver;
	g_tables[kind][i].count = s->count;
	memcpy(g_tables[kind][i].def, s->defbytes, 4);
	g_tables[kind][i].b = b;
	plat_rw_exclusive_done(&g_bounds_lock);
}
static void bounds_keep(const Surface *s, Rect b) { keep(EXACT, s, b); }

void surface_bounds_moved(const Surface *dst, const Surface *src, int dx, int dy) {
	Rect b;
	if (dst->count == 0 || src->count == 0) return;
	for (int kind = 0; kind < BOUNDS_KINDS; kind++) {
		if (!known(kind, src, &b)) continue;
		if (!rect_is_empty(b)) b = rect_make(b.x0 + dx, b.y0 + dy, b.x1 + dx, b.y1 + dy);
		keep(kind, dst, b);
		if (kind == EXACT) return;
	}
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

/* ---- without computing tiles ---- */

bool surface_waits(const Surface *s) {
	if (!s->may_defer) return false;
	for (int i = 0; i < s->cap; i++) {
		Tile *t = s->slots[i].t;
		if (t && tile_is_deferred(t) && !tile_recipe_is_cheap(t)) return true;
	}
	return false;
}

Rect surface_bounds_outer(const Surface *s) {
	Rect b = { 0, 0, 0, 0 };
	if (!s || s->count == 0 || bounds_known(s, &b)) return b;
	if (!surface_waits(s)) return surface_content_bounds(s);
	return known(OUTER, s, &b) ? rect_isect(b, surface_tile_bounds(s)) : surface_tile_bounds(s);
}

void surface_bounds_outer_set(const Surface *s, Rect b) { if (s && s->count > 0) keep(OUTER, s, b); }

static void scan_mini_bounds(Tile *t, int ox, int oy, int bpp, const uint8_t *def, Rect *b) {
	const uint8_t *m = tile_mini(t);
	for (int y = 0; y < MINI; y++)
		for (int x = 0; x < MINI; x++, m += bpp) {
			Rect c = rect_make(ox + x * MINI_STEP, oy + y * MINI_STEP, ox + (x + 1) * MINI_STEP, oy + (y + 1) * MINI_STEP);
			if (memcmp(m, def, (size_t)bpp) != 0 && (rect_is_empty(*b) || c.x0 < b->x0 || c.y0 < b->y0 || c.x1 > b->x1 || c.y1 > b->y1)) *b = rect_union(*b, c);
		}
}

Rect surface_bounds_seen(const Surface *s) {
	Rect b = { 0, 0, 0, 0 };
	if (!s || s->count == 0 || bounds_known(s, &b) || known(SEEN, s, &b)) return b;
	if (!surface_waits(s)) return surface_content_bounds(s);
	int bpp = pf_bpp(s->fmt);
	uint32_t def32 = 0;
	if (bpp == 4) memcpy(&def32, s->defbytes, 4);
	Rect tb = surface_tile_bounds(s);
	for (int pass = 0; pass < 2; pass++) /* the outermost tiles first: most others are then inside */
		for (int i = 0; i < s->cap; i++) {
			Tile *t = s->slots[i].t;
			if (!t) continue;
			Rect r = tile_rect(s->slots[i].x, s->slots[i].y);
			if (!pass && r.x0 != tb.x0 && r.y0 != tb.y0 && r.x1 != tb.x1 && r.y1 != tb.y1) continue;
			if (!rect_is_empty(b) && r.x0 >= b.x0 && r.y0 >= b.y0 && r.x1 <= b.x1 && r.y1 <= b.y1) continue;
			if (t->mini || (tile_is_deferred(t) && !tile_mini_waits(t))) scan_mini_bounds(t, r.x0, r.y0, bpp, s->defbytes, &b);
			else scan_tile_bounds(t, r.x0, r.y0, bpp, s->defbytes, def32, &b);
		}
	b = rect_isect(b, surface_bounds_outer(s));
	if (rect_is_empty(b)) return surface_content_bounds(s); /* nothing as large as a small copy's pixel: look at the real ones */
	keep(SEEN, s, b);
	return b;
}

/* ---- the exact bounds, when somebody needs them ---- */

struct SurfaceBox {
	volatile long refs, state; /* state: 1 = inner is known, 2 = exact too */
	Surface of;
	bool covered;
	Rect outer, inner, exact;
	PlatRw lock;
	Tile **edge;               /* those that say where the content ends; every thread that needs to know computes some */
	int nedge;
	volatile long next;
};

static Rect box_of(const Surface *s, bool covered) {
	Rect c = surface_content_bounds(s);
	int n = pf_channels(s->fmt);
	if (!covered || !s->fmt.alpha || n < 2 || s->def[n - 1] > 0.0f || rect_is_empty(c)) return c;
	return surface_nonzero_bounds_in(s, c);
}

SurfaceBox *surface_box_new(const Surface *s, bool covered) {
	SurfaceBox *b = xcalloc(1, sizeof *b);
	b->refs = 1; b->covered = covered;
	b->outer = surface_bounds_outer(s);
	if (s->count == 0 || (!covered && bounds_known(s, &b->exact))) { b->state = 2; return b; }
	if (!covered && !surface_waits(s)) { b->exact = b->outer; b->state = 2; return b; } /* covered: a look at the pixels, which few need */
	surface_clone(&b->of, s);
	return b;
}

SurfaceBox *surface_box_known(Rect r) {
	SurfaceBox *b = xcalloc(1, sizeof *b);
	b->refs = 1; b->state = 2; b->outer = b->exact = r;
	return b;
}

SurfaceBox *surface_box_retain(SurfaceBox *b) { plat_inc(&b->refs); return b; }

void surface_box_release(SurfaceBox *b) {
	if (!b || plat_dec(&b->refs) > 0) return;
	surface_free(&b->of);
	xfree(b->edge);
	xfree(b);
}

Rect surface_box_outer(const SurfaceBox *b) { return b->state == 2 ? b->exact : b->outer; }

static bool inside(Rect r, Rect in) { return r.x0 >= in.x0 && r.y0 >= in.y0 && r.x1 <= in.x1 && r.y1 <= in.y1; }

/* Clearly there, so that a small copy's rounding cannot have made it up. */
static bool strong(PixelFormat f, const uint8_t *px, const float *def) {
	int n = pf_channels(f);
	for (int c = f.alpha ? n - 1 : 0; c < n; c++) {
		float v = read_sample(px, f.sample, (size_t)c) - def[c];
		if (v >= 0.25f || v <= -0.25f) return true;
	}
	return false;
}

/* A box the content fills at least from side to side, or an empty one. */
static Rect inner_box(const Surface *s) {
	Rect b = { 0, 0, 0, 0 };
	if (s->slack == SLACK_UNKNOWN) return b;
	size_t bpp = (size_t)pf_bpp(s->fmt);
	for (int i = 0; i < s->cap; i++) {
		if (!s->slots[i].t) continue;
		Rect r = tile_rect(s->slots[i].x, s->slots[i].y);
		if (!rect_is_empty(b) && inside(r, b)) continue;
		const uint8_t *m = tile_mini(s->slots[i].t);
		for (int y = 0; y < MINI; y++)
			for (int x = 0; x < MINI; x++, m += bpp) {
				Rect c = rect_make(r.x0 + x * MINI_STEP, r.y0 + y * MINI_STEP, r.x0 + (x + 1) * MINI_STEP, r.y0 + (y + 1) * MINI_STEP);
				if ((rect_is_empty(b) || !inside(c, b)) && strong(s->fmt, m, s->def)) b = rect_union(b, c);
			}
	}
	int k = MINI_STEP + s->slack;
	b = rect_make(b.x0 + k, b.y0 + k, b.x1 - k, b.y1 - k);
	return b.x1 <= b.x0 || b.y1 <= b.y0 ? rect_make(0, 0, 0, 0) : b;
}

/* No lock is held while something is worked out: two threads may do the same, and one of them is thrown away. */
static void box_look(SurfaceBox *b) {
	if (b->state) return;
	Rect in = inner_box(&b->of);
	Tile **v = xmalloc(sizeof *v * (size_t)imax(1, b->of.count));
	int n = 0;
	for (int i = 0; i < b->of.cap; i++) {
		Tile *t = b->of.slots[i].t;
		if (t && tile_is_deferred(t) && !inside(tile_rect(b->of.slots[i].x, b->of.slots[i].y), in)) v[n++] = t;
	}
	plat_rw_exclusive(&b->lock);
	if (!b->state) { b->inner = in; b->edge = v; b->nedge = n; v = NULL; plat_barrier(); b->state = 1; }
	plat_rw_exclusive_done(&b->lock);
	xfree(v);
}

bool surface_box_holds(SurfaceBox *b, Rect r) {
	if (b->state != 2) box_look(b);
	/* exact by now, but the caller's plan may be older and stand on the outer one: near the edge it has to look again */
	if (b->state == 2) return inside(r, b->exact);
	return !rect_is_empty(b->inner) && inside(r, b->inner);
}

Rect surface_box_exact(SurfaceBox *b) {
	if (b->state == 2) return b->exact;
	box_look(b);
	for (long i; b->state != 2 && (i = plat_inc(&b->next) - 1) < b->nedge;) compute_one(b->edge, (int)i);
	if (b->state == 2) return b->exact;
	Rect e = box_of(&b->of, b->covered); /* waits for those that others still compute */
	plat_rw_exclusive(&b->lock);
	if (b->state != 2) { b->exact = e; plat_barrier(); b->state = 2; }
	plat_rw_exclusive_done(&b->lock);
	return e;
}
