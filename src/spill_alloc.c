/* Coalescing scratch extent allocator (L0): keeps free extents sorted by file offset and merges
 * neighbouring free ranges on release. Caller holds g_alloc_lock. */
#define PC_MEM_TAG MEM_SCRATCH
#include "spill.h"
#include <string.h>

typedef struct { uint64_t off, size; } FreeExt;
static FreeExt *g_exts;
static int g_nexts, g_capexts;

void spill_ext_reset(void) {
	g_nexts = 0;
}

uint64_t spill_ext_alloc(uint64_t bytes, uint64_t *end_io) {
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

void spill_ext_free(uint64_t off, uint64_t bytes, uint64_t *end_io) {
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
