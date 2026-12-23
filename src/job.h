/* Unified priority job scheduler (L0): replaces ad-hoc thread pools and par_for.
 * Supports 5 priority levels, generation-based cancellation, and zero-alloc par_for. */
#ifndef PC_JOB_H
#define PC_JOB_H

#include "base.h"

typedef enum {
	JOB_PRIO_FRAME = 0,    /* visible tiles for current frame / par_for */
	JOB_PRIO_COMMIT = 1,   /* background edit / transform / AI commit */
	JOB_PRIO_REFINE = 2,   /* progressive cache refinement */
	JOB_PRIO_PREFETCH = 3, /* background tile prefetch and mips */
	JOB_PRIO_THUMB = 4,    /* layer/document thumbnails */
	JOB_PRIO_COUNT = 5
} JobPrio;

typedef void (*JobFn)(void *ctx, int i);
typedef void (*JobDoneFn)(void *ctx, bool cancelled);

typedef struct {
	uint32_t idx;
	uint32_t seq;
} JobHandle;

#define JOB_HANDLE_NONE ((JobHandle){ 0, 0 })

typedef struct {
	JobPrio prio;
	int n;                           /* number of items [0, n) */
	JobFn fn;                        /* item callback: fn(ctx, i) */
	JobDoneFn on_done;               /* optional completion callback: on_done(ctx, cancelled) */
	void *ctx;
	uint64_t gen;                    /* expected generation */
	const volatile int64_t *gen_ptr; /* if non-NULL and *gen_ptr != (int64_t)gen, job is cancelled */
	uint64_t deadline_ticks;         /* X4: 0 = FIFO, non-zero = EDF ordering (and expiry for PREFETCH/THUMB) */
} JobDesc;

void job_init(void);
int job_threads(void);
bool job_frame_pending(void); /* L3: true when a FRAME job/par_for is queued or running */
void par_set_serial(bool on); /* test hook: force par_for to execute serially on caller thread */
void par_serial_nested_begin(void); /* par_for on this thread runs inline until the matching end */
void par_serial_nested_end(void);
int par_nested_suspend(void); /* par_for uses every core again until the matching resume, whatever the scopes around it */
void par_nested_resume(int depth);

/* Submit an async job. Returns JOB_HANDLE_NONE if n <= 0 or already cancelled. */
JobHandle job_submit(const JobDesc *desc);
/* X4: Frame-deadline helpers & EDF submission. */
uint64_t job_deadline_from_ms(double budget_ms);
bool job_deadline_expired(uint64_t deadline_ticks);
JobHandle job_submit_deadline(const JobDesc *desc, double budget_ms);

/* Non-blocking check: true if handle is invalid, finished, or slot was reused. */
bool job_done(JobHandle h);

/* Block until the job completes (or if already done, returns immediately). */
void job_wait(JobHandle h);

/* Atomically increment *gen_ptr and return the new generation, cancelling stale jobs. */
uint64_t job_bump_gen(volatile int64_t *gen_ptr);

/* P6.1: Per-worker thread-local bump arena (2 MB per worker, O(1) mark/reset). */
size_t job_arena_mark(void);
void *job_arena_alloc(size_t bytes);
void job_arena_reset(size_t mark);

#endif
