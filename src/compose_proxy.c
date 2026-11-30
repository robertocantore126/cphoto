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
	if (!c || !d || !state || hist_id == 0) return;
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
	if (!c) return false;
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
	if (!c || !d || hist_id == 0 || cache_skip_manual_inval()) return false;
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
	if (c->gpu_dirty) { memset(c->gpu_dirty, 1, nt); c->gpu_dirty_gen++; }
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
