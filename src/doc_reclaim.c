/* Frees documents the history drops, off the UI thread (L1). Undoing a few large edits and then
 * editing discards thousands of tiles at once: on the caller that was a 58 ms frame. */
#define PC_MEM_TAG MEM_DOC
#include "doc.h"
#include "job.h"
#include "plat.h"
#include "trace/trace.h"
#include <string.h>

/* Documents waiting for the worker. Fixed slots: an edit after an undo must not allocate for this. */
#define RECLAIM_SLOTS 16
static struct { volatile long used; Document doc; } g_slot[RECLAIM_SLOTS];
static volatile long g_pending;

static void reclaim_job(void *ctx, int i) {
	(void)i;
	int k = (int)(intptr_t)ctx;
	PC_ZONE_BEGIN("doc.reclaim", CAT_WORKER);
	doc_free_fields(&g_slot[k].doc);
	PC_ZONE_END();
	plat_xchg(&g_slot[k].used, 0);
	plat_dec(&g_pending);
}

/* doc_free_fields, later: the fields move out of d, which is left empty. */
void doc_free_fields_later(Document *d) {
	if (!d) return;
	job_init();
	int k = 0;
	while (k < RECLAIM_SLOTS && plat_cas(&g_slot[k].used, 1, 0) != 0) k++;
	if (k == RECLAIM_SLOTS || job_threads() <= 1) { /* no slot or no worker: here and now */
		if (k < RECLAIM_SLOTS) plat_xchg(&g_slot[k].used, 0);
		doc_free_fields(d);
		return;
	}
	g_slot[k].doc = *d;
	memset(d, 0, sizeof *d);
	plat_inc(&g_pending);
	JobDesc desc = { JOB_PRIO_PREFETCH, 1, reclaim_job, NULL, (void *)(intptr_t)k, 0, NULL };
	job_submit(&desc); /* every slot busy: it ran here */
}

/* Blocks until everything handed over is freed: before a decision made on the memory in use. */
void doc_reclaim_wait(void) {
	while (plat_cas(&g_pending, 0, 0) > 0) plat_sleep(1);
}
