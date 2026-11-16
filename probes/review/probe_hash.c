/* After backward-shift deletion, are the tiles still in the cache found? With pure LRU, the last
 * 512 distinct keys put must all be present and an older evicted one must be absent. */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "trace/trace.h"
#include <stdio.h>

static void key_of(int i, int *L, int *tx, int *ty) {
	uint32_t h = (uint32_t)i * 2654435761u;
	*L = (int)(h >> 29);          /* 0..7: mixes levels so keys collide in odd patterns */
	*tx = (int)((h >> 8) & 2047) + (i & 1) * 4096;
	*ty = i;                      /* makes every key distinct */
}

int main(void) {
	par_init(); trace_init();
	CompCache c;
	cache_init(&c, 2000, 2000);
	long bad_hit = 0, bad_miss = 0, checks = 0;
	for (int i = 0; i < 1000000; i++) {
		int L, tx, ty;
		key_of(i, &L, &tx, &ty);
		uint8_t *p = comp_tile_cache_put(&c, L, tx, ty);
		p[0] = (uint8_t)i;
		if (i % 997 != 0 || i < 600) continue;
		for (int k = i - 511; k <= i; k++) {
			key_of(k, &L, &tx, &ty);
			const uint8_t *q = cache_tile_ptr(&c, L, tx, ty);
			if (!q || q[0] != (uint8_t)k) bad_miss++;
			checks++;
		}
		for (int k = i - 600; k < i - 512; k++) {
			key_of(k, &L, &tx, &ty);
			if (cache_tile_ptr(&c, L, tx, ty)) bad_hit++;
		}
	}
	printf("checked %ld present keys: %ld missing or wrong; evicted keys found: %ld\n", checks, bad_miss, bad_hit);
	cache_free(&c);
	return bad_miss || bad_hit;
}
