/* Unified priority job scheduler (L0). */
#include "job.h"
#include "plat.h"
#include "trace/trace.h"
#include <stdio.h>

#define JOB_SLOTS 256
#define PAR_EV_POOL 32

typedef struct JobNode JobNode;
struct JobNode {
	JobPrio prio;
	int n;
	volatile long next;
	volatile int64_t left;
	JobFn fn;
	JobDoneFn on_done;
	void *ctx;
	uint64_t gen;
	const volatile int64_t *gen_ptr;
	void *done_ev;
	JobNode *q_next;
	bool is_slot;
	bool cancelled;
	uint32_t slot_idx;
	int max_workers;          /* L3: worker cap for REFINE/PREFETCH/THUMB par_for (0 = uncapped) */
	volatile long active_w;   /* L3: workers currently executing items of this node */
	uint64_t deadline_ticks;  /* X4: earliest-deadline-first scheduling */
};

typedef struct {
	JobNode node;
	uint32_t seq;
	int waiters;
	bool in_use;
	bool finished;
} JobSlot;

typedef struct {
	JobNode *head;
	JobNode *tail;
} JobQueue;

static volatile long g_init_state = 0;
static int g_threads = 1;
static PlatRw g_q_lock;
static JobQueue g_queues[JOB_PRIO_COUNT];
static JobSlot g_slots[JOB_SLOTS];
static uint32_t g_seq_gen = 1;

static void *g_w_wake[PAR_MAX_THREADS];
static bool g_w_sleeping[PAR_MAX_THREADS];

static void *g_par_evs[PAR_EV_POOL];
static uint32_t g_par_ev_used; /* bitmask of in-use events from g_par_evs */

static volatile long g_frame_pending;
bool job_frame_pending(void) { return g_frame_pending > 0; }

#ifdef _MSC_VER
static __declspec(thread) int t_worker_index = 0;
static __declspec(thread) JobPrio t_job_prio = JOB_PRIO_FRAME;
#else
static _Thread_local int t_worker_index = 0;
static _Thread_local JobPrio t_job_prio = JOB_PRIO_FRAME;
#endif

static bool job_is_cancelled(const JobNode *node) {
	if (node->gen_ptr && plat_add64((volatile int64_t *)node->gen_ptr, 0) != (int64_t)node->gen) return true;
	if (node->deadline_ticks != 0 && node->prio >= JOB_PRIO_PREFETCH && plat_ticks() >= node->deadline_ticks) return true;
	return false;
}

static void queue_push_locked(JobPrio prio, JobNode *node) {
	JobQueue *q = &g_queues[prio];
	node->q_next = NULL;
	if (node->deadline_ticks != 0 && q->head != NULL) {
		/* X4: insert in earliest-deadline-first order */
		JobNode *prev = NULL, *cur = q->head;
		while (cur && cur->deadline_ticks != 0 && cur->deadline_ticks <= node->deadline_ticks) {
			prev = cur; cur = cur->q_next;
		}
		node->q_next = cur;
		if (prev) prev->q_next = node; else q->head = node;
		if (!cur) q->tail = node;
		return;
	}
	if (q->tail) q->tail->q_next = node;
	else q->head = node;
	q->tail = node;
}

static void queue_remove_locked(JobPrio prio, JobNode *prev, JobNode *node) {
	JobQueue *q = &g_queues[prio];
	if (prev) prev->q_next = node->q_next;
	else q->head = node->q_next;
	if (q->tail == node) q->tail = prev;
	node->q_next = NULL;
}

static void queue_unlink_locked(JobPrio prio, JobNode *node) {
	JobNode *prev = NULL, *cur = g_queues[prio].head;
	while (cur) {
		if (cur == node) { queue_remove_locked(prio, prev, cur); return; }
		prev = cur; cur = cur->q_next;
	}
}

static void wake_workers_locked(int want) {
	if (want > g_threads - 1) want = g_threads - 1;
	for (int w = 1; w < g_threads && want > 0; w++) {
		if (g_w_sleeping[w]) {
			g_w_sleeping[w] = false;
			plat_event_set(g_w_wake[w]);
			want--;
		}
	}
}

static void finalize_job(JobNode *node) {
	if (node->is_slot) {
		JobSlot *s = &g_slots[node->slot_idx];
		if (node->on_done) node->on_done(node->ctx, node->cancelled);
		plat_rw_exclusive(&g_q_lock);
		s->finished = true;
		s->in_use = false;
		if (s->waiters > 0 && node->done_ev) plat_event_set(node->done_ev);
		plat_rw_exclusive_done(&g_q_lock);
	} else {
		if (node->done_ev) plat_event_set(node->done_ev);
	}
}

static JobNode *dequeue_next_locked(int *out_item, bool *out_finish_cancelled) {
	*out_item = -1;
	*out_finish_cancelled = false;
	for (int p = 0; p < JOB_PRIO_COUNT; p++) {
		JobNode *prev = NULL;
		JobNode *cur = g_queues[p].head;
		while (cur) {
			if (job_is_cancelled(cur)) {
				JobNode *next = cur->q_next;
				cur->cancelled = true;
				queue_remove_locked((JobPrio)p, prev, cur);
				long old_next = plat_xchg(&cur->next, cur->n);
				int64_t skipped = (old_next < cur->n) ? (int64_t)(cur->n - old_next) : 0;
				if (skipped > 0 && plat_add64(&cur->left, -skipped) == 0) {
					*out_finish_cancelled = true;
					return cur;
				}
				cur = next;
				continue;
			}
			if (cur->max_workers > 0 && cur->active_w >= cur->max_workers) {
				prev = cur;
				cur = cur->q_next;
				continue;
			}
			long idx = plat_inc(&cur->next) - 1;
			if (idx < cur->n) {
				if (cur->max_workers > 0) plat_inc(&cur->active_w);
				if (idx + 1 >= cur->n) queue_remove_locked((JobPrio)p, prev, cur);
				*out_item = (int)idx;
				return cur;
			}
			/* Exhausted by another thread; unlink and continue. */
			JobNode *next = cur->q_next;
			queue_remove_locked((JobPrio)p, prev, cur);
			cur = next;
		}
	}
	return NULL;
}

/* > 0 while a par_serial_nested_begin scope is open on this thread: par_for then runs its items
 * inline. Only the open-time effects rebuild uses it (each item builds effects whose filters call
 * par_for again); compose, transform and filter jobs keep their parallel loops. */
static __declspec(thread) int t_par_depth;
void par_serial_nested_begin(void) { t_par_depth++; }
void par_serial_nested_end(void) { t_par_depth--; }
int par_nested_suspend(void) { int d = t_par_depth; t_par_depth = 0; return d; }
void par_nested_resume(int depth) { t_par_depth = depth; }

static void job_worker_main(void *arg) {
	int w = (int)(intptr_t)arg;
	t_worker_index = w;
	for (;;) {
		int item = -1;
		bool finish_cancelled = false;
		plat_rw_exclusive(&g_q_lock);
		JobNode *job = dequeue_next_locked(&item, &finish_cancelled);
		if (!job) {
			g_w_sleeping[w] = true;
			plat_rw_exclusive_done(&g_q_lock);
			plat_event_wait(g_w_wake[w], 0xFFFFFFFFu);
			continue;
		}
		plat_rw_exclusive_done(&g_q_lock);

		if (finish_cancelled) {
			finalize_job(job);
			continue;
		}

		JobPrio saved_prio = t_job_prio;
		t_job_prio = job->prio;
		bool bg_prio = (job->prio >= JOB_PRIO_REFINE);
		if (bg_prio) plat_thread_set_low_priority(true);
		bool fast_frame = (!job->is_slot && job->prio == JOB_PRIO_FRAME && job->max_workers == 0);
		for (;;) {
			if (job_is_cancelled(job)) job->cancelled = true;
			else job->fn(job->ctx, item);
			if (fast_frame && !job_is_cancelled(job)) {
				long next_idx = plat_inc(&job->next) - 1;
				if (next_idx < job->n) {
					plat_add64(&job->left, -1); /* safe: next_idx keeps job->left >= 1 */
					item = (int)next_idx;
					continue;
				}
			}
			break;
		}
		if (bg_prio) plat_thread_set_low_priority(false);
		t_job_prio = saved_prio;

		if (job->max_workers > 0) plat_dec(&job->active_w);
		if (plat_add64(&job->left, -1) == 0) finalize_job(job);
	}
}

void job_init(void) {
	if (plat_cas(&g_init_state, 1, 0) == 0) {
		int n = plat_cpu_count();
		if (n < 1) n = 1;
		if (n > PAR_MAX_THREADS - PAR_OWN_THREADS) n = PAR_MAX_THREADS - PAR_OWN_THREADS;
		int started = 1;
		for (int i = 1; i < n; i++) {
			g_w_wake[i] = plat_event_create();
			if (!g_w_wake[i]) break;
			char name[32];
			snprintf(name, sizeof name, "worker %d", i);
			if (!plat_thread_start(job_worker_main, (void *)(intptr_t)i, name)) {
				plat_event_destroy(g_w_wake[i]);
				g_w_wake[i] = NULL;
				break;
			}
			started++;
		}
		g_threads = started;
		plat_barrier();
		plat_xchg(&g_init_state, 2);
		return;
	}
	while (plat_cas(&g_init_state, 2, 2) != 2) plat_sleep(0);
}

void par_init(void) { job_init(); }
int job_threads(void) { return g_threads; }
int par_threads(void) { return g_threads; }
int par_worker_index(void) { return t_worker_index; }
void par_adopt_thread(ParOwnThread who) { t_worker_index = PAR_MAX_THREADS - 1 - (int)who; }

JobHandle job_submit(const JobDesc *desc) {
	if (!desc || desc->n <= 0 || !desc->fn) {
		if (desc && desc->on_done) desc->on_done(desc->ctx, false);
		return JOB_HANDLE_NONE;
	}
	if (desc->gen_ptr && plat_add64((volatile int64_t *)desc->gen_ptr, 0) != (int64_t)desc->gen) {
		if (desc->on_done) desc->on_done(desc->ctx, true);
		return JOB_HANDLE_NONE;
	}
	job_init();
	JobPrio prio = desc->prio;
	if (prio < 0 || prio >= JOB_PRIO_COUNT) prio = JOB_PRIO_REFINE;

	plat_rw_exclusive(&g_q_lock);
	int free_idx = -1;
	for (int i = 0; i < JOB_SLOTS; i++) {
		if (!g_slots[i].in_use && g_slots[i].waiters == 0) {
			free_idx = i;
			break;
		}
	}
	if (free_idx < 0) {
		plat_rw_exclusive_done(&g_q_lock);
		/* Fallback if all slots are busy: run synchronously on caller. */
		bool cancelled = false;
		for (int i = 0; i < desc->n; i++) {
			if (desc->gen_ptr && plat_add64((volatile int64_t *)desc->gen_ptr, 0) != (int64_t)desc->gen) {
				cancelled = true;
				break;
			}
			desc->fn(desc->ctx, i);
		}
		if (desc->on_done) desc->on_done(desc->ctx, cancelled);
		return JOB_HANDLE_NONE;
	}

	JobSlot *s = &g_slots[free_idx];
	uint32_t seq = g_seq_gen++;
	if (g_seq_gen == 0) g_seq_gen = 1;
	s->seq = seq;
	s->in_use = true;
	s->finished = false;
	if (!s->node.done_ev) s->node.done_ev = plat_event_create();

	JobNode *node = &s->node;
	node->prio = prio;
	node->n = desc->n;
	node->next = 0;
	node->left = desc->n;
	node->fn = desc->fn;
	node->on_done = desc->on_done;
	node->ctx = desc->ctx;
	node->gen = desc->gen;
	node->gen_ptr = desc->gen_ptr;
	node->q_next = NULL;
	node->is_slot = true;
	node->cancelled = false;
	node->slot_idx = (uint32_t)free_idx;
	node->max_workers = 0;
	node->active_w = 0;
	node->deadline_ticks = desc->deadline_ticks;

	queue_push_locked(prio, node);
	wake_workers_locked(desc->n);
	plat_rw_exclusive_done(&g_q_lock);

	JobHandle h = { (uint32_t)free_idx, seq };
	return h;
}

uint64_t job_deadline_from_ms(double budget_ms) {
	if (budget_ms <= 0.0) return plat_ticks();
	return plat_ticks() + (uint64_t)(budget_ms * (double)plat_tick_freq() / 1000.0);
}

bool job_deadline_expired(uint64_t deadline_ticks) {
	return deadline_ticks != 0 && plat_ticks() >= deadline_ticks;
}

JobHandle job_submit_deadline(const JobDesc *desc, double budget_ms) {
	if (!desc) return JOB_HANDLE_NONE;
	JobDesc d = *desc;
	d.deadline_ticks = job_deadline_from_ms(budget_ms);
	return job_submit(&d);
}

bool job_done(JobHandle h) {
	if (h.seq == 0 || h.idx >= JOB_SLOTS) return true;
	plat_rw_exclusive(&g_q_lock);
	JobSlot *s = &g_slots[h.idx];
	bool done = (s->seq != h.seq) || s->finished;
	plat_rw_exclusive_done(&g_q_lock);
	return done;
}

void job_wait(JobHandle h) {
	if (h.seq == 0 || h.idx >= JOB_SLOTS) return;
	plat_rw_exclusive(&g_q_lock);
	JobSlot *s = &g_slots[h.idx];
	if (s->seq != h.seq || s->finished) {
		plat_rw_exclusive_done(&g_q_lock);
		return;
	}
	s->waiters++;
	void *ev = s->node.done_ev;
	plat_rw_exclusive_done(&g_q_lock);

	plat_event_wait(ev, 0xFFFFFFFFu);

	plat_rw_exclusive(&g_q_lock);
	s->waiters--;
	if (s->waiters > 0 && (s->seq != h.seq || s->finished)) plat_event_set(ev);
	plat_rw_exclusive_done(&g_q_lock);
}

uint64_t job_bump_gen(volatile int64_t *gen_ptr) {
	if (!gen_ptr) return 0;
	return (uint64_t)plat_add64(gen_ptr, 1);
}

static int acquire_par_ev_locked(void **out_ev) {
	for (int i = 0; i < PAR_EV_POOL; i++) {
		uint32_t bit = 1u << i;
		if (!(g_par_ev_used & bit)) {
			g_par_ev_used |= bit;
			if (!g_par_evs[i]) g_par_evs[i] = plat_event_create();
			*out_ev = g_par_evs[i];
			return i;
		}
	}
	*out_ev = NULL;
	return -1;
}

static void release_par_ev_locked(int idx) {
	if (idx >= 0 && idx < PAR_EV_POOL) g_par_ev_used &= ~(1u << idx);
}

static bool try_claim_stack_job(JobNode *node, int *out_item) {
	plat_rw_exclusive(&g_q_lock);
	long idx = plat_inc(&node->next) - 1;
	if (idx < node->n) {
		if (idx + 1 >= node->n) {
			/* Find and unlink node from node->prio if still linked. */
			JobNode *prev = NULL;
			JobNode *cur = g_queues[node->prio].head;
			while (cur) {
				if (cur == node) {
					queue_remove_locked(node->prio, prev, cur);
					break;
				}
				prev = cur;
				cur = cur->q_next;
			}
		}
		plat_rw_exclusive_done(&g_q_lock);
		*out_item = (int)idx;
		return true;
	}
	plat_rw_exclusive_done(&g_q_lock);
	return false;
}

static volatile long g_par_serial;
void par_set_serial(bool on) { g_par_serial = on ? 1 : 0; }

void par_for(int n, ParFn fn, void *ctx) {
	if (n <= 0) return;
	if (n == 1) {
		fn(ctx, 0);
		return;
	}
	job_init();
	if (g_threads <= 1 || g_par_serial || t_par_depth > 0) {
		for (int i = 0; i < n; i++) fn(ctx, i);
		return;
	}

	bool bg = t_job_prio >= JOB_PRIO_REFINE;
	JobPrio prio = bg ? t_job_prio : JOB_PRIO_FRAME;
	if (!bg) plat_inc(&g_frame_pending);

	void *ev = NULL;
	plat_rw_exclusive(&g_q_lock);
	int ev_idx = acquire_par_ev_locked(&ev);
	if (ev_idx < 0) {
		plat_rw_exclusive_done(&g_q_lock);
		for (int i = 0; i < n; i++) fn(ctx, i);
		if (!bg) plat_dec(&g_frame_pending);
		return;
	}

	JobNode node = { 0 };
	node.prio = prio;
	node.n = n;
	node.next = 0;
	node.left = n;
	node.fn = fn;
	node.ctx = ctx;
	node.done_ev = ev;
	node.is_slot = false;
	node.max_workers = bg ? imax(1, g_threads - 2) : 0;
	node.active_w = 0;

	queue_push_locked(prio, &node);
	wake_workers_locked(bg ? imin(n - 1, imax(1, g_threads - 3)) : (n - 1));
	plat_rw_exclusive_done(&g_q_lock);

	bool caller_finished = false;
	int item = 0;
	for (;;) {
		if (!bg) {
			long idx = plat_inc(&node.next) - 1;
			if (idx >= node.n) break;
			item = (int)idx;
		} else {
			if (!try_claim_stack_job(&node, &item)) break;
			if (g_frame_pending > 0) plat_sleep(1);
		}
		fn(ctx, item);
		if (plat_add64(&node.left, -1) == 0) {
			caller_finished = true;
			break;
		}
	}
	if (!caller_finished) plat_event_wait(ev, 0xFFFFFFFFu);

	plat_rw_exclusive(&g_q_lock);
	queue_unlink_locked(prio, &node);
	release_par_ev_locked(ev_idx);
	plat_rw_exclusive_done(&g_q_lock);
	if (!bg) plat_dec(&g_frame_pending);
}

/* ---- P6.1: Per-worker bump arena ---- */

enum { JOB_ARENA_CAP = 2 * 1024 * 1024 };
static _Thread_local uint8_t *t_arena;
static _Thread_local size_t t_arena_pos;

size_t job_arena_mark(void) { return t_arena_pos; }

void *job_arena_alloc(size_t bytes) {
	size_t aligned = (bytes + 15u) & ~(size_t)15u;
	if (aligned == 0) aligned = 16u;
	if (!t_arena && !CPHOTO_SW(CPHOTO_NO_WORKER_ARENA))
		t_arena = (uint8_t *)pc_alloc(JOB_ARENA_CAP, MEM_SCRATCH);
	if (t_arena && t_arena_pos + aligned <= JOB_ARENA_CAP) {
		void *p = t_arena + t_arena_pos;
		t_arena_pos += aligned;
		return p;
	}
	return NULL; /* caller falls back to pc_alloc when arena is full */
}

void job_arena_reset(size_t mark) {
	if (mark <= t_arena_pos) t_arena_pos = mark;
}
