/* Fixed-budget LRU layer-stack checkpoint cache keyed by (row, shift, vx, vy) (Plan 2.2, Step 6). */
#define PC_MEM_TAG MEM_CACHE
#include "compose_gpu_cp.h"
#include "trace/trace.h"
#include <string.h>

#define CP_HASH_CAP 2048u
#define CP_HASH_MASK (CP_HASH_CAP - 1u)
#define CP_NONE 0xFFFFFFFFu

typedef struct {
	uint64_t key;
	uint64_t fp;
	uint64_t last_use;
	uint32_t buf, slot;
	uint8_t row, step, used, valid;
} CpEntry;

struct GpuCpCache {
	uint64_t clock;
	uint32_t count;
	CpEntry entries[GPU_CP_MAX_ENTRIES];
	uint32_t htab[CP_HASH_CAP];
};

static inline uint64_t cp_key(int row, int shift, int vx, int vy) {
	return (((uint64_t)(uint32_t)row) << 48) | (((uint64_t)(uint32_t)shift) << 40) |
	       (((uint64_t)(uint32_t)vy) << 20) | (uint64_t)(uint32_t)vx;
}

static inline uint32_t cp_hash(uint64_t k) {
	k ^= k >> 33;
	k *= 0xff51afd7ed558ccdULL;
	k ^= k >> 33;
	return (uint32_t)k & CP_HASH_MASK;
}

static void cp_rehash(GpuCpCache *cc) {
	for (uint32_t i = 0; i < CP_HASH_CAP; i++) cc->htab[i] = CP_NONE;
	for (uint32_t i = 0; i < GPU_CP_MAX_ENTRIES; i++) {
		if (!cc->entries[i].used) continue;
		uint32_t h = cp_hash(cc->entries[i].key);
		while (cc->htab[h] != CP_NONE) h = (h + 1u) & CP_HASH_MASK;
		cc->htab[h] = i;
	}
}

static uint32_t cp_find(const GpuCpCache *cc, uint64_t key) {
	if (!cc) return CP_NONE;
	uint32_t h = cp_hash(key);
	for (uint32_t k = 0; k < CP_HASH_CAP; k++) {
		uint32_t i = cc->htab[(h + k) & CP_HASH_MASK];
		if (i == CP_NONE) return CP_NONE;
		if (cc->entries[i].used && cc->entries[i].key == key) return i;
	}
	return CP_NONE;
}

GpuCpCache *gpu_cp_create(void) {
	GpuCpCache *cc = (GpuCpCache *)pc_calloc(1, sizeof(GpuCpCache), MEM_CACHE);
	for (uint32_t i = 0; i < CP_HASH_CAP; i++) cc->htab[i] = CP_NONE;
	return cc;
}

void gpu_cp_clear(GpuCpCache *cc, PlatGpuRes *res, bool keep_hot, int hot_from_row) {
	if (!cc) return;
	for (uint32_t i = 0; i < GPU_CP_MAX_ENTRIES; i++) {
		CpEntry *e = &cc->entries[i];
		if (!e->used) continue;
		if (keep_hot && (int)e->row >= hot_from_row) continue;
		if (res) plat_gpu_res_free_slot(res, e->buf, e->slot);
		e->used = 0;
		e->valid = 0;
		cc->count--;
	}
	cp_rehash(cc);
}

void gpu_cp_destroy(GpuCpCache *cc, PlatGpuRes *res) {
	if (!cc) return;
	gpu_cp_clear(cc, res, false, 0);
	pc_free(cc);
}

bool gpu_cp_lookup(GpuCpCache *cc, int row, int shift, int vx, int vy,
                   uint64_t fp, uint8_t step, uint32_t *out_buf, uint32_t *out_slot) {
	if (!cc || row < 0 || shift < 0 || vx < 0 || vy < 0) return false;
	uint32_t idx = cp_find(cc, cp_key(row, shift, vx, vy));
	if (idx == CP_NONE) { PC_COUNT(C_CP_MISS, 1); return false; }
	CpEntry *e = &cc->entries[idx];
	if (!e->valid || e->step > step || e->fp != fp) { PC_COUNT(C_CP_MISS, 1); return false; }
	e->last_use = ++cc->clock;
	*out_buf = e->buf;
	*out_slot = e->slot;
	PC_COUNT(C_CP_HIT, 1);
	return true;
}

bool gpu_cp_acquire(GpuCpCache *cc, PlatGpuRes *res, int row, int shift, int vx, int vy,
                    uint32_t *out_buf, uint32_t *out_slot, GpuCpAllocFn alloc_fn, void *alloc_ctx) {
	if (!cc || !alloc_fn || row < 0 || shift < 0 || vx < 0 || vy < 0) return false;
	uint64_t key = cp_key(row, shift, vx, vy);
	uint32_t idx = cp_find(cc, key);
	if (idx != CP_NONE) {
		cc->entries[idx].last_use = ++cc->clock;
		*out_buf = cc->entries[idx].buf;
		*out_slot = cc->entries[idx].slot;
		return true;
	}
	uint32_t dst = CP_NONE;
	if (cc->count < GPU_CP_MAX_ENTRIES) {
		for (uint32_t i = 0; i < GPU_CP_MAX_ENTRIES; i++) {
			if (!cc->entries[i].used) { dst = i; break; }
		}
	} else {
		uint64_t oldest = UINT64_MAX;
		for (uint32_t i = 0; i < GPU_CP_MAX_ENTRIES; i++) {
			if (cc->entries[i].last_use < oldest) { oldest = cc->entries[i].last_use; dst = i; }
		}
	}
	if (dst == CP_NONE) return false;
	uint32_t buf = 0, slot = 0;
	if (cc->entries[dst].used) {
		/* Reuse the evicted entry's GPU pool slot directly! */
		buf = cc->entries[dst].buf;
		slot = cc->entries[dst].slot;
		cc->entries[dst].used = 0;
		cc->count--;
		PC_COUNT(C_CP_EVICT, 1);
		cp_rehash(cc);
		(void)res;
	} else {
		if (!alloc_fn(alloc_ctx, &buf, &slot)) return false;
	}
	cc->entries[dst] = (CpEntry){ key, 0, ++cc->clock, buf, slot, (uint8_t)row, 0xFF, 1, 0 };
	cc->count++;
	uint32_t h = cp_hash(key);
	while (cc->htab[h] != CP_NONE) h = (h + 1u) & CP_HASH_MASK;
	cc->htab[h] = dst;
	*out_buf = buf;
	*out_slot = slot;
	return true;
}

void gpu_cp_commit(GpuCpCache *cc, int row, int shift, int vx, int vy, uint64_t fp, uint8_t step) {
	if (!cc || row < 0 || shift < 0 || vx < 0 || vy < 0) return;
	uint32_t idx = cp_find(cc, cp_key(row, shift, vx, vy));
	if (idx == CP_NONE) return;
	cc->entries[idx].fp = fp;
	cc->entries[idx].step = step;
	cc->entries[idx].valid = 1;
	cc->entries[idx].last_use = ++cc->clock;
}

uint32_t gpu_cp_count(const GpuCpCache *cc) {
	return cc ? cc->count : 0u;
}
