/* Gate test for Step 3: unified priority job scheduler (job.c).
 * Verifies:
 *   1. Priority ordering (FRAME > COMMIT > REFINE > PREFETCH > THUMB).
 *   2. Generation-based cancellation of stale jobs.
 *   3. Nested par_for inside background jobs without deadlock.
 *   4. Zero lost wakeups across thousands of sleep/wake cycles. */
#include "job.h"
#include "plat.h"
#include <stdio.h>
#include <stdlib.h>

static volatile int64_t g_gate = 0;
static volatile long g_ready_workers = 0;

static void blocker_fn(void *ctx, int i) {
	(void)ctx;
	(void)i;
	plat_inc(&g_ready_workers);
	while (plat_add64(&g_gate, 0) == 0) plat_sleep(1);
}

typedef struct {
	int prio;
	volatile long seq;
	volatile long *global_seq;
	volatile long first_seq;
} PrioCtx;

static void prio_fn(void *ctx, int i) {
	(void)i;
	PrioCtx *pc = (PrioCtx *)ctx;
	long s = plat_inc(pc->global_seq);
	plat_cas(&pc->first_seq, s, 0);
	plat_sleep(1);
}

static void test_priority_ordering(void) {
	job_init();
	int w = job_threads() - 1;
	if (w < 2) {
		printf("  priority ordering: skipped (threads=%d)\n", job_threads());
		return;
	}

	/* Hold all workers busy so queued jobs accumulate in priority order. */
	g_gate = 0;
	g_ready_workers = 0;
	JobDesc blk = { JOB_PRIO_FRAME, w, blocker_fn, NULL, NULL, 0, NULL };
	JobHandle hblk = job_submit(&blk);
	while (plat_add64((volatile int64_t *)&g_ready_workers, 0) < w) plat_sleep(0);
	/* Give workers a moment to enter blocker_fn wait loop cleanly. */
	plat_sleep(2);

	volatile long global_seq = 0;
	PrioCtx ctxs[JOB_PRIO_COUNT];
	JobHandle hs[JOB_PRIO_COUNT];
	int n_items = w * 2;

	/* Submit in REVERSE priority order: THUMB first, FRAME last. */
	for (int p = JOB_PRIO_COUNT - 1; p >= 0; p--) {
		ctxs[p].prio = p;
		ctxs[p].seq = 0;
		ctxs[p].global_seq = &global_seq;
		ctxs[p].first_seq = 0;
		JobDesc d = { (JobPrio)p, n_items, prio_fn, NULL, &ctxs[p], 0, NULL };
		hs[p] = job_submit(&d);
	}

	/* Release all blocked workers. */
	plat_add64(&g_gate, 1);
	job_wait(hblk);
	for (int p = 0; p < JOB_PRIO_COUNT; p++) job_wait(hs[p]);

	for (int p = 0; p + 1 < JOB_PRIO_COUNT; p++) {
		if (ctxs[p].first_seq >= ctxs[p + 1].first_seq) {
			fprintf(stderr, "FAIL priority order: prio %d first_seq=%ld >= prio %d first_seq=%ld\n",
				p, ctxs[p].first_seq, p + 1, ctxs[p + 1].first_seq);
			exit(1);
		}
	}
	printf("  priority ordering: OK (first_seqs: %ld < %ld < %ld < %ld < %ld)\n",
		ctxs[0].first_seq, ctxs[1].first_seq, ctxs[2].first_seq,
		ctxs[3].first_seq, ctxs[4].first_seq);
}

typedef struct {
	volatile long ran;
	bool done_called;
	bool done_cancelled;
} CancelCtx;

static void cancel_fn(void *ctx, int i) {
	(void)i;
	CancelCtx *cc = (CancelCtx *)ctx;
	plat_inc(&cc->ran);
	plat_sleep(1);
}

static void cancel_done(void *ctx, bool cancelled) {
	CancelCtx *cc = (CancelCtx *)ctx;
	cc->done_called = true;
	cc->done_cancelled = cancelled;
}

static void test_generation_cancel(void) {
	volatile int64_t gen = 1;
	CancelCtx cc = { 0, false, false };
	JobDesc d = { JOB_PRIO_PREFETCH, 1000, cancel_fn, cancel_done, &cc, 1, &gen };
	JobHandle h = job_submit(&d);
	plat_sleep(15);
	uint64_t new_gen = job_bump_gen(&gen);
	if (new_gen != 2) {
		fprintf(stderr, "FAIL job_bump_gen: got %llu expected 2\n", (unsigned long long)new_gen);
		exit(1);
	}
	job_wait(h);
	if (!cc.done_called || !cc.done_cancelled) {
		fprintf(stderr, "FAIL generation cancel: done_called=%d done_cancelled=%d\n",
			cc.done_called, cc.done_cancelled);
		exit(1);
	}
	if (cc.ran >= 1000) {
		fprintf(stderr, "FAIL generation cancel: ran all %ld items\n", cc.ran);
		exit(1);
	}
	printf("  generation cancel: OK (ran %ld/1000 items before cancel)\n", cc.ran);
}

typedef struct {
	volatile int64_t sum;
} NestedSum;

static void nested_par_fn64(void *ctx, int i) {
	NestedSum *ns = (NestedSum *)ctx;
	plat_add64(&ns->sum, i);
}

static void bg_nested_job(void *ctx, int i) {
	volatile long *ok = (volatile long *)ctx;
	(void)i;
	NestedSum ns = { 0 };
	par_for(64, nested_par_fn64, &ns);
	if (ns.sum == 64 * 63 / 2) plat_inc(ok);
}

static void test_nested_par_for(void) {
	int n_jobs = job_threads() * 2;
	volatile long ok = 0;
	JobHandle hs[64];
	if (n_jobs > 64) n_jobs = 64;
	for (int k = 0; k < n_jobs; k++) {
		JobDesc d = { JOB_PRIO_COMMIT, 1, bg_nested_job, NULL, (void *)&ok, 0, NULL };
		hs[k] = job_submit(&d);
	}
	for (int k = 0; k < n_jobs; k++) job_wait(hs[k]);
	if (ok != n_jobs) {
		fprintf(stderr, "FAIL nested par_for: ok=%ld expected %d\n", ok, n_jobs);
		exit(1);
	}
	printf("  nested par_for: OK (%d concurrent bg jobs)\n", n_jobs);
}

static void wake_fn(void *ctx, int i) {
	(void)i;
	plat_inc((volatile long *)ctx);
}

static void test_no_lost_wakeups(void) {
	volatile long total = 0;
	const int N = 4000;
	for (int k = 0; k < N; k++) {
		JobDesc d = { JOB_PRIO_REFINE, 4, wake_fn, NULL, (void *)&total, 0, NULL };
		JobHandle h = job_submit(&d);
		job_wait(h);
	}
	if (total != N * 4) {
		fprintf(stderr, "FAIL lost wakeups: total=%ld expected %d\n", total, N * 4);
		exit(1);
	}
	printf("  no lost wakeups: OK (%d jobs, %ld items)\n", N, total);
}

typedef struct {
	volatile long started;
	volatile long done;
} BgCtx;

static void bg_band_fn(void *ctx, int i) {
	(void)i;
	BgCtx *bc = ctx;
	plat_inc(&bc->started);
	plat_sleep(20);
	plat_inc(&bc->done);
}

static void bg_refine_par_job(void *ctx, int i) {
	(void)i;
	par_for(32, bg_band_fn, ctx);
}

static void frame_item_fn(void *ctx, int i) {
	(void)i;
	volatile int64_t *first_tick = ctx;
	uint64_t now = plat_ticks();
	if (*first_tick == 0) plat_add64(first_tick, (int64_t)now);
}

static void test_bg_yields_to_frame(void) {
	BgCtx bc = { 0, 0 };
	JobDesc rd = { JOB_PRIO_REFINE, 1, bg_refine_par_job, NULL, &bc, 0, NULL };
	JobHandle rh = job_submit(&rd);
	while (bc.started == 0) plat_sleep(1);
	uint64_t t0 = plat_ticks();
	volatile int64_t first = 0;
	par_for(8, frame_item_fn, (void *)&first);
	double ms = (double)(plat_ticks() - t0) * 1000.0 / (double)plat_tick_freq();
	job_wait(rh);
	if (ms > 45.0) {
		fprintf(stderr, "FAIL L3 bg_yields_to_frame: FRAME par_for took %.1f ms (expected < 45 ms)\n", ms);
		exit(1);
	}
	printf("  L3 bg_yields_to_frame: OK (FRAME par_for completed in %.2f ms while REFINE par_for ran)\n", ms);
}

int main(void) {
	printf("test_job_scheduler:\n");
	test_priority_ordering();
	test_generation_cancel();
	test_nested_par_for();
	test_no_lost_wakeups();
	test_bg_yields_to_frame();
	printf("test_job_scheduler: ALL OK\n");
	return 0;
}
