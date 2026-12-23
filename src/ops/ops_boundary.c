/* Sparse tiled boundary extraction for selection masks (L2, inspired by GIMP's
 * app/core/gimpboundary.c). Iterates only stored tiles when the default pixel is
 * unselected (0), emitting run-length merged horizontal/vertical document-space
 * segments with zero document-sized flat mask allocation. */
#define PC_MEM_TAG MEM_SCRATCH
#include "ops.h"
#include "trace/trace.h"

void boundary_free(BoundaryList *b) {
	if (!b) return;
	xfree(b->segs);
	b->segs = NULL;
	b->n = b->cap = 0;
}

static void boundary_push(BoundaryList *b, int32_t x0, int32_t y0, int32_t x1, int32_t y1) {
	if (b->n == b->cap) {
		b->cap = b->cap ? b->cap * 2 : 256;
		b->segs = xrealloc(b->segs, (size_t)b->cap * sizeof(BoundarySeg));
	}
	b->segs[b->n++] = (BoundarySeg){ x0, y0, x1, y1 };
}

static void extract_tile_h(const uint8_t *cur, const uint8_t *up, const uint8_t *dn,
	bool def_in, Rect r, Rect clip, uint8_t thresh, BoundaryList *out) {
	for (int y = r.y0; y < r.y1; y++) {
		int ly = y & 255;
		const uint8_t *row = cur ? cur + (size_t)ly * TILE_SIZE : NULL;
		const uint8_t *rup = (y > clip.y0) ? (ly > 0 ? (cur ? cur + (size_t)(ly - 1) * TILE_SIZE : NULL)
			: (up ? up + (size_t)255 * TILE_SIZE : NULL)) : NULL;
		const uint8_t *rdn = (y + 1 < clip.y1) ? (ly < 255 ? (cur ? cur + (size_t)(ly + 1) * TILE_SIZE : NULL)
			: dn) : NULL;
		bool has_up = y > clip.y0, has_dn = y + 1 < clip.y1;
		bool in_t = false, in_b = false;
		int t0 = 0, b0 = 0;
		for (int x = r.x0; x < r.x1; x++) {
			int lx = x & 255;
			bool in = row ? (row[lx] >= thresh) : def_in;
			bool up_in = has_up && (rup ? (rup[lx] >= thresh) : def_in);
			bool dn_in = has_dn && (rdn ? (rdn[lx] >= thresh) : def_in);
			if (in && !up_in) { if (!in_t) { t0 = x; in_t = true; } }
			else if (in_t) { boundary_push(out, t0, y, x, y); in_t = false; }
			if (in && !dn_in) { if (!in_b) { b0 = x; in_b = true; } }
			else if (in_b) { boundary_push(out, b0, y + 1, x, y + 1); in_b = false; }
		}
		if (in_t) boundary_push(out, t0, y, r.x1, y);
		if (in_b) boundary_push(out, b0, y + 1, r.x1, y + 1);
	}
}

static void extract_tile_v(const uint8_t *cur, const uint8_t *lt, const uint8_t *rt,
	bool def_in, Rect r, Rect clip, uint8_t thresh, BoundaryList *out) {
	for (int x = r.x0; x < r.x1; x++) {
		int lx = x & 255;
		bool has_lt = x > clip.x0, has_rt = x + 1 < clip.x1;
		bool in_l = false, in_r = false;
		int l0 = 0, r0 = 0;
		for (int y = r.y0; y < r.y1; y++) {
			size_t roff = (size_t)(y & 255) * TILE_SIZE;
			bool in = cur ? (cur[roff + lx] >= thresh) : def_in;
			bool lt_in = has_lt && (lx > 0 ? (cur ? cur[roff + lx - 1] >= thresh : def_in)
				: (lt ? lt[roff + 255] >= thresh : def_in));
			bool rt_in = has_rt && (lx < 255 ? (cur ? cur[roff + lx + 1] >= thresh : def_in)
				: (rt ? rt[roff] >= thresh : def_in));
			if (in && !lt_in) { if (!in_l) { l0 = y; in_l = true; } }
			else if (in_l) { boundary_push(out, x, l0, x, y); in_l = false; }
			if (in && !rt_in) { if (!in_r) { r0 = y; in_r = true; } }
			else if (in_r) { boundary_push(out, x + 1, r0, x + 1, y); in_r = false; }
		}
		if (in_l) boundary_push(out, x, l0, x, r.y1);
		if (in_r) boundary_push(out, x + 1, r0, x + 1, r.y1);
	}
}

static void extract_one_tile(const Surface *mask, int tx, int ty, Tile *t, bool def_in,
	Rect clip, uint8_t thresh, BoundaryList *out) {
	Rect r = rect_isect(tile_rect(tx, ty), clip);
	if (rect_is_empty(r)) return;
	Tile *tup = surface_tile_get(mask, tx, ty - 1);
	Tile *tdn = surface_tile_get(mask, tx, ty + 1);
	Tile *tlt = surface_tile_get(mask, tx - 1, ty);
	Tile *trt = surface_tile_get(mask, tx + 1, ty);
	const uint8_t *cur = t ? tile_pin(t) : NULL;
	const uint8_t *up = tup ? tile_pin(tup) : NULL;
	const uint8_t *dn = tdn ? tile_pin(tdn) : NULL;
	const uint8_t *lt = tlt ? tile_pin(tlt) : NULL;
	const uint8_t *rt = trt ? tile_pin(trt) : NULL;
	extract_tile_h(cur, up, dn, def_in, r, clip, thresh, out);
	extract_tile_v(cur, lt, rt, def_in, r, clip, thresh, out);
	if (rt) tile_unpin(trt);
	if (lt) tile_unpin(tlt);
	if (dn) tile_unpin(tdn);
	if (up) tile_unpin(tup);
	if (t) tile_unpin(t);
}

void op_extract_mask_boundary(const Surface *mask, Rect clip, uint8_t thresh, BoundaryList *out) {
	if (!out) return;
	out->n = 0;
	if (!mask || rect_is_empty(clip)) return;
	if (mask->fmt.mode != MODE_GRAYSCALE || mask->fmt.sample != SAMPLE_U8 || mask->fmt.alpha) return;
	bool def_in = mask->defbytes[0] >= thresh;
	if (mask->count == 0) {
		if (def_in) {
			boundary_push(out, clip.x0, clip.y0, clip.x1, clip.y0);
			boundary_push(out, clip.x0, clip.y1, clip.x1, clip.y1);
			boundary_push(out, clip.x0, clip.y0, clip.x0, clip.y1);
			boundary_push(out, clip.x1, clip.y0, clip.x1, clip.y1);
		}
		return;
	}
	PC_ZONE_BEGIN("ops.boundary", CAT_CPU);
	if (!def_in) {
		for (int i = 0; i < mask->cap; i++) {
			const TileSlot *e = &mask->slots[i];
			if (e->t) extract_one_tile(mask, e->x, e->y, e->t, false, clip, thresh, out);
		}
	} else {
		int tx0 = tile_of(clip.x0), tx1 = tile_of(clip.x1 - 1);
		int ty0 = tile_of(clip.y0), ty1 = tile_of(clip.y1 - 1);
		for (int ty = ty0; ty <= ty1; ty++)
			for (int tx = tx0; tx <= tx1; tx++)
				extract_one_tile(mask, tx, ty, surface_tile_get(mask, tx, ty), true, clip, thresh, out);
	}
	PC_ZONE_END();
}
