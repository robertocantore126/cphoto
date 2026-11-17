#define PC_MEM_TAG MEM_CACHE
#include "compose.h"
#include "job.h"
#include "plat.h"

typedef struct {
	PlatRw lock;
	CompCache *cache;
	const Document *doc;
	volatile int64_t gen;
	JobHandle job;
	volatile long stop;
	volatile long cancel;
	volatile long active;
	volatile long has_updates;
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
	return job_submit(&desc);
}

static void async_job_fn(void *ctx, int i) {
	(void)i;
	CompAsync *a = ctx;
	plat_rw_exclusive(&a->lock);
	if (a->stop || a->cancel || !a->doc) {
		a->last_did = false;
		plat_rw_exclusive_done(&a->lock);
		return;
	}
	const Document *d = a->doc;
	plat_rw_exclusive_done(&a->lock);

	bool did = false;
	if (cache_bg_pending(a->cache))
		did = cache_step_bg(a->cache, d, 4);
	if (!did && !a->cancel && cache_refine_pending(a->cache))
		did = cache_refine_step(a->cache, d, 16.0);

	plat_rw_exclusive(&a->lock);
	a->last_did = did;
	if (did) a->has_updates = 1;
	plat_rw_exclusive_done(&a->lock);
}

static void async_job_done(void *ctx, bool cancelled) {
	CompAsync *a = ctx;
	plat_rw_exclusive(&a->lock);
	bool more = !cancelled && !a->stop && !a->cancel && a->doc && a->last_did &&
		(cache_bg_pending(a->cache) || cache_refine_pending(a->cache));
	if (!more) {
		a->active = 0;
		a->job = JOB_HANDLE_NONE;
		plat_rw_exclusive_done(&a->lock);
		return;
	}
	uint64_t gen = (uint64_t)plat_add64(&a->gen, 0);
	plat_rw_exclusive_done(&a->lock);

	JobHandle next = submit_async_job(a, gen);
	plat_rw_exclusive(&a->lock);
	if (next.seq != 0) a->job = next;
	else {
		a->active = 0;
		a->job = JOB_HANDLE_NONE;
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
	if (a->stop) {
		plat_rw_exclusive_done(&a->lock);
		return;
	}
	a->doc = d;
	a->cancel = 0;
	if (a->active) {
		plat_rw_exclusive_done(&a->lock);
		return;
	}
	a->active = 1;
	a->last_did = false;
	uint64_t gen = (uint64_t)plat_add64(&a->gen, 0);
	plat_rw_exclusive_done(&a->lock);

	JobHandle h = submit_async_job(a, gen);
	plat_rw_exclusive(&a->lock);
	if (h.seq != 0) a->job = h;
	else {
		a->active = 0;
		a->job = JOB_HANDLE_NONE;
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
	for (int i = 0; i < d->nlayers; i++) {
		const Layer *l = d->layers[i];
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
