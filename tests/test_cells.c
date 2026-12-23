/* Gate: a tile nobody reads and at most three quarters used keeps only its used 32 x 32 cells, and gives back exactly its pixels. */
#define PC_MEM_TAG MEM_MISC
#include "raster.h"
#include "spill.h"
#include "job.h"
#include "trace/trace.h"
#include <stdio.h>
#include <string.h>

static int g_bad;
static void check(bool ok, const char *what) { if (!ok) { g_bad++; fprintf(stderr, "FAIL: %s\n", what); } }

static uint32_t g_r = 12345;
static uint32_t rnd(void) { g_r ^= g_r << 13; g_r ^= g_r >> 17; g_r ^= g_r << 5; return g_r; }

/* len bytes: fill everywhere, noise in the first `used` cells of a scattered order, one odd pixel in the last of them */
static void paint(uint8_t *px, size_t bpp, int used, const uint8_t *fill) {
	for (size_t i = 0; i < (size_t)TILE_SIZE * TILE_SIZE; i++) memcpy(px + i * bpp, fill, bpp);
	for (int k = 0; k < used; k++) {
		int c = k * 37 % 64, x0 = c % 8 * 32, y0 = c / 8 * 32;
		if (k == used - 1) { px[((size_t)(y0 + 31) * TILE_SIZE + x0 + 31) * bpp + bpp - 1] ^= 1; continue; }
		for (int y = y0; y < y0 + 32; y++) for (size_t b = 0; b < 32 * bpp; b++) px[((size_t)y * TILE_SIZE + x0) * bpp + b] = (uint8_t)rnd();
	}
}

static void forms(void) {
	static const size_t BPP[] = { 1, 2, 4, 8, 16 };
	static uint8_t a[TILE_SIZE * TILE_SIZE * 16], b[sizeof a], packed[sizeof a];
	const uint8_t fill[16] = { 9, 8, 7, 6, 5, 4, 3, 2, 1, 200, 201, 202, 203, 204, 205, 206 };
	for (int f = 0; f < 5; f++)
		for (int used = 0; used <= 60; used += used < 50 ? 1 : 5) {
			size_t len = BPP[f] * TILE_SIZE * TILE_SIZE;
			paint(a, BPP[f], used, fill);
			size_t n = cells_pack(a, len, packed);
			char what[96];
			snprintf(what, sizeof what, "%zu bytes a pixel, %d cells used: %zu bytes", BPP[f], used, n);
			if (used > 48) { check(n == 0, what); continue; }
			memset(b, 0xEE, len);
			check(n > 0 && n <= cells_most(len) && cells_unpack(packed, n, b, len) && memcmp(a, b, len) == 0, what);
			check(!cells_unpack(packed, n - 1, b, len) && !cells_unpack(packed, 8, b, len), "a packed tile that was cut short is refused");
		}
	paint(a, 4, 5, fill); /* the check itself: another pixel is noticed */
	size_t n = cells_pack(a, 262144, packed);
	packed[n - 1] ^= 1;
	check(cells_unpack(packed, n, b, 262144) && memcmp(a, b, 262144) != 0, "a changed cell shows (the comparison can fail)");
}

static void tiles(void) {
	enum { N = 56, LEN = TILE_SIZE * TILE_SIZE * 4 };
	const uint8_t fill[4] = { 0, 0, 0, 0 };
	Tile *t[N];
	uint8_t *want = xmalloc((size_t)N * LEN);
	for (int i = 0; i < N; i++) {
		paint(want + (size_t)i * LEN, 4, i, fill);
		t[i] = tile_new(LEN);
		memcpy(tile_pin_mut(t[i]), want + (size_t)i * LEN, LEN);
		tile_unpin_mut(t[i]);
	}
	SpillStats s0, s1, s2;
	spill_stats(&s0);
	const uint8_t *held = tile_pin(t[3]);
	spill_thin_round(); /* the first round only notes when each was read */
	spill_stats(&s1);
	check(s1.thinned == s0.thinned, "a tile just made is left alone");
	spill_thin_round();
	spill_stats(&s1);
	check(s1.thinned - s0.thinned == 48, "the 49 idle tiles that are three quarters used or less, but the one held");
	spill_pool_drain();
	spill_stats(&s1);
	check(s0.resident - s1.resident > 5 * 1048576, "and memory was given back");
	check(held[0] == want[3u * LEN], "a pinned tile stays where it is");
	tile_unpin(t[3]);
	for (int i = 0; i < N; i++) {
		bool pinned = false;
		const uint8_t *p = i & 1 ? tile_pin(t[i]) : tile_peek_ro(t[i], &pinned);
		check(memcmp(p, want + (size_t)i * LEN, LEN) == 0, "a tile's pixels after it was thinned");
		if (i & 1 || pinned) tile_unpin(t[i]);
	}
	tile_pin_mut(t[1])[5] = 77; tile_unpin_mut(t[1]);
	spill_thin_round(); spill_thin_round();
	const uint8_t *p = tile_pin(t[1]);
	check(p[5] == 77, "written, thinned and read again");
	tile_unpin(t[1]);
	spill_thin_round(); spill_thin_round();
	spill_stats(&s2);
	for (int i = 0; i < N; i++) tile_release(t[i]);
	spill_stats(&s2);
	check(s2.live == s0.live - N && s2.packed_bytes == 0, "nothing is left behind");
	xfree(want);
}

int main(void) {
	trace_init(); par_init();
	forms();
	tiles();
	if (g_bad) return 1;
	printf("test_cells: PASS\n");
	return 0;
}
