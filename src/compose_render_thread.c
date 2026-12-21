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

enum { RT_MAX_RUN = 4, RT_MAX_READY = 256, RT_MAX_AGE = 120 }; /* a full view is up to 72 single-tile batches; age in frames */

typedef struct {
	Document snap;
	GpuCpuJob *jobs;
	uint8_t *consumed;
	int njobs;
	uint8_t *rgba;
	uint64_t doc_id, struct_rev, part_fp;
	int from, step;
	uint8_t prefetch, cancelled;
	uint16_t age;              /* frames spent in the ready list */
	volatile long done;
	JobHandle handle;
} RenderBatch;

static struct {
	RenderBatch *run[RT_MAX_RUN];
	RenderBatch *ready[RT_MAX_READY];
	int nr, nready;
	volatile int64_t gen;
	uint32_t *def; int ndef, cap_def;   /* tiles turned away while the run list was full: dirtied again later */
	uint32_t just[64]; uint8_t just_step[64]; uint64_t just_rev; int njust; /* whole tiles uploaded by this sync */
} g_rt;

static void rt_defer(uint32_t tidx) {
	for (int i = 0; i < g_rt.ndef; i++) if (g_rt.def[i] == tidx) return;
	if (g_rt.ndef == g_rt.cap_def) { g_rt.cap_def = g_rt.cap_def ? g_rt.cap_def * 2 : 64; g_rt.def = (uint32_t *)xrealloc(g_rt.def, (size_t)g_rt.cap_def * sizeof(uint32_t)); }
	g_rt.def[g_rt.ndef++] = tidx;
}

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
	compose_gpu_run_cpu_jobs_bg(&b->snap, b->jobs, b->njobs, b->rgba);
	PC_ZONE_END();
}

/* done is set here, cancelled or not: a cancelled batch that never reported done stayed in the run
 * list for ever, and four of them blocked every later submit (tiles marked done, never drawn) */
static void rt_done(void *ctx, bool cancelled) {
	RenderBatch *b = (RenderBatch *)ctx;
	b->cancelled = cancelled ? 1 : 0;
	plat_xchg(&b->done, 1);
}

static void rt_harvest(void) {
	for (int i = 0; i < g_rt.nr; ) {
		RenderBatch *b = g_rt.run[i];
		if (!b || plat_cas(&b->done, 0, 0) == 0) { i++; continue; }
		g_rt.run[i] = g_rt.run[--g_rt.nr];
		if (b->cancelled) { if (!b->prefetch) for (int j = 0; j < b->njobs; j++) rt_defer(b->jobs[j].tile_idx); rt_free_batch(b); continue; }
		if (g_rt.nready >= RT_MAX_READY) { RenderBatch *o = g_rt.ready[0]; if (!o->prefetch) for (int j = 0; j < o->njobs; j++) if (!o->consumed[j]) rt_defer(o->jobs[j].tile_idx); /* evicted unread: sync those tiles again */ rt_free_batch(o); memmove(&g_rt.ready[0], &g_rt.ready[1], sizeof(RenderBatch *) * (size_t)(g_rt.nready - 1)); g_rt.nready--; }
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
	g_rt.ndef = 0; g_rt.njust = 0;
}

bool render_thread_pending(void) {
	if (!cphoto_env_opt_in("CPHOTO_RENDER_THREAD")) return false;
	rt_harvest();
	for (int i = 0; i < g_rt.nr; i++) if (!g_rt.run[i]->prefetch) return true;
	for (int i = 0; i < g_rt.nready; i++) if (!g_rt.ready[i]->prefetch) return true;
	return g_rt.ndef > 0; /* turned-away tiles are re-dirtied by the next frame's requeue */
}

void render_thread_requeue_ready(CompCache *c, const Document *d) {
	if (!c || !d || !c->gpu_dirty || !cphoto_env_opt_in("CPHOTO_RENDER_THREAD")) return;
	rt_harvest();
	int nt = c->tw * c->th;
	if (g_rt.ndef > 0 && g_rt.nr < RT_MAX_RUN && g_rt.nr + g_rt.nready < RT_MAX_READY) { /* room again: the turned-away tiles get another sync */
		for (int i = 0; i < g_rt.ndef; i++) if ((int)g_rt.def[i] < nt) c->gpu_dirty[g_rt.def[i]] = 1;
		g_rt.ndef = 0; c->gpu_dirty_gen++;
	}
	if (g_rt.nready <= 0) return;
	bool marked = false;
	for (int r = 0; r < g_rt.nready; ) {
		RenderBatch *b = g_rt.ready[r];
		if (b->prefetch || b->doc_id != d->id) { r++; continue; }
		/* a result whose tile never comes back into a sync (scrolled off screen) kept pending() true and
		 * this function bumping the generation every frame; its tile keeps its dirty bit when dropped */
		if (++b->age > RT_MAX_AGE) { rt_remove_ready(r); continue; }
		for (int i = 0; i < b->njobs; i++) {
			if (b->consumed[i]) continue;
			uint32_t tidx = b->jobs[i].tile_idx;
			if ((int)tidx < nt && !c->gpu_dirty[tidx]) { c->gpu_dirty[tidx] = 1; marked = true; }
		}
		r++;
	}
	if (marked) c->gpu_dirty_gen++; /* only when a bit changed: a bump forces a tree rebuild and re-plan */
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
/* Only this sync's tiles: a result consumed by another batch's sync was uploaded where nothing drew
 * it later (the view syncs 8 tiles at a time), and its tile stayed a hole. */
void render_thread_upload_ready(CompGpu *cg, const Document *d, const uint32_t *tiles, int ntiles, int from, int step, uint64_t part_fp) {
	if (!cg || !d || !cphoto_env_opt_in("CPHOTO_RENDER_THREAD")) return;
	rt_harvest();
	g_rt.njust = 0; g_rt.just_rev = d->struct_rev;
	for (int i = 0; i < g_rt.nready; ) {
		RenderBatch *b = g_rt.ready[i];
		if (b->prefetch) { i++; continue; }
		if (b->doc_id != d->id) { rt_remove_ready(i); continue; }
		bool left = false;
		for (int j = 0; j < b->njobs; j++) {
			if (b->consumed[j]) continue;
			const GpuCpuJob *job = &b->jobs[j];
			bool mine = false;
			for (int t = 0; t < ntiles && !mine; t++) mine = tiles[t] == job->tile_idx;
			if (!mine) { left = true; continue; }
			bool valid = job->is_full ? (b->struct_rev == d->struct_rev && b->step == step)
				: (b->from == from && b->step == step && b->part_fp == part_fp);
			/* a result for another fingerprint, step or edit is dropped: kept, it would mark its
			 * tile dirty on every frame (render_thread_requeue_ready) and never be used */
			if (!valid) { b->consumed[j] = 1; continue; }
			const uint8_t *tile = b->rgba + (size_t)j * TILE_SIZE * TILE_SIZE * 4u;
			compose_gpu_upload_render_tile(cg, job, b->step, b->part_fp, tile);
			if (job->is_full && g_rt.njust < 64) { g_rt.just[g_rt.njust] = job->tile_idx; g_rt.just_step[g_rt.njust++] = (uint8_t)b->step; }
			b->consumed[j] = 1;
		}
		if (!left) rt_remove_ready(i); else i++;
	}
}

/* Submit a new batch only for tiles not already running or ready (R3). */
int render_thread_submit_missing(CompGpu *cg, const Document *d, GpuCpuJob *jobs, int njobs,
                                 int from, int step, uint64_t part_fp) {
	if (!d || !jobs || njobs <= 0 || !cphoto_env_opt_in("CPHOTO_RENDER_THREAD")) return 0;
	/* a prefix result lands only in its CG_CP_PART slot: in a temp slot it leaked and seeded nothing */
	int na = 0;
	for (int j = 0; j < njobs; j++)
		if (compose_gpu_upload_render_tile(cg, &jobs[j], step, part_fp, NULL)) { GpuCpuJob t = jobs[na]; jobs[na++] = jobs[j]; jobs[j] = t; }
	njobs = na;
	if (njobs <= 0) return 0;
	rt_harvest();
	GpuCpuJob *miss = (GpuCpuJob *)pc_alloc((size_t)njobs * sizeof(GpuCpuJob), MEM_SCRATCH);
	int nm = 0;
	for (int j = 0; j < njobs; j++) {
		bool cov = false;
		for (int r = 0; r < g_rt.nr && !cov; r++)
			cov = batch_covers(g_rt.run[r], d, &jobs[j], from, step, part_fp, d->struct_rev);
		for (int r = 0; r < g_rt.nready && !cov; r++)
			cov = batch_covers(g_rt.ready[r], d, &jobs[j], from, step, part_fp, d->struct_rev);
		/* a whole tile this sync just received is drawn: submitting it again re-dirtied it on landing,
		 * a loop that kept the app busy while idle */
		if (jobs[j].is_full && d->struct_rev == g_rt.just_rev)
			for (int u = 0; u < g_rt.njust && !cov; u++) cov = g_rt.just[u] == jobs[j].tile_idx && g_rt.just_step[u] == (uint8_t)step;
		if (!cov) miss[nm++] = jobs[j];
	}
	/* full: wait for room instead of pushing an unread result out of the ready list (evicted and
	 * resubmitted, a cycle that never settled when one sync had a single tile) */
	bool full = g_rt.nr >= RT_MAX_RUN || g_rt.nr + g_rt.nready >= RT_MAX_READY;
	if (nm > 0 && full) for (int j = 0; j < nm; j++) rt_defer(miss[j].tile_idx);
	if (nm == 0 || full) { pc_free(miss); return njobs; }
	if (compose_gpu_tf_note_cpu(d, miss, nm)) { pc_free(miss); return 0; } /* abort: UI thread swaps to CPU preview */
	compose_kids_ensure(d); /* share one kid tree across all render-thread snapshots instead of rebuilding per batch */
	RenderBatch *b = (RenderBatch *)pc_calloc(1, sizeof *b, MEM_CACHE);
	doc_clone_into(&b->snap, d);
	b->jobs = (GpuCpuJob *)pc_alloc((size_t)nm * sizeof(GpuCpuJob), MEM_CACHE);
	memcpy(b->jobs, miss, (size_t)nm * sizeof(GpuCpuJob));
	b->consumed = (uint8_t *)pc_calloc((size_t)nm, 1, MEM_CACHE);
	b->njobs = nm;
	b->rgba = (uint8_t *)pc_alloc((size_t)nm * TILE_SIZE * TILE_SIZE * 4u, MEM_SCRATCH);
	b->doc_id = d->id; b->struct_rev = d->struct_rev; b->from = from; b->step = step; b->part_fp = part_fp;
	g_rt.run[g_rt.nr++] = b;
	uint64_t gen = (uint64_t)plat_add64(&g_rt.gen, 0); /* only render_thread_drop cancels */
	JobDesc desc = { JOB_PRIO_FRAME, 1, rt_worker, rt_done, b, gen, &g_rt.gen, 0 };
	b->handle = job_submit_deadline(&desc, 16.0);
	if (b->handle.seq == 0 && plat_cas(&b->done, 0, 0) == 0) { rt_worker(b, 0); rt_done(b, false); }
	pc_free(miss);
	return njobs;
}

/* R6/Z4: Submit next-zoom prefetch tiles as a lowest-priority render-thread job. Never runs inline
 * on the UI thread; returns false when the job cannot be queued. */
bool render_thread_submit_prefetch(const Document *d, const uint32_t *tiles, int ntiles, int step, int tw) {
	if (!d || !tiles || ntiles <= 0 || step <= 1 || tw <= 0 || compose_gpu_tf_active() || !cphoto_env_opt_in("CPHOTO_RENDER_THREAD")) return false;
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
	compose_kids_ensure(d);
	RenderBatch *b = (RenderBatch *)pc_calloc(1, sizeof *b, MEM_CACHE);
	doc_clone_into(&b->snap, d);
	b->jobs = (GpuCpuJob *)pc_alloc((size_t)nm * sizeof(GpuCpuJob), MEM_CACHE);
	memcpy(b->jobs, jobs, (size_t)nm * sizeof(GpuCpuJob));
	b->consumed = (uint8_t *)pc_calloc((size_t)nm, 1, MEM_CACHE);
	b->njobs = nm;
	b->rgba = (uint8_t *)pc_alloc((size_t)nm * TILE_SIZE * TILE_SIZE * 4u, MEM_SCRATCH);
	b->doc_id = d->id; b->struct_rev = d->struct_rev; b->step = step; b->prefetch = 1;
	g_rt.run[g_rt.nr++] = b;
	uint64_t gen = (uint64_t)plat_add64(&g_rt.gen, 0);
	JobDesc desc = { JOB_PRIO_PREFETCH, 1, rt_worker, rt_done, b, gen, &g_rt.gen, 0 };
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
	bool tf_on = compose_gpu_tf_active();
	for (int i = 0; i < g_rt.nready; ) {
		RenderBatch *b = g_rt.ready[i];
		if (!b->prefetch) { i++; continue; }
		if (tf_on || b->doc_id != d->id || b->struct_rev != d->struct_rev) { rt_remove_ready(i); continue; }
		bool left = false;
		for (int j = 0; j < b->njobs; j++) {
			if (b->consumed[j]) continue;
			const GpuCpuJob *job = &b->jobs[j];
			if ((int)job->tile_idx >= nt) { b->consumed[j] = 1; continue; }
			uint8_t es = ever_step[job->tile_idx]; /* the tile already shows this step or a finer one: keep it */
			if (es != 0 && !(es & 0x80u) && es <= (uint8_t)b->step) { b->consumed[j] = 1; continue; }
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
