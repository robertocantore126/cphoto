/* H5 (history cache swaps for last 2 states) and H6 (PhotoCraft proxy.rs reduced preview). */
#define PC_MEM_TAG MEM_CACHE
#include "compose.h"
#include "compose_view_tiles.h"
#include "compose_gpu_vtile.h"
#include "compose_gpu_thread.h"
#include "plat.h"
#include "trace/trace.h"
#include <math.h>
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
	bool gate = g_hist_cost_gate >= 0 ? g_hist_cost_gate != 0 : CPHOTO_SW(CPHOTO_HIST_COST_GATE);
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

/* ---------------- resident GPU progressive view driver ---------------- */
static double ms_since(uint64_t t0) { return (double)(plat_ticks() - t0) * 1000.0 / (double)plat_tick_freq(); }
static double g_view_ms = 14.0; void compose_gpu_view_budget(double ms) { g_view_ms = ms; } static bool g_view_whole; void compose_gpu_view_whole(void) { g_view_whole = true; } static bool g_view_working, g_view_has_more, g_view_behind; static uint64_t g_view_synced_gen;
static bool flush_sync_batch(CompGpu *cg, CompCache *c, const Document *d, ViewTileStore *vt, const uint32_t *batch, int nb, int step, uint8_t flag) {
	if (nb <= 0) return true;
	if (!compose_gpu_sync_view(cg, c, d, batch, nb, step) || compose_gpu_route(cg) == GPU_ROUTE_CPU) return false;
	if (compose_gpu_tf_failed()) return true; /* leave gpu_dirty set: app_canvas switches to CPU preview */
	(void)flag;
	for (int k = 0; k < nb; k++) { c->gpu_dirty[batch[k]] = 0; view_tiles_doc_mark_ready(vt, step, batch[k]); } return true;
}

static bool sync_tile_box(CompGpu *cg, CompCache *c, const Document *d, ViewTileStore *vt, int tw, int tx0, int ty0, int tx1, int ty1, int pass_ring, int vtx0, int vty0, int vtx1, int vty1, int step, uint8_t flag, uint64_t t0, uint64_t budget) {
	uint32_t stack_ord[256], batch[64]; int max_o = (step >= 16 && !CPHOTO_SW(CPHOTO_ZOOM_MAX_STEP8)) ? 4096 : 256;
	uint32_t *order = max_o > 256 ? (uint32_t *)pc_alloc((size_t)max_o * sizeof(uint32_t), MEM_SCRATCH) : stack_ord;
	int no = 0, nb = 0; bool has_cold = false, ok = true; for (int ty = ty0; ty <= ty1 && no < max_o; ty++) for (int tx = tx0; tx <= tx1 && no < max_o; tx++) {
		if (pass_ring && tx >= vtx0 && tx <= vtx1 && ty >= vty0 && ty <= vty1) continue;
		uint32_t idx = (uint32_t)(ty * tw + tx);
		if (!c->gpu_dirty[idx] && view_tiles_doc_is_ready(vt, step, idx)) continue;
		order[no++] = idx;
	}
	compose_gpu_sort_center_out(order, no, tw, (vtx0 + vtx1) / 2, (vty0 + vty1) / 2);
	no = compose_ready_tiles_gpu(d, order, no, tw, step, pass_ring ? 0.0 : 6.0);
	compose_gpu_note_todo(cg, no);
	for (int oi = 0; oi < no; oi++) {
		uint32_t idx = order[oi]; if (!view_tiles_doc_is_ready(vt, step, idx)) has_cold = true;
		batch[nb++] = idx; int max_lim = step >= 16 ? 64 : ((d->nlayers >= 256) ? ((has_cold || step == 1) ? 8 : 16) : (has_cold ? 16 : 64));
		uint64_t now = plat_ticks(); int limit = compose_gpu_adaptive_batch(d->id, step, (now - t0 < budget) ? (budget - (now - t0)) : 0, max_lim);
		if (nb >= (step >= 16 ? imax(limit, imin(max_lim, d->nlayers / 160)) : limit)) { /* each batch looks at all layers */ uint64_t bt0 = plat_ticks(); if (!flush_sync_batch(cg, c, d, vt, batch, nb, step, flag)) { ok = false; break; } compose_gpu_note_batch_time(d->id, step, nb, plat_ticks() - bt0); nb = 0; has_cold = false; if (compose_gpu_tf_failed() || plat_ticks() - t0 >= budget) break; }
	}
	if (ok && nb > 0) { uint64_t bt0 = plat_ticks(); ok = flush_sync_batch(cg, c, d, vt, batch, nb, step, flag); if (ok) compose_gpu_note_batch_time(d->id, step, nb, plat_ticks() - bt0); }
	if (order != stack_ord) pc_free(order); return ok;
}

static CompGpu *g_view_cg = NULL; static PlatGpu *g_view_g = NULL;
static bool g_view_reset; /* a new view has not marked every tile dirty yet */
CompGpu *compose_gpu_view_cg(void) { return g_view_cg; }

/* An edit in an unchanged view never shows tiles of two states: the last complete picture stays until the next one is
 * complete. That one is not started over for the edits that come meanwhile, or a steady drag would show nothing at all. */
enum { HOLD_MS = 400 }; /* longer than this, tiles are shown as they come */
static struct { PlatGpuViewParams vp; uint64_t doc_id, since; bool complete; double took; int step, x0, y0, x1, y1; } g_pic;
double compose_gpu_view_took_ms(void) { return g_pic.since ? fmax(g_pic.took, ms_since(g_pic.since)) : g_pic.took; }
static bool pic_same_view(const Document *d, const PlatGpuViewParams *vp) {
	const PlatGpuViewParams *o = &g_pic.vp;
	return g_pic.doc_id == d->id && o->doc_w == vp->doc_w && o->doc_h == vp->doc_h && o->dst_w == vp->dst_w && o->dst_h == vp->dst_h && o->pan_x == vp->pan_x && o->pan_y == vp->pan_y && o->inv_zoom == vp->inv_zoom && o->bg_argb == vp->bg_argb;
}
/* How long the window's thread waits for a picture: most are there at once. One that already takes long will not be, and the
 * wait only makes the pointer slow. */
static double pic_wait(double ms) { return fmin(ms, g_pic.since && ms_since(g_pic.since) > 40.0 ? 3.0 : 10.0); }
static void pic_done(void) { if (g_pic.since) { g_pic.took = ms_since(g_pic.since); g_pic.since = 0; } }
/* The picture asked for before: shown when it is there, before the newer edits are looked at. True: not yet. */
static bool pic_under_way(CompGpu *cg, PlatGpu *g, ViewTileStore *vt, int tw, const PlatGpuViewParams *vp, double ms) {
	if (!g_pic.since) return false;
	PlatGpuViewParams p = *vp; p.mip_shift = g_pic.step;
	compose_gpu_thread_wait(ms);
	if (compose_gpu_thread_drawing()) {
		if (ms_since(g_pic.since) > HOLD_MS) compose_gpu_present(cg, g, &p);
		return true;
	}
	if (!compose_gpu_thread_ok() || !view_tiles_all_vis_ready(vt, NULL, tw, g_pic.x0, g_pic.y0, g_pic.x1, g_pic.y1, g_pic.step)) return false;
	if (compose_gpu_present(cg, g, &p)) pic_done();
	return false;
}
static int g_view_step = 1;
int compose_gpu_view_shown_step(void) { return g_view_working ? g_view_step : 1; }

/* The display's device is going away: drop what hangs from it now. A new device may land at the
 * same address, and by then this one's lock and context are freed. */
void compose_gpu_view_drop(void) {
	compose_gpu_thread_forget();
	render_thread_drop();
	if (g_view_cg) compose_gpu_destroy(g_view_cg);
	g_view_cg = NULL; g_view_g = NULL;
	memset(&g_pic, 0, sizeof g_pic);
}

bool compose_gpu_view_frame(PlatGpu *g, CompCache *c, const Document *d, const PlatGpuViewParams *vp) {
	if (!g || !c || !d || !vp) return false;
	PC_ZONE_BEGIN("gpu.view_frame", CAT_UI);
	if (g_view_g != g) { compose_gpu_view_drop(); g_view_cg = compose_gpu_create(g); g_view_g = g; g_view_reset = true; }
	CompGpu *s_cg = g_view_cg;
	if (!s_cg || !c->gpu_dirty) { PC_ZONE_END(); return false; }
	int tw = (d->w + TILE_SIZE - 1) / TILE_SIZE, th = (d->h + TILE_SIZE - 1) / TILE_SIZE, nt = tw * th;
	if (nt != c->tw * c->th) { PC_ZONE_END(); return false; }
	ViewTileStore *vt = compose_gpu_view_tiles(s_cg); static int s_shown_step = 0;
	if (g_view_reset || !view_tiles_holds(vt, d->id, d->w, d->h)) {
		compose_gpu_thread_forget(); memset(&g_pic, 0, sizeof g_pic); s_shown_step = 0; memset(c->gpu_dirty, 1, (size_t)nt); c->gpu_dirty_gen++;
		compose_gpu_reset_doc(s_cg); view_tiles_ensure_doc(vt, d->id, d->w, d->h); plat_gpu_res_ensure_pool(compose_gpu_res(s_cg), 64); g_view_reset = false;
	}
	int cur_step = compose_gpu_view_step(vp->inv_zoom);
	g_view_step = cur_step;
	if (vp->mip_shift > cur_step && (vp->mip_shift == 2 || vp->mip_shift == 4 || vp->mip_shift == 8)) cur_step = vp->mip_shift;
	view_tiles_begin_frame(vt, vp, cur_step);
	int vx0 = iclamp((int)floor(vp->pan_x), 0, d->w), vy0 = iclamp((int)floor(vp->pan_y), 0, d->h), vx1 = iclamp((int)ceil(vp->pan_x + vp->dst_w * vp->inv_zoom), 0, d->w), vy1 = iclamp((int)ceil(vp->pan_y + vp->dst_h * vp->inv_zoom), 0, d->h);
	int vtx0 = 0, vty0 = 0, vtx1 = -1, vty1 = -1; if (vx0 < vx1 && vy0 < vy1) { vtx0 = vx0 >> 8; vty0 = vy0 >> 8; vtx1 = (vx1 - 1) >> 8; vty1 = (vy1 - 1) >> 8; }
	/* whole view tiles: one is shown when all of it is there */ if (vtx1 >= 0) { int al = (s_shown_step > 0 && cur_step > s_shown_step ? imin(64, cur_step * 2) : cur_step) - 1; vtx0 &= ~al; vty0 &= ~al; vtx1 = imin(tw - 1, vtx1 | al); vty1 = imin(th - 1, vty1 | al); }
	double ms = g_view_ms; g_view_ms = 14.0; uint64_t t0 = plat_ticks();
	bool whole = (g_view_whole || (g_pic.complete && pic_same_view(d, vp))) && CPHOTO_SW(CPHOTO_RENDER_THREAD); g_view_whole = false;
	if (whole && pic_under_way(s_cg, g, vt, tw, vp, pic_wait(ms))) { g_view_has_more = g_view_working = g_view_behind = true; PC_ZONE_END(); return true; }
	if (whole && ms_since(t0) > 1.0) ms = fmax(1.0, ms - ms_since(t0));
	if (!compose_gpu_thread_busy()) { render_thread_requeue_ready(c, d); render_thread_upload_prefetch(s_cg, d, vt, tw); }
	if (c->gpu_dirty_gen != g_view_synced_gen) { view_tiles_sync_dirty(vt, c->gpu_dirty, nt); memset(c->gpu_dirty, 0, (size_t)nt); } /* from here the view tiles know what is old, during a transform too */
	g_view_synced_gen = c->gpu_dirty_gen;
	bool vis_ready = view_tiles_all_vis_ready(vt, c->gpu_dirty, tw, vtx0, vty0, vtx1, vty1, cur_step);
	if (!vis_ready && !whole && ((ms <= 0.0 && s_shown_step > 0) || compose_gpu_zoom_defer(cur_step, s_shown_step))) { g_view_has_more = true; g_view_working = true; PlatGpuViewParams pvp = *vp; pvp.mip_shift = s_shown_step; bool pres = compose_gpu_present(s_cg, g, &pvp); PC_ZONE_END(); return pres; }
	int ring = cur_step <= 4 ? cur_step : 0, rtx0 = imax(0, vtx0 - ring), rty0 = imax(0, vty0 - ring), rtx1 = vtx1 >= vtx0 ? imin(tw - 1, vtx1 + ring) : -1, rty1 = vty1 >= vty0 ? imin(th - 1, vty1 + ring) : -1;
	uint64_t freq = plat_tick_freq(), budget = (uint64_t)((double)freq * fmax(ms, 1.0) / 1000.0);
	bool zoom_out = s_shown_step > 0 && cur_step > s_shown_step && !CPHOTO_SW(CPHOTO_ZOOM_SYNC), ok = true, vis_dirty = !vis_ready, more = false;
	compose_gpu_xf_sync(s_cg, d);
	if (CPHOTO_SW(CPHOTO_RENDER_THREAD)) {
		more = !view_tiles_all_vis_ready(vt, c->gpu_dirty, tw, rtx0, rty0, rtx1, rty1, cur_step);
		ok = (!(vis_dirty || more || compose_gpu_thread_warm_due(s_cg, d, cur_step, vtx0, vty0, vtx1, vty1)) || compose_gpu_thread_submit(s_cg, d, vt, tw, cur_step, vtx0, vty0, vtx1, vty1, rtx0, rty0, rtx1, rty1, zoom_out, whole)) && compose_gpu_thread_ok();
		if (vis_dirty) { g_pic.step = cur_step; g_pic.x0 = vtx0; g_pic.y0 = vty0; g_pic.x1 = vtx1; g_pic.y1 = vty1; if (!g_pic.since) g_pic.since = plat_ticks(); }
		if (vis_dirty && ok) { compose_gpu_thread_wait(pic_wait(ms)); ok = compose_gpu_thread_ok(); vis_dirty = !view_tiles_all_vis_ready(vt, c->gpu_dirty, tw, vtx0, vty0, vtx1, vty1, cur_step); }
	} else {
		compose_gpu_thread_wait_idle(); compose_gpu_tf_apply_current(compose_gpu_res(s_cg)); view_tiles_composing(vt, UINT32_MAX);
		int run_step = zoom_out ? imin(64, cur_step * 2) : cur_step;
		int how = compose_gpu_vtile_sync(s_cg, c, d, vt, run_step, vtx0, vty0, vtx1, vty1, t0, budget); ok = how != VTILE_OTHER ? how == VTILE_DONE : sync_tile_box(s_cg, c, d, vt, tw, vtx0, vty0, vtx1, vty1, 0, vtx0, vty0, vtx1, vty1, run_step, zoom_out ? 0x80u : 0u, t0, budget);
		vis_dirty = !view_tiles_all_vis_ready(vt, c->gpu_dirty, tw, vtx0, vty0, vtx1, vty1, cur_step);
		uint64_t ring_budget = (freq * 4ULL) / 1000ULL;
		if (ok && !vis_dirty && plat_ticks() - t0 < ring_budget) ok = (how = compose_gpu_vtile_sync(s_cg, c, d, vt, cur_step, rtx0, rty0, rtx1, rty1, t0, ring_budget)) != VTILE_OTHER ? how == VTILE_DONE : sync_tile_box(s_cg, c, d, vt, tw, rtx0, rty0, rtx1, rty1, 1, vtx0, vty0, vtx1, vty1, cur_step, 0u, t0, ring_budget);
		more = !view_tiles_all_vis_ready(vt, c->gpu_dirty, tw, rtx0, rty0, rtx1, rty1, cur_step);
	}
	if (ok && !vis_dirty && !more && !compose_gpu_thread_busy() && !render_thread_pending())
		compose_gpu_prefetch_next_zoom(s_cg, c, d, vt, tw, vtx0, vty0, vtx1, vty1, cur_step, t0, freq);
	g_view_has_more = more || compose_gpu_thread_busy(); g_view_behind = ok && vis_dirty; g_view_working = ok; if (ok) s_shown_step = cur_step;
	if (!ok) { g_pic.since = 0; PC_ZONE_END(); return false; } PlatGpuViewParams pvp = *vp; pvp.mip_shift = cur_step; PC_ZONE_BEGIN_ID(zp, "gpu.present", CAT_UI);
	bool pres = (whole && vis_dirty) || compose_gpu_present(s_cg, g, &pvp);
	if (!vis_dirty) pic_done();
	if (!whole || !vis_dirty) { g_pic.vp = *vp; g_pic.doc_id = d->id; g_pic.complete = pres && !vis_dirty; }
	PC_ZONE_END_ID(zp);
	PC_ZONE_END();
	return pres;
}

bool compose_gpu_view_pending(const CompCache *c) {
	return g_view_working && c && c->gpu_dirty && (g_view_has_more || c->gpu_dirty_gen != g_view_synced_gen || compose_gpu_thread_busy() || render_thread_pending());
}
bool compose_gpu_view_behind(void) { return g_view_behind; }
bool compose_gpu_view_active(void) { return g_view_working; }

/* ---------------- LUT dedup, parallel 3D baking, and hybrid CPU tile fallback ---------------- */

#define CG_LUT3D_SZ 33u

static bool adjust_uses_3d(AdjustKind k) {
	return k == ADJ_HUE_SATURATION || k == ADJ_VIBRANCE || k == ADJ_COLOR_BALANCE ||
		k == ADJ_BLACK_WHITE || k == ADJ_PHOTO_FILTER || k == ADJ_CHANNEL_MIXER ||
		k == ADJ_COLOR_LOOKUP || k == ADJ_PHOTO_LOOK || k == ADJ_GRADIENT_MAP || k == ADJ_SELECTIVE_COLOR || k == ADJ_DESATURATE;
}

static bool probe_lut_slot(GpuLutSlot *luts, uint64_t gen, const Adjust *norm, uint64_t h, bool is_3d,
                           uint32_t *out_idx, bool *out_hit) {
	uint32_t s0 = (uint32_t)((h * 0x9E3779B97F4A7C15ULL) >> 40) & (CG_LUT_SLOTS - 1u);
	uint32_t free_idx = UINT32_MAX;
	bool unused = false; /* an empty slot beats a baked one this sync has not asked for yet */
	for (uint32_t k = 0; k < CG_LUT_SLOTS; k++) {
		uint32_t i = (s0 + k) & (CG_LUT_SLOTS - 1u);
		GpuLutSlot *e = &luts[i];
		if (e->used && e->is_3d == is_3d && e->hash == h && adjust_equal(&e->adj, norm)) {
			e->sync_gen = gen;
			*out_idx = e->lut_idx;
			*out_hit = true;
			return true;
		}
		if (!unused && (!e->used || (free_idx == UINT32_MAX && e->sync_gen != gen))) { free_idx = i; unused = !e->used; }
	}
	*out_idx = free_idx;
	*out_hit = false;
	return free_idx != UINT32_MAX;
}

typedef struct {
	const GpuLutSlot *luts;
	const uint32_t *miss_slots;
	float *fpx_pool;
	uint8_t *cubes;
} BakeLutCtx;

static void bake_lut3d_job(void *ctx, int k) {
	BakeLutCtx *bc = (BakeLutCtx *)ctx;
	const int N = (int)CG_LUT3D_SZ, total = N * N * N;
	const float inv = 1.0f / (float)(N - 1);
	float *fpx = bc->fpx_pool + (size_t)par_worker_index() * (size_t)total * 4u;
	uint8_t *cube = bc->cubes + (size_t)k * (size_t)total * 4u;
	for (int b = 0, o = 0; b < N; b++) for (int g = 0; g < N; g++) for (int r = 0; r < N; r++, o += 4)
		{ fpx[o] = r * inv; fpx[o + 1] = g * inv; fpx[o + 2] = b * inv; fpx[o + 3] = 1.0f; }
	adjust_apply(fpx, total, &bc->luts[bc->miss_slots[k]].adj, 1.0f, NULL, 8);
	for (int i = 0; i < total; i++) {
		size_t o = (size_t)i * 4u;
		cube[o] = (uint8_t)iclamp((int)(fpx[o] * 255.0f + 0.5f), 0, 255);
		cube[o + 1] = (uint8_t)iclamp((int)(fpx[o + 1] * 255.0f + 0.5f), 0, 255);
		cube[o + 2] = (uint8_t)iclamp((int)(fpx[o + 2] * 255.0f + 0.5f), 0, 255);
		cube[o + 3] = 255;
	}
}

void compose_gpu_prebake_luts(struct PlatGpuRes *res, GpuLutSlot *luts, uint64_t gen,
                              const Document *d, const GpuTreeState *ts) {
	if (!res || !luts || !d || !ts || !ts->layer_mask || ts->nadj_layers <= 0) return;
	uint32_t miss_slots[CG_LUT_SLOTS];
	int nmiss = 0;
	for (int a = 0; a < ts->nadj_layers; a++) {
		int i = ts->adj_layers[a];
		const Layer *l = d->layers[i];
		if (!l->visible || l->kind != LAYER_ADJUSTMENT || ts->layer_mask[i] == 0ULL) continue;
		if (l->adjust.kind == ADJ_THRESHOLD || l->adjust.kind == ADJ_EQUALIZE ||
			(compose_look_is_spatial(l) && !compose_look_can_gpu_spatial(d, i)) || !adjust_uses_3d(l->adjust.kind)) continue;
		Adjust norm = l->adjust;
		norm.grad_dither = false;
		if (norm.kind == ADJ_PHOTO_LOOK && adj_look_has_spatial(&norm) && norm.look_intensity < 100.0f) norm.look_intensity = 100.0f;
		uint64_t h = adjust_fingerprint(&norm);
		uint32_t idx = 0; bool hit = false;
		if (!probe_lut_slot(luts, gen, &norm, h, true, &idx, &hit) || hit) continue;
		luts[idx] = (GpuLutSlot){ h, gen, norm, idx, true, true };
		miss_slots[nmiss++] = idx;
	}
	if (nmiss <= 0) return;
	size_t total = (size_t)CG_LUT3D_SZ * CG_LUT3D_SZ * CG_LUT3D_SZ;
	float *fpx_pool = (float *)pc_alloc((size_t)PAR_MAX_THREADS * total * 4u * sizeof(float), MEM_SCRATCH);
	uint8_t *cubes = (uint8_t *)pc_alloc((size_t)nmiss * total * 4u, MEM_SCRATCH);
	BakeLutCtx ctx = { luts, miss_slots, fpx_pool, cubes };
	par_for(nmiss, bake_lut3d_job, &ctx);
	for (int k = 0; k < nmiss; k++) plat_gpu_res_upload_lut3d(res, miss_slots[k], cubes + (size_t)k * total * 4u);
	pc_free(cubes);
	pc_free(fpx_pool);
}

uint32_t compose_gpu_ensure_lut(struct PlatGpuRes *res, GpuLutSlot *luts, uint64_t gen,
                                const Layer *l, bool *out_3d, bool *out_miss) {
	bool is_3d = adjust_uses_3d(l->adjust.kind);
	*out_3d = is_3d;
	Adjust norm = l->adjust;
	if (is_3d) norm.grad_dither = false;
	if (norm.kind == ADJ_PHOTO_LOOK && adj_look_has_spatial(&norm) && norm.look_intensity < 100.0f) norm.look_intensity = 100.0f;
	uint64_t h = adjust_fingerprint(&norm);
	uint32_t idx = 0; bool hit = false;
	if (!probe_lut_slot(luts, gen, &norm, h, is_3d, &idx, &hit)) { if (out_miss) *out_miss = true; return 0; }
	if (hit) return idx;
	luts[idx] = (GpuLutSlot){ h, gen, norm, idx, is_3d, true };
	if (is_3d) {
		size_t total = (size_t)CG_LUT3D_SZ * CG_LUT3D_SZ * CG_LUT3D_SZ;
		float *fpx = (float *)pc_alloc(total * 4u * sizeof(float), MEM_SCRATCH);
		uint8_t *cube = (uint8_t *)pc_alloc(total * 4u, MEM_SCRATCH);
		BakeLutCtx ctx = { luts, &idx, fpx, cube };
		bake_lut3d_job(&ctx, 0);
		plat_gpu_res_upload_lut3d(res, idx, cube);
		pc_free(cube); pc_free(fpx);
	} else {
		float fpx[256 * 4]; uint8_t lut[256 * 3];
		for (int i = 0; i < 256; i++) { fpx[i * 4] = fpx[i * 4 + 1] = fpx[i * 4 + 2] = i / 255.0f; fpx[i * 4 + 3] = 1.0f; }
		adjust_apply(fpx, 256, &norm, 1.0f, NULL, 8);
		for (int i = 0; i < 256; i++) for (int ch = 0; ch < 3; ch++)
			lut[i * 3 + ch] = (uint8_t)iclamp((int)(fpx[i * 4 + ch] * 255.0f + 0.5f), 0, 255);
		plat_gpu_res_upload_lut1d(res, idx, lut);
	}
	return idx;
}

/* ---------------- GPU census, route planner, tree & spatial dirty masks ---------------- */

typedef struct { uint64_t id; int pslot; } GpuIdMap;

static inline uint32_t ptr_hash_p(const void *p) {
	uint64_t x = (uint64_t)(uintptr_t)p;
	x ^= x >> 33; x *= 0xff51afd7ed558ccdULL; x ^= x >> 33; x *= 0xc4ceb9fe1a85ec53ULL;
	return (uint32_t)(x ^ (x >> 33));
}

static void count_surface_tiles(const Surface *s, const Tile **seen, uint32_t cap, int *n_uniq) {
	if (!s || !s->slots) return;
	for (int i = 0; i < s->cap; i++) {
		const Tile *t = s->slots[i].t;
		if (!t) continue;
		uint32_t h = ptr_hash_p(t) & (cap - 1);
		while (seen[h] && seen[h] != t) h = (h + 1) & (cap - 1);
		if (!seen[h]) { seen[h] = t; (*n_uniq)++; }
	}
}

size_t compose_gpu_census(const Document *d, int *out_unique_tiles) {
	if (out_unique_tiles) *out_unique_tiles = 0;
	if (!d) return 0;
	uint32_t cap = 65536u;
	int total = 0;
	for (int i = 0; i < d->nlayers; i++)
		total += d->layers[i]->pixels.count + (d->layers[i]->has_mask ? d->layers[i]->mask.count : 0);
	while (cap < (uint32_t)total * 2u) cap *= 2u;
	const Tile **seen = (const Tile **)pc_calloc(cap, sizeof(Tile *), MEM_SCRATCH);
	int uniq = 0;
	for (int i = 0; i < d->nlayers; i++) {
		const Layer *l = d->layers[i];
		if (!l->visible) continue;
		count_surface_tiles(&l->pixels, seen, cap, &uniq);
		if (l->has_mask && l->mask_enabled) count_surface_tiles(&l->mask, seen, cap, &uniq);
	}
	pc_free((void *)seen);
	if (out_unique_tiles) *out_unique_tiles = uniq;
	return (size_t)uniq * (size_t)TILE_SIZE * (size_t)TILE_SIZE * 4u;
}

GpuRoute compose_gpu_choose_route(const Document *d, uint64_t vram_bytes, int *out_prefix_end) {
	if (out_prefix_end) *out_prefix_end = 0;
	if (!d || vram_bytes == 0) return GPU_ROUTE_CPU;
	if (CPHOTO_SW(CPHOTO_GPU_NO_PARTIAL)) return GPU_ROUTE_FULL;
	uint64_t pool_cap = (uint64_t)plat_gpu_res_max_slots() * (uint64_t)TILE_SIZE * TILE_SIZE * 4ULL;
	uint64_t pm = plat_physical_memory();
	if (pm > 0 && ((pm * 15ULL) / 100ULL) < pool_cap) pool_cap = (pm * 15ULL) / 100ULL;
	uint64_t vram_budget = (vram_bytes * 50ULL) / 100ULL, pool_budget = (pool_cap * 65ULL) / 100ULL;
	uint64_t budget = vram_budget < pool_budget ? vram_budget : pool_budget, raw_tiles = 0;
	for (int i = 0; i < d->nlayers; i++) {
		const Layer *l = d->layers[i];
		if (!l->visible) continue;
		raw_tiles += (uint64_t)l->pixels.count + (uint64_t)((l->has_mask && l->mask_enabled) ? (l->mask.count + 3) / 4 : 0);
	}
	if (raw_tiles * (uint64_t)TILE_SIZE * TILE_SIZE * 4ULL <= budget) return GPU_ROUTE_FULL;
	int uniq = 0;
	if ((uint64_t)compose_gpu_census(d, &uniq) <= budget) return GPU_ROUTE_FULL;
	int prefix = 0; size_t acc = 0;
	for (int i = d->nlayers - 1; i >= 0; i--) {
		const Layer *l = d->layers[i];
		if (!l->visible) continue;
		size_t lb = (size_t)(l->pixels.count + ((l->has_mask && l->mask_enabled) ? (l->mask.count + 3) / 4 : 0)) * (size_t)TILE_SIZE * TILE_SIZE * 4u;
		if ((uint64_t)(acc + lb) > budget / 2ULL) { prefix = i + 1; break; }
		acc += lb;
	}
	while (prefix > 0 && prefix < d->nlayers) {
		int top = prefix;
		while (top < d->nlayers && d->layers[top]->parent_id != 0) top++;
		if (d->layers[prefix - 1]->parent_id == 0 && top < d->nlayers && !d->layers[top]->clipped) break;
		prefix--;
	}
	if (out_prefix_end) *out_prefix_end = prefix;
	return GPU_ROUTE_PARTIAL;
}

void compose_gpu_tree_free(GpuTreeState *ts) {
	if (!ts) return;
	pc_free(ts->need_base); pc_free(ts->kid_start); pc_free(ts->kid_list);
	pc_free(ts->cpu_layers); pc_free(ts->adj_layers); pc_free(ts->layer_mask); pc_free(ts->lfp); pc_free(ts->lfp_key); pc_free(ts->tile_bit); pc_free(ts->lbox);
	memset(ts, 0, sizeof *ts);
}

static bool blend_if_gpu_ok(const Layer *l) {
	if (l->kind != LAYER_RASTER && l->kind != LAYER_SMART && l->kind != LAYER_TEXT && l->kind != LAYER_SHAPE && l->kind != LAYER_FILL) return false;
	if (l->fx && l->fx->on && l->fx_stack && (l->fx_stack->next > 0 || l->fx_stack->nover > 0)) return false;
	if (!CPHOTO_SW(CPHOTO_NO_GPU_COLOR_BIF)) return true;
	if ((l->ox & 255) != 0 || (l->oy & 255) != 0) return false;
	for (int c = 1; c < 4; c++) {
		const uint8_t *r = l->blend_if[c];
		if (r[0] || r[1] || r[2] < 255 || r[3] < 255 || r[4] || r[5] || r[6] < 255 || r[7] < 255) return false;
	}
	return true;
}

static int gpu_layer_cpu_reason(const GpuTreeState *ts, const Document *d, int i) {
	const Layer *l = d->layers[i]; if (!l->visible) return 0;
	bool has_fx = l->fx && l->fx->on && l->opacity > 0.0f && l->fx_stack && (l->fx_stack->next + l->fx_stack->nover > 0);
	if (l->knockout != 0 && (CPHOTO_SW(CPHOTO_NO_GPU_KNOCKOUT) || has_fx || l->kind == LAYER_GROUP || l->kind == LAYER_ADJUSTMENT || (l->knockout == 2 && d->nlayers > 0 && d->layers[0]->is_background))) return 1;
	if (!layer_blend_if_is_default(l) && !blend_if_gpu_ok(l)) return 2;
	if (l->blend_interior && has_fx && l->fx_stack->nover > 0 && (l->kind == LAYER_GROUP || l->kind == LAYER_FILL || l->kind == LAYER_ADJUSTMENT || !compose_fx_use_isolated(l))) return 3;
	if (l->kind == LAYER_ADJUSTMENT && (l->adjust.kind == ADJ_EQUALIZE || (compose_look_is_spatial(l) && !compose_look_can_gpu_spatial(d, i)))) return 4;
	if (l->kind == LAYER_GROUP && has_fx && (l->blend_interior || compose_fx_use_isolated(l) || CPHOTO_SW(CPHOTO_NO_GPU_GROUP_FX))) return 5;
	if (l->kind == LAYER_GROUP && l->blend == BLEND_PASS_THROUGH && ts->need_base && ts->need_base[i] != 0 && CPHOTO_SW(CPHOTO_NO_GPU_PASS_BASE)) return 6;
	return 0;
}

void compose_gpu_build_tree(GpuTreeState *ts, const Document *d) {
	doc_hot_settle(d); /* it queries every layer: make those queries O(1) */
	int n = d->nlayers;
	uint8_t sw_bits = (uint8_t)((CPHOTO_SW(CPHOTO_NO_GPU_KNOCKOUT) ? 1 : 0) | (CPHOTO_SW(CPHOTO_NO_GPU_GROUP_FX) ? 2 : 0) | (CPHOTO_SW(CPHOTO_NO_GPU_PASS_BASE) ? 4 : 0));
	if (ts->tree_fp != 0 && d->id == ts->tree_doc_id && d->struct_rev == ts->tree_struct_rev &&
	    d->topo_rev == ts->tree_topo_rev && d->parent_rev == ts->tree_parent_rev &&
	    n == ts->tree_nlayers && sw_bits == ts->tree_sw_bits) return;
	uint64_t fp = 0x5452454500000001ULL ^ d->id ^ ((uint64_t)n << 32) ^ ((uint64_t)sw_bits << 56);
	for (int i = 0; i < n; i++) {
		const Layer *l = d->layers[i];
		bool has_fx = l->fx && l->fx->on && l->fx_stack && (l->fx_stack->next + l->fx_stack->nover > 0);
		bool look_sp = compose_look_is_spatial(l) && !compose_look_can_gpu_spatial(d, i);
		uint64_t v = l->id ^ (l->parent_id * 0x9E3779B97F4A7C15ULL) ^ ((uint64_t)l->visible << 56) ^
			((uint64_t)l->clipped << 57) ^ ((uint64_t)has_fx << 58) ^ ((uint64_t)look_sp << 59) ^
			((uint64_t)(l->blend & 63) << 50) ^ ((uint64_t)(l->kind & 7) << 47) ^
			((uint64_t)(l->knockout & 3) << 45) ^ ((uint64_t)blend_if_gpu_ok(l) << 44) ^ ((uint64_t)layer_blend_if_is_default(l) << 43) ^ ((uint64_t)l->blend_interior << 42) ^ (uint64_t)l->adjust.kind;
		fp = (fp ^ v) * 0x100000001b3ULL;
	}
	ts->tree_doc_id = d->id; ts->tree_struct_rev = d->struct_rev; ts->tree_topo_rev = d->topo_rev;
	ts->tree_parent_rev = d->parent_rev; ts->tree_nlayers = n; ts->tree_sw_bits = sw_bits;
	if (fp == ts->tree_fp) return;
	ts->tree_fp = fp;
	if (n + 2 > ts->tree_cap) {
		int nc = (n + 2) < 64 ? 64 : (n + 2) * 2;
		pc_free(ts->need_base); pc_free(ts->kid_start); pc_free(ts->kid_list);
		ts->need_base = (uint8_t *)pc_alloc((size_t)nc, MEM_CACHE);
		ts->kid_start = (int *)pc_alloc((size_t)nc * sizeof(int), MEM_CACHE);
		ts->kid_list = (int *)pc_alloc((size_t)nc * sizeof(int), MEM_CACHE);
		ts->tree_cap = nc;
	}
	memset(ts->need_base, 0, (size_t)n + 1);
	memset(ts->kid_start, 0, ((size_t)n + 2) * sizeof(int));
	uint32_t ht_cap = 16u;
	while (ht_cap < (uint32_t)(n + 1) * 2u) ht_cap *= 2u;
	GpuIdMap *ht = (GpuIdMap *)pc_calloc(ht_cap, sizeof(GpuIdMap), MEM_SCRATCH);
	for (int i = 0; i < n; i++) {
		uint64_t id = d->layers[i]->id;
		uint32_t h = (uint32_t)((id * 0x9E3779B97F4A7C15ull) >> 32) & (ht_cap - 1);
		while (ht[h].id != 0) h = (h + 1) & (ht_cap - 1);
		ht[h] = (GpuIdMap){ id, i + 1 };
	}
	int *pslot = (int *)pc_alloc(((size_t)n + 1) * sizeof(int), MEM_SCRATCH);
	int8_t *last = (int8_t *)pc_calloc((size_t)n + 1, 1, MEM_SCRATCH);
	for (int i = 0; i < n; i++) {
		uint64_t pid = d->layers[i]->parent_id; int p = 0;
		if (pid != 0) {
			uint32_t h = (uint32_t)((pid * 0x9E3779B97F4A7C15ull) >> 32) & (ht_cap - 1); p = -1;
			while (ht[h].id != 0) { if (ht[h].id == pid) { p = ht[h].pslot; break; } h = (h + 1) & (ht_cap - 1); }
		}
		pslot[i] = p;
		if (p >= 0) ts->kid_start[p + 1]++;
	}
	pc_free(ht);
	for (int p = 0; p <= n; p++) ts->kid_start[p + 1] += ts->kid_start[p];
	int *fill = (int *)pc_alloc(((size_t)n + 1) * sizeof(int), MEM_SCRATCH);
	memcpy(fill, ts->kid_start, ((size_t)n + 1) * sizeof(int));
	for (int i = 0; i < n; i++) if (pslot[i] >= 0) ts->kid_list[fill[pslot[i]]++] = i;
	for (int i = n - 1; i >= 0; i--) if (pslot[i] >= 0) { ts->need_base[i] = (uint8_t)(last[pslot[i]] == 1); last[pslot[i]] = d->layers[i]->clipped ? 1 : 0; }
	pc_free(fill); pc_free(last); pc_free(pslot);
	if (n > ts->cpu_layers_cap) {
		int nc = ts->cpu_layers_cap < 64 ? 64 : ts->cpu_layers_cap * 2;
		while (nc < n) nc *= 2;
		pc_free(ts->cpu_layers); ts->cpu_layers = (int *)pc_alloc((size_t)nc * sizeof(int), MEM_CACHE); ts->cpu_layers_cap = nc;
	}
	ts->ncpu_layers = 0; ts->nadj_layers = 0;
	int fbr[7] = { 0 };
	for (int i = 0; i < n; i++) {
		int rsn = gpu_layer_cpu_reason(ts, d, i);
		if (rsn && doc_layer_ancestors_visible(d, i)) { ts->cpu_layers[ts->ncpu_layers++] = i; fbr[rsn]++; }
		const Layer *l = d->layers[i];
		if (l->visible && l->kind == LAYER_ADJUSTMENT && l->adjust.kind != ADJ_THRESHOLD && l->adjust.kind != ADJ_EQUALIZE &&
			!(compose_look_is_spatial(l) && !compose_look_can_gpu_spatial(d, i)) && adjust_uses_3d(l->adjust.kind)) {
			if (ts->nadj_layers >= ts->adj_layers_cap) {
				int nc = ts->adj_layers_cap < 32 ? 32 : ts->adj_layers_cap * 2;
				int *na = (int *)pc_alloc((size_t)nc * sizeof(int), MEM_CACHE);
				if (ts->nadj_layers > 0) memcpy(na, ts->adj_layers, (size_t)ts->nadj_layers * sizeof(int));
				pc_free(ts->adj_layers); ts->adj_layers = na; ts->adj_layers_cap = nc;
			}
			ts->adj_layers[ts->nadj_layers++] = i;
		}
	}
	if (ts->ncpu_layers > 0) { PC_COUNT(C_GPU_FB_KO, fbr[1]); PC_COUNT(C_GPU_FB_BIF, fbr[2]); PC_COUNT(C_GPU_FB_BI, fbr[3]); PC_COUNT(C_GPU_FB_ADJ, fbr[4]); PC_COUNT(C_GPU_FB_GFX, fbr[5]); PC_COUNT(C_GPU_FB_GPT, fbr[6]); PC_LOG(PC_LOG_GPU, "fallback layers=%d ko=%d bif=%d bi=%d adj=%d gfx=%d gpt=%d", ts->ncpu_layers, fbr[1], fbr[2], fbr[3], fbr[4], fbr[5], fbr[6]); PC_ZONE_BEGIN("gpu.fallback_reasons", CAT_UI); PC_ZONE_NOTE("cpu=%d ko=%d bif=%d bi=%d adj=%d gfx=%d gpt=%d", ts->ncpu_layers, fbr[1], fbr[2], fbr[3], fbr[4], fbr[5], fbr[6]); PC_ZONE_END(); }
}

static uint64_t surface_dirty_bits(const GpuTreeState *ts, const Surface *s, int ox, int oy,
                                   const uint32_t *dirty_tiles, int ndirty, int tw, int th) {
	if (!s || s->count <= 0 || !s->slots) return 0ULL;
	uint64_t m = 0ULL;
	if (s->count < ndirty * 2) {
		for (int j = 0; j < s->cap; j++) if (s->slots[j].t) {
			int x0 = imax(0, s->slots[j].x * TILE_SIZE + ox), y0 = imax(0, s->slots[j].y * TILE_SIZE + oy);
			int x1 = imin(tw * TILE_SIZE, (s->slots[j].x + 1) * TILE_SIZE + ox);
			int y1 = imin(th * TILE_SIZE, (s->slots[j].y + 1) * TILE_SIZE + oy);
			if (x0 >= x1 || y0 >= y1) continue;
			for (int ty = y0 >> 8; ty <= (y1 - 1) >> 8; ty++) for (int tx = x0 >> 8; tx <= (x1 - 1) >> 8; tx++) {
				int16_t b = ts->tile_bit[ty * tw + tx];
				if (b >= 0) m |= 1ULL << b;
			}
		}
		return m;
	}
	for (int k = 0; k < ndirty; k++) {
		int tx = (int)(dirty_tiles[k] % (uint32_t)tw), ty = (int)(dirty_tiles[k] / (uint32_t)tw);
		bool hit = (ox == 0 && oy == 0) ? (surface_tile_get(s, tx, ty) != NULL)
			: surface_has_tiles_in(s, rect_make(tx * TILE_SIZE - ox, ty * TILE_SIZE - oy, (tx + 1) * TILE_SIZE - ox, (ty + 1) * TILE_SIZE - oy));
		if (hit) m |= 1ULL << k;
	}
	return m;
}

static uint64_t fx_dirty_bits(const GpuTreeState *ts, const Layer *l, uint64_t all_bits,
                              const uint32_t *dirty_tiles, int ndirty, int tw, int th) {
	uint64_t m = 0ULL;
	for (int f = 0; f < l->fx_stack->next; f++) {
		const FxPlane *p = &l->fx_stack->ext[f];
		if (!p->no_pixels) m |= (p->pixels.def[p->is_solid ? 0 : 3] > 0.0f) ? all_bits : surface_dirty_bits(ts, &p->pixels, l->ox, l->oy, dirty_tiles, ndirty, tw, th);
	}
	for (int f = 0; f < l->fx_stack->nover; f++) {
		const FxPlane *p = &l->fx_stack->over[f];
		if (!p->no_pixels) m |= (p->pixels.def[p->is_solid ? 0 : 3] > 0.0f) ? all_bits : surface_dirty_bits(ts, &p->pixels, l->ox, l->oy, dirty_tiles, ndirty, tw, th);
	}
	return m;
}

static void update_layer_box(GpuLayerBox *b, const Layer *l, int tw, int th) {
	uint64_t key = l->gen ^ (l->pixels.ver * 0x9E3779B97F4A7C15ULL) ^ (l->mask.ver * 0xBF58476D1CE4E5B9ULL) ^ (((uint64_t)(uint32_t)tw << 16) ^ (uint64_t)(uint32_t)th) ^ ((uint64_t)(l->fx && l->fx->on) << 63) ^ ((uint64_t)(l->lazy ? l->lazy_state : 2) << 60) ^ ((uint64_t)(uintptr_t)l->fx_stack * 0x517CC1B727220A95ULL);
	if (b->id == l->id && b->key == key && b->ox == l->ox && b->oy == l->oy) return;
	b->id = l->id; b->key = key; b->ox = l->ox; b->oy = l->oy; b->mask_fp = 0ULL;
	bool has_fx = l->fx && l->fx->on && l->opacity > 0.0f && l->fx_stack && (l->fx_stack->next + l->fx_stack->nover > 0);
	if (l->kind == LAYER_ADJUSTMENT || l->kind == LAYER_FILL || !l->pixels.fmt.alpha || l->pixels.def[3] > 0.0f || has_fx) {
		b->x0 = 0; b->y0 = 0; b->x1 = (int16_t)(tw - 1); b->y1 = (int16_t)(th - 1); return;
	}
	Rect r = (l->lazy && l->lazy_state != 2) ? (l->lazy->has_bounds ? l->lazy->bounds : rect_make(0, 0, tw * TILE_SIZE, th * TILE_SIZE)) : surface_tile_bounds(&l->pixels);
	if (rect_is_empty(r)) { b->x0 = 1; b->y0 = 1; b->x1 = 0; b->y1 = 0; return; }
	int x0 = imax(0, floor_div(r.x0 + l->ox, TILE_SIZE)), y0 = imax(0, floor_div(r.y0 + l->oy, TILE_SIZE));
	int x1 = imin(tw - 1, floor_div(r.x1 + l->ox - 1, TILE_SIZE)), y1 = imin(th - 1, floor_div(r.y1 + l->oy - 1, TILE_SIZE));
	b->x0 = (int16_t)x0; b->y0 = (int16_t)y0; b->x1 = (int16_t)x1; b->y1 = (int16_t)y1;
}

static uint64_t eval_layer_mask(GpuTreeState *ts, const Document *d, int i, uint64_t all_bits,
                                const uint32_t *dirty_tiles, int ndirty, int tw, int th, const int16_t dbb[4]) {
	const Layer *l = d->layers[i];
	if (!l->visible || (l->opacity <= 0.0f && !ts->need_base[i]) || compose_gpu_tf_hidden(l->id)) return 0ULL;
	const GpuTfLayer *tfl = compose_gpu_tf_find(l->id);
	if (tfl) {
		uint64_t tm = 0ULL;
		if (!rect_is_empty(tfl->dst_bb)) {
			int tx0 = imax(0, floor_div(tfl->dst_bb.x0, TILE_SIZE)), ty0 = imax(0, floor_div(tfl->dst_bb.y0, TILE_SIZE));
			int tx1 = imin(tw - 1, floor_div(tfl->dst_bb.x1 - 1, TILE_SIZE)), ty1 = imin(th - 1, floor_div(tfl->dst_bb.y1 - 1, TILE_SIZE));
			for (int k = 0; k < ndirty; k++) {
				int tidx = (int)dirty_tiles[k], tx = tidx % tw, ty = tidx / tw;
				if (tx >= tx0 && tx <= tx1 && ty >= ty0 && ty <= ty1) tm |= 1ULL << k;
			}
		}
		return tm;
	}
	if (l->kind == LAYER_GROUP) return 0ULL;
	GpuLayerBox *b = (ts->lbox && i < ts->lbox_cap) ? &ts->lbox[i] : NULL;
	if (b) {
		update_layer_box(b, l, tw, th);
		if (b->x0 > dbb[2] || b->x1 < dbb[0] || b->y0 > dbb[3] || b->y1 < dbb[1]) return 0ULL;
		if (ts->dirty_fp && b->mask_fp == ts->dirty_fp) return b->mask_val;
	}
	if (l->lazy && l->lazy_state != 2 && l->lazy->has_bounds && l->kind != LAYER_ADJUSTMENT && l->kind != LAYER_FILL &&
	    l->pixels.def[3] <= 0.0f && !(l->fx && l->fx->on)) {
		Rect b = l->lazy->bounds;
		Rect lb = rect_make(b.x0 + l->ox, b.y0 + l->oy, b.x1 + l->ox, b.y1 + l->oy);
		if (rect_is_empty(lb)) return 0ULL;
		int tx0 = imax(0, floor_div(lb.x0, TILE_SIZE)), ty0 = imax(0, floor_div(lb.y0, TILE_SIZE));
		int tx1 = imin(tw - 1, floor_div(lb.x1 - 1, TILE_SIZE)), ty1 = imin(th - 1, floor_div(lb.y1 - 1, TILE_SIZE));
		bool hit = false;
		for (int k = 0; k < ndirty; k++) {
			int tidx = (int)dirty_tiles[k], tx = tidx % tw, ty = tidx / tw;
			if (tx >= tx0 && tx <= tx1 && ty >= ty0 && ty <= ty1) { hit = true; break; }
		}
		if (!hit) return 0ULL;
	}
	layer_ensure_loaded(l);
	bool has_fx = l->fx && l->fx->on && l->opacity > 0.0f && l->fx_stack && (l->fx_stack->next + l->fx_stack->nover > 0);
	bool has_mask = l->has_mask && l->mask_enabled;
	uint64_t res = 0ULL;
	if (has_mask && l->mask.def[0] > 0.0f && l->mask.def[0] < 1.0f) { res = all_bits; goto cache_mask; }
	uint64_t mm = all_bits;
	if (has_mask && l->mask.def[0] <= 0.0f && (!has_fx || l->mask_hides_fx)) {
		mm = surface_dirty_bits(ts, &l->mask, l->ox, l->oy, dirty_tiles, ndirty, tw, th);
		if (mm == 0ULL) goto cache_mask;
	}
	if (l->kind == LAYER_ADJUSTMENT || l->kind == LAYER_FILL) { res = mm; goto cache_mask; }
	uint64_t m = (!l->pixels.fmt.alpha || l->pixels.def[3] > 0.0f) ? all_bits : surface_dirty_bits(ts, &l->pixels, l->ox, l->oy, dirty_tiles, ndirty, tw, th);
	if (has_fx && m != all_bits) m |= fx_dirty_bits(ts, l, all_bits, dirty_tiles, ndirty, tw, th);
	res = m & mm;
cache_mask:
	if (b && ts->dirty_fp) { b->mask_fp = ts->dirty_fp; b->mask_val = res; }
	return res;
}

static uint64_t propagate_masks(GpuTreeState *ts, const Document *d, const DocHotTable *hot, bool tf_any, int pslot, int start_idx, uint64_t all_bits,
                                const uint32_t *dirty_tiles, int ndirty, int tw, int th, const int16_t dbb[4]) {
	uint64_t m = 0ULL, base_mask = 0ULL;
	bool base_vis = false;
	for (int k = ts->kid_start[pslot]; k < ts->kid_start[pslot + 1]; k++) {
		int i = ts->kid_list[k];
		if (pslot == 0 && i < start_idx) continue;
		const Layer *l = d->layers[i];
		if (!l->clipped) { base_vis = l->visible; base_mask = 0ULL; }
		if (!l->visible || (l->clipped && !base_vis)) { ts->layer_mask[i] = 0ULL; continue; }
		if (l->kind == LAYER_GROUP) {
			if (compose_gpu_tf_find(l->id)) { ts->layer_mask[i] = eval_layer_mask(ts, d, i, all_bits, dirty_tiles, ndirty, tw, th, dbb); }
			else {
				uint64_t gkey = (hot && i < hot->nlayers && !tf_any) ? (hot->rows[i].sub_ver ^ (((uint64_t)(uint32_t)tw << 16) | (uint64_t)(uint32_t)th)) : 0ULL;
				GpuLayerBox *gb = (gkey && ts->lbox && i < ts->lbox_cap) ? &ts->lbox[i] : NULL;
				if (gb && gb->id == l->id && gb->key == gkey && ((gb->x0 > dbb[2] || gb->x1 < dbb[0] || gb->y0 > dbb[3] || gb->y1 < dbb[1]) || (ts->dirty_fp && gb->mask_fp == ts->dirty_fp && gb->mask_val == 0ULL))) {
					ts->layer_mask[i] = 0ULL;
				} else {
					bool has_fx = l->fx && l->fx->on && l->opacity > 0.0f && l->fx_stack && (l->fx_stack->next + l->fx_stack->nover > 0);
					uint64_t cm = propagate_masks(ts, d, hot, tf_any, i + 1, 0, all_bits, dirty_tiles, ndirty, tw, th, dbb);
					if (has_fx) cm |= fx_dirty_bits(ts, l, all_bits, dirty_tiles, ndirty, tw, th);
					if (l->has_mask && l->mask_enabled && l->mask.def[0] <= 0.0f && (!has_fx || l->mask_hides_fx)) {
						layer_ensure_loaded(l); cm &= surface_dirty_bits(ts, &l->mask, l->ox, l->oy, dirty_tiles, ndirty, tw, th);
					}
					ts->layer_mask[i] = cm;
					if (gb) {
						int16_t x0 = has_fx ? 0 : (int16_t)tw, y0 = has_fx ? 0 : (int16_t)th, x1 = has_fx ? (int16_t)(tw - 1) : -1, y1 = has_fx ? (int16_t)(th - 1) : -1;
						bool cvis = false;
						for (int ck = ts->kid_start[i + 1]; !has_fx && ck < ts->kid_start[i + 2]; ck++) {
							int ci = ts->kid_list[ck]; const Layer *cl = d->layers[ci];
							if (!cl->clipped) cvis = cl->visible;
							if (!cl->visible || (cl->clipped && !cvis) || (cl->kind != LAYER_GROUP && cl->opacity <= 0.0f && !ts->need_base[ci])) continue;
							const GpuLayerBox *cb = &ts->lbox[ci];
							if (cb->id != cl->id) { x0 = 0; y0 = 0; x1 = (int16_t)(tw - 1); y1 = (int16_t)(th - 1); break; }
							if (cb->x0 <= cb->x1 && cb->y0 <= cb->y1) { if (cb->x0 < x0) x0 = cb->x0; if (cb->y0 < y0) y0 = cb->y0; if (cb->x1 > x1) x1 = cb->x1; if (cb->y1 > y1) y1 = cb->y1; }
						}
						gb->id = l->id; gb->key = gkey; gb->x0 = x0; gb->y0 = y0; gb->x1 = x1; gb->y1 = y1;
						gb->mask_fp = ts->dirty_fp; gb->mask_val = cm;
					}
				}
			}
		} else {
			ts->layer_mask[i] = eval_layer_mask(ts, d, i, all_bits, dirty_tiles, ndirty, tw, th, dbb);
		}
		if (l->clipped) ts->layer_mask[i] &= base_mask;
		else base_mask = (l->kind == LAYER_ADJUSTMENT) ? all_bits : ts->layer_mask[i];
		m |= ts->layer_mask[i];
	}
	return m;
}

void compose_gpu_build_masks(GpuTreeState *ts, const Document *d, const uint32_t *dirty_tiles, int ndirty, int tw, int th, int min_root) {
	int n = d->nlayers, nt = tw * th;
	if (n + 1 > ts->layer_mask_cap) {
		int nc = ts->layer_mask_cap < 64 ? 64 : ts->layer_mask_cap * 2; while (nc < n + 1) nc *= 2;
		pc_free(ts->layer_mask); ts->layer_mask = (uint64_t *)pc_alloc((size_t)nc * sizeof(uint64_t), MEM_CACHE); ts->layer_mask_cap = nc;
	}
	if (n > ts->lbox_cap) {
		int nc = ts->lbox_cap < 64 ? 64 : ts->lbox_cap * 2; while (nc < n) nc *= 2;
		pc_free(ts->lbox); ts->lbox = (GpuLayerBox *)pc_calloc((size_t)nc, sizeof(GpuLayerBox), MEM_CACHE); ts->lbox_cap = nc;
	}
	if (ndirty > 64) { for (int i = 0; i < n; i++) ts->layer_mask[i] = ~0ULL; return; }
	if (nt > ts->tile_bit_cap) {
		pc_free(ts->tile_bit); ts->tile_bit = (int16_t *)pc_alloc((size_t)nt * sizeof(int16_t), MEM_CACHE);
		memset(ts->tile_bit, 0xFF, (size_t)nt * sizeof(int16_t)); ts->tile_bit_cap = nt;
	}
	int16_t dbb[4] = { (int16_t)tw, (int16_t)th, -1, -1 };
	uint64_t dfp = 0xcbf29ce484222325ULL ^ ((uint64_t)(uint32_t)tw << 32) ^ (uint64_t)(uint32_t)th ^ ((uint64_t)(uint32_t)ndirty << 16);
	for (int k = 0; k < ndirty; k++) if ((int)dirty_tiles[k] < nt) {
		ts->tile_bit[dirty_tiles[k]] = (int16_t)k; dfp = (dfp ^ dirty_tiles[k]) * 0x100000001b3ULL;
		int16_t tx = (int16_t)(dirty_tiles[k] % (uint32_t)tw), ty = (int16_t)(dirty_tiles[k] / (uint32_t)tw);
		if (tx < dbb[0]) dbb[0] = tx; if (ty < dbb[1]) dbb[1] = ty; if (tx > dbb[2]) dbb[2] = tx; if (ty > dbb[3]) dbb[3] = ty;
	}
	ts->dirty_fp = CPHOTO_SW(CPHOTO_NO_GPU_MASK_CACHE) ? 0ULL : (dfp | 1ULL);
	uint64_t all_bits = (ndirty == 64) ? ~0ULL : ((1ULL << ndirty) - 1ULL);
	memset(ts->layer_mask, 0, (size_t)n * sizeof(uint64_t));
	if (min_root > 0) {
		for (int c = 0; c < ts->ncpu_layers; c++) {
			int i = ts->cpu_layers[c];
			if (i < min_root) ts->layer_mask[i] = eval_layer_mask(ts, d, i, all_bits, dirty_tiles, ndirty, tw, th, dbb);
		}
	}
	propagate_masks(ts, d, doc_hot_ensure(d), compose_gpu_tf_active(), 0, min_root, all_bits, dirty_tiles, ndirty, tw, th, dbb);
	for (int k = 0; k < ndirty; k++) if ((int)dirty_tiles[k] < nt) ts->tile_bit[dirty_tiles[k]] = -1;
}
