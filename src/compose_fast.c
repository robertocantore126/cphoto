/* Fast-path compose kernels (L3): K5 multi-layer register-batched blending, K6 one-colour uniform
 * areas (PhotoCraft uniform.rs), and L5 area-averaged reduced views. */
#define PC_MEM_TAG MEM_SCRATCH
#include "compose.h"
#include "trace/trace.h"
#include <string.h>

static bool g_layer_batch = true;
void compose_set_layer_batch(bool on) { g_layer_batch = on; }
bool compose_layer_batch_enabled(void) { return g_layer_batch && cphoto_env_on("CPHOTO_LAYER_BATCH"); }

/* Blend up to 4 plain RGBA8 layers into straight-float RGBA `out` in one pass, keeping each pixel
 * of the accumulator in registers across all layers of the run (K5, PhotoCraft batch.rs). */
void compose_blend_batch_rgba8_over_f32(float *out, int out_stride, Rect r,
	const BatchLayer *layers, int nlayers) {
	if (nlayers <= 0) return;
	Rect ur = layers[0].sr;
	for (int k = 1; k < nlayers; k++) ur = rect_union(ur, layers[k].sr);
	ur = rect_isect(ur, r);
	if (rect_is_empty(ur)) return;
	const float inv255 = 1.0f / 255.0f;
	int64_t px_blended = 0;
	for (int y = ur.y0; y < ur.y1; y++) {
		/* Collect which layers cover this row */
		int active[4], na = 0;
		int rx0 = ur.x1, rx1 = ur.x0;
		for (int k = 0; k < nlayers; k++) {
			if (y >= layers[k].sr.y0 && y < layers[k].sr.y1) {
				active[na++] = k;
				if (layers[k].sr.x0 < rx0) rx0 = layers[k].sr.x0;
				if (layers[k].sr.x1 > rx1) rx1 = layers[k].sr.x1;
			}
		}
		if (na == 0 || rx1 <= rx0) continue;
		px_blended += (int64_t)(rx1 - rx0) * na;
		float *orow = out + (size_t)(y - r.y0) * out_stride * 4;
		for (int x = rx0; x < rx1; x++) {
			float *ox = orow + (size_t)(x - r.x0) * 4;
			float dr = ox[0], dg = ox[1], db = ox[2], da = ox[3];
			bool dirty = false;
			for (int a = 0; a < na; a++) {
				const BatchLayer *bl = &layers[active[a]];
				if (x < bl->sr.x0 || x >= bl->sr.x1) continue;
				const uint8_t *sp = bl->px + ((size_t)(y - bl->tile_y0) * bl->stride + (x - bl->tile_x0)) * 4;
				uint8_t sa = sp[3];
				if (!sa) continue;
				float as = (float)sa * bl->op_inv255;
				if (as <= 0.0f) continue;
				float sr = sp[0] * inv255, sg = sp[1] * inv255, sb = sp[2] * inv255;
				if (as >= 1.0f) { dr = sr; dg = sg; db = sb; da = 1.0f; dirty = true; continue; }
				if (da <= 0.0f) { dr = sr; dg = sg; db = sb; da = as; dirty = true; continue; }
				float ao = as + da * (1.0f - as);
				float inv = 1.0f / ao, f0 = (1.0f - as) * da * inv, f1 = as * inv;
				dr = dr * f0 + sr * f1;
				dg = dg * f0 + sg * f1;
				db = db * f0 + sb * f1;
				da = ao;
				dirty = true;
			}
			if (dirty) { ox[0] = dr; ox[1] = dg; ox[2] = db; ox[3] = da; }
		}
	}
	PC_COUNT(C_PIXELS_BLENDED, px_blended);
}

static bool layer_batch_ok(const Document *d, const Layer *l, int li, uint64_t parent_id) {
	if (l->parent_id != parent_id || !l->visible || l->clipped) return false;
	if (l->kind == LAYER_ADJUSTMENT || l->kind == LAYER_GROUP || l->kind == LAYER_FILL) return false;
	if (l->blend != BLEND_NORMAL && l->blend != BLEND_PASS_THROUGH) return false;
	if ((l->has_mask && l->mask_enabled) || l->knockout != 0 || l->ox != 0 || l->oy != 0) return false;
	if (l->fx && l->fx->on && l->opacity > 0.0f && l->fx_stack && (l->fx_stack->next + l->fx_stack->nover > 0)) return false;
	if (!layer_blend_if_is_default(l)) return false;
	if (l->pixels.fmt.mode != MODE_RGB || l->pixels.fmt.sample != SAMPLE_U8 || !l->pixels.fmt.alpha || l->pixels.def[3] > 0.0f) return false;
	/* Must not be clipped into by the next sibling in the same list */
	for (int j = li + 1; j < d->nlayers; j++) {
		if (d->layers[j]->parent_id == parent_id) return !d->layers[j]->clipped;
	}
	return true;
}

/* Attempts to blend a run of 2..4 consecutive plain layers starting at `li` (up to `end_li`) in
 * one register-resident pass. Returns the last layer index consumed if >= 2 layers were batched,
 * or -1 if the caller should compose `li` normally. */
int compose_try_batch_run(const Document *d, uint64_t parent_id, int li, int end_li, Rect r, float *out, bool in_refine) {
	if (!compose_layer_batch_enabled() || d->depth != SAMPLE_U8) return -1;
	int tx = tile_of(r.x0), ty = tile_of(r.y0);
	/* Fast single-tile alignment check (standard 256x256 tile or band inside one tile) */
	if (tile_of(r.x1 - 1) != tx || tile_of(r.y1 - 1) != ty) return -1;

	int idxs[4], nrun = 0;
	for (int k = li; k < end_li && nrun < 4; k++) {
		const Layer *l = d->layers[k];
		if (l->parent_id != parent_id) continue;
		if (!layer_batch_ok(d, l, k, parent_id)) break;
		idxs[nrun++] = k;
	}
	if (nrun < 2) return -1;

	BatchLayer bl[4];
	Tile *pinned[4];
	int nb = 0;
	for (int k = 0; k < nrun; k++) {
		const Layer *l = d->layers[idxs[k]];
		PC_COUNT(C_LAYER_TILE_VISITS, 1);
		if (in_refine) PC_COUNT(C_REFINE_LAYERS, 1);
		layer_ensure_loaded(l);
		Tile *t = surface_tile_get(&l->pixels, tx, ty);
		if (!t) continue;
		Rect sr = r;
		if (cphoto_env_on("CPHOTO_LAYER_SUBRECT")) {
			TileMeta m;
			tile_meta_get(&l->pixels, t, &m);
			if (m.nz_x1 <= m.nz_x0 || m.nz_y1 <= m.nz_y0) continue;
			sr = rect_isect(r, rect_make(tx * TILE_SIZE + m.nz_x0, ty * TILE_SIZE + m.nz_y0,
				tx * TILE_SIZE + m.nz_x1, ty * TILE_SIZE + m.nz_y1));
			if (rect_is_empty(sr)) continue;
		}
		float op = l->opacity * l->fill_opacity;
		if (op <= 0.0f) continue;
		pinned[nb] = t;
		bl[nb].px = tile_pin(t);
		bl[nb].stride = TILE_SIZE;
		bl[nb].tile_x0 = tx * TILE_SIZE;
		bl[nb].tile_y0 = ty * TILE_SIZE;
		bl[nb].sr = sr;
		bl[nb].op_inv255 = op * (1.0f / 255.0f);
		nb++;
	}
	if (nb > 0) {
		uint64_t kt0 = g_trace_on ? plat_ticks() : 0;
		compose_blend_batch_rgba8_over_f32(out, rect_w(r), r, bl, nb);
		if (kt0) PC_COUNT(C_KIND_RASTER_TICKS, (int64_t)(plat_ticks() - kt0));
		for (int k = 0; k < nb; k++) tile_unpin(pinned[k]);
	}
	return idxs[nrun - 1];
}
