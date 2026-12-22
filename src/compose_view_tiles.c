/* Screen-sized GPU canvas view tile pool (Plan 2.2, Steps 4-9).
 * Thread-safe via an internal leaf PlatRw lock (never held across D3D11 calls) so the
 * background GPU compose thread and the UI presentation thread can share it safely. */
#define PC_MEM_TAG MEM_CACHE
#include "compose_view_tiles.h"
#include "trace/trace.h"
#include <math.h>
#include <string.h>

#define VT_HASH_CAP 4096u
#define VT_HASH_MASK (VT_HASH_CAP - 1u)

typedef struct {
	uint64_t key;
	uint64_t last_use;
	uint64_t pin_frame;
	uint16_t vx, vy;
	uint16_t sub_done, sub_need;
	uint8_t shift;
	uint8_t used;
	uint8_t ready;
	uint8_t stale;
} ViewSlot;

struct ViewTileStore {
	PlatRw lock;
	uint64_t doc_id;
	int doc_w, doc_h;
	int tw, th, nt;
	uint64_t clock;
	uint64_t frame_gen;
	uint32_t used_count;
	uint32_t high_water;
	ViewSlot slots[VIEW_TILE_MAX_SLOTS];
	uint32_t htab[VT_HASH_CAP];
	uint8_t *doc_ready; /* per doc tile: bitmask (bit sh = clean at shift sh) */
	uint32_t *changed;  /* per doc tile: the edit count when it was last invalidated */
	uint32_t edits;     /* how often tiles were invalidated */
	uint32_t composing; /* the edit count of the document being composed */
	uint32_t *vtable_buf;
	uint32_t vtable_cap;
};

static inline uint64_t vt_key(int shift, int vx, int vy) {
	return (((uint64_t)(uint32_t)shift) << 40) | (((uint64_t)(uint32_t)vy) << 20) | (uint64_t)(uint32_t)vx;
}

static inline uint32_t vt_hash(uint64_t k) {
	k ^= k >> 33; k *= 0xff51afd7ed558ccdULL; k ^= k >> 33;
	return (uint32_t)k & VT_HASH_MASK;
}

static uint16_t vt_sub_need(const ViewTileStore *vt, int shift, int vx, int vy) {
	int step = 1 << shift;
	int tx0 = vx * step, ty0 = vy * step;
	int tx1 = imin(tx0 + step, vt->tw), ty1 = imin(ty0 + step, vt->th);
	return (tx1 > tx0 && ty1 > ty0) ? (uint16_t)((tx1 - tx0) * (ty1 - ty0)) : 1u;
}

static void vt_rehash(ViewTileStore *vt) {
	for (uint32_t i = 0; i < VT_HASH_CAP; i++) vt->htab[i] = VIEW_TILE_NONE;
	for (uint32_t s = 0; s < vt->high_water; s++) {
		if (!vt->slots[s].used) continue;
		uint32_t h = vt_hash(vt->slots[s].key);
		while (vt->htab[h] != VIEW_TILE_NONE) h = (h + 1u) & VT_HASH_MASK;
		vt->htab[h] = s;
	}
}

static uint32_t vt_find_locked(const ViewTileStore *vt, uint64_t key) {
	uint32_t h = vt_hash(key);
	for (uint32_t k = 0; k < VT_HASH_CAP; k++) {
		uint32_t s = vt->htab[(h + k) & VT_HASH_MASK];
		if (s == VIEW_TILE_NONE) return VIEW_TILE_NONE;
		if (vt->slots[s].used && vt->slots[s].key == key) return s;
	}
	return VIEW_TILE_NONE;
}

static void vt_reset_locked(ViewTileStore *vt) {
	memset(vt->slots, 0, sizeof vt->slots);
	for (uint32_t i = 0; i < VT_HASH_CAP; i++) vt->htab[i] = VIEW_TILE_NONE;
	vt->used_count = 0; vt->high_water = 0; vt->clock = 0; vt->frame_gen = 0;
	if (vt->doc_ready && vt->nt > 0) { memset(vt->doc_ready, 0, (size_t)vt->nt); memset(vt->changed, 0, (size_t)vt->nt * sizeof *vt->changed); }
	vt->edits = 0; vt->composing = UINT32_MAX;
	vt->doc_id = 0;
}

ViewTileStore *view_tiles_create(void) {
	ViewTileStore *vt = (ViewTileStore *)pc_calloc(1, sizeof(ViewTileStore), MEM_CACHE);
	for (uint32_t i = 0; i < VT_HASH_CAP; i++) vt->htab[i] = VIEW_TILE_NONE;
	return vt;
}

void view_tiles_destroy(ViewTileStore *vt) {
	if (!vt) return;
	pc_free(vt->doc_ready); pc_free(vt->changed);
	pc_free(vt->vtable_buf);
	pc_free(vt);
}

void view_tiles_reset(ViewTileStore *vt) {
	if (!vt) return;
	plat_rw_exclusive(&vt->lock);
	vt_reset_locked(vt);
	plat_rw_exclusive_done(&vt->lock);
}

bool view_tiles_ensure_doc(ViewTileStore *vt, uint64_t doc_id, int doc_w, int doc_h) {
	if (!vt || doc_w <= 0 || doc_h <= 0) return false;
	int tw = (doc_w + TILE_SIZE - 1) / TILE_SIZE, th = (doc_h + TILE_SIZE - 1) / TILE_SIZE, nt = tw * th;
	plat_rw_exclusive(&vt->lock);
	if (vt->doc_id == doc_id && vt->doc_w == doc_w && vt->doc_h == doc_h && vt->nt == nt && vt->doc_ready) {
		plat_rw_exclusive_done(&vt->lock);
		return false;
	}
	vt_reset_locked(vt);
	pc_free(vt->doc_ready); pc_free(vt->changed);
	vt->changed = nt > 0 ? (uint32_t *)pc_calloc((size_t)nt, sizeof *vt->changed, MEM_CACHE) : NULL;
	vt->doc_ready = nt > 0 ? (uint8_t *)pc_calloc((size_t)nt, 1, MEM_CACHE) : NULL;
	vt->doc_id = doc_id; vt->doc_w = doc_w; vt->doc_h = doc_h;
	vt->tw = tw; vt->th = th; vt->nt = nt;
	plat_rw_exclusive_done(&vt->lock);
	return true;
}

uint32_t view_tiles_lookup(const ViewTileStore *vt, int shift, int vx, int vy) {
	if (!vt || shift < 0 || shift >= VIEW_TILE_LEVELS || vx < 0 || vy < 0) return VIEW_TILE_NONE;
	plat_rw_shared((PlatRw *)&vt->lock);
	uint32_t s = vt_find_locked(vt, vt_key(shift, vx, vy));
	plat_rw_shared_done((PlatRw *)&vt->lock);
	return s;
}

static uint32_t vt_acquire_locked(ViewTileStore *vt, int shift, int vx, int vy) {
	uint64_t key = vt_key(shift, vx, vy);
	uint32_t s = vt_find_locked(vt, key);
	if (s != VIEW_TILE_NONE) {
		vt->slots[s].last_use = ++vt->clock;
		vt->slots[s].pin_frame = vt->frame_gen;
		PC_COUNT(C_VPOOL_HIT, 1);
		return s;
	}
	PC_COUNT(C_VPOOL_MISS, 1);
	uint32_t dst = VIEW_TILE_NONE;
	if (vt->high_water < VIEW_TILE_MAX_SLOTS) {
		dst = vt->high_water++;
	} else {
		uint64_t best_use = UINT64_MAX;
		for (uint32_t i = 0; i < VIEW_TILE_MAX_SLOTS; i++) {
			if (!vt->slots[i].used) { dst = i; break; }
			if (vt->slots[i].pin_frame == vt->frame_gen) continue;
			if (vt->slots[i].last_use < best_use) { best_use = vt->slots[i].last_use; dst = i; }
		}
		if (dst == VIEW_TILE_NONE) {
			for (uint32_t i = 0; i < VIEW_TILE_MAX_SLOTS; i++)
				if (vt->slots[i].last_use < best_use) { best_use = vt->slots[i].last_use; dst = i; }
		}
		if (vt->slots[dst].used) {
			int osh = vt->slots[dst].shift, ostep = 1 << osh;
			int tx0 = (int)vt->slots[dst].vx * ostep, ty0 = (int)vt->slots[dst].vy * ostep;
			uint8_t bit = (uint8_t)(1u << osh);
			if (vt->doc_ready) {
				for (int ty = ty0; ty < ty0 + ostep && ty < vt->th; ty++)
					for (int tx = tx0; tx < tx0 + ostep && tx < vt->tw; tx++)
						vt->doc_ready[ty * vt->tw + tx] &= (uint8_t)~bit;
			}
			vt->slots[dst].used = 0; vt->used_count--;
			PC_COUNT(C_VPOOL_EVICT, 1);
			vt_rehash(vt);
		}
	}
	uint16_t need = vt_sub_need(vt, shift, vx, vy);
	vt->slots[dst] = (ViewSlot){ key, ++vt->clock, vt->frame_gen, (uint16_t)vx, (uint16_t)vy, 0, need, (uint8_t)shift, 1, 0, 0 };
	vt->used_count++;
	uint32_t h = vt_hash(key);
	while (vt->htab[h] != VIEW_TILE_NONE) h = (h + 1u) & VT_HASH_MASK;
	vt->htab[h] = dst;
	return dst;
}

uint32_t view_tiles_acquire(ViewTileStore *vt, int shift, int vx, int vy) {
	if (!vt || shift < 0 || shift >= VIEW_TILE_LEVELS || vx < 0 || vy < 0) return VIEW_TILE_NONE;
	plat_rw_exclusive(&vt->lock);
	uint32_t s = vt_acquire_locked(vt, shift, vx, vy);
	plat_rw_exclusive_done(&vt->lock);
	return s;
}

void view_tiles_mark_ready(ViewTileStore *vt, int shift, int vx, int vy) {
	if (!vt || shift < 0 || shift >= VIEW_TILE_LEVELS || vx < 0 || vy < 0) return;
	plat_rw_exclusive(&vt->lock);
	uint32_t s = vt_find_locked(vt, vt_key(shift, vx, vy));
	if (s != VIEW_TILE_NONE) { vt->slots[s].sub_done = vt->slots[s].sub_need; vt->slots[s].ready = 1; vt->slots[s].stale = 0; }
	plat_rw_exclusive_done(&vt->lock);
}

void view_tiles_mark_vtile_ready(ViewTileStore *vt, int shift, int vx, int vy, uint8_t *gpu_dirty) {
	if (!vt || shift < 0 || shift >= VIEW_TILE_LEVELS) return;
	plat_rw_exclusive(&vt->lock);
	uint32_t s = vt_find_locked(vt, vt_key(shift, vx, vy));
	int step = 1 << shift, tx0 = vx * step, ty0 = vy * step, tx1 = imin(tx0 + step, vt->tw), ty1 = imin(ty0 + step, vt->th), done = 0;
	uint8_t bit = (uint8_t)(1u << shift);
	if (s != VIEW_TILE_NONE && vt->doc_ready) {
		for (int ty = ty0; ty < ty1; ty++) for (int tx = tx0; tx < tx1; tx++) {
			int idx = ty * vt->tw + tx;
			if (vt->changed[idx] > vt->composing) continue; /* edited since: what was drawn is the old picture */
			vt->doc_ready[idx] |= bit; done++;
			if (gpu_dirty) gpu_dirty[idx] = 0;
		}
		vt->slots[s].sub_done = (uint16_t)done; vt->slots[s].ready = 1;
		vt->slots[s].stale = done < vt->slots[s].sub_need;
	}
	plat_rw_exclusive_done(&vt->lock);
}

uint32_t view_tiles_edits(ViewTileStore *vt) {
	plat_rw_shared(&vt->lock);
	uint32_t e = vt->edits;
	plat_rw_shared_done(&vt->lock);
	return e;
}

void view_tiles_composing(ViewTileStore *vt, uint32_t edits) {
	plat_rw_exclusive(&vt->lock);
	vt->composing = edits;
	plat_rw_exclusive_done(&vt->lock);
}

bool view_tiles_holds(const ViewTileStore *vt, uint64_t doc_id, int doc_w, int doc_h) {
	plat_rw_shared((PlatRw *)&vt->lock);
	bool ok = vt->doc_id == doc_id && vt->doc_w == doc_w && vt->doc_h == doc_h && vt->doc_ready;
	plat_rw_shared_done((PlatRw *)&vt->lock);
	return ok;
}

bool view_tiles_is_ready(const ViewTileStore *vt, int shift, int vx, int vy) {
	if (!vt || shift < 0 || shift >= VIEW_TILE_LEVELS || vx < 0 || vy < 0) return false;
	plat_rw_shared((PlatRw *)&vt->lock);
	uint32_t s = vt_find_locked(vt, vt_key(shift, vx, vy));
	bool ok = s != VIEW_TILE_NONE && vt->slots[s].ready && !vt->slots[s].stale;
	plat_rw_shared_done((PlatRw *)&vt->lock);
	return ok;
}

void view_tiles_begin_frame(ViewTileStore *vt, const PlatGpuViewParams *vp, int cur_step) {
	if (!vt || !vp) return;
	plat_rw_exclusive(&vt->lock);
	if (vt->doc_w <= 0 || vt->doc_h <= 0) { plat_rw_exclusive_done(&vt->lock); return; }
	vt->frame_gen++;
	int vx0 = iclamp((int)floor(vp->pan_x), 0, vt->doc_w);
	int vy0 = iclamp((int)floor(vp->pan_y), 0, vt->doc_h);
	int vx1 = iclamp((int)ceil(vp->pan_x + vp->dst_w * vp->inv_zoom), 0, vt->doc_w);
	int vy1 = iclamp((int)ceil(vp->pan_y + vp->dst_h * vp->inv_zoom), 0, vt->doc_h);
	if (vx0 < vx1 && vy0 < vy1) {
		int csh = view_step_to_shift(cur_step);
		for (int sh = csh; sh < VIEW_TILE_LEVELS; sh++) {
			int span = TILE_SIZE << sh;
			int gx0 = imax(0, (vx0 / span) - 1), gy0 = imax(0, (vy0 / span) - 1);
			int gx1 = imin((vt->doc_w + span - 1) / span - 1, (vx1 - 1) / span + 1);
			int gy1 = imin((vt->doc_h + span - 1) / span - 1, (vy1 - 1) / span + 1);
			for (int gy = gy0; gy <= gy1; gy++) for (int gx = gx0; gx <= gx1; gx++) {
				uint32_t s = vt_find_locked(vt, vt_key(sh, gx, gy));
				if (s != VIEW_TILE_NONE) { vt->slots[s].pin_frame = vt->frame_gen; vt->slots[s].last_use = ++vt->clock; }
			}
		}
	}
	plat_rw_exclusive_done(&vt->lock);
}

uint32_t view_tiles_slot_for_doc(const ViewTileStore *vt, int step, uint32_t doc_tidx) {
	if (!vt) return VIEW_TILE_NONE;
	plat_rw_shared((PlatRw *)&vt->lock);
	uint32_t s = VIEW_TILE_NONE;
	if (vt->tw > 0 && (int)doc_tidx < vt->nt) {
		int sh = view_step_to_shift(step);
		s = vt_find_locked(vt, vt_key(sh, (int)(doc_tidx % (uint32_t)vt->tw) >> sh, (int)(doc_tidx / (uint32_t)vt->tw) >> sh));
	}
	plat_rw_shared_done((PlatRw *)&vt->lock);
	return s;
}

uint32_t view_tiles_acquire_for_doc(ViewTileStore *vt, int step, uint32_t doc_tidx) {
	if (!vt) return VIEW_TILE_NONE;
	plat_rw_exclusive(&vt->lock);
	uint32_t s = VIEW_TILE_NONE;
	if (vt->tw > 0 && (int)doc_tidx < vt->nt) {
		int sh = view_step_to_shift(step);
		s = vt_acquire_locked(vt, sh, (int)(doc_tidx % (uint32_t)vt->tw) >> sh, (int)(doc_tidx / (uint32_t)vt->tw) >> sh);
	}
	plat_rw_exclusive_done(&vt->lock);
	return s;
}

uint32_t view_tiles_slot_doc(const ViewTileStore *vt, uint32_t doc_tidx) {
	return view_tiles_slot_for_doc(vt, 1, doc_tidx);
}

bool view_tiles_doc_is_ready(const ViewTileStore *vt, int step, uint32_t doc_tidx) {
	if (!vt) return false;
	plat_rw_shared((PlatRw *)&vt->lock);
	bool ok = false;
	if (vt->doc_ready && vt->tw > 0 && (int)doc_tidx < vt->nt) {
		int sh = view_step_to_shift(step);
		if (vt->doc_ready[doc_tidx] & (1u << sh)) {
			int tx = (int)(doc_tidx % (uint32_t)vt->tw), ty = (int)(doc_tidx / (uint32_t)vt->tw);
			ok = vt_find_locked(vt, vt_key(sh, tx >> sh, ty >> sh)) != VIEW_TILE_NONE;
		}
	}
	plat_rw_shared_done((PlatRw *)&vt->lock);
	return ok;
}

bool view_tiles_all_vis_ready(const ViewTileStore *vt, const uint8_t *gpu_dirty, int tw, int vtx0, int vty0, int vtx1, int vty1, int step) {
	if (!vt || vtx1 < vtx0 || vty1 < vty0) return false;
	plat_rw_shared((PlatRw *)&vt->lock);
	bool ok = vt->doc_ready && vt->tw == tw;
	int sh = view_step_to_shift(step);
	uint8_t bit = (uint8_t)(1u << sh);
	for (int ty = vty0; ok && ty <= vty1; ty++) for (int tx = vtx0; ok && tx <= vtx1; tx++) {
		uint32_t idx = (uint32_t)(ty * tw + tx);
		if ((int)idx >= vt->nt || (gpu_dirty && gpu_dirty[idx]) || !(vt->doc_ready[idx] & bit) ||
			vt_find_locked(vt, vt_key(sh, tx >> sh, ty >> sh)) == VIEW_TILE_NONE)
			ok = false;
	}
	plat_rw_shared_done((PlatRw *)&vt->lock);
	return ok;
}

void view_tiles_doc_mark_ready(ViewTileStore *vt, int step, uint32_t doc_tidx) {
	if (!vt) return;
	plat_rw_exclusive(&vt->lock);
	if (vt->doc_ready && vt->tw > 0 && (int)doc_tidx < vt->nt && vt->changed[doc_tidx] <= vt->composing) {
		int sh = view_step_to_shift(step);
		uint8_t bit = (uint8_t)(1u << sh);
		int tx = (int)(doc_tidx % (uint32_t)vt->tw), ty = (int)(doc_tidx / (uint32_t)vt->tw);
		uint32_t s = vt_find_locked(vt, vt_key(sh, tx >> sh, ty >> sh));
		if (s != VIEW_TILE_NONE) {
			if (!(vt->doc_ready[doc_tidx] & bit)) {
				vt->doc_ready[doc_tidx] |= bit;
				if (vt->slots[s].sub_done < vt->slots[s].sub_need) vt->slots[s].sub_done++;
			}
			if (vt->slots[s].sub_done >= vt->slots[s].sub_need) { vt->slots[s].ready = 1; vt->slots[s].stale = 0; }
		}
	}
	plat_rw_exclusive_done(&vt->lock);
}

static void vt_inval_locked(ViewTileStore *vt, uint32_t doc_tidx) {
	uint8_t mask = vt->doc_ready[doc_tidx];
	vt->changed[doc_tidx] = vt->edits;
	if (mask == 0) return;
	vt->doc_ready[doc_tidx] = 0;
	int tx = (int)(doc_tidx % (uint32_t)vt->tw), ty = (int)(doc_tidx / (uint32_t)vt->tw);
	for (int sh = 0; sh < VIEW_TILE_LEVELS; sh++) {
		if (!(mask & (1u << sh))) continue;
		uint32_t s = vt_find_locked(vt, vt_key(sh, tx >> sh, ty >> sh));
		if (s != VIEW_TILE_NONE) {
			if (vt->slots[s].sub_done > 0) vt->slots[s].sub_done--;
			vt->slots[s].stale = 1;
		}
	}
}

void view_tiles_doc_invalidate(ViewTileStore *vt, uint32_t doc_tidx) {
	if (!vt) return;
	plat_rw_exclusive(&vt->lock);
	if (vt->doc_ready && (int)doc_tidx < vt->nt) { vt->edits++; vt_inval_locked(vt, doc_tidx); }
	plat_rw_exclusive_done(&vt->lock);
}

void view_tiles_sync_dirty(ViewTileStore *vt, const uint8_t *gpu_dirty, int nt) {
	if (!vt || !gpu_dirty) return;
	plat_rw_exclusive(&vt->lock);
	if (vt->doc_ready) {
		int n = imin(nt, vt->nt);
		vt->edits++;
		for (int i = 0; i < n; i++) if (gpu_dirty[i]) vt_inval_locked(vt, (uint32_t)i);
	}
	plat_rw_exclusive_done(&vt->lock);
}

void view_tiles_upload_cpu_doc(ViewTileStore *vt, PlatGpuRes *res, uint32_t doc_tidx, int step, const uint8_t *rgba8_256) {
	if (!vt || !res || !rgba8_256) return;
	uint32_t s = view_tiles_acquire_for_doc(vt, step, doc_tidx);
	if (s == VIEW_TILE_NONE) return;
	if (!plat_gpu_res_ensure_pool(res, view_tiles_need_slots(vt))) return;
	if (step <= 1) {
		plat_gpu_res_upload_out_tile(res, s, rgba8_256);
		view_tiles_doc_mark_ready(vt, step, doc_tidx);
		return;
	}
	int sh = view_step_to_shift(step), st = 1 << sh;
	plat_rw_shared(&vt->lock);
	int tw = vt->tw;
	plat_rw_shared_done(&vt->lock);
	if (tw <= 0) return;
	int tx = (int)(doc_tidx % (uint32_t)tw), ty = (int)(doc_tidx / (uint32_t)tw);
	int n = TILE_SIZE >> sh;
	int dx = (tx & (st - 1)) * n, dy = (ty & (st - 1)) * n;
	uint8_t sub[128 * 128 * 4];
	for (int y = 0; y < n; y++) {
		const uint8_t *src_row = rgba8_256 + (size_t)(y << sh) * TILE_SIZE * 4u;
		uint8_t *dst_row = sub + (size_t)y * (size_t)n * 4u;
		for (int x = 0; x < n; x++) memcpy(dst_row + (size_t)x * 4u, src_row + (size_t)(x << sh) * 4u, 4u);
	}
	plat_gpu_res_upload_out_subrect(res, s, dx, dy, n, n, sub);
	view_tiles_doc_mark_ready(vt, step, doc_tidx);
}

void view_tiles_build_table(ViewTileStore *vt, const PlatGpuViewParams *vp, int cur_step, PlatGpuViewTable *out_vt) {
	memset(out_vt, 0, sizeof *out_vt);
	if (!vt || !vp) return;
	plat_rw_exclusive(&vt->lock);
	if (vt->doc_w <= 0 || vt->doc_h <= 0) { plat_rw_exclusive_done(&vt->lock); return; }
	int csh = view_step_to_shift(cur_step);
	out_vt->cur_shift = (uint32_t)csh;
	int vx0 = iclamp((int)floor(vp->pan_x), 0, vt->doc_w);
	int vy0 = iclamp((int)floor(vp->pan_y), 0, vt->doc_h);
	int vx1 = iclamp((int)ceil(vp->pan_x + vp->dst_w * vp->inv_zoom), 0, vt->doc_w);
	int vy1 = iclamp((int)ceil(vp->pan_y + vp->dst_h * vp->inv_zoom), 0, vt->doc_h);
	if (vx0 >= vx1 || vy0 >= vy1) { plat_rw_exclusive_done(&vt->lock); return; }
	uint32_t total = 0;
	int gx0[VIEW_TILE_LEVELS], gy0[VIEW_TILE_LEVELS], gw[VIEW_TILE_LEVELS], gh[VIEW_TILE_LEVELS];
	for (int sh = 0; sh < VIEW_TILE_LEVELS; sh++) {
		int span = TILE_SIZE << sh;
		int max_x = (vt->doc_w + span - 1) / span, max_y = (vt->doc_h + span - 1) / span;
		int x0 = imax(0, (vx0 / span) - 1), y0 = imax(0, (vy0 / span) - 1);
		int x1 = imin(max_x - 1, (vx1 - 1) / span + 1), y1 = imin(max_y - 1, (vy1 - 1) / span + 1);
		int w = x1 >= x0 ? x1 - x0 + 1 : 0, h = y1 >= y0 ? y1 - y0 + 1 : 0;
		if (sh < csh && (uint64_t)w * (uint64_t)h > 1024ULL) { w = h = 0; }
		gx0[sh] = x0; gy0[sh] = y0; gw[sh] = w; gh[sh] = h;
		out_vt->lvl_info[sh][0] = (uint32_t)x0;
		out_vt->lvl_info[sh][1] = (uint32_t)y0;
		out_vt->lvl_info[sh][2] = (uint32_t)w | ((uint32_t)h << 16);
		out_vt->lvl_info[sh][3] = total;
		total += (uint32_t)(w * h);
	}
	if (total > 0) {
		if (total > vt->vtable_cap) {
			uint32_t nc = total < 256u ? 256u : total * 2u;
			pc_free(vt->vtable_buf);
			vt->vtable_buf = (uint32_t *)pc_alloc((size_t)nc * sizeof(uint32_t), MEM_CACHE);
			vt->vtable_cap = nc;
		}
		for (int sh = 0; sh < VIEW_TILE_LEVELS; sh++) {
			uint32_t off = out_vt->lvl_info[sh][3];
			for (int y = 0; y < gh[sh]; y++) for (int x = 0; x < gw[sh]; x++) {
				uint32_t s = vt_find_locked(vt, vt_key(sh, gx0[sh] + x, gy0[sh] + y));
				if (s != VIEW_TILE_NONE) s = vt->slots[s].ready ? (s | (vt->slots[s].stale ? 0x80000000u : 0u)) : VIEW_TILE_NONE;
				vt->vtable_buf[off + (uint32_t)y * (uint32_t)gw[sh] + (uint32_t)x] = s;
			}
		}
		out_vt->slots = vt->vtable_buf;
		out_vt->nslots = total;
	}
	plat_rw_exclusive_done(&vt->lock);
}

uint32_t view_tiles_need_slots(const ViewTileStore *vt) {
	if (!vt) return 1u;
	plat_rw_shared((PlatRw *)&vt->lock);
	uint32_t n = vt->high_water > 0 ? vt->high_water : 1u;
	plat_rw_shared_done((PlatRw *)&vt->lock);
	return n;
}

uint32_t view_tiles_used_slots(const ViewTileStore *vt) {
	if (!vt) return 0u;
	plat_rw_shared((PlatRw *)&vt->lock);
	uint32_t n = vt->used_count;
	plat_rw_shared_done((PlatRw *)&vt->lock);
	return n;
}

uint32_t view_tiles_evict_unpinned(ViewTileStore *vt, uint32_t target) {
	if (!vt || target == 0) return 0u;
	plat_rw_exclusive(&vt->lock);
	uint32_t freed = 0;
	for (uint32_t i = 0; i < vt->high_water && freed < target; i++) {
		ViewSlot *s = &vt->slots[i];
		if (!s->used || s->pin_frame == vt->frame_gen) continue;
		if (vt->doc_ready && vt->tw > 0) {
			int span = 1 << s->shift, tx0 = s->vx * span, ty0 = s->vy * span;
			int tx1 = imin(vt->tw, tx0 + span), ty1 = imin(vt->th, ty0 + span);
			uint8_t clr = (uint8_t)~(1u << s->shift);
			for (int ty = ty0; ty < ty1; ty++)
				for (int tx = tx0; tx < tx1; tx++)
					vt->doc_ready[ty * vt->tw + tx] &= clr;
		}
		s->used = 0; s->ready = 0; s->stale = 0;
		vt->used_count--; freed++;
	}
	if (freed > 0) vt_rehash(vt);
	plat_rw_exclusive_done(&vt->lock);
	return freed;
}

int view_tiles_doc_nt(const ViewTileStore *vt) {
	if (!vt) return 0;
	plat_rw_shared((PlatRw *)&vt->lock);
	int n = vt->nt;
	plat_rw_shared_done((PlatRw *)&vt->lock);
	return n;
}
