/* Freed tile buffers kept for the next tiles, split from spill.c. */
#define PC_MEM_TAG MEM_TILE
#include "spill.h"
#include "plat.h"
#include <string.h>

static volatile int64_t g_pooled;
int64_t spill_pooled(void) { return g_pooled; }

/* Bounded recycle pool for 64/128/256 KB tile buffers: avoids Windows VirtualAlloc/VirtualFree
 * kernel page faults on high-churn transforms; drained automatically under spill pressure. */
#define TPOOL_MAX 1024 /* per size class, and TPOOL_BYTES in all */
#define TPOOL_BYTES (256LL << 20)
static uint8_t *g_tpool[3][TPOOL_MAX];
static int g_tpool_n[3];
static PlatRw g_tpool_lock;
static inline int tpool_cls(size_t len) { return len == 262144u ? 2 : len == 131072u ? 1 : len == 65536u ? 0 : -1; }
uint8_t *spill_pool_take(size_t len) {
	int c = tpool_cls(len);
	if (c >= 0 && g_tpool_n[c] > 0) {
		plat_rw_exclusive(&g_tpool_lock);
		uint8_t *p = g_tpool_n[c] > 0 ? g_tpool[c][--g_tpool_n[c]] : NULL; if (p) plat_add64(&g_pooled, -(int64_t)len);
		plat_rw_exclusive_done(&g_tpool_lock);
		if (p) return p;
	}
	return pc_alloc(len, MEM_TILE);
}
void spill_pool_give(uint8_t *p, size_t len, bool keep) {
	int c = tpool_cls(len);
	if (c >= 0 && g_tpool_n[c] < TPOOL_MAX && g_pooled + (int64_t)len <= TPOOL_BYTES && keep) {
		plat_rw_exclusive(&g_tpool_lock);
		if (g_tpool_n[c] < TPOOL_MAX && g_pooled + (int64_t)len <= TPOOL_BYTES) { g_tpool[c][g_tpool_n[c]++] = p; plat_add64(&g_pooled, (int64_t)len); plat_rw_exclusive_done(&g_tpool_lock); return; }
		plat_rw_exclusive_done(&g_tpool_lock);
	}
	pc_free(p);
}
void spill_pool_drain(void) {
	if (!g_tpool_n[0] && !g_tpool_n[1] && !g_tpool_n[2]) return;
	uint8_t *tmp[3][TPOOL_MAX]; int n[3];
	plat_rw_exclusive(&g_tpool_lock);
	for (int c = 0; c < 3; c++) { n[c] = g_tpool_n[c]; if (n[c] > 0) memcpy(tmp[c], g_tpool[c], (size_t)n[c] * sizeof(uint8_t *)); g_tpool_n[c] = 0; }
	plat_add64(&g_pooled, -((int64_t)n[0] * 65536 + (int64_t)n[1] * 131072 + (int64_t)n[2] * 262144));
	plat_rw_exclusive_done(&g_tpool_lock);
	for (int c = 0; c < 3; c++) for (int i = 0; i < n[c]; i++) pc_free(tmp[c][i]);
}
