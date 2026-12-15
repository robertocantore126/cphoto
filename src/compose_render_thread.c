/* S3 first slice: Asynchronous render thread for CPU prefix and CPU tile jobs
 * (CPHOTO_RENDER_THREAD). Moves compose_gpu_run_cpu_jobs off the UI thread onto a
 * deadline-scheduled worker reading an immutable CoW Document snapshot, so the UI
 * presents the old tile contents immediately and swaps in finished tiles next frame. */
#define PC_MEM_TAG MEM_CACHE
#include "compose.h"
#include "job.h"
#include "plat.h"
#include "trace/trace.h"
#include <string.h>

typedef struct {
	Document snap;
	GpuCpuJob *jobs;
	int njobs;
	uint8_t *rgba;
	uint64_t doc_id, struct_rev;
	int from, step;
	volatile long done;
} RenderBatch;

static struct {
	RenderBatch *inflight;
	RenderBatch *ready;
	volatile int64_t gen;
	JobHandle handle;
} g_rt;

static void rt_free_batch(RenderBatch *b) {
	if (!b) return;
	doc_free_fields_later(&b->snap);
	pc_free(b->jobs);
	pc_free(b->rgba);
	pc_free(b);
}

static void rt_worker(void *ctx, int i) {
	(void)i;
	RenderBatch *b = (RenderBatch *)ctx;
	PC_ZONE_BEGIN("render_thread.cpu_jobs", CAT_WORKER);
	compose_gpu_run_cpu_jobs(NULL, &b->snap, b->jobs, b->njobs, b->rgba);
	PC_ZONE_END();
	plat_xchg(&b->done, 1);
}

static void rt_harvest(void) {
	if (g_rt.inflight && plat_cas(&g_rt.inflight->done, 0, 0) != 0) {
		rt_free_batch(g_rt.ready);
		g_rt.ready = g_rt.inflight;
		g_rt.inflight = NULL;
	}
}

void render_thread_drop(void) {
	job_bump_gen(&g_rt.gen);
	if (g_rt.inflight) {
		job_wait(g_rt.handle);
		rt_free_batch(g_rt.inflight);
		g_rt.inflight = NULL;
	}
	rt_free_batch(g_rt.ready);
	g_rt.ready = NULL;
}

bool render_thread_pending(void) {
	if (!cphoto_env_opt_in("CPHOTO_RENDER_THREAD")) return false;
	rt_harvest();
	return g_rt.inflight != NULL || g_rt.ready != NULL;
}

void render_thread_requeue_ready(CompCache *c, const Document *d) {
	if (!c || !d || !c->gpu_dirty || !cphoto_env_opt_in("CPHOTO_RENDER_THREAD")) return;
	rt_harvest();
	if (!g_rt.ready) return;
	if (g_rt.ready->doc_id != d->id || g_rt.ready->struct_rev != d->struct_rev) {
		rt_free_batch(g_rt.ready);
		g_rt.ready = NULL;
		return;
	}
	int nt = c->tw * c->th;
	for (int i = 0; i < g_rt.ready->njobs; i++) {
		uint32_t tidx = g_rt.ready->jobs[i].tile_idx;
		if ((int)tidx < nt) c->gpu_dirty[tidx] = 1;
	}
	c->gpu_dirty_gen++;
}

/* Returns true if out_rgba was filled from a finished render-thread batch for these jobs;
 * otherwise submits the batch asynchronously and returns false (caller skips sync wait). */
bool render_thread_run_or_submit(const Document *d, const GpuCpuJob *jobs, int njobs,
                                 int from, int step, uint8_t **out_rgba_ptr, int *out_n) {
	if (!d || !jobs || njobs <= 0 || !cphoto_env_opt_in("CPHOTO_RENDER_THREAD")) return false;
	rt_harvest();
	if (g_rt.ready && g_rt.ready->doc_id == d->id && g_rt.ready->struct_rev == d->struct_rev &&
	    g_rt.ready->from == from && g_rt.ready->step == step && g_rt.ready->njobs == njobs) {
		bool match = true;
		for (int i = 0; i < njobs && match; i++)
			if (g_rt.ready->jobs[i].tile_idx != jobs[i].tile_idx ||
			    g_rt.ready->jobs[i].is_full != jobs[i].is_full) match = false;
		if (match) {
			*out_rgba_ptr = g_rt.ready->rgba;
			*out_n = g_rt.ready->njobs;
			g_rt.ready->rgba = NULL;
			rt_free_batch(g_rt.ready);
			g_rt.ready = NULL;
			return true;
		}
	}
	if (g_rt.inflight) {
		if (g_rt.inflight->doc_id == d->id && g_rt.inflight->struct_rev == d->struct_rev &&
		    g_rt.inflight->from == from && g_rt.inflight->step == step)
			return false; /* already computing this exact batch */
		/* Newer document state: let old inflight finish in background and drop on harvest. */
		return false;
	}
	RenderBatch *b = (RenderBatch *)pc_calloc(1, sizeof *b, MEM_CACHE);
	doc_clone_into(&b->snap, d);
	b->jobs = (GpuCpuJob *)pc_alloc((size_t)njobs * sizeof(GpuCpuJob), MEM_CACHE);
	memcpy(b->jobs, jobs, (size_t)njobs * sizeof(GpuCpuJob));
	b->njobs = njobs;
	b->rgba = (uint8_t *)pc_alloc((size_t)njobs * TILE_SIZE * TILE_SIZE * 4u, MEM_SCRATCH);
	b->doc_id = d->id; b->struct_rev = d->struct_rev; b->from = from; b->step = step;
	g_rt.inflight = b;
	uint64_t gen = job_bump_gen(&g_rt.gen);
	JobDesc desc = { JOB_PRIO_FRAME, 1, rt_worker, NULL, b, gen, &g_rt.gen, 0 };
	g_rt.handle = job_submit_deadline(&desc, 16.0);
	if (g_rt.handle.seq == 0 && plat_cas(&b->done, 0, 0) == 0) rt_worker(b, 0);
	return false;
}

/* S3 later: Synchronous tools (eyedropper, Sample All Layers, Select Subject) wait with a deadline. */
bool render_thread_wait_deadline(double timeout_ms) {
	if (!cphoto_env_opt_in("CPHOTO_RENDER_THREAD")) return true;
	rt_harvest();
	if (!g_rt.inflight) return true;
	uint64_t deadline = job_deadline_from_ms(timeout_ms);
	while (g_rt.inflight) {
		rt_harvest();
		if (!g_rt.inflight) return true;
		if (job_deadline_expired(deadline)) return false;
		plat_sleep(1);
	}
	return true;
}
