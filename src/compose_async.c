#define PC_MEM_TAG MEM_CACHE
#include "compose.h"
#include "ops.h"
#include "job.h"
#include "plat.h"
#include "trace/trace.h"
#include <immintrin.h>

typedef struct {
	PlatRw lock;
	CompCache *cache;
	Document *snap;
	uint64_t snap_id;
	volatile int64_t gen;
	uint64_t job_seq;
	JobHandle job;
	volatile long stop;
	volatile long cancel;
	volatile long active;
	volatile long has_updates;
	Rect refined;
	bool last_did;
} CompAsync;

static void async_job_fn(void *ctx, int i);
static void async_job_done(void *ctx, bool cancelled);

static JobHandle submit_async_job(CompAsync *a, uint64_t gen) {
	JobPrio prio = cache_bg_pending(a->cache) ? JOB_PRIO_PREFETCH : JOB_PRIO_REFINE;
	JobDesc desc = {
		prio,
		1,
		async_job_fn,
		async_job_done,
		a,
		gen,
		&a->gen
	};
	return cphoto_env_opt_in("CPHOTO_RENDER_THREAD") ? job_submit_deadline(&desc, 16.0) : job_submit(&desc);
}

static void async_job_fn(void *ctx, int i) {
	(void)i;
	CompAsync *a = ctx;
	plat_rw_exclusive(&a->lock);
	if (a->stop || a->cancel || !a->snap) {
		a->last_did = false;
		plat_rw_exclusive_done(&a->lock);
		return;
	}
	const Document *d = a->snap;
	plat_rw_exclusive_done(&a->lock);

	bool did = false;
	if (cache_bg_pending(a->cache)) {
		int batch = chunk_ctrl_batch(&a->cache->bg_chunk, 12.0);
		uint64_t t0 = plat_ticks();
		int tiles = cache_step_bg(a->cache, d, batch);
		did = tiles > 0;
		if (did) {
			double ms = (double)(plat_ticks() - t0) * 1000.0 / (double)plat_tick_freq();
			chunk_ctrl_record(&a->cache->bg_chunk, tiles, ms);
		}
	}
	if (!did && !a->cancel && cache_refine_pending(a->cache))
		did = cache_refine_step(a->cache, d, 16.0);

	plat_rw_exclusive(&a->lock);
	a->last_did = did;
	if (!rect_is_empty(a->cache->refined)) {
		a->refined = rect_union(a->refined, a->cache->refined);
		a->cache->refined = rect_make(0, 0, 0, 0);
	}
	if (did) a->has_updates = 1;
	plat_rw_exclusive_done(&a->lock);
}

static void async_job_done(void *ctx, bool cancelled) {
	CompAsync *a = ctx;
	plat_rw_exclusive(&a->lock);
	bool more = !cancelled && !a->stop && !a->cancel && a->snap && a->last_did &&
		(cache_bg_pending(a->cache) || cache_refine_pending(a->cache));
	if (!more) {
		a->active = 0;
		a->job = JOB_HANDLE_NONE;
		plat_rw_exclusive_done(&a->lock);
		return;
	}
	uint64_t gen = (uint64_t)plat_add64(&a->gen, 0);
	uint64_t my_seq = ++a->job_seq;
	a->job = JOB_HANDLE_NONE;
	plat_rw_exclusive_done(&a->lock);

	JobHandle next = submit_async_job(a, gen);
	plat_rw_exclusive(&a->lock);
	if (a->job_seq == my_seq && a->active) {
		if (next.seq != 0) a->job = next;
		else {
			a->active = 0;
			a->job = JOB_HANDLE_NONE;
		}
	}
	plat_rw_exclusive_done(&a->lock);
}

void cache_async_kick(CompCache *c, const Document *d) {
	if (!c || !d) return;
	CompAsync *a = (CompAsync *)c->async;
	if (!a) {
		a = xcalloc(1, sizeof *a);
		a->cache = c;
		a->job = JOB_HANDLE_NONE;
		c->async = a;
	}
	plat_rw_exclusive(&a->lock);
	if (a->stop || a->active) {
		plat_rw_exclusive_done(&a->lock);
		return;
	}
	cache_ensure_index(c, d);
	Document *old_snap = a->snap;
	a->snap = doc_clone(d);
	a->snap_id = d->id;
	a->cancel = 0;
	a->active = 1;
	a->last_did = false;
	uint64_t gen = (uint64_t)plat_add64(&a->gen, 0);
	uint64_t my_seq = ++a->job_seq;
	a->job = JOB_HANDLE_NONE;
	plat_rw_exclusive_done(&a->lock);
	if (old_snap) doc_free(old_snap);

	JobHandle h = submit_async_job(a, gen);
	plat_rw_exclusive(&a->lock);
	if (a->job_seq == my_seq && a->active) {
		if (h.seq != 0) a->job = h;
		else {
			a->active = 0;
			a->job = JOB_HANDLE_NONE;
		}
	}
	plat_rw_exclusive_done(&a->lock);
}

void cache_async_wait(CompCache *c) {
	CompAsync *a = c ? (CompAsync *)c->async : NULL;
	if (!a) return;
	for (;;) {
		plat_rw_exclusive(&a->lock);
		a->cancel = 1;
		job_bump_gen(&a->gen);
		JobHandle h = a->job;
		bool active = a->active != 0;
		/* the job is over: the cancel was for it, not for whoever refines next (left set, every
		 * cache_refine_step after a wait stopped before its first tile) */
		if (!active) a->cancel = 0;
		plat_rw_exclusive_done(&a->lock);
		if (!active) break;
		if (h.seq != 0) job_wait(h);
		else plat_sleep(1);
	}
}

void cache_async_stop(CompCache *c) {
	CompAsync *a = c ? (CompAsync *)c->async : NULL;
	if (!a) return;
	for (;;) {
		plat_rw_exclusive(&a->lock);
		a->stop = 1;
		a->cancel = 1;
		job_bump_gen(&a->gen);
		JobHandle h = a->job;
		bool active = a->active != 0;
		plat_rw_exclusive_done(&a->lock);
		if (!active) break;
		if (h.seq != 0) job_wait(h);
		else plat_sleep(1);
	}
	if (a->snap) doc_free(a->snap);
	xfree(a);
	c->async = NULL;
}

bool cache_async_poll(CompCache *c) {
	CompAsync *a = c ? (CompAsync *)c->async : NULL;
	if (!a) return false;
	plat_rw_exclusive(&a->lock);
	bool u = a->has_updates != 0;
	a->has_updates = 0;
	plat_rw_exclusive_done(&a->lock);
	return u;
}

bool cache_async_busy(const CompCache *c) {
	CompAsync *a = c ? (CompAsync *)c->async : NULL;
	if (!a) return false;
	plat_rw_exclusive(&a->lock);
	bool b = a->active != 0;
	plat_rw_exclusive_done(&a->lock);
	return b;
}

bool cache_async_cancelled(const CompCache *c) {
	CompAsync *a = c ? (CompAsync *)c->async : NULL;
	return a && a->cancel != 0;
}

Rect cache_async_take_refined(CompCache *c) {
	CompAsync *a = c ? (CompAsync *)c->async : NULL;
	if (!a) return rect_make(0, 0, 0, 0);
	plat_rw_exclusive(&a->lock);
	Rect r = a->refined;
	a->refined = rect_make(0, 0, 0, 0);
	plat_rw_exclusive_done(&a->lock);
	return r;
}

static bool gpu_can_compose_doc(const Document *d) {
	if (!d || d->nlayers <= 0) return false;
	for (int i = 0; i < d->nlayers; i++) {
		const Layer *l = d->layers[i];
		if (!l->visible) continue;
		if (l->kind != LAYER_RASTER || l->parent_id != 0 || l->blend == BLEND_DISSOLVE) return false;
		if (l->fx && (l->fx->on || l->fx->n > 0)) return false;
		if (l->knockout != 0 || !layer_blend_if_is_default(l) || l->blend_interior) return false;
	}
	return true;
}

static PlatGpu *gpu_singleton(void) {
	static PlatRw lock;
	static PlatGpu *gpu;
	static bool tried;
	plat_rw_exclusive(&lock);
	if (!tried) {
		tried = true;
		gpu = plat_gpu_create();
	}
	plat_rw_exclusive_done(&lock);
	return gpu;
}

static uint64_t gpu_surface_region_key(const Surface *s, Rect lr) {
	int tx0 = floor_div(lr.x0, TILE_SIZE), ty0 = floor_div(lr.y0, TILE_SIZE);
	int tx1 = floor_div(lr.x1 - 1, TILE_SIZE), ty1 = floor_div(lr.y1 - 1, TILE_SIZE);
	uint64_t h = 14695981039346656037ULL;
	h = (h ^ ((uint64_t)pf_bpp(s->fmt) | ((uint64_t)pf_channels(s->fmt) << 8))) * 1099511628211ULL;
	h = (h ^ (uint64_t)(uint32_t)(lr.x0 - tx0 * TILE_SIZE)) * 1099511628211ULL;
	h = (h ^ (uint64_t)(uint32_t)(lr.y0 - ty0 * TILE_SIZE)) * 1099511628211ULL;
	h = (h ^ (uint64_t)(uint32_t)rect_w(lr)) * 1099511628211ULL;
	h = (h ^ (uint64_t)(uint32_t)rect_h(lr)) * 1099511628211ULL;
	for (int ty = ty0; ty <= ty1; ty++) {
		for (int tx = tx0; tx <= tx1; tx++) {
			Tile *t = surface_tile_get(s, tx, ty);
			h = (h ^ (t ? t->seq : 0ULL)) * 1099511628211ULL;
		}
	}
	return h ? h : 1ULL;
}

bool compose_region_gpu(const Document *d, Rect r, float *out) {
	if (!gpu_can_compose_doc(d)) { compose_region(d, r, out); return false; }
	PlatGpu *g = gpu_singleton();
	if (!g) { compose_region(d, r, out); return false; }
	int w = rect_w(r), h = rect_h(r);
	size_t n = (size_t)w * (size_t)h;
	PlatGpuLayer *gl = xcalloc((size_t)d->nlayers, sizeof *gl);
	float **bufs = xcalloc((size_t)d->nlayers * 2, sizeof *bufs);
	int ng = 0;
	bool base_vis = true;
	for (int i = 0; i < d->nlayers; i++) {
		const Layer *l = d->layers[i];
		if (!l->clipped) base_vis = l->visible && l->opacity > 0.0f;
		if (!l->visible || l->opacity <= 0.0f || (l->clipped && !base_vis)) continue;
		layer_ensure_loaded(l);
		Rect lr = rect_make(r.x0 - l->ox, r.y0 - l->oy, r.x1 - l->ox, r.y1 - l->oy);
		float *rgba = xmalloc(n * 4 * sizeof(float));
		surface_read_rgba_region(&l->pixels, lr, rgba);
		bufs[ng * 2] = rgba;
		float *mask = NULL;
		if (l->has_mask && l->mask_enabled) {
			mask = xmalloc(n * sizeof(float));
			surface_read_mask_region(&l->mask, lr, mask);
			bufs[ng * 2 + 1] = mask;
		}
		uint64_t rkey = gpu_surface_region_key(&l->pixels, lr);
		uint64_t mkey = mask ? gpu_surface_region_key(&l->mask, lr) : 0;
		gl[ng++] = (PlatGpuLayer){
			rgba, mask, (int)l->blend, l->opacity, l->fill_opacity, l->clipped, rkey, mkey
		};
	}
	bool ok = plat_gpu_compose_tile(g, w, h, gl, ng, out);
	for (int i = 0; i < ng * 2; i++) xfree(bufs[i]);
	xfree(bufs);
	xfree(gl);
	if (!ok) compose_region(d, r, out);
	return ok;
}

static bool gpu_can_compose_layer(const Layer *l) {
	if (!l->visible) return true;
	if (l->kind != LAYER_RASTER || l->parent_id != 0 || l->blend == BLEND_DISSOLVE) return false;
	if (l->fx && (l->fx->on || l->fx->n > 0)) return false;
	if (l->knockout != 0 || !layer_blend_if_is_default(l) || l->blend_interior) return false;
	return true;
}

static uint64_t fnv64(uint64_t h, uint64_t v) {
	return (h ^ v) * 1099511628211ULL;
}

static uint64_t gpu_tile_seq_key(const Surface *s, const Tile *t, bool is_mask) {
	if (!t) return 0;
	uint64_t h = 14695981039346656037ULL;
	h = fnv64(h, is_mask ? 0x4D41534BULL : 0x52474241ULL);
	h = fnv64(h, (uint64_t)pf_bpp(s->fmt) | ((uint64_t)pf_channels(s->fmt) << 8));
	h = fnv64(h, t->seq);
	return h ? h : 1ULL;
}

static uint64_t gpu_cpu_base_key(const Document *d, int end_li, int tx, int ty) {
	uint64_t h = 14695981039346656037ULL;
	h = fnv64(h, d->id);
	h = fnv64(h, (uint64_t)end_li);
	h = fnv64(h, (uint64_t)(uint32_t)tx);
	h = fnv64(h, (uint64_t)(uint32_t)ty);
	Rect tr = compose_look_reach(d, end_li, rect_xywh(tx * TILE_SIZE, ty * TILE_SIZE, TILE_SIZE, TILE_SIZE));
	for (int i = 0; i < end_li; i++) {
		const Layer *l = d->layers[i];
		h = fnv64(h, l->id ^ (l->parent_id * 0x9E3779B97F4A7C15ULL));
		h = fnv64(h, l->gen);
		h = fnv64(h, (uint64_t)(l->visible ? 1 : 0) | ((uint64_t)l->blend << 1) |
			((uint64_t)l->clipped << 8) | ((uint64_t)l->kind << 9) |
			((uint64_t)(l->has_mask && l->mask_enabled) << 13) |
			((uint64_t)l->knockout << 14) | ((uint64_t)l->blend_interior << 16) |
			((uint64_t)l->mask_hides_fx << 17));
		if (!l->visible) continue;
		uint32_t op, fo;
		memcpy(&op, &l->opacity, 4);
		memcpy(&fo, &l->fill_opacity, 4);
		h = fnv64(h, (uint64_t)(uint32_t)l->ox | ((uint64_t)(uint32_t)l->oy << 32));
		h = fnv64(h, (uint64_t)op | ((uint64_t)fo << 32));
		if (l->kind == LAYER_ADJUSTMENT) h = fnv64(h, adjust_fingerprint(&l->adjust) ^ 0xA000A000ULL);
		else if (l->kind == LAYER_FILL) h = fnv64(h, (uint64_t)l->fill_kind ^ 0xF111F111ULL);
		if (l->fx && l->fx->on) h = fnv64(h, (uint64_t)l->fx->n ^ 0xF00DF00DULL);
		Rect lr = rect_make(tr.x0 - l->ox, tr.y0 - l->oy, tr.x1 - l->ox, tr.y1 - l->oy);
		int ltx0 = floor_div(lr.x0, TILE_SIZE), lty0 = floor_div(lr.y0, TILE_SIZE);
		int ltx1 = floor_div(lr.x1 - 1, TILE_SIZE), lty1 = floor_div(lr.y1 - 1, TILE_SIZE);
		for (int lty = lty0; lty <= lty1; lty++) {
			for (int ltx = ltx0; ltx <= ltx1; ltx++) {
				Tile *pt = surface_tile_get(&l->pixels, ltx, lty);
				h = fnv64(h, pt ? pt->seq : 0ULL);
				if (l->has_mask && l->mask_enabled) {
					Tile *mt = surface_tile_get(&l->mask, ltx, lty);
					h = fnv64(h, mt ? mt->seq : 0ULL);
				}
			}
		}
	}
	return h ? h : 1ULL;
}

static int32_t ensure_default_rgba(PlatGpu *g, const Surface *s, float *scratch) {
	if (s->def[pf_channels(s->fmt) - 1] <= 0.0f) return -1;
	float def_rgba[4];
	pf_to_rgba(s->fmt, s->def, def_rgba);
	uint64_t dkey = 0x52444546ULL;
	for (int c = 0; c < 4; c++) {
		uint32_t u; memcpy(&u, &def_rgba[c], 4);
		dkey = fnv64(dkey, u);
	}
	int32_t slot = plat_gpu_atlas_find_rgba(g, dkey);
	if (slot >= 0) return slot;
	for (size_t i = 0; i < (size_t)TILE_SIZE * TILE_SIZE; i++) memcpy(scratch + i * 4, def_rgba, 16);
	return plat_gpu_atlas_upload_rgba(g, dkey, scratch);
}

static int32_t ensure_default_mask(PlatGpu *g, const Surface *s, float *scratch) {
	if (s->def[0] >= 1.0f) return -1;
	uint32_t du; memcpy(&du, &s->def[0], 4);
	uint64_t dkey = fnv64(0x4D444546ULL, du);
	int32_t slot = plat_gpu_atlas_find_mask(g, dkey);
	if (slot >= 0) return slot;
	for (size_t i = 0; i < (size_t)TILE_SIZE * TILE_SIZE; i++) scratch[i] = s->def[0];
	return plat_gpu_atlas_upload_mask(g, dkey, scratch);
}

static int32_t ensure_rgba_tile(PlatGpu *g, const Surface *s, int tx, int ty, int mip_shift, float *scratch) {
	if (mip_shift == 0) {
		Tile *t = surface_tile_get(s, tx, ty);
		if (!t) return ensure_default_rgba(g, s, scratch);
		uint64_t key = gpu_tile_seq_key(s, t, false);
		int32_t slot = plat_gpu_atlas_find_rgba(g, key);
		if (slot >= 0) return slot;
		Rect tr = rect_xywh(tx * TILE_SIZE, ty * TILE_SIZE, TILE_SIZE, TILE_SIZE);
		surface_read_rgba_region(s, tr, scratch);
		return plat_gpu_atlas_upload_rgba(g, key, scratch);
	}
	int span = 1 << mip_shift, stx0 = tx * span, sty0 = ty * span;
	uint64_t h = 14695981039346656037ULL;
	h = fnv64(h, 0x4D495052ULL | ((uint64_t)mip_shift << 32));
	h = fnv64(h, (uint64_t)pf_bpp(s->fmt) | ((uint64_t)pf_channels(s->fmt) << 8));
	bool any = false;
	for (int sy = 0; sy < span; sy++) {
		for (int sx = 0; sx < span; sx++) {
			Tile *t = surface_tile_get(s, stx0 + sx, sty0 + sy);
			if (t) { any = true; h = fnv64(h, t->seq); }
			else h = fnv64(h, 0);
		}
	}
	if (!any) return ensure_default_rgba(g, s, scratch);
	if (!h) h = 1;
	int32_t slot = plat_gpu_atlas_find_rgba(g, h);
	if (slot >= 0) return slot;
	surface_read_rgba_step(s, stx0 * TILE_SIZE, sty0 * TILE_SIZE, TILE_SIZE, TILE_SIZE, span, scratch);
	return plat_gpu_atlas_upload_rgba(g, h, scratch);
}

static int32_t ensure_mask_tile(PlatGpu *g, const Surface *s, int tx, int ty, int mip_shift, float *scratch) {
	if (mip_shift == 0) {
		Tile *t = surface_tile_get(s, tx, ty);
		if (!t) return ensure_default_mask(g, s, scratch);
		uint64_t key = gpu_tile_seq_key(s, t, true);
		int32_t slot = plat_gpu_atlas_find_mask(g, key);
		if (slot >= 0) return slot;
		Rect tr = rect_xywh(tx * TILE_SIZE, ty * TILE_SIZE, TILE_SIZE, TILE_SIZE);
		surface_read_mask_region(s, tr, scratch);
		return plat_gpu_atlas_upload_mask(g, key, scratch);
	}
	int span = 1 << mip_shift, stx0 = tx * span, sty0 = ty * span;
	uint64_t h = 14695981039346656037ULL;
	h = fnv64(h, 0x4D49504DULL | ((uint64_t)mip_shift << 32));
	bool any = false;
	for (int sy = 0; sy < span; sy++) {
		for (int sx = 0; sx < span; sx++) {
			Tile *t = surface_tile_get(s, stx0 + sx, sty0 + sy);
			if (t) { any = true; h = fnv64(h, t->seq); }
			else h = fnv64(h, 0);
		}
	}
	if (!any) return ensure_default_mask(g, s, scratch);
	if (!h) h = 1;
	int32_t slot = plat_gpu_atlas_find_mask(g, h);
	if (slot >= 0) return slot;
	surface_read_mask_step(s, stx0 * TILE_SIZE, sty0 * TILE_SIZE, TILE_SIZE, TILE_SIZE, span, scratch);
	return plat_gpu_atlas_upload_mask(g, h, scratch);
}

bool compose_view_gpu(PlatGpu *g, const Document *d, Rect cr,
                      double pan_x, double pan_y, double zoom,
                      uint32_t bg_argb, int checker_sz) {
	if (!g || !d || rect_is_empty(cr) || zoom <= 0.0) return false;
	int vw = rect_w(cr), vh = rect_h(cr);
	double inv_zoom = 1.0 / zoom;
	double lpx = pan_x - cr.x0, lpy = pan_y - cr.y0;
	int dx0 = iclamp((int)floor((0.5 - lpx) * inv_zoom), 0, d->w);
	int dy0 = iclamp((int)floor((0.5 - lpy) * inv_zoom), 0, d->h);
	int dx1 = iclamp((int)floor(((double)vw - 0.5 - lpx) * inv_zoom) + 1, 0, d->w);
	int dy1 = iclamp((int)floor(((double)vh - 0.5 - lpy) * inv_zoom) + 1, 0, d->h);
	int mip_shift = zoom < 0.5 ? iclamp((int)floor(log2(1.0 / zoom)), 0, 4) : 0;

	int last_cpu = -1;
	for (int i = 0; i < d->nlayers; i++) {
		if (!gpu_can_compose_layer(d->layers[i])) last_cpu = i;
	}
	if (last_cpu >= 0) {
		while (last_cpu + 1 < d->nlayers && d->layers[last_cpu + 1]->clipped) last_cpu++;
	}

	plat_gpu_begin_frame(g);
	uint64_t t0 = plat_ticks(), upload_budget = (uint64_t)(plat_tick_freq() * 8 / 1000);
	int max_layers = d->nlayers + 1;
	PlatGpuViewLayer *vlayers = xcalloc((size_t)max_layers, sizeof *vlayers);
	int32_t **alloc_slots = xcalloc((size_t)max_layers * 2, sizeof *alloc_slots);
	int nalloc = 0, nl = 0;
	float *tile_buf = xmalloc((size_t)TILE_SIZE * TILE_SIZE * 4 * sizeof(float));
	float *base_alpha = xmalloc((size_t)TILE_SIZE * TILE_SIZE * sizeof(float));
	bool ok = true;

	if (dx1 > dx0 && dy1 > dy0) {
		if (last_cpu >= 0) {
			int tx0 = floor_div(dx0, TILE_SIZE), ty0 = floor_div(dy0, TILE_SIZE);
			int tx1 = floor_div(dx1 - 1, TILE_SIZE), ty1 = floor_div(dy1 - 1, TILE_SIZE);
			int tw = tx1 - tx0 + 1, th = ty1 - ty0 + 1;
			if (mip_shift > 0 || tw * th > 16) { ok = false; goto cleanup; }
			int32_t *rslots = xmalloc((size_t)tw * th * sizeof(int32_t));
			alloc_slots[nalloc++] = rslots;
			for (int ty = ty0; ok && ty <= ty1; ty++) {
				for (int tx = tx0; tx <= tx1; tx++) {
					uint64_t key = gpu_cpu_base_key(d, last_cpu + 1, tx, ty);
					int32_t slot = plat_gpu_atlas_find_rgba(g, key);
					if (slot < 0) {
						if (plat_ticks() - t0 >= upload_budget) { ok = false; break; }
						Rect tr = rect_xywh(tx * TILE_SIZE, ty * TILE_SIZE, TILE_SIZE, TILE_SIZE);
						memset(tile_buf, 0, (size_t)TILE_SIZE * TILE_SIZE * 4 * sizeof(float));
						compose_range_bits(d, 0, last_cpu + 1, tr, tile_buf, base_alpha, NULL, 0);
						slot = plat_gpu_atlas_upload_rgba(g, key, tile_buf);
						if (slot == -2) { ok = false; break; }
					}
					rslots[(ty - ty0) * tw + (tx - tx0)] = slot;
				}
			}
			if (!ok) goto cleanup;
			vlayers[nl++] = (PlatGpuViewLayer){
				0, 0, BLEND_NORMAL, 1.0f, 1.0f, false, tx0, ty0, tw, th, rslots, NULL
			};
		}

		int step_shift = 8 + mip_shift;
		bool base_vis = (last_cpu >= 0);
		for (int i = last_cpu + 1; ok && i < d->nlayers; i++) {
			const Layer *l = d->layers[i];
			if (!l->clipped) base_vis = l->visible && l->opacity > 0.0f;
			else if (!base_vis) continue;
			if (!l->visible || l->opacity <= 0.0f) continue;
			layer_ensure_loaded(l);
			int tx0 = (dx0 - l->ox) >> step_shift, ty0 = (dy0 - l->oy) >> step_shift;
			int tx1 = (dx1 - 1 - l->ox) >> step_shift, ty1 = (dy1 - 1 - l->oy) >> step_shift;
			int tw = tx1 - tx0 + 1, th = ty1 - ty0 + 1;
			int32_t *rslots = xmalloc((size_t)tw * th * sizeof(int32_t));
			alloc_slots[nalloc++] = rslots;
			bool has_mask = l->has_mask && l->mask_enabled;
			int32_t *mslots = has_mask ? xmalloc((size_t)tw * th * sizeof(int32_t)) : NULL;
			if (mslots) alloc_slots[nalloc++] = mslots;
			for (int ty = ty0; ok && ty <= ty1; ty++) {
				for (int tx = tx0; tx <= tx1; tx++) {
					if (plat_ticks() - t0 >= upload_budget) { ok = false; break; }
					int gi = (ty - ty0) * tw + (tx - tx0);
					int32_t rs = ensure_rgba_tile(g, &l->pixels, tx, ty, mip_shift, tile_buf);
					if (rs == -2) { ok = false; break; }
					rslots[gi] = rs;
					if (mslots) {
						int32_t ms = ensure_mask_tile(g, &l->mask, tx, ty, mip_shift, tile_buf);
						if (ms == -2) { ok = false; break; }
						mslots[gi] = ms;
					}
				}
			}
			if (!ok) goto cleanup;
			vlayers[nl++] = (PlatGpuViewLayer){
				l->ox, l->oy, (int)l->blend, l->opacity, l->fill_opacity, l->clipped,
				tx0, ty0, tw, th, rslots, mslots
			};
		}
	}

	PlatGpuViewParams vp = { vw, vh, d->w, d->h, lpx, lpy, inv_zoom, bg_argb, checker_sz, mip_shift, true };
	ok = plat_gpu_render_view(g, &vp, vlayers, nl);

cleanup:
	xfree(base_alpha);
	xfree(tile_buf);
	for (int i = 0; i < nalloc; i++) xfree(alloc_slots[i]);
	xfree(alloc_slots);
	xfree(vlayers);
	return ok;
}

/* ---- backdrop of an interactive edit/drag ---- */

static void edit_split_start(CompCache *c, const Document *d, uint64_t gid, int lo, int hi, Rect area) {
	c->edit_level = cache_edit_level(c, area);
	c->edit_group = gid;
	c->edit_lo = lo;
	c->edit_hi = hi;
	c->edit_ab_from = compose_flat_from_in(d, gid, hi);
	c->edit_id = d->layers[lo]->id;
	bool persist = true;
	bool reuse = persist && c->split_valid && c->split_id == c->edit_id && c->split_group == gid &&
		c->split_lo == lo && c->split_hi == hi && c->split_ab_from == c->edit_ab_from;
	if (!reuse) {
		tree_cache_inval_kind(&c->tree, TREE_TILE_BELOW);
		tree_cache_inval_kind(&c->tree, TREE_TILE_ABOVE);
		c->split_valid = persist;
		c->split_id = c->edit_id; c->split_group = gid;
		c->split_lo = lo; c->split_hi = hi; c->split_ab_from = c->edit_ab_from;
	}
	c->edit_active = true;
	c->idx_edit_dirty = false;
	c->lowres = pc_calloc((size_t)c->tw * c->th, 1, MEM_CACHE);
	int split_tiles = c->tw * c->th * (c->edit_ab_from < d->nlayers ? 2 : 1);
	if (split_tiles > 192) split_tiles = 192;
	size_t tile_px_bytes = ((size_t)TILE_SIZE * TILE_SIZE * 4 * sizeof(uint16_t)) >> (2 * c->edit_level);
	tree_cache_reserve(&c->tree, split_tiles, tile_px_bytes);
}

void cache_backdrop_begin(CompCache *c, const Document *d, int li) { cache_backdrop_begin_range(c, d, li, li); }

void cache_backdrop_begin_range(CompCache *c, const Document *d, int lo, int hi) {
	cache_backdrop_end(c);
	if (lo <= 0 || hi < lo || hi >= d->nlayers) return;
	int raw_lo = lo, raw_hi = hi;
	Rect area = cache_edit_area(d, lo, hi);
	uint64_t gid = d->layers[lo]->parent_id;
	bool same_group = true;
	for (int i = lo + 1; i <= hi; i++)
		if (d->layers[i]->parent_id != gid) { same_group = false; break; }
	if (!same_group) gid = 0;
	if (gid != 0) {
		int gp = doc_find_layer_by_id(d, gid);
		if (gp < 0) return;
		const Layer *gl = d->layers[gp];
		bool has_fx = gl->fx && gl->fx->on && gl->opacity > 0.0f && gl->fx_stack && (gl->fx_stack->next + gl->fx_stack->nover > 0);
		if (gl->blend == BLEND_PASS_THROUGH && !has_fx) gid = 0;
	}
	if (gid == 0) {
		while (lo < d->nlayers && d->layers[lo]->parent_id != 0) lo++;
		if (lo >= d->nlayers || d->layers[lo]->clipped) return;
		int top = hi;
		for (int guard = 0; d->layers[top]->parent_id != 0 && guard < 32; guard++) {
			int p = doc_find_layer_by_id(d, d->layers[top]->parent_id);
			if (p < 0) return;
			top = p;
		}
		hi = top;
	} else {
		while (lo < d->nlayers && d->layers[lo]->parent_id != gid) lo++;
		if (lo >= d->nlayers || d->layers[lo]->clipped) return;
	}
	edit_split_start(c, d, gid, lo, hi, area);
	cache_edit_mark_groups(c, d, raw_lo, raw_hi);
}

void cache_backdrop_end(CompCache *c) {
	cache_async_wait(c);
	if (!cache_skip_manual_inval()) c->id_inval_calls++;
	bool defer = c->bg_dirty && !rect_is_empty(c->view_rect);
	bool keep = c->progressive && c->pending && c->dense_from == 0 && c->edit_level > 0;
	if (keep && c->edit_level > c->preview_level) { c->coarse_kept = true; c->coarse_kept_level = c->preview_level; }
	bool any_gpu = false;
	for (int i = 0; c->edit_active && i < c->tw * c->th; i++) {
		if (c->lowres && c->lowres[i]) {
			if (defer && rect_is_empty(rect_isect(tile_rect(i % c->tw, i / c->tw), c->view_rect)))
				c->bg_dirty[i] = 1;
			else if (keep && !c->dirty[i])
				c->pending[i] = (uint8_t)imax(c->pending[i], c->edit_level);
			else
				c->dirty[i] = 1;
			if (c->gpu_dirty) { c->gpu_dirty[i] = 1; any_gpu = true; }
		}
	}
	if (any_gpu) c->gpu_dirty_gen++;
	uint64_t eg = c->edit_group;
	xfree(c->lowres);
	c->lowres = NULL;
	c->edit_level = 0;
	c->edit_active = false;
	c->edit_group = 0;
	c->edit_id = 0;
	c->edit_lo = c->edit_hi = c->edit_ab_from = 0;
	c->edit_raw_lo = 1; c->edit_raw_hi = 0; c->edit_nanc = 0;
	if (eg != 0) tree_cache_inval_node_kind(&c->tree, eg, TREE_TILE_FULL);
}

void compose_fill_layer_step(const Layer *l, const Document *d, int x0, int y0, int w, int h, int step, float *src) {
	size_t n = (size_t)w * h;
	if (l->fill_kind == FILL_SOLID) {
		float c[4] = { l->fill_rgb[0], l->fill_rgb[1], l->fill_rgb[2], fclamp(l->fill_rgb[3], 0.0f, 1.0f) };
		for (size_t i = 0; i < n; i++) memcpy(src + i * 4, c, 4 * sizeof(float));
		return;
	}
	if (l->fill_kind == FILL_GRADIENT) {
		Rect b = doc_bounds(d);
		FxGradLut lut;
		op_gradient_lut_build(&l->fill_grad, &lut);
		for (int y = 0; y < h; y++)
			for (int x = 0; x < w; x++) {
				int px = x0 + x * step, py = y0 + y * step;
				float t = op_gradient_t(&l->fill_grad, (float)px + 0.5f, (float)py + 0.5f, b);
				float *dst = src + ((size_t)y * w + x) * 4;
				op_gradient_lut_sample(&lut, t, dst);
				if (l->fill_grad.dither) {
					float nv = (dither_noise(px, py) - 0.5f) / 255.0f;
					for (int c = 0; c < 3; c++) dst[c] = fclamp(dst[c] + nv, 0.0f, 1.0f);
				}
			}
		return;
	}
	uint8_t pbuf[32 * 16 * 4];
	PatternTile pat = { 0, 0, pbuf };
	op_pattern_builtin_tile((PatternKind)l->fill_pat_kind, l->fill_pat_fg, l->fill_pat_bg, pbuf, &pat.w, &pat.h);
	float inv_s = 1.0f / fmax2(l->fill_pat_scale, 0.05f);
	float rad = -l->fill_pat_angle * 0.0174532925f, cs = cosf(rad), sn = sinf(rad);
	for (int y = 0; y < h; y++)
		for (int x = 0; x < w; x++) {
			float sx = (float)(x0 + x * step), sy = (float)(y0 + y * step);
			op_pattern_sample(&pat, (sx * cs - sy * sn) * inv_s, (sx * sn + sy * cs) * inv_s, src + ((size_t)y * w + x) * 4);
		}
}

void compose_fill_layer(const Layer *l, const Document *d, Rect lr, float *src) {
	compose_fill_layer_step(l, d, lr.x0, lr.y0, rect_w(lr), rect_h(lr), 1, src);
}

/* K2: blend straight RGBA8 tile bytes (plus optional 8-bit mask) directly into straight float
 * RGBA accumulator with AVX2 32-byte transparency skip, avoiding float unpack & scatter copies. */
static bool avx2_skip8_alpha0(const uint8_t *p) {
	__m256i px8 = _mm256_loadu_si256((const __m256i *)p);
	return _mm256_testz_si256(px8, _mm256_set1_epi32((int)0xFF000000u)) != 0;
}

static bool avx2_all8_opaque(const uint8_t *p) {
	__m256i px8 = _mm256_loadu_si256((const __m256i *)p);
	return _mm256_testc_si256(px8, _mm256_set1_epi32((int)0xFF000000u)) != 0;
}

void compose_blend_rgba8_over_f32(float *out, int out_stride, const uint8_t *src_rgba8, int src_stride,
	const uint8_t *mask_g8, int mask_stride, int w, int h, float opacity) {
	const float inv255 = 1.0f / 255.0f;
	const float op_scale = opacity * inv255;
	const float op_mask_scale = opacity * inv255 * inv255;
	bool avx2 = cpu_has_avx2();
	for (int y = 0; y < h; y++) {
		float *o = out + (size_t)y * out_stride * 4;
		const uint8_t *s = src_rgba8 + (size_t)y * src_stride * 4;
		const uint8_t *m = mask_g8 ? mask_g8 + (size_t)y * mask_stride : NULL;
		int x = 0;
		while (x < w) {
			if (avx2 && x + 8 <= w) {
				if (avx2_skip8_alpha0(s + x * 4)) { x += 8; continue; }
				if (!m && opacity >= 1.0f && avx2_all8_opaque(s + x * 4)) {
					raster_unpack_rgba8_avx2(o + x * 4, s + x * 4, 8);
					x += 8;
					continue;
				}
				int end = x + 8;
				for (; x < end; x++) {
					uint8_t sa = s[x * 4 + 3];
					if (!sa) continue;
					float as = m ? (float)sa * (float)m[x] * op_mask_scale : (float)sa * op_scale;
					if (as <= 0.0f) continue;
					float *ox = o + x * 4;
					float sr = s[x * 4 + 0] * inv255, sg = s[x * 4 + 1] * inv255, sb = s[x * 4 + 2] * inv255;
					if (as >= 1.0f) { ox[0] = sr; ox[1] = sg; ox[2] = sb; ox[3] = 1.0f; continue; }
					float ab = ox[3];
					if (ab <= 0.0f) { ox[0] = sr; ox[1] = sg; ox[2] = sb; ox[3] = as; continue; }
					float ao = as + ab * (1.0f - as);
					float inv = 1.0f / ao, f0 = (1.0f - as) * ab * inv, f1 = as * inv;
					ox[0] = ox[0] * f0 + sr * f1;
					ox[1] = ox[1] * f0 + sg * f1;
					ox[2] = ox[2] * f0 + sb * f1;
					ox[3] = ao;
				}
				continue;
			}
			uint8_t sa = s[x * 4 + 3];
			if (sa) {
				float as = m ? (float)sa * (float)m[x] * op_mask_scale : (float)sa * op_scale;
				if (as > 0.0f) {
					float *ox = o + x * 4;
					float sr = s[x * 4 + 0] * inv255, sg = s[x * 4 + 1] * inv255, sb = s[x * 4 + 2] * inv255;
					if (as >= 1.0f) { ox[0] = sr; ox[1] = sg; ox[2] = sb; ox[3] = 1.0f; }
					else if (ox[3] <= 0.0f) { ox[0] = sr; ox[1] = sg; ox[2] = sb; ox[3] = as; }
					else {
						float ab = ox[3], ao = as + ab * (1.0f - as);
						float inv = 1.0f / ao, f0 = (1.0f - as) * ab * inv, f1 = as * inv;
						ox[0] = ox[0] * f0 + sr * f1;
						ox[1] = ox[1] * f0 + sg * f1;
						ox[2] = ox[2] * f0 + sb * f1;
						ox[3] = ao;
					}
				}
			}
			x++;
		}
	}
}

void compose_fast_normal_tiles(const Layer *l, Rect sr, Rect r, float *out, bool masked) {
	int w = rect_w(r);
	Rect slr = rect_make(sr.x0 - l->ox, sr.y0 - l->oy, sr.x1 - l->ox, sr.y1 - l->oy);
	float op = l->opacity * l->fill_opacity;
	if (op <= 0.0f) return;
	for (int ty = tile_of(slr.y0); ty <= tile_of(slr.y1 - 1); ty++) {
		for (int tx = tile_of(slr.x0); tx <= tile_of(slr.x1 - 1); tx++) {
			Tile *pt = surface_tile_get(&l->pixels, tx, ty);
			if (!pt) continue;
			Rect hit = rect_isect(tile_rect(tx, ty), slr);
			int hw = rect_w(hit), hh = rect_h(hit);
			if (hw <= 0 || hh <= 0) continue;
			Tile *mt = masked ? surface_tile_get(&l->mask, tx, ty) : NULL;
			float tile_op = op;
			if (masked && !mt) {
				if (l->mask.def[0] <= 0.0f) continue;
				tile_op *= l->mask.def[0];
			}
			const uint8_t *ppx = tile_pin(pt);
			const uint8_t *mpx = mt ? tile_pin(mt) : NULL;
			int lx = hit.x0 - tx * TILE_SIZE, ly = hit.y0 - ty * TILE_SIZE;
			int ox = hit.x0 + l->ox - r.x0, oy = hit.y0 + l->oy - r.y0;
			compose_blend_rgba8_over_f32(out + ((size_t)oy * w + ox) * 4, w,
				ppx + ((size_t)ly * TILE_SIZE + lx) * 4, TILE_SIZE,
				mpx ? mpx + (size_t)ly * TILE_SIZE + lx : NULL, TILE_SIZE, hw, hh, tile_op);
			if (mt) tile_unpin(mt);
			tile_unpin(pt);
			PC_COUNT(C_PIXELS_BLENDED, (int64_t)hw * hh);
		}
	}
}
