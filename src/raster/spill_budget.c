/* Unified memory budgets and working-set admission (see spill.h), split from spill.c. */
#define PC_MEM_TAG MEM_TILE
#include "spill.h"
#include <stdio.h>
#include <string.h>

/* ---- M1: unified memory budgets & working-set admission (CPHOTO_UNIFIED_BUDGET2) ---- */

static volatile int64_t g_reserved;
static PlatRw g_res_lock;

int64_t spill_default_budget(void) {
	uint64_t phys = plat_physical_memory();
	if (phys == 0) return 2LL << 30;
	int64_t half = (int64_t)(phys / 2);
	int64_t sub = 512LL << 20;
	if (half > sub + (256LL << 20)) return half - sub;
	return half > (256LL << 20) ? (256LL << 20) : half;
}

/* The limit for tiles follows what the PC has free. Past that point Windows writes memory to its page file, and then
 * any touch of a tile or of the window's own data can wait for the disk: the program looked frozen with 3.5 GB paged
 * out. It goes down at once and comes back slowly. Small configured limits are kept as they are. */
int64_t spill_follow(int64_t active, int64_t budget, int64_t resident, uint64_t avail, uint64_t total) {
	const int64_t gib = 1LL << 30;
	if (budget <= gib || total == 0) return budget;
	int64_t low = (int64_t)(total / 12), have = (int64_t)avail;
	if (low < 768LL << 20) low = 768LL << 20;
	if (low > 3 * gib) low = 3 * gib;
	int64_t to = active;
	if (have < low) { int64_t less = resident - (low - have); if (less < to) to = less; }
	else if (have > low + low / 2) to = active + (have - low) / 8;
	return to < gib ? gib : to > budget ? budget : to;
}

void spill_memory_budgets(MemoryBudgets *out) {
	if (!out) return;
	memset(out, 0, sizeof *out);
	const int64_t mib = 1LL << 20;
	int64_t set = spill_configured_budget(), ceiling = set > 0 ? set : spill_default_budget();
	if (ceiling < mib) ceiling = mib;
	uint64_t total = plat_physical_memory(), avail = plat_available_memory();
	PlatMemory pm; plat_process_memory(&pm);
	int64_t rss = (int64_t)pm.working_set, headroom = (int64_t)(total / 20);
	if (headroom < 256 * mib) headroom = 256 * mib;
	int64_t effective = ceiling;
	if (total > 0) { int64_t room = rss + (int64_t)avail - headroom; if (room < mib) room = mib; if (room < effective) effective = room; }
	int64_t transient = effective / 8;
	if (transient < mib) transient = mib;
	if (transient > (2LL << 30)) transient = 2LL << 30;
	int64_t untiled = rss > spill_ram_resident() ? rss - spill_ram_resident() : 0, tiles = effective - untiled - transient;
	if (tiles < mib) tiles = mib;
	out->ceiling = ceiling; out->effective = effective; out->tile_budget = tiles;
	out->transient_budget = transient; out->reserved = g_reserved;
}

static bool reserve_try_add(int64_t bytes, int64_t limit) {
	plat_rw_exclusive(&g_res_lock);
	bool ok = bytes >= 0 && g_reserved <= limit - bytes;
	if (ok) g_reserved += bytes;
	plat_rw_exclusive_done(&g_res_lock);
	return ok;
}

bool spill_reserve(int64_t bytes, char *err, size_t err_cap) {
	if (bytes <= 0) return true;
	MemoryBudgets b;
	spill_memory_budgets(&b);
	if (reserve_try_add(bytes, b.transient_budget)) return true;
	if (err && err_cap > 0)
		snprintf(err, err_cap, "Not enough working memory (needs %.1f MB, %.1f MB streaming limit); wait for other jobs or raise Memory for documents in Preferences.",
			(double)bytes / (1024.0 * 1024.0), (double)b.transient_budget / (1024.0 * 1024.0));
	return false;
}

static bool op_fits(int64_t bytes, int64_t *room, char *err, size_t err_cap) {
	MemoryBudgets b;
	spill_memory_budgets(&b);
	PlatMemory pm;
	plat_process_memory(&pm);
	int64_t evictable = spill_active_budget() ? spill_ram_resident() : 0;
	int64_t untiled = (int64_t)pm.working_set > evictable ? (int64_t)pm.working_set - evictable : 0;
	int64_t available = b.effective - untiled;
	if (available < b.transient_budget) available = b.transient_budget;
	if (bytes > available) {
		if (err && err_cap > 0)
			snprintf(err, err_cap, "Not enough memory for this operation (needs %.1f MB, %.1f MB available); reduce the region or raise Memory for documents in Preferences.",
				(double)bytes / (1024.0 * 1024.0), (double)available / (1024.0 * 1024.0));
		return false;
	}
	*room = available;
	return true;
}
bool spill_op_fits(int64_t bytes, char *err, size_t err_cap) { int64_t room; return op_fits(bytes, &room, err, err_cap); }

bool spill_reserve_op(int64_t bytes, char *err, size_t err_cap) {
	if (bytes <= 0) return true;
	int64_t available;
	if (!op_fits(bytes, &available, err, err_cap)) return false;
	/* Fits alone: wait briefly for concurrent working sets to finish. */
	uint64_t t0 = plat_ticks(), freq = plat_tick_freq();
	uint64_t limit_ticks = freq ? freq * 5 : 1;
	for (;;) {
		if (reserve_try_add(bytes, available)) return true;
		if (plat_ticks() - t0 >= limit_ticks) {
			if (err && err_cap > 0)
				snprintf(err, err_cap, "Not enough working memory (other operations in flight); try again in a moment.");
			return false;
		}
		plat_sleep(10);
	}
}

void spill_release(int64_t bytes) {
	if (bytes <= 0) return;
	plat_rw_exclusive(&g_res_lock);
	g_reserved -= bytes;
	if (g_reserved < 0) g_reserved = 0;
	plat_rw_exclusive_done(&g_res_lock);
}

/* ---- the caches that give memory back before tiles do ---- */

enum { MAX_EVICTORS = 16 };
typedef struct { SpillEvictCb cb; void *ctx; } ExtEvictor;
static ExtEvictor g_evictors[MAX_EVICTORS];
static int g_nevictors;
static PlatRw g_evictors_lock, g_running_lock;

void spill_register_evictor(SpillEvictCb cb, void *ctx) {
	if (!cb) return;
	plat_rw_exclusive(&g_evictors_lock);
	bool there = false;
	for (int i = 0; i < g_nevictors; i++) there |= g_evictors[i].cb == cb && g_evictors[i].ctx == ctx;
	if (!there && g_nevictors < MAX_EVICTORS) g_evictors[g_nevictors++] = (ExtEvictor){ cb, ctx };
	plat_rw_exclusive_done(&g_evictors_lock);
}

void spill_unregister_evictor(SpillEvictCb cb, void *ctx) {
	plat_rw_exclusive(&g_evictors_lock);
	for (int i = 0; i < g_nevictors; i++)
		if (g_evictors[i].cb == cb && g_evictors[i].ctx == ctx) { g_evictors[i] = g_evictors[--g_nevictors]; break; }
	plat_rw_exclusive_done(&g_evictors_lock);
	/* a call that uses ctx may still be running: it has returned before this does */
	plat_rw_exclusive(&g_running_lock); plat_rw_exclusive_done(&g_running_lock);
}

int64_t spill_evictors_run(int64_t target, bool wait, uint64_t until, int64_t most) {
	if (wait) plat_rw_exclusive(&g_running_lock);
	else if (!plat_rw_try_exclusive(&g_running_lock)) return 0;
	ExtEvictor cbs[MAX_EVICTORS];
	plat_rw_exclusive(&g_evictors_lock);
	int n = g_nevictors;
	memcpy(cbs, g_evictors, sizeof cbs[0] * (size_t)n);
	plat_rw_exclusive_done(&g_evictors_lock);
	int64_t freed = 0;
	for (int i = 0; i < n && spill_budgeted() > target && !(until && plat_ticks() >= until); i++) {
		int64_t need = spill_budgeted() - target;
		freed += cbs[i].cb(need > most ? most : need, cbs[i].ctx);
	}
	plat_rw_exclusive_done(&g_running_lock);
	return freed;
}
