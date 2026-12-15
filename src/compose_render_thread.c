/* S3 first slice: Asynchronous render thread for CPU prefix and CPU tile jobs
 * (CPHOTO_RENDER_THREAD). Moves compose_gpu_run_cpu_jobs off the UI thread onto a
 * deadline-scheduled worker reading an immutable CoW Document snapshot, so the UI
 * presents the old tile contents immediately and swaps in finished tiles next frame.
 * R3: results are keyed per tile: a prefix result is valid for
 * (tile_idx, step, from, part_fp) and lands in CG_CP_PART; whole tiles keep struct_rev. */
#define PC_MEM_TAG MEM_CACHE
#include "compose.h"
#include "job.h"
#include "plat.h"
#include "trace/trace.h"
#include <string.h>

enum { RT_MAX_RUN = 4, RT_MAX_READY = 8 };

typedef struct {
	Document snap;
	GpuCpuJob *jobs;
	uint8_t *consumed;
	int njobs;
	uint8_t *rgba;
	uint64_t doc_id, struct_rev, part_fp;
	int from, step;
	uint8_t prefetch;
	volatile long done;
	JobHandle handle;
} RenderBatch;

static struct {
	RenderBatch *run[RT_MAX_RUN];
	RenderBatch *ready[RT_MAX_READY];
	int nr, nready;
	volatile int64_t gen;
} g_rt;

static void rt_free_batch(RenderBatch *b) {
	if (!b) return;
	doc_free_fields_later(&b->snap);
	pc_free(b->jobs);
	pc_free(b->consumed);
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
	for (int i = 0; i < g_rt.nr; ) {
		RenderBatch *b = g_rt.run[i];
		if (!b || plat_cas(&b->done, 0, 0) == 0) { i++; continue; }
		g_rt.run[i] = g_rt.run[--g_rt.nr];
		if (g_rt.nready >= RT_MAX_READY) { rt_free_batch(g_rt.ready[0]); memmove(&g_rt.ready[0], &g_rt.ready[1], sizeof(RenderBatch *) * (size_t)(g_rt.nready - 1)); g_rt.nready--; }
		g_rt.ready[g_rt.nready++] = b;
	}
}

static void rt_remove_run(int i) {
	RenderBatch *b = g_rt.run[i];
	g_rt.run[i] = g_rt.run[--g_rt.nr];
	rt_free_batch(b);
}

static void rt_remove_ready(int i) {
	RenderBatch *b = g_rt.ready[i];
	g_rt.ready[i] = g_rt.ready[--g_rt.nready];
	rt_free_batch(b);
}

void render_thread_drop(void) {
	job_bump_gen(&g_rt.gen);
	for (int i = 0; i < g_rt.nr; i++) { job_wait(g_rt.run[i]->handle); rt_free_batch(g_rt.run[i]); }
	g_rt.nr = 0;
	for (int i = 0; i < g_rt.nready; i++) rt_free_batch(g_rt.ready[i]);
	g_rt.nready = 0;
}

bool render_thread_pending(void) {
	if (!cphoto_env_opt_in("CPHOTO_RENDER_THREAD")) return false;
	rt_harvest();
	for (int i = 0; i < g_rt.nr; i++) if (!g_rt.run[i]->prefetch) return true;
	for (int i = 0; i < g_rt.nready; i++) if (!g_rt.ready[i]->prefetch) return true;
	return false;
}

void render_thread_requeue_ready(CompCache *c, const Document *d) {
	if (!c || !d || !c->gpu_dirty || !cphoto_env_opt_in("CPHOTO_RENDER_THREAD")) return;
	rt_harvest();
	if (g_rt.nready <= 0) return;
	int nt = c->tw * c->th;
	for (int r = 0; r < g_rt.nready; r++) {
		RenderBatch *b = g_rt.ready[r];
		if (b->prefetch || b->doc_id != d->id) continue;
		for (int i = 0; i < b->njobs; i++) {
			if (b->consumed[i]) continue;
			uint32_t tidx = b->jobs[i].tile_idx;
			if ((int)tidx < nt) c->gpu_dirty[tidx] = 1;
		}
	}
	c->gpu_dirty_gen++;
}

static bool batch_covers(const RenderBatch *b, const Document *d, const GpuCpuJob *job, int from, int step,
                         uint64_t part_fp, uint64_t struct_rev) {
	if (b->prefetch || b->doc_id != d->id) return false;
	for (int i = 0; i < b->njobs; i++) {
		if (b->consumed[i]) continue;
		if (b->jobs[i].tile_idx != job->tile_idx || b->jobs[i].is_full != job->is_full) continue;
		if (job->is_full) return b->struct_rev == struct_rev && b->step == step;
		return b->from == from && b->step == step && b->part_fp == part_fp;
	}
	return false;
}

/* Upload every finished result whose key still matches this sync; prefix results land in the
 * CG_CP_PART slot with their own part_fp so init_tile_states hits them on later syncs. */
void render_thread_upload_ready(CompGpu *cg, const Document *d, int from, int step, uint64_t part_fp) {
	if (!cg || !d || !cphoto_env_opt_in("CPHOTO_RENDER_THREAD")) return;
	rt_harvest();
	for (int i = 0; i < g_rt.nready; ) {
		RenderBatch *b = g_rt.ready[i];
		if (b->prefetch) { i++; continue; }
		if (b->doc_id != d->id) { rt_remove_ready(i); continue; }
		bool left = false;
		for (int j = 0; j < b->njobs; j++) {
			if (b->consumed[j]) continue;
			const GpuCpuJob *job = &b->jobs[j];
			bool valid = job->is_full ? (b->struct_rev == d->struct_rev && b->step == step)
				: (b->from == from && b->step == step && b->part_fp == part_fp);
			/* a result for another fingerprint, step or edit is dropped: kept, it would mark its
			 * tile dirty on every frame (render_thread_requeue_ready) and never be used */
			if (!valid) { b->consumed[j] = 1; continue; }
			const uint8_t *tile = b->rgba + (size_t)j * TILE_SIZE * TILE_SIZE * 4u;
			compose_gpu_upload_render_tile(cg, job, b->step, b->part_fp, tile);
			b->consumed[j] = 1;
		}
		if (!left) rt_remove_ready(i); else i++;
	}
}

/* Submit a new batch only for tiles not already running or ready (R3). */
void render_thread_submit_missing(CompGpu *cg, const Document *d, const GpuCpuJob *jobs, int njobs,
                                  int from, int step, uint64_t part_fp) {
	(void)cg;
	if (!d || !jobs || njobs <= 0 || !cphoto_env_opt_in("CPHOTO_RENDER_THREAD")) return;
	rt_harvest();
	GpuCpuJob *miss = (GpuCpuJob *)pc_alloc((size_t)njobs * sizeof(GpuCpuJob), MEM_SCRATCH);
	int nm = 0;
	for (int j = 0; j < njobs; j++) {
		bool cov = false;
		for (int r = 0; r < g_rt.nr && !cov; r++)
			cov = batch_covers(g_rt.run[r], d, &jobs[j], from, step, part_fp, d->struct_rev);
		for (int r = 0; r < g_rt.nready && !cov; r++)
			cov = batch_covers(g_rt.ready[r], d, &jobs[j], from, step, part_fp, d->struct_rev);
		if (!cov) miss[nm++] = jobs[j];
	}
	if (nm == 0 || g_rt.nr >= RT_MAX_RUN) { pc_free(miss); return; }
	RenderBatch *b = (RenderBatch *)pc_calloc(1, sizeof *b, MEM_CACHE);
	doc_clone_into(&b->snap, d);
	b->jobs = (GpuCpuJob *)pc_alloc((size_t)nm * sizeof(GpuCpuJob), MEM_CACHE);
	memcpy(b->jobs, miss, (size_t)nm * sizeof(GpuCpuJob));
	b->consumed = (uint8_t *)pc_calloc((size_t)nm, 1, MEM_CACHE);
	b->njobs = nm;
	b->rgba = (uint8_t *)pc_alloc((size_t)nm * TILE_SIZE * TILE_SIZE * 4u, MEM_SCRATCH);
	b->doc_id = d->id; b->struct_rev = d->struct_rev; b->from = from; b->step = step; b->part_fp = part_fp;
	g_rt.run[g_rt.nr++] = b;
	uint64_t gen = job_bump_gen(&g_rt.gen);
	JobDesc desc = { JOB_PRIO_FRAME, 1, rt_worker, NULL, b, gen, &g_rt.gen, 0 };
	b->handle = job_submit_deadline(&desc, 16.0);
	if (b->handle.seq == 0 && plat_cas(&b->done, 0, 0) == 0) rt_worker(b, 0);
	pc_free(miss);
}

/* R6/Z4: Submit next-zoom prefetch tiles as a lowest-priority render-thread job. Never runs inline
 * on the UI thread; returns false when the job cannot be queued. */
bool render_thread_submit_prefetch(const Document *d, const uint32_t *tiles, int ntiles, int step, int tw) {
	if (!d || !tiles || ntiles <= 0 || step <= 1 || tw <= 0 || !cphoto_env_opt_in("CPHOTO_RENDER_THREAD")) return false;
	rt_harvest();
	if (g_rt.nr >= RT_MAX_RUN) return false;
	GpuCpuJob jobs[2]; int nm = 0;
	for (int k = 0; k < ntiles && nm < 2; k++) {
		uint32_t tidx = tiles[k]; bool cov = false;
		for (int r = 0; r < g_rt.nr && !cov; r++) {
			RenderBatch *b = g_rt.run[r];
			if (!b->prefetch || b->doc_id != d->id || b->struct_rev != d->struct_rev || b->step != step) continue;
			for (int j = 0; j < b->njobs && !cov; j++) if (b->jobs[j].tile_idx == tidx) cov = true;
		}
		for (int r = 0; r < g_rt.nready && !cov; r++) {
			RenderBatch *b = g_rt.ready[r];
			if (!b->prefetch || b->doc_id != d->id || b->struct_rev != d->struct_rev || b->step != step) continue;
			for (int j = 0; j < b->njobs && !cov; j++) if (b->jobs[j].tile_idx == tidx) cov = true;
		}
		if (!cov) jobs[nm++] = (GpuCpuJob){ (int)(tidx % (uint32_t)tw), (int)(tidx / (uint32_t)tw), 0, d->nlayers, step, tidx, true };
	}
	if (nm <= 0) return false;
	RenderBatch *b = (RenderBatch *)pc_calloc(1, sizeof *b, MEM_CACHE);
	doc_clone_into(&b->snap, d);
	b->jobs = (GpuCpuJob *)pc_alloc((size_t)nm * sizeof(GpuCpuJob), MEM_CACHE);
	memcpy(b->jobs, jobs, (size_t)nm * sizeof(GpuCpuJob));
	b->consumed = (uint8_t *)pc_calloc((size_t)nm, 1, MEM_CACHE);
	b->njobs = nm;
	b->rgba = (uint8_t *)pc_alloc((size_t)nm * TILE_SIZE * TILE_SIZE * 4u, MEM_SCRATCH);
	b->doc_id = d->id; b->struct_rev = d->struct_rev; b->step = step; b->prefetch = 1;
	g_rt.run[g_rt.nr++] = b;
	uint64_t gen = job_bump_gen(&g_rt.gen);
	JobDesc desc = { JOB_PRIO_PREFETCH, 1, rt_worker, NULL, b, gen, &g_rt.gen, 0 };
	b->handle = job_submit_deadline(&desc, 250.0);
	if (b->handle.seq == 0 && plat_cas(&b->done, 0, 0) == 0) { /* do not run prefetch inline on UI */
		for (int i = 0; i < g_rt.nr; i++) if (g_rt.run[i] == b) { g_rt.run[i] = g_rt.run[--g_rt.nr]; break; }
		rt_free_batch(b); return false;
	}
	return true;
}

/* Upload finished next-step prefetch tiles on the UI thread; drop results from an older document edit. */
void render_thread_upload_prefetch(CompGpu *cg, const Document *d, uint8_t *ever_step, int tw, int nt) {
	if (!cg || !d || !ever_step || !cphoto_env_opt_in("CPHOTO_RENDER_THREAD") || !cphoto_env_opt_in("CPHOTO_ZOOM_PREFETCH")) return;
	rt_harvest();
	for (int i = 0; i < g_rt.nready; ) {
		RenderBatch *b = g_rt.ready[i];
		if (!b->prefetch) { i++; continue; }
		if (b->doc_id != d->id || b->struct_rev != d->struct_rev) { rt_remove_ready(i); continue; }
		bool left = false;
		for (int j = 0; j < b->njobs; j++) {
			if (b->consumed[j]) continue;
			const GpuCpuJob *job = &b->jobs[j];
			if ((int)job->tile_idx >= nt) { b->consumed[j] = 1; continue; }
			const uint8_t *tile = b->rgba + (size_t)j * TILE_SIZE * TILE_SIZE * 4u;
			compose_gpu_upload_render_tile(cg, job, b->step, 0, tile);
			ever_step[job->tile_idx] = (uint8_t)b->step;
			b->consumed[j] = 1;
		}
		if (!left) rt_remove_ready(i); else i++;
	}
	(void)tw;
}

/* S3 later: Synchronous tools (eyedropper, Sample All Layers, Select Subject) wait with a deadline. */
bool render_thread_wait_deadline(double timeout_ms) {
	if (!cphoto_env_opt_in("CPHOTO_RENDER_THREAD")) return true;
	rt_harvest();
	uint64_t deadline = job_deadline_from_ms(timeout_ms);
	while (g_rt.nr > 0) {
		rt_harvest();
		if (g_rt.nr <= 0) return true;
		if (job_deadline_expired(deadline)) return false;
		plat_sleep(1);
	}
	return true;
}
