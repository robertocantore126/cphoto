#define PC_MEM_TAG MEM_CACHE
#include "compose.h"
#include "plat.h"

typedef struct {
	PlatRw lock;
	void *wake;
	void *done;
	CompCache *cache;
	const Document *doc;
	volatile long stop;
	volatile long busy;
	volatile long cancel;
	volatile long pending_kick;
	volatile long has_updates;
	volatile long exited;
	bool started;
} CompAsync;

static void async_worker(void *ctx) {
	CompAsync *a = ctx;
	for (;;) {
		plat_event_wait(a->wake, 250);
		for (;;) {
			plat_rw_exclusive(&a->lock);
			if (a->stop || !a->pending_kick || !a->doc) {
				bool stopping = a->stop != 0;
				a->pending_kick = 0;
				plat_rw_exclusive_done(&a->lock);
				if (stopping) goto exit_thread;
				break;
			}
			const Document *d = a->doc;
			a->pending_kick = 0;
			a->cancel = 0;
			a->busy = 1;
			plat_rw_exclusive_done(&a->lock);

			bool did = false;
			if (cache_bg_pending(a->cache))
				did = cache_step_bg(a->cache, d, 4);
			if (!did && cache_refine_pending(a->cache))
				did = cache_refine_step(a->cache, d, 16.0);

			plat_rw_exclusive(&a->lock);
			a->busy = 0;
			if (did) a->has_updates = 1;
			if (!a->stop && !a->cancel && did && (cache_bg_pending(a->cache) || cache_refine_pending(a->cache)))
				a->pending_kick = 1;
			plat_event_set(a->done);
			plat_rw_exclusive_done(&a->lock);
			if (!did || a->cancel) break;
		}
	}
exit_thread:
	plat_rw_exclusive(&a->lock);
	a->exited = 1;
	plat_event_set(a->done);
	plat_rw_exclusive_done(&a->lock);
}

void cache_async_kick(CompCache *c, const Document *d) {
	if (!c || !d) return;
	CompAsync *a = (CompAsync *)c->async;
	if (!a) {
		a = xcalloc(1, sizeof *a);
		a->cache = c;
		a->wake = plat_event_create();
		a->done = plat_event_create();
		if (!a->wake || !a->done || !plat_thread_start(async_worker, a, "cphoto-compose")) {
			plat_event_destroy(a->wake);
			plat_event_destroy(a->done);
			xfree(a);
			return;
		}
		a->started = true;
		c->async = a;
	}
	plat_rw_exclusive(&a->lock);
	a->doc = d;
	a->pending_kick = 1;
	plat_rw_exclusive_done(&a->lock);
	plat_event_set(a->wake);
}

void cache_async_wait(CompCache *c) {
	CompAsync *a = c ? (CompAsync *)c->async : NULL;
	if (!a) return;
	plat_rw_exclusive(&a->lock);
	a->cancel = 1;
	a->pending_kick = 0;
	while (a->busy) {
		plat_rw_exclusive_done(&a->lock);
		plat_event_wait(a->done, 50);
		plat_rw_exclusive(&a->lock);
	}
	plat_rw_exclusive_done(&a->lock);
}

void cache_async_stop(CompCache *c) {
	CompAsync *a = c ? (CompAsync *)c->async : NULL;
	if (!a) return;
	plat_rw_exclusive(&a->lock);
	a->stop = 1;
	a->cancel = 1;
	a->pending_kick = 0;
	while (a->busy) {
		plat_rw_exclusive_done(&a->lock);
		plat_event_wait(a->done, 50);
		plat_rw_exclusive(&a->lock);
	}
	plat_rw_exclusive_done(&a->lock);
	plat_event_set(a->wake);
	while (!a->exited) plat_event_wait(a->done, 50);
	plat_event_destroy(a->wake);
	plat_event_destroy(a->done);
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
	bool b = a->busy != 0 || a->pending_kick != 0;
	plat_rw_exclusive_done(&a->lock);
	return b;
}

bool cache_async_cancelled(const CompCache *c) {
	CompAsync *a = c ? (CompAsync *)c->async : NULL;
	return a && a->cancel != 0;
}

static bool gpu_can_compose_doc(const Document *d) {
	if (!d || d->nlayers <= 0) return false;
	for (int i = 0; i < d->nlayers; i++) {
		const Layer *l = &d->layers[i];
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
	for (int i = 0; i < d->nlayers; i++) {
		const Layer *l = &d->layers[i];
		if (!l->visible || l->opacity <= 0.0f) continue;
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
