/* Group layer effects: bounds, TreeCache-backed isolated content, and group FX compositing (L3). */
#define PC_MEM_TAG MEM_CACHE
#include "compose.h"
#include "job.h"
#include "trace/trace.h"
#include <math.h>
#include <string.h>

static __declspec(thread) TreeCache *t_fx_tree;
void compose_fx_set_tree(TreeCache *tc) { t_fx_tree = tc; }
TreeCache *compose_fx_get_tree(void) { return t_fx_tree; }

static bool descendant_visible_under(const Document *d, const Layer *l, uint64_t root_gid) {
	if (!l->visible || l->opacity <= 0.0f) return false;
	uint64_t pid = l->parent_id;
	for (int hop = 0; hop < 32 && pid != 0 && pid != root_gid; hop++) {
		int p = doc_find_layer_by_id(d, pid);
		if (p < 0) return false;
		const Layer *gl = d->layers[p];
		if (!gl->visible || gl->opacity <= 0.0f) return false;
		pid = gl->parent_id;
	}
	return pid == root_gid;
}

Rect compose_group_bounds(const Document *d, const Layer *g) {
	Rect r = rect_make(0, 0, 0, 0);
	if (!d || !g) return r;
	for (int i = 0; i < d->nlayers; i++) {
		const Layer *c = d->layers[i];
		if (c == g || !descendant_visible_under(d, c, g->id)) continue;
		if (c->kind == LAYER_FILL || c->kind == LAYER_ADJUSTMENT ||
			c->pixels.def[pf_channels(c->pixels.fmt) - 1] > 0.0f) {
			r = rect_union(r, doc_bounds(d));
		} else if (c->kind == LAYER_GROUP) {
			Rect fb = layer_fx_bounds(c);
			if (!rect_is_empty(fb)) r = rect_union(r, fb);
		} else {
			Rect tb = layer_tile_bounds(c);
			if (!rect_is_empty(tb)) r = rect_union(r, tb);
		}
	}
	return r;
}

static void copy_subrect(float *dst, Rect dr, const float *src, Rect sr, Rect ir) {
	int dw = rect_w(dr), sw = rect_w(sr), cw = rect_w(ir);
	for (int y = ir.y0; y < ir.y1; y++) {
		memcpy(dst + ((size_t)(y - dr.y0) * dw + (ir.x0 - dr.x0)) * 4,
			src + ((size_t)(y - sr.y0) * sw + (ir.x0 - sr.x0)) * 4,
			(size_t)cw * 4 * sizeof(float));
	}
}

void compose_group_content(const Document *d, const Layer *g, Rect r, float *out, TreeCache *tree) {
	if (!d || !g || !out || rect_is_empty(r)) return;
	if (!tree) tree = t_fx_tree;
	int w = rect_w(r), h = rect_h(r);
	memset(out, 0, (size_t)w * h * 4 * sizeof(float));
	int tw = (d->w + TILE_SIZE - 1) / TILE_SIZE, th = (d->h + TILE_SIZE - 1) / TILE_SIZE;
	Rect db = doc_bounds(d);
	for (int ty = tile_of(r.y0); ty <= tile_of(r.y1 - 1); ty++) {
		for (int tx = tile_of(r.x0); tx <= tile_of(r.x1 - 1); tx++) {
			Rect tr = tile_rect(tx, ty), ir = rect_isect(tr, r);
			if (rect_is_empty(ir)) continue;
			bool in_doc = tx >= 0 && ty >= 0 && tx < tw && ty < th;
			Rect dtr = in_doc ? rect_isect(tr, db) : rect_make(0, 0, 0, 0);
			bool fits_doc_tile = in_doc && ir.x0 >= dtr.x0 && ir.y0 >= dtr.y0 && ir.x1 <= dtr.x1 && ir.y1 <= dtr.y1;
			if (tree && g->knockout == 0 && fits_doc_tile) {
				int dtw = rect_w(dtr), dth = rect_h(dtr);
				TreeTile *cached = tree_cache_get(tree, g->id, tx, ty, 0, TREE_TILE_FULL);
				float *tbuf = compose_scratch((size_t)dtw * dth * 4);
				if (cached && cached->w == dtw && cached->h == dth) {
					tree_unpack_subrect(tbuf, cached, 0, 0, dtw, dth);
					tree_tile_release(cached);
				} else {
					if (cached) tree_tile_release(cached);
					uint64_t gt0 = plat_ticks();
					compose_group_tile_isolated(d, g, dtr, tbuf);
					uint32_t us = (uint32_t)imax(1, (int)(trace_ticks_ms(plat_ticks() - gt0) * 1000.0));
					tree_cache_put_cost(tree, g->id, tx, ty, 0, TREE_TILE_FULL, dtw, dth, tbuf, us, 1);
				}
				copy_subrect(out, r, tbuf, dtr, ir);
			} else {
				float *tbuf = compose_scratch((size_t)rect_w(ir) * rect_h(ir) * 4);
				compose_group_tile_isolated(d, g, ir, tbuf);
				copy_subrect(out, r, tbuf, ir, ir);
			}
		}
	}
}

void compose_fx_iso_pass(const FxStack *st, Rect lr, int w, int h, Rect r, float *dst, float *pl, const float *shape, bool want_grp, bool grp_filter) {
	size_t n = (size_t)w * h;
	for (int k = 0; k < st->nover; k++) {
		const FxPlane *p = &st->over[k];
		float op = fclamp(p->opacity, 0.0f, 1.0f);
		if (p->shades_composite || op <= 0.0f) continue;
		if (grp_filter && p->in_interior_group != want_grp) continue;
		if (p->no_pixels) {
			for (size_t i = 0; i < n; i++) {
				pl[i * 4] = p->solid_rgb[0]; pl[i * 4 + 1] = p->solid_rgb[1];
				pl[i * 4 + 2] = p->solid_rgb[2]; pl[i * 4 + 3] = shape[i] > 0.5f / 255.0f ? 1.0f : 0.0f;
			}
			compose_blend_src_buf(dst, pl, w, h, r, p->blend, op);
			continue;
		}
		if (!compose_surface_touches_rect(&p->pixels, lr)) continue;
		compose_read_fx_plane_buf(p, lr, w, h, pl);
		compose_blend_src_buf(dst, pl, w, h, r, p->blend, op);
	}
}

void compose_group_apply_fx(const Layer *l, Rect r, int w, int h, int shift, float *out, float *grp,
	const float *knock_shallow, const float *knock_deep, bool masked, float *cov,
	bool clipped, float *base_alpha, bool *base_loaded) {
	size_t n = (size_t)w * h;
	Rect lr = rect_make((r.x0 << shift) - l->ox, (r.y0 << shift) - l->oy,
		(r.x1 << shift) - l->ox, (r.y1 << shift) - l->oy);
	const FxStack *st = l->fx_stack;
	bool mask_fx = l->mask_hides_fx;
	float *pl = compose_scratch_slot(22, n * 4);
	if (st->next > 0)
		compose_fx_planes_buf(st->ext, st->next, lr, r, w, h, l->opacity, clipped, base_alpha, mask_fx, masked ? cov : NULL, pl, out);
	if (compose_fx_use_isolated(l)) {
		float *shape = compose_scratch_slot(23, n);
		float fill = fclamp(l->fill_opacity, 0.0f, 1.0f);
		bool grp_fill = l->blend_interior && fill < 1.0f;
		float init_fill = grp_fill ? 1.0f : fill;
		for (size_t i = 0; i < n; i++) {
			shape[i] = grp[i * 4 + 3];
			grp[i * 4 + 3] = shape[i] > 0.5f / 255.0f ? init_fill : 0.0f;
		}
		if (grp_fill) {
			compose_fx_iso_pass(st, lr, w, h, r, grp, pl, shape, true, true);
			for (size_t i = 0; i < n; i++) grp[i * 4 + 3] *= fill;
			compose_fx_iso_pass(st, lr, w, h, r, grp, pl, shape, false, true);
		} else {
			compose_fx_iso_pass(st, lr, w, h, r, grp, pl, shape, false, false);
		}
		for (size_t i = 0; i < n; i++) grp[i * 4 + 3] *= fminf(shape[i], 1.0f);
		compose_source_finish_buf(l, w, h, r, out, grp, knock_shallow, knock_deep, masked, cov, clipped, base_alpha, base_loaded,
			l->opacity, shape);
		for (int k = 0; k < st->nover; k++)
			if (st->over[k].shades_composite)
				compose_fx_planes_buf(&st->over[k], 1, lr, r, w, h, l->opacity, clipped, base_alpha, false, masked ? cov : NULL, pl, out);
	} else {
		compose_source_finish_buf(l, w, h, r, out, grp, knock_shallow, knock_deep, masked, cov, clipped, base_alpha, base_loaded,
			l->opacity * l->fill_opacity, NULL);
		if (st->nover > 0)
			compose_fx_planes_buf(st->over, st->nover, lr, r, w, h, l->opacity, clipped, base_alpha, mask_fx, masked ? cov : NULL, pl, out);
	}
}

typedef struct {
	const Document *d;
	int shift, pw, ph;
	uint8_t *out;
} PreviewBandCtx;

static void preview_band_worker(void *ctx, int i) {
	const PreviewBandCtx *p = (const PreviewBandCtx *)ctx;
	int y0 = i * 16, y1 = imin(p->ph, y0 + 16), bh = y1 - y0;
	if (bh <= 0) return;
	float *fbuf = compose_scratch((size_t)p->pw * (size_t)bh * 4);
	compose_region_shift(p->d, rect_make(0, y0, p->pw, y1), p->shift, fbuf);
	compose_store_premul_rgba8(p->out, p->pw, 0, y0, p->pw, bh, fbuf);
}

void compose_make_doc_preview(const Document *d, int shift, int pw, int ph, uint8_t *out_rgba) {
	if (!d || pw <= 0 || ph <= 0 || !out_rgba) return;
	int nbands = (ph + 15) / 16;
	PreviewBandCtx ctx = { d, shift, pw, ph, out_rgba };
	par_for(nbands, preview_band_worker, &ctx);
}

typedef struct { const uint8_t *src; int sw, sh; uint8_t *dst; int dw, dh; } UpsampleJob;
static void upsample_rows(void *vp, int i) {
	const UpsampleJob *j = vp;
	const uint8_t *src = j->src;
	uint8_t *dst = j->dst;
	int sw = j->sw, sh = j->sh, dw = j->dw, dh = j->dh;
	for (int y = i * 32; y < imin(dh, (i + 1) * 32); y++) {
		float fy = sh > 1 ? ((float)y + 0.5f) * (float)sh / (float)dh - 0.5f : 0.0f;
		int y0 = iclamp((int)floorf(fy), 0, sh - 1), y1 = iclamp(y0 + 1, 0, sh - 1);
		float ty = fclamp(fy - (float)y0, 0.0f, 1.0f), ity = 1.0f - ty;
		const uint8_t *r0 = src + (size_t)y0 * (size_t)sw * 4;
		const uint8_t *r1 = src + (size_t)y1 * (size_t)sw * 4;
		uint8_t *dr = dst + (size_t)y * (size_t)dw * 4;
		for (int x = 0; x < dw; x++) {
			float fx = sw > 1 ? ((float)x + 0.5f) * (float)sw / (float)dw - 0.5f : 0.0f;
			int x0 = iclamp((int)floorf(fx), 0, sw - 1), x1 = iclamp(x0 + 1, 0, sw - 1);
			float tx = fclamp(fx - (float)x0, 0.0f, 1.0f), itx = 1.0f - tx;
			float w00 = itx * ity, w10 = tx * ity, w01 = itx * ty, w11 = tx * ty;
			const uint8_t *p00 = r0 + (size_t)x0 * 4, *p10 = r0 + (size_t)x1 * 4;
			const uint8_t *p01 = r1 + (size_t)x0 * 4, *p11 = r1 + (size_t)x1 * 4;
			for (int ch = 0; ch < 4; ch++)
				dr[x * 4 + ch] = (uint8_t)(p00[ch] * w00 + p10[ch] * w10 + p01[ch] * w01 + p11[ch] * w11 + 0.5f);
		}
	}
}

static void upsample_preview_level(const uint8_t *src, int sw, int sh, uint8_t *dst, int dw, int dh) {
	UpsampleJob j = { src, sw, sh, dst, dw, dh };
	par_for((dh + 31) / 32, upsample_rows, &j);
}

void cache_seed_preview(CompCache *c, const Document *d) {
	if (!c || !d || c->preview_seeded || c->dense_from >= c->levels || !c->lvl[c->dense_from]) return;
	const uint8_t *src = NULL;
	int sw = 0, sh = 0;
	uint8_t *tmp = NULL;
	if (d->preview && d->preview->rgba && d->preview->w > 0 && d->preview->h > 0) {
		src = d->preview->rgba;
		sw = d->preview->w;
		sh = d->preview->h;
	} else if (c->slice_ms > 0.0f && (c->tw * c->th > 16 || d->nlayers >= 32)) {
		int shift = (imax(d->w, d->h) >= 1024) ? 4 : 2;
		while (shift > 0 && ((d->w >> shift) < 1 || (d->h >> shift) < 1)) shift--;
		sw = imax(1, (d->w + (1 << shift) - 1) >> shift);
		sh = imax(1, (d->h + (1 << shift) - 1) >> shift);
		tmp = pc_alloc((size_t)sw * (size_t)sh * 4, MEM_SCRATCH);
		compose_make_doc_preview(d, shift, sw, sh, tmp);
		src = tmp;
	}
	if (!src) return;
	for (int k = 0; k < c->levels; k++) {
		if (!c->lvl[k] || c->lw[k] <= 0 || c->lh[k] <= 0) continue;
		upsample_preview_level(src, sw, sh, c->lvl[k], c->lw[k], c->lh[k]);
	}
	pc_free(tmp);
	c->preview_seeded = true;
	c->generation++;
}
