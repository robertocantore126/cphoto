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

void cache_hist_save(CompCache *c, const Document *d, uint64_t hist_id) {
	if (!c || !d || hist_id == 0 || !cphoto_env_on("CPHOTO_HIST_CACHE_SWAP")) return;
	if (c->dense_from > 0 || !c->lvl[0] || c->edit_active || cache_refine_pending(c)) return;
	uint64_t npix = (uint64_t)c->lw[0] * (uint64_t)c->lh[0];
	if (npix == 0 || npix > HIST_SWAP_MAX_PIXELS) return;
	int nt = c->tw * c->th;
	for (int i = 0; i < nt; i++) if (c->dirty[i]) return;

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
	sl->w = c->w;
	sl->h = c->h;
	sl->valid = true;
}

bool cache_hist_try_swap(CompCache *c, const Document *d, uint64_t hist_id) {
	if (!c || !d || hist_id == 0 || cache_skip_manual_inval() || !cphoto_env_on("CPHOTO_HIST_CACHE_SWAP")) return false;
	if (c->dense_from > 0 || !c->lvl[0]) return false;
	int slot_i = -1;
	for (int i = 0; i < 2; i++) {
		const HistCacheSlot *sl = &c->hist_snap[i];
		if (sl->valid && sl->hist_id == hist_id && sl->doc_id == d->id && sl->w == c->w && sl->h == c->h && sl->lvl0) {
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
