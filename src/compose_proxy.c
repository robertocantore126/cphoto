/* H5 (history cache swaps for last 2 states) and H6 (PhotoCraft proxy.rs reduced preview). */
#define PC_MEM_TAG MEM_CACHE
#include "compose.h"
#include "plat.h"
#include <string.h>

#define HIST_SWAP_MAX_PIXELS (32ULL << 20)

void cache_hist_free(CompCache *c) {
	if (!c) return;
	for (int i = 0; i < 2; i++) {
		xfree(c->hist_snap[i].lvl0);
		memset(&c->hist_snap[i], 0, sizeof c->hist_snap[i]);
	}
	c->hist_cur_id = 0;
	c->hist_next = 0;
}

static uint64_t hist_doc_fp(const Document *d) {
	uint64_t h = 0xcbf29ce484222325ULL ^ d->id ^ ((uint64_t)d->w << 16) ^ ((uint64_t)d->h << 32) ^
		((uint64_t)d->nlayers << 48) ^ ((uint64_t)d->mode << 4) ^ (uint64_t)d->depth;
	for (int i = 0; i < d->nlayers; i++) {
		const Layer *l = d->layers[i];
		uint32_t op_bits, fop_bits;
		memcpy(&op_bits, &l->opacity, 4);
		memcpy(&fop_bits, &l->fill_opacity, 4);
		uint64_t v = l->id ^ (l->gen * 0x9E3779B97F4A7C15ULL) ^ (l->pixels.ver * 0xBF58476D1CE4E5B9ULL) ^
			(l->mask.ver * 0x94D049BB133111EBULL) ^ ((uint64_t)(uint32_t)l->ox << 32) ^ (uint32_t)l->oy ^
			((uint64_t)op_bits << 24) ^ (uint64_t)fop_bits ^ ((uint64_t)(uintptr_t)l->fx_stack * 0x517cc1b727220a95ULL) ^
			((uint64_t)l->visible << 60) ^ ((uint64_t)l->clipped << 61) ^ ((uint64_t)l->has_mask << 62) ^ ((uint64_t)l->blend << 52);
		h = (h ^ v) * 0x100000001b3ULL;
	}
	return h;
}

void cache_hist_save(CompCache *c, const Document *d, uint64_t hist_id, const Document *state) {
	if (!c || !d || !state || hist_id == 0 || !cphoto_env_on("CPHOTO_HIST_CACHE_SWAP")) return;
	if (c->dense_from > 0 || !c->lvl[0] || c->edit_active) return;
	uint64_t npix = (uint64_t)c->lw[0] * (uint64_t)c->lh[0];
	if (npix == 0 || npix > HIST_SWAP_MAX_PIXELS) return;
	/* an edit that bypassed history (or one not pushed yet) makes the display something else than
	 * the state it would be filed under */
	uint64_t fp = hist_doc_fp(d);
	if (fp != hist_doc_fp(state)) return;

	int slot_i = -1;
	for (int i = 0; i < 2; i++)
		if (c->hist_snap[i].valid && c->hist_snap[i].hist_id == hist_id) { slot_i = i; break; }
	if (slot_i < 0) {
		slot_i = c->hist_next & 1;
		c->hist_next = (c->hist_next + 1) & 1;
	}
	HistCacheSlot *sl = &c->hist_snap[slot_i];
	size_t bytes = (size_t)npix * 4;
	if (sl->bytes != bytes || !sl->lvl0) {
		xfree(sl->lvl0);
		sl->lvl0 = pc_alloc(bytes, MEM_CACHE);
		sl->bytes = bytes;
	}
	memcpy(sl->lvl0, c->lvl[0], bytes);
	sl->hist_id = hist_id;
	sl->doc_id = d->id;
	sl->doc_fp = fp;
	sl->w = c->w;
	sl->h = c->h;
	sl->valid = true;
}

bool cache_hist_has(const CompCache *c, const Document *d, uint64_t hist_id) {
	if (!c || !d || hist_id == 0 || !c->lvl[0] || c->dense_from > 0) return false;
	uint64_t fp = 0;
	bool fp_done = false;
	for (int i = 0; i < 2; i++) {
		const HistCacheSlot *sl = &c->hist_snap[i];
		if (!sl->valid || sl->hist_id != hist_id || sl->doc_id != d->id || sl->w != c->w || sl->h != c->h || !sl->lvl0) continue;
		if (!fp_done) { fp = hist_doc_fp(d); fp_done = true; }
		if (sl->doc_fp == fp) return true;
	}
	return false;
}

bool cache_hist_clean(const CompCache *c) {
	if (!c || !c->lvl[0] || c->dense_from > 0 || c->edit_active || cache_refine_pending(c)) return false;
	int nt = c->tw * c->th;
	for (int i = 0; i < nt; i++) if (c->dirty[i]) return false;
	return true;
}

static int g_hist_cost_gate = -1;
void cache_hist_set_cost_gate(int mode) { g_hist_cost_gate = mode; }

bool cache_hist_worth(const CompCache *c, bool swapped) {
	if (!c || !cphoto_env_on("CPHOTO_HIST_CACHE_SWAP")) return false;
	bool gate = g_hist_cost_gate >= 0 ? g_hist_cost_gate != 0 : cphoto_env_on("CPHOTO_HIST_COST_GATE");
	if (swapped || !gate) return true; /* flipping between kept states */
	if (c->tile_ms <= 0.0f) return false;                               /* no measured cost yet */
	int nt = c->tw * c->th, k = 0;
	for (int i = 0; i < nt; i++) k += c->dirty[i] != 0;
	double recompose_ms = (double)k * c->tile_ms;
	double copy_ms = 2.0 * (double)c->lw[0] * c->lh[0] * 4.0 / 8.0e6; /* ~8 GB/s memcpy, save + swap */
	return recompose_ms > copy_ms;
}

bool cache_hist_try_swap(CompCache *c, const Document *d, uint64_t hist_id) {
	if (!c || !d || hist_id == 0 || cache_skip_manual_inval() || !cphoto_env_on("CPHOTO_HIST_CACHE_SWAP")) return false;
	if (c->dense_from > 0 || !c->lvl[0]) return false;
	uint64_t fp = hist_doc_fp(d);
	int slot_i = -1;
	for (int i = 0; i < 2; i++) {
		const HistCacheSlot *sl = &c->hist_snap[i];
		if (sl->valid && sl->hist_id == hist_id && sl->doc_id == d->id && sl->doc_fp == fp && sl->w == c->w && sl->h == c->h && sl->lvl0) {
			slot_i = i;
			break;
		}
	}
	if (slot_i < 0) return false;
	cache_async_wait(c);
	/* Validate TreeCache/chunks/runs/splits selectively against the restored document (keeping
	 * unaffected lower checkpoints warm), then swap in the exact level-0 display snapshot. */
	cache_validate_identity(c, d);
	HistCacheSlot *sl = &c->hist_snap[slot_i];
	memcpy(c->lvl[0], sl->lvl0, sl->bytes);
	size_t nt = (size_t)c->tw * c->th;
	memset(c->dirty, 0, nt);
	if (c->band_done) memset(c->band_done, 0, nt);
	if (c->pending) memset(c->pending, 0, nt);
	if (c->cell_dirty) memset(c->cell_dirty, 0, nt * sizeof(uint16_t));
	c->edit_active = false;
	c->coarse_kept = false;
	comp_tile_cache_inval_all(c);
	cache_refresh_mips(c, 0, rect_make(0, 0, c->w, c->h));
	c->generation++;
	return true;
}

/* ---- H6 (PhotoCraft proxy.rs): reduced-resolution proxy document ---- */

static bool layer_effectively_visible(const Document *d, const Layer *l) {
	if (!l->visible) return false;
	uint64_t pid = l->parent_id;
	for (int guard = 0; pid != 0 && guard < 32; guard++) {
		int p = doc_find_layer_by_id(d, pid);
		if (p < 0) break;
		if (!d->layers[p]->visible) return false;
		pid = d->layers[p]->parent_id;
	}
	return true;
}

bool compose_proxy_faithful(const Document *d) {
	if (!d || !cphoto_env_on("CPHOTO_PROXY_PREVIEW")) return false;
	for (int i = 0; i < d->nlayers; i++) {
		const Layer *l = d->layers[i];
		if (!layer_effectively_visible(d, l)) continue;
		if (l->fx && l->fx->on && l->fx->n > 0) return false;
		if (l->kind == LAYER_FILL && l->fill_kind == FILL_PATTERN) return false;
	}
	return true;
}

static void downsample_surface_box(Surface *dst, const Surface *src, int k, bool is_mask) {
	if (k <= 1) { surface_clone(dst, src); return; }
	surface_init(dst, src->fmt, src->def);
	Rect b = surface_tile_bounds(src);
	if (rect_is_empty(b)) return;
	int x0 = (b.x0 >= 0) ? b.x0 / k : (b.x0 - k + 1) / k;
	int y0 = (b.y0 >= 0) ? b.y0 / k : (b.y0 - k + 1) / k;
	int x1 = (b.x1 >= 0) ? (b.x1 + k - 1) / k : b.x1 / k;
	int y1 = (b.y1 >= 0) ? (b.y1 + k - 1) / k : b.y1 / k;
	int ow = x1 - x0, oh = y1 - y0;
	if (ow <= 0 || oh <= 0) return;
	int sw = ow * k;
	int ch_stride = is_mask ? 1 : 4;
	float *srow = pc_alloc((size_t)sw * k * ch_stride * sizeof(float), MEM_SCRATCH);
	float *orow = pc_alloc((size_t)ow * ch_stride * sizeof(float), MEM_SCRATCH);
	float inv_kk = 1.0f / (float)(k * k);
	for (int oy = 0; oy < oh; oy++) {
		int sy0 = (y0 + oy) * k;
		Rect sr = rect_make(x0 * k, sy0, x0 * k + sw, sy0 + k);
		if (is_mask) surface_read_mask_region(src, sr, srow);
		else surface_read_rgba_region(src, sr, srow);
		for (int ox = 0; ox < ow; ox++) {
			if (is_mask) {
				float acc = 0.0f;
				for (int dy = 0; dy < k; dy++)
					for (int dx = 0; dx < k; dx++)
						acc += srow[(size_t)dy * sw + ox * k + dx];
				orow[ox] = acc * inv_kk;
			} else {
				float acc[4] = { 0, 0, 0, 0 };
				for (int dy = 0; dy < k; dy++)
					for (int dx = 0; dx < k; dx++) {
						const float *p = srow + ((size_t)dy * sw + ox * k + dx) * 4;
						float a = fclamp(p[3], 0.0f, 1.0f);
						acc[0] += p[0] * a; acc[1] += p[1] * a; acc[2] += p[2] * a; acc[3] += a;
					}
				float *o = orow + (size_t)ox * 4;
				float a = acc[3] * inv_kk;
				if (a > 1e-6f) {
					float inv_a = 1.0f / acc[3];
					o[0] = fclamp(acc[0] * inv_a, 0.0f, 1.0f);
					o[1] = fclamp(acc[1] * inv_a, 0.0f, 1.0f);
					o[2] = fclamp(acc[2] * inv_a, 0.0f, 1.0f);
				} else o[0] = o[1] = o[2] = 0.0f;
				o[3] = fclamp(a, 0.0f, 1.0f);
			}
		}
		Rect dr = rect_make(x0, y0 + oy, x1, y0 + oy + 1);
		if (is_mask) surface_write_mask_region(dst, dr, orow);
		else surface_write_rgba_region(dst, dr, orow);
	}
	pc_free(orow);
	pc_free(srow);
	surface_prune(dst);
}

Document *compose_proxy_document(const Document *d, int k) {
	if (!d) return NULL;
	Document *p = doc_clone(d);
	if (k <= 1 || !cphoto_env_on("CPHOTO_PROXY_PREVIEW")) return p;
	p->w = imax(1, (d->w + k - 1) / k);
	p->h = imax(1, (d->h + k - 1) / k);
	for (int i = 0; i < p->nlayers; i++) {
		Layer *l = doc_layer_mut(p, i);
		layer_ensure_loaded(l);
		Surface np, nm;
		downsample_surface_box(&np, &l->pixels, k, false);
		surface_free(&l->pixels);
		l->pixels = np;
		if (l->has_mask) {
			downsample_surface_box(&nm, &l->mask, k, true);
			surface_free(&l->mask);
			l->mask = nm;
		}
		l->ox /= k;
		l->oy /= k;
	}
	if (p->has_selection) {
		Surface ns;
		downsample_surface_box(&ns, &p->selection, k, true);
		surface_free(&p->selection);
		p->selection = ns;
	}
	for (int i = 0; i < p->nchannels; i++) {
		Surface nc;
		downsample_surface_box(&nc, &p->channels[i].data, k, true);
		surface_free(&p->channels[i].data);
		p->channels[i].data = nc;
	}
	return p;
}
