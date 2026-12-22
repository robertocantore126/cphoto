/* Dedicated background GPU compose worker thread (Plan 2.2, Step 9). */
#define PC_MEM_TAG MEM_CACHE
#include "compose_gpu_thread.h"
#include "compose_gpu_vtile.h"
#include "doc.h"
#include "plat.h"
#include "trace/trace.h"
#include <string.h>

typedef struct {
	CompGpu *cg;
	ViewTileStore *vt;
	Document snap;
	GpuTfSnap *tf_snap;
	int tw, step;
	int vtx0, vty0, vtx1, vty1;
	int rtx0, rty0, rtx1, rty1;
	uint32_t edits;
	uint64_t seq;
	bool zoom_out, whole;
	bool valid;
} GpuComposeReq;

static struct {
	PlatRw lock;
	void *wake_ev;
	void *idle_ev;
	bool started;
	bool working;
	bool last_ok; /* how the last finished request went; a new one does not change it */
	volatile int64_t seq, shown; /* shown: the request whose tiles on screen are all there; the worker may still be on others */
	GpuComposeReq pending;
	GpuComposeReq run; /* what the worker is on: to compare with, it owns nothing */
} g_gct = { .last_ok = true };
static __declspec(thread) uint64_t t_gct_req_seq = 0;
static __declspec(thread) bool t_unseen; /* the worker is on something that is not on screen */

uint64_t compose_gpu_thread_ticket(void) { return t_unseen ? t_gct_req_seq : 0; }
bool compose_gpu_thread_late(uint64_t ticket) { return ticket != 0 && (uint64_t)plat_add64(&g_gct.seq, 0) != ticket; }

bool compose_gpu_thread_cancelled(void) {
	return t_gct_req_seq != 0 && (uint64_t)plat_add64(&g_gct.seq, 0) != t_gct_req_seq;
}

static bool worker_sync_box(CompGpu *cg, const Document *d, ViewTileStore *vt,
                            int tw, int tx0, int ty0, int tx1, int ty1, int pass_ring,
                            int vtx0, int vty0, int vtx1, int vty1, int step,
                            uint64_t t0, uint64_t budget) {
	uint32_t stack_ord[256], batch[64];
	int max_o = (step >= 16 && !CPHOTO_SW(CPHOTO_ZOOM_MAX_STEP8)) ? 4096 : 256;
	uint32_t *order = max_o > 256 ? (uint32_t *)pc_alloc((size_t)max_o * sizeof(uint32_t), MEM_SCRATCH) : stack_ord;
	int no = 0, nb = 0;
	bool ok = true;
	for (int ty = ty0; ty <= ty1 && no < max_o; ty++) for (int tx = tx0; tx <= tx1 && no < max_o; tx++) {
		if (pass_ring && tx >= vtx0 && tx <= vtx1 && ty >= vty0 && ty <= vty1) continue;
		uint32_t idx = (uint32_t)(ty * tw + tx);
		if (view_tiles_doc_is_ready(vt, step, idx)) continue;
		order[no++] = idx;
	}
	compose_gpu_sort_center_out(order, no, tw, (vtx0 + vtx1) / 2, (vty0 + vty1) / 2);
	if (!compose_gpu_thread_cancelled()) no = compose_ready_tiles_gpu(d, order, no, tw, step, pass_ring ? 0.0 : 6.0);
	else no = 0;
	compose_gpu_note_todo(cg, no);
	for (int oi = 0; oi < no; oi++) {
		if (compose_gpu_thread_cancelled()) { nb = 0; break; }
		batch[nb++] = order[oi];
		int max_lim = step >= 16 ? 64 : (d->nlayers >= 256 ? 16 : 64);
		if (nb >= max_lim) {
			if (!compose_gpu_sync_view(cg, NULL, d, batch, nb, step)) { ok = false; break; }
			if (compose_gpu_thread_cancelled()) { nb = 0; break; }
			if (compose_gpu_route(cg) == GPU_ROUTE_CPU) { ok = false; break; }
			for (int k = 0; k < nb; k++) view_tiles_doc_mark_ready(vt, step, batch[k]);
			nb = 0;
			if (plat_ticks() - t0 >= budget) break;
		}
	}
	if (ok && nb > 0 && !compose_gpu_thread_cancelled()) {
		if (!compose_gpu_sync_view(cg, NULL, d, batch, nb, step)) ok = false;
		else if (!compose_gpu_thread_cancelled()) {
			if (compose_gpu_route(cg) == GPU_ROUTE_CPU) ok = false;
			else for (int k = 0; k < nb; k++) view_tiles_doc_mark_ready(vt, step, batch[k]);
		}
	}
	if (order != stack_ord) pc_free(order);
	return ok;
}

/* One round takes a list of so many tiles at most, and leaves out those whose pixels are still being read: a whole picture needs them all. */
static bool worker_rest(const GpuComposeReq *q, int step, bool *cancelled) {
	enum { WAIT_MS = 400 }; /* so long without them */
	uint64_t t0 = plat_ticks(), room = (uint64_t)plat_tick_freq() * WAIT_MS / 1000;
	bool ok = true;
	while (ok && !*cancelled && !view_tiles_all_vis_ready(q->vt, NULL, q->tw, q->vtx0, q->vty0, q->vtx1, q->vty1, step) && plat_ticks() - t0 < room) {
		ok = worker_sync_box(q->cg, &q->snap, q->vt, q->tw, q->vtx0, q->vty0, q->vtx1, q->vty1, 0, q->vtx0, q->vty0, q->vtx1, q->vty1, step, t0, UINT64_MAX);
		*cancelled = compose_gpu_thread_cancelled();
	}
	return ok;
}

/* Nothing is left to draw: the layer that is selected is the one to be changed next. */
static void warm_below(const GpuComposeReq *q) {
	if (compose_gpu_route(q->cg) != GPU_ROUTE_PARTIAL || q->tf_snap || q->step >= 16) return;
	enum { MOST = 256 };
	uint32_t t[MOST]; int n = 0;
	for (int ty = q->vty0; ty <= q->vty1; ty++) for (int tx = q->vtx0; tx <= q->vtx1; tx++) {
		uint32_t i = (uint32_t)(ty * q->tw + tx);
		if (n == MOST || !view_tiles_doc_is_ready(q->vt, q->step, i)) return; /* still drawing: later */
		t[n++] = i;
	}
	/* a change has only just been drawn: the next one of a slider would wait for this */
	enum { PAUSE_MS = 150, LOOK_MS = 5 };
	for (int ms = 0; ms < PAUSE_MS; ms += LOOK_MS) { if (compose_gpu_thread_cancelled()) return; plat_event_wait(g_gct.wake_ev, LOOK_MS); }
	compose_gpu_sort_center_out(t, n, q->tw, (q->vtx0 + q->vtx1) / 2, (q->vty0 + q->vty1) / 2);
	compose_gpu_warm_below(q->cg, &q->snap, t, n, q->tw, q->step);
}

static void warm_active(const GpuComposeReq *q) {
	const Document *d = &q->snap;
	if (compose_gpu_route(q->cg) != GPU_ROUTE_PARTIAL || q->tf_snap || q->step >= 16 || d->active < 0 || d->active >= d->nlayers) return;
	if (!view_tiles_all_vis_ready(q->vt, NULL, q->tw, q->rtx0, q->rty0, q->rtx1, q->rty1, q->step)) return;
	const Layer *l = d->layers[d->active];
	int x0 = q->rtx0, y0 = q->rty0, x1 = q->rtx1, y1 = q->rty1; /* the ring round the view is drawn after every change too */
	if (l->kind != LAYER_GROUP && l->kind != LAYER_ADJUSTMENT && l->kind != LAYER_FILL && l->pixels.count > 0) {
		Rect b = surface_tile_bounds(&l->pixels); int m = l->fx_stack ? TILE_SIZE : 0; /* its shadow */
		x0 = imax(x0, tile_of(b.x0 + l->ox - m)); y0 = imax(y0, tile_of(b.y0 + l->oy - m));
		x1 = imin(x1, tile_of(b.x1 + l->ox - 1 + m)); y1 = imin(y1, tile_of(b.y1 + l->oy - 1 + m));
	}
	enum { MOST = 512 }; /* as many as the split keeps */
	uint32_t t[MOST]; int n = 0;
	for (int ty = y0; ty <= y1; ty++) for (int tx = x0; tx <= x1; tx++) {
		uint32_t i = (uint32_t)(ty * q->tw + tx);
		if (n == MOST) return;
		if (view_tiles_doc_is_ready(q->vt, q->step, i)) t[n++] = i;
	}
	compose_gpu_sort_center_out(t, n, q->tw, (x0 + x1) / 2, (y0 + y1) / 2);
	if (n > 0 && compose_ready_tiles_gpu(d, t, n, q->tw, q->step, 0.0) == n) compose_gpu_warm(q->cg, d, d->active, t, n, q->step);
}

static void gct_worker_fn(void *arg) {
	(void)arg;
	trace_thread_name("gpu-compose");
	for (;;) {
		plat_rw_exclusive(&g_gct.lock);
		if (!g_gct.pending.valid) {
			g_gct.working = false;
			if (g_gct.idle_ev) plat_event_set(g_gct.idle_ev);
			plat_rw_exclusive_done(&g_gct.lock);
			plat_event_wait(g_gct.wake_ev, 250);
			continue;
		}
		GpuComposeReq req = g_gct.pending;
		g_gct.pending.valid = false;
		g_gct.working = true;
		g_gct.run = req;
		plat_rw_exclusive_done(&g_gct.lock);

		PC_ZONE_BEGIN("gpu_thread.compose", CAT_WORKER);
		uint64_t t0 = plat_ticks(), freq = plat_tick_freq();
		uint64_t budget = req.whole ? UINT64_MAX : (freq * 16ULL) / 1000ULL;
		t_gct_req_seq = req.seq;
		bool cancelled = compose_gpu_thread_cancelled(), ok = true;
		if (!cancelled) {
			view_tiles_composing(req.vt, req.edits);
			compose_gpu_tf_snap_bind(req.tf_snap);
			if (req.tf_snap) compose_gpu_tf_snap_apply(req.tf_snap, compose_gpu_res(req.cg));
			compose_gpu_set_frame(req.cg, req.seq);
			int run_step = req.zoom_out ? imin(64, req.step * 2) : req.step;
			int how = compose_gpu_vtile_sync(req.cg, NULL, &req.snap, req.vt, run_step, req.vtx0, req.vty0, req.vtx1, req.vty1, t0, budget);
			cancelled = how == VTILE_CANCELLED || compose_gpu_thread_cancelled();
			ok = cancelled ? true : how != VTILE_OTHER ? how == VTILE_DONE
				: worker_sync_box(req.cg, &req.snap, req.vt, req.tw, req.vtx0, req.vty0, req.vtx1, req.vty1, 0,
				                  req.vtx0, req.vty0, req.vtx1, req.vty1, run_step, t0, budget);
			cancelled = cancelled || compose_gpu_thread_cancelled();
			if (ok && !cancelled && req.whole && how == VTILE_OTHER) ok = worker_rest(&req, run_step, &cancelled);
			if (ok && !cancelled && !req.zoom_out && view_tiles_all_vis_ready(req.vt, NULL, req.tw, req.vtx0, req.vty0, req.vtx1, req.vty1, req.step)) {
				uint64_t rb = (freq * 4ULL) / 1000ULL;
				t_unseen = true;
				plat_barrier(); g_gct.shown = (int64_t)req.seq;
				if (g_gct.idle_ev) plat_event_set(g_gct.idle_ev);
				if (plat_ticks() - t0 < rb) {
					how = compose_gpu_vtile_sync(req.cg, NULL, &req.snap, req.vt, req.step, req.rtx0, req.rty0, req.rtx1, req.rty1, t0, rb);
					cancelled = how == VTILE_CANCELLED || compose_gpu_thread_cancelled();
					ok = cancelled ? true : how != VTILE_OTHER ? how == VTILE_DONE
						: worker_sync_box(req.cg, &req.snap, req.vt, req.tw, req.rtx0, req.rty0, req.rtx1, req.rty1, 1,
						                  req.vtx0, req.vty0, req.vtx1, req.vty1, req.step, t0, rb);
					cancelled = cancelled || compose_gpu_thread_cancelled();
				}
			}
			if (ok && !cancelled) { t_unseen = true; warm_active(&req); warm_below(&req); }
			t_unseen = false;
			compose_gpu_tf_snap_bind(NULL);
		}
		t_gct_req_seq = 0;
		plat_rw_exclusive(&g_gct.lock);
		g_gct.run.valid = false; /* before what it points at goes */
		plat_rw_exclusive_done(&g_gct.lock);
		compose_gpu_tf_snap_release(req.tf_snap);
		doc_free_fields_later(&req.snap);
		PC_ZONE_END();

		plat_rw_exclusive(&g_gct.lock);
		if (!cancelled) g_gct.last_ok = ok; /* a cancelled job is not a failure */
		if (!g_gct.pending.valid) {
			g_gct.working = false;
			if (g_gct.idle_ev) plat_event_set(g_gct.idle_ev);
		}
		plat_rw_exclusive_done(&g_gct.lock);
	}
}

static bool gct_ensure_started(void) {
	if (g_gct.started) return true;
	g_gct.wake_ev = plat_event_create();
	g_gct.idle_ev = plat_event_create();
	if (!g_gct.wake_ev || !g_gct.idle_ev) return false;
	if (!plat_thread_start(gct_worker_fn, NULL, "gpu-compose")) return false;
	g_gct.started = true;
	return true;
}

/* The same picture asked again: starting over would only throw away what is done of it. */
static bool same_request(const GpuComposeReq *a, const GpuComposeReq *b) {
	return a->valid && a->cg == b->cg && a->vt == b->vt && a->snap.id == b->snap.id && a->snap.llist == b->snap.llist && a->snap.nlayers == b->snap.nlayers && a->snap.active == b->snap.active &&
		a->tf_snap == b->tf_snap && a->tw == b->tw && a->step == b->step && a->edits == b->edits && a->zoom_out == b->zoom_out && a->whole == b->whole &&
		!memcmp(&a->vtx0, &b->vtx0, 8 * sizeof(int));
}

/* Another layer is selected, or it is seen in another place: worth a request with nothing to draw. */
bool compose_gpu_thread_warm_due(CompGpu *cg, const Document *d, int step, int vtx0, int vty0, int vtx1, int vty1) {
	static uint64_t s_id; static int s_at[5];
	if (compose_gpu_thread_busy() || compose_gpu_route(cg) != GPU_ROUTE_PARTIAL || d->active < 0 || d->active >= d->nlayers) return false;
	int at[5] = { step, vtx0, vty0, vtx1, vty1 };
	if (s_id == d->layers[d->active]->id && !memcmp(at, s_at, sizeof at)) return false;
	s_id = d->layers[d->active]->id; memcpy(s_at, at, sizeof at);
	return true;
}

bool compose_gpu_thread_submit(CompGpu *cg, const Document *d, ViewTileStore *vt,
                               int tw, int step, int vtx0, int vty0, int vtx1, int vty1,
                               int rtx0, int rty0, int rtx1, int rty1, bool zoom_out, bool whole) {
	if (!cg || !d || !vt) return false;
	compose_kids_ensure(d);
	GpuTfSnap *tf_snap = compose_gpu_tf_snap_hold();
	GpuComposeReq req = { cg, vt, { 0 }, tf_snap, tw, step, vtx0, vty0, vtx1, vty1, rtx0, rty0, rtx1, rty1, view_tiles_edits(vt), 0, zoom_out, whole, true };
	req.snap.id = d->id; req.snap.llist = d->llist; req.snap.nlayers = d->nlayers; req.snap.active = d->active; /* only to compare */
	plat_rw_shared(&g_gct.lock);
	bool same = g_gct.pending.valid ? same_request(&g_gct.pending, &req)
		: g_gct.working && same_request(&g_gct.run, &req) && g_gct.run.seq == (uint64_t)plat_add64(&g_gct.seq, 0);
	plat_rw_shared_done(&g_gct.lock);
	if (same) { compose_gpu_tf_snap_release(tf_snap); return true; }
	Document snap = { 0 };
	doc_clone_into(&snap, d);
	plat_rw_exclusive(&g_gct.lock);
	if (!gct_ensure_started()) {
		plat_rw_exclusive_done(&g_gct.lock);
		compose_gpu_tf_snap_release(tf_snap);
		doc_free_fields_later(&snap);
		return false;
	}
	if (g_gct.pending.valid) {
		compose_gpu_tf_snap_release(g_gct.pending.tf_snap);
		doc_free_fields_later(&g_gct.pending.snap);
	}
	req.seq = (uint64_t)plat_add64(&g_gct.seq, 1);
	req.snap = snap;
	g_gct.pending = req;
	plat_event_set(g_gct.wake_ev);
	plat_rw_exclusive_done(&g_gct.lock);
	return true;
}

bool compose_gpu_thread_busy(void) {
	plat_rw_shared(&g_gct.lock);
	bool b = g_gct.working || g_gct.pending.valid;
	plat_rw_shared_done(&g_gct.lock);
	return b;
}

bool compose_gpu_thread_drawing(void) { return compose_gpu_thread_busy() && g_gct.shown != g_gct.seq; }

void compose_gpu_thread_wait(double ms) {
	PC_ZONE_BEGIN("gpu_thread.wait", CAT_UI);
	uint64_t t0 = plat_ticks(), freq = plat_tick_freq();
	while (compose_gpu_thread_drawing()) {
		double left = ms - (double)(plat_ticks() - t0) * 1000.0 / (double)freq;
		if (left < 0.1) break;
		plat_event_wait_fine(g_gct.idle_ev, left);
	}
	PC_ZONE_END();
}

bool compose_gpu_thread_ok(void) {
	plat_rw_shared(&g_gct.lock);
	bool ok = g_gct.last_ok;
	plat_rw_shared_done(&g_gct.lock);
	return ok;
}

void compose_gpu_thread_forget(void) {
	compose_gpu_thread_wait_idle();
	plat_rw_exclusive(&g_gct.lock);
	g_gct.last_ok = true;
	plat_rw_exclusive_done(&g_gct.lock);
}

void compose_gpu_thread_wait_idle(void) {
	if (!g_gct.started) return;
	PC_ZONE_BEGIN("gpu_thread.wait_idle", CAT_UI);
	for (;;) {
		plat_rw_exclusive(&g_gct.lock);
		plat_add64(&g_gct.seq, 1); /* cancel in-flight batch between tiles */
		if (g_gct.pending.valid) {
			compose_gpu_tf_snap_release(g_gct.pending.tf_snap);
			doc_free_fields_later(&g_gct.pending.snap);
			g_gct.pending.valid = false;
		}
		bool busy = g_gct.working;
		plat_rw_exclusive_done(&g_gct.lock);
		if (!busy) break;
		plat_event_wait(g_gct.idle_ev, 10);
	}
	PC_ZONE_END();
}
