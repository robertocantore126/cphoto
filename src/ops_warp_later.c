/* Masks and effect planes through a homography, tile by tile when something reads them (raster_defer.h). */
#define PC_MEM_TAG MEM_TILE
#include "ops_warp.h"
#include "raster_defer.h"
#include "spill.h"
#include <math.h>
#include <string.h>

/* ---- masks ---- */

/* A mask is warped as gray + alpha, opaque inside its content box: what comes from outside is its default. */
typedef struct { Surface src; SurfaceBox *box; } MaskCtx;

static void mask_ctx_free(void *p) { MaskCtx *c = p; surface_box_release(c->box); surface_free(&c->src); xfree(c); }

static void box_line(const MaskCtx *c, Rect box, const uint8_t *in, int y, int x0, int n, int step, uint8_t *out) {
	SampleType st = c->src.fmt.sample;
	size_t b = (size_t)sample_bytes(st);
	uint8_t one[4];
	write_sample(one, st, 0, 1.0f);
	if (y < box.y0 || y >= box.y1) return;
	for (int i = 0; i < n; i++) {
		int x = x0 + i * step;
		if (x < box.x0 || x >= box.x1) continue;
		memcpy(out + (size_t)i * 2 * b, in ? in + (size_t)i * b : c->src.defbytes, b);
		memcpy(out + ((size_t)i * 2 + 1) * b, one, b);
	}
}

static void box_tile(void *p, int tx, int ty, uint8_t *out) {
	const MaskCtx *c = p;
	size_t row = (size_t)TILE_SIZE * (size_t)sample_bytes(c->src.fmt.sample);
	memset(out, 0, row * 2 * TILE_SIZE);
	Tile *t = surface_tile_get(&c->src, tx, ty);
	const uint8_t *in = t ? tile_pin(t) : NULL;
	Rect r = tile_rect(tx, ty), box = surface_box_holds(c->box, r) ? r : surface_box_exact(c->box);
	for (int y = 0; y < TILE_SIZE; y++) box_line(c, box, in ? in + row * y : NULL, ty * TILE_SIZE + y, tx * TILE_SIZE, TILE_SIZE, 1, out + row * 2 * y);
	if (t) tile_unpin(t);
}

static bool box_mini(void *p, int tx, int ty, uint8_t *out) {
	const MaskCtx *c = p;
	size_t row = (size_t)MINI * (size_t)sample_bytes(c->src.fmt.sample);
	memset(out, 0, row * 2 * MINI);
	Tile *t = surface_tile_get(&c->src, tx, ty);
	const uint8_t *in = t ? tile_mini(t) : NULL;
	Rect box = surface_box_outer(c->box);
	for (int y = 0; y < MINI; y++) box_line(c, box, in ? in + row * y : NULL, ty * TILE_SIZE + y * MINI_STEP, tx * TILE_SIZE, MINI, MINI_STEP, out + row * 2 * y);
	return true;
}

/* Back to gray: the mask's default shows through where the warped one is not opaque. src: the warped gray + alpha. */
typedef struct { Surface src; float def; } FlatCtx;

static void flat_ctx_free(void *p) { FlatCtx *c = p; surface_free(&c->src); xfree(c); }

static void flat_pixels(const FlatCtx *c, const uint8_t *in, int n, uint8_t *out) {
	SampleType st = c->src.fmt.sample;
	for (int i = 0; i < n; i++) {
		float v = in ? read_sample(in, st, (size_t)i * 2) : 0.0f, a = in ? read_sample(in, st, (size_t)i * 2 + 1) : 0.0f;
		write_sample(out, st, (size_t)i, v * a + c->def * (1.0f - a));
	}
}

static void flat_tile(void *p, int tx, int ty, uint8_t *out) {
	const FlatCtx *c = p;
	Tile *t = surface_tile_get(&c->src, tx, ty);
	flat_pixels(c, t ? tile_pin(t) : NULL, TILE_SIZE * TILE_SIZE, out);
	if (t) tile_unpin(t);
}

static bool flat_mini(void *p, int tx, int ty, uint8_t *out) {
	const FlatCtx *c = p;
	Tile *t = surface_tile_get(&c->src, tx, ty);
	flat_pixels(c, t ? tile_mini(t) : NULL, MINI * MINI, out);
	return true;
}

void op_warp_mask_deferred(Surface *s, const Homography *h, InterpMode interp) {
	surface_chain_cut(s);
	SurfaceBox *edge = surface_box_new(s, false);
	Rect box = surface_box_outer(edge);
	if (rect_is_empty(box)) { surface_box_release(edge); return; }
	float zero[MAX_CHANNELS] = { 0 };
	MaskCtx *m = xcalloc(1, sizeof *m);
	surface_clone(&m->src, s);
	m->box = edge;
	Surface ga, warped, out;
	surface_init(&ga, pf_make(MODE_GRAYSCALE, s->fmt.sample, true), zero);
	TileRecipe *r = tile_recipe_new(box_tile, mask_ctx_free, m, false);
	r->mini = box_mini;
	for (int ty = tile_of(box.y0); ty <= tile_of(box.y1 - 1); ty++)
		for (int tx = tile_of(box.x0); tx <= tile_of(box.x1 - 1); tx++)
			surface_put_tile(&ga, tx, ty, tile_new_deferred(surface_tile_bytes(&ga), r, tx, ty));
	tile_recipe_release(r);
	surface_defer_from(&ga, s, 1.0, 1.0);
	ops_warp_box_deferred(&warped, &ga, edge, h, interp);
	surface_free(&ga);
	Rect reach = surface_bounds_outer(&warped);

	FlatCtx *f = xcalloc(1, sizeof *f);
	f->src = warped;
	f->def = s->def[0];
	surface_init(&out, s->fmt, s->def);
	r = tile_recipe_new(flat_tile, flat_ctx_free, f, false);
	r->mini = flat_mini;
	r->rough = ROUGH_COUNTED;
	for (int i = 0; i < warped.cap; i++) {
		TileSlot e = warped.slots[i];
		if (e.t) surface_put_tile(&out, e.x, e.y, tile_new_deferred(surface_tile_bytes(&out), r, e.x, e.y));
	}
	tile_recipe_release(r);
	double most, least;
	ops_warp_stretch(h, box, &most, &least);
	surface_defer_from(&out, s, most, least);
	surface_free(s);
	*s = out;
	surface_bounds_outer_set(s, reach);
	defer_fill(s);
}

/* ---- planes ---- */

typedef struct { Surface src; Homography inv; Rect area; } PlaneCtx;

static void plane_ctx_free(void *p) { PlaneCtx *c = p; surface_free(&c->src); xfree(c); }

static bool plane_from(const void *p, double x, double y, double *sx, double *sy) {
	const PlaneCtx *c = p;
	if (homography_w(&c->inv, x, y) <= 0.0) return false;
	homography_apply(&c->inv, x, y, sx, sy);
	return *sx >= c->area.x0 && *sy >= c->area.y0 && *sx < c->area.x1 && *sy < c->area.y1;
}

static bool plane_mini(void *p, int tx, int ty, uint8_t *out) { mini_sample(&((PlaneCtx *)p)->src, plane_from, p, tx, ty, out); return true; }

static void plane_tile(void *p, int tx, int ty, uint8_t *out) {
	const PlaneCtx *c = p;
	size_t bpp = (size_t)pf_bpp(c->src.fmt);
	Tile *t = NULL;
	const uint8_t *in = NULL;
	int ltx = INT_MIN, lty = 0;
	for (int y = 0; y < TILE_SIZE; y++)
		for (int x = 0; x < TILE_SIZE; x++, out += bpp) {
			double u, v;
			memcpy(out, c->src.defbytes, bpp);
			if (!plane_from(c, tx * TILE_SIZE + x + 0.5, ty * TILE_SIZE + y + 0.5, &u, &v)) continue;
			int sx = (int)floor(u), sy = (int)floor(v);
			if (tile_of(sx) != ltx || tile_of(sy) != lty) {
				if (t) tile_unpin(t);
				ltx = tile_of(sx); lty = tile_of(sy);
				t = surface_tile_get(&c->src, ltx, lty);
				in = t ? tile_pin(t) : NULL;
			}
			if (in) memcpy(out, in + ((size_t)(sy & (TILE_SIZE - 1)) * TILE_SIZE + (size_t)(sx & (TILE_SIZE - 1))) * bpp, bpp);
		}
	if (t) tile_unpin(t);
}

void op_warp_plane_quick(Surface *s, const Homography *h) {
	Rect a = surface_tile_bounds(s), to = { 0, 0, 0, 0 };
	Homography inv;
	if (rect_is_empty(a) || !homography_inverse(h, &inv)) return;
	for (int i = 0; i < 4; i++) {
		double x, y;
		homography_apply(h, i & 1 ? a.x1 : a.x0, i & 2 ? a.y1 : a.y0, &x, &y);
		Rect q = rect_make((int)floor(x) - 1, (int)floor(y) - 1, (int)ceil(x) + 1, (int)ceil(y) + 1);
		to = i ? rect_union(to, q) : q;
	}
	PlaneCtx *c = xcalloc(1, sizeof *c);
	surface_clone(&c->src, s);
	c->inv = inv;
	c->area = a;
	TileRecipe *r = tile_recipe_new(plane_tile, plane_ctx_free, c, false);
	r->mini = plane_mini;
	Surface out;
	surface_init(&out, s->fmt, s->def);
	for (int ty = tile_of(to.y0); ty <= tile_of(to.y1 - 1); ty++)
		for (int tx = tile_of(to.x0); tx <= tile_of(to.x1 - 1); tx++)
			surface_put_tile(&out, tx, ty, tile_new_deferred(surface_tile_bytes(&out), r, tx, ty));
	tile_recipe_release(r);
	surface_defer_from(&out, &c->src, 1.0, 1.0);
	out.slack = SLACK_UNKNOWN;
	surface_free(s);
	*s = out;
}
