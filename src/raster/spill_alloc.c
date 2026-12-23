/* Coalescing scratch extent allocator (L0): keeps free extents sorted by file offset and merges
 * neighbouring free ranges on release. */
#define PC_MEM_TAG MEM_SCRATCH
#include "spill.h"
#include <string.h>

typedef struct { uint64_t off, size; } FreeExt;
static FreeExt *g_exts;
static int g_nexts, g_capexts;

static uint64_t ext_alloc(uint64_t bytes, uint64_t *end_io) {
	int best = -1;
	for (int i = 0; i < g_nexts; i++) {
		if (g_exts[i].size < bytes) continue;
		if (g_exts[i].size == bytes) { best = i; break; }
		if (best < 0 || g_exts[i].size < g_exts[best].size) best = i;
	}
	if (best >= 0) {
		uint64_t off = g_exts[best].off;
		if (g_exts[best].size == bytes) {
			memmove(&g_exts[best], &g_exts[best + 1], (size_t)(g_nexts - best - 1) * sizeof *g_exts);
			g_nexts--;
		} else {
			g_exts[best].off += bytes;
			g_exts[best].size -= bytes;
		}
		return off;
	}
	uint64_t off = *end_io;
	*end_io += bytes;
	return off;
}

static void ext_free(uint64_t off, uint64_t bytes, uint64_t *end_io) {
	if (bytes == 0) return;
	int lo = 0, hi = g_nexts;
	while (lo < hi) {
		int mid = (lo + hi) >> 1;
		if (g_exts[mid].off < off) lo = mid + 1;
		else hi = mid;
	}
	bool merge_left = lo > 0 && g_exts[lo - 1].off + g_exts[lo - 1].size == off;
	bool merge_right = lo < g_nexts && off + bytes == g_exts[lo].off;
	int pos;
	if (merge_left && merge_right) {
		g_exts[lo - 1].size += bytes + g_exts[lo].size;
		memmove(&g_exts[lo], &g_exts[lo + 1], (size_t)(g_nexts - lo - 1) * sizeof *g_exts);
		g_nexts--;
		pos = lo - 1;
	} else if (merge_left) {
		g_exts[lo - 1].size += bytes;
		pos = lo - 1;
	} else if (merge_right) {
		g_exts[lo].off = off;
		g_exts[lo].size += bytes;
		pos = lo;
	} else {
		if (g_nexts == g_capexts) {
			g_capexts = g_capexts ? g_capexts * 2 : 64;
			g_exts = pc_realloc(g_exts, sizeof *g_exts * (size_t)g_capexts, MEM_SCRATCH);
		}
		memmove(&g_exts[lo + 1], &g_exts[lo], (size_t)(g_nexts - lo) * sizeof *g_exts);
		g_exts[lo].off = off;
		g_exts[lo].size = bytes;
		g_nexts++;
		pos = lo;
	}
	if (pos == g_nexts - 1 && g_exts[pos].off + g_exts[pos].size == *end_io) {
		*end_io = g_exts[pos].off;
		g_nexts--;
	}
}

/* ---- what spill.c asks ---- */

#define SPACE_CHECK_EVERY (64ll << 20)
static PlatRw g_lock;
static uint64_t g_end, g_next_check;
static volatile int64_t g_used;

uint64_t spill_extent_take(uint32_t bytes) {
	plat_rw_exclusive(&g_lock);
	uint64_t off = ext_alloc(bytes, &g_end);
	plat_add64(&g_used, (int64_t)bytes);
	plat_rw_exclusive_done(&g_lock);
	return off;
}

bool spill_extent_give(PlatFile *f, uint64_t off, uint32_t bytes) {
	bool ok = true;
	plat_rw_exclusive(&g_lock);
	uint64_t prev_end = g_end;
	ext_free(off, bytes, &g_end);
	if (plat_add64(&g_used, -(int64_t)bytes) == 0) { /* empty: start the file over */
		g_nexts = 0;
		g_end = g_next_check = 0;
		ok = !f || plat_file_truncate(f, 0);
	} else if (f && g_end + (4ull << 20) <= prev_end) {
		ok = plat_file_truncate(f, g_end);
		if (g_next_check > g_end) g_next_check = g_end;
	}
	plat_rw_exclusive_done(&g_lock);
	return ok;
}

bool spill_extent_check_due(void) {
	plat_rw_exclusive(&g_lock);
	bool due = g_end > g_next_check;
	if (due) g_next_check = g_end + SPACE_CHECK_EVERY;
	plat_rw_exclusive_done(&g_lock);
	return due;
}

int64_t spill_extents_used(void) { return g_used; }
