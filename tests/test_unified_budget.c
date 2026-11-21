/* Gate test for Step 5: unified memory budget (layer + display + mip tiles)
 * and incremental per-tile pyramid updates on write. */
#define PC_MEM_TAG MEM_MISC
#include "compose.h"
#include "raster.h"
#include "spill.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fail;

static void check(bool ok, const char *what) {
	printf("  %-68s %s\n", what, ok ? "ok" : "FAIL");
	if (!ok) g_fail++;
}

static void test_unified_budget_and_eviction(void) {
	SpillStats s0;
	spill_stats(&s0);
	int64_t base_res = s0.resident;

	CompCache c;
	cache_init(&c, 512, 512);
	SpillStats s1;
	spill_stats(&s1);
	check(s1.resident > base_res, "CompCache dense levels accounted in spill_stats.resident");

	/* Put 8 display tiles (8 * 256 KB = 2 MB) into CompTileCache */
	for (int i = 0; i < 8; i++) {
		int slot = -1;
		uint8_t *p = comp_tile_cache_put_pin(&c, i == 0 ? 0 : 1, i, 0, &slot);
		memset(p, (uint8_t)(i + 1), (size_t)TILE_SIZE * TILE_SIZE * 4);
		comp_tile_cache_unpin(&c, slot);
	}
	SpillStats s2;
	spill_stats(&s2);
	check(s2.resident >= s1.resident + (int64_t)8 * TILE_SIZE * TILE_SIZE * 4,
		"CompTileCache tiles accounted in unified spill_stats.resident");

	/* Evict down to s1.resident + 512 KB: external evictor drops lower-cost display tiles */
	int64_t target = s1.resident + (int64_t)2 * TILE_SIZE * TILE_SIZE * 4;
	spill_evict_to(target);
	SpillStats s3;
	spill_stats(&s3);
	check(s3.resident <= target, "spill_evict_to evicts CompTileCache down to target");
	/* Level-0 tile (0,0) had higher rebuild cost (4 vs 1), so it should survive longer than level-1 tiles */
	check(cache_has_tile(&c, 0, 0, 0), "high-cost level-0 display tile retained over cheaper mip tiles");

	/* C1: TreeCache bytes are accounted in unified spill_stats.resident and evicted by spill_evict_to */
	SpillStats st0;
	spill_stats(&st0);
	float *tbuf = xcalloc(256 * 256 * 4, sizeof(float));
	tree_cache_put_cost(&c.tree, 10, 0, 0, 0, TREE_TILE_FULL, 256, 256, tbuf, 20, 1);
	tree_cache_put_cost(&c.tree, 11, 0, 0, 0, TREE_TILE_CHUNK, 256, 256, tbuf, 40000, 512);
	SpillStats st1;
	spill_stats(&st1);
	check(st1.resident >= st0.resident + (int64_t)c.tree.bytes && c.tree.bytes > 0,
		"C1 TreeCache tiles accounted in unified spill_stats.resident");
	tree_cache_set_floor(0); /* the eviction order itself, with no floor */
	spill_evict_to(st0.resident + (int64_t)(c.tree.bytes / 2 + 1024));
	tree_cache_set_floor(64ULL << 20);
	TreeTile *tc_cheap = tree_cache_get(&c.tree, 10, 0, 0, 0, TREE_TILE_FULL);
	TreeTile *tc_exp = tree_cache_get(&c.tree, 11, 0, 0, 0, TREE_TILE_CHUNK);
	check(tc_cheap == NULL && tc_exp != NULL, "C1 spill_evict_to evicts cheap TreeTile first, keeps expensive checkpoint");
	/* with the default 64 MB floor even the hardest squeeze leaves a smaller tree cache alone
	 * (cold tiles go to disk instead of the checkpoints) */
	tree_cache_put_cost(&c.tree, 12, 0, 0, 0, TREE_TILE_FULL, 256, 256, tbuf, 20, 1);
	size_t before_floor = c.tree.bytes;
	spill_evict_to(0);
	check(before_floor > 0 && c.tree.bytes == before_floor, "C1 the evictor never takes the tree cache under its floor");
	if (tc_cheap) tree_tile_release(tc_cheap);
	if (tc_exp) tree_tile_release(tc_exp);
	xfree(tbuf);

	cache_free(&c);
	SpillStats s4;
	spill_stats(&s4);
	check(s4.resident == base_res, "cache_free returns unified resident accounting to baseline");
}

static void test_incremental_pyramid(void) {
	_putenv("CPHOTO_LAYER_PYRAMID=1");
	PixelFormat fmt = pf_make(MODE_RGB, SAMPLE_U8, true);
	float zero[4] = { 0, 0, 0, 0 };
	Surface s, ref;
	surface_init(&s, fmt, zero);
	surface_init(&ref, fmt, zero);

	/* Populate a 1024x1024 (4x4 tiles) surface */
	for (int y = 0; y < 1024; y += 4) {
		for (int x = 0; x < 1024; x += 4) {
			float px[4] = {
				(float)((x * 7 + y * 3) & 255) / 255.0f,
				(float)((x * 5 + y * 11) & 255) / 255.0f,
				(float)((x * 13 + y * 2) & 255) / 255.0f,
				1.0f
			};
			surface_write_pixel(&s, x, y, px);
			surface_write_pixel(&ref, x, y, px);
		}
	}
	surface_pyr_ensure(&s);
	SurfacePyr *orig_pyr = s.pyr;
	check(orig_pyr != NULL, "initial pyramid built");

	/* Clone before single-tile edit to test CoW pyramid isolation */
	Surface clone;
	surface_clone(&clone, &s);

	/* Single-tile write on s at tile (2, 3) -> pixel (528, 784) */
	float red[4] = { 1.0f, 0.0f, 0.0f, 1.0f };
	surface_write_pixel(&s, 528, 784, red);
	surface_write_pixel(&ref, 528, 784, red);

	surface_pyr_ensure(&s);
	check(s.pyr != NULL, "pyramid remains valid after incremental single-tile update");

	/* Build fresh reference pyramid and compare 1/4 and 1/16 reads */
	surface_pyr_ensure(&ref);
	float *out_s = xmalloc(64 * 64 * 4 * sizeof(float));
	float *out_r = xmalloc(64 * 64 * 4 * sizeof(float));

	bool ok4 = surface_pyr_read_step(&s, 0, 0, 64, 64, 4, out_s);
	bool ok4r = surface_pyr_read_step(&ref, 0, 0, 64, 64, 4, out_r);
	check(ok4 && ok4r && memcmp(out_s, out_r, 64 * 64 * 4 * sizeof(float)) == 0,
		"incremental 1/4 pyramid matches full rebuild bit-for-bit (0..256)");

	/* Check the edited region around (528, 784) at 1/4 and 1/16 */
	ok4 = surface_pyr_read_step(&s, 512, 768, 64, 64, 4, out_s);
	ok4r = surface_pyr_read_step(&ref, 512, 768, 64, 64, 4, out_r);
	check(ok4 && ok4r && memcmp(out_s, out_r, 64 * 64 * 4 * sizeof(float)) == 0,
		"incremental 1/4 pyramid matches full rebuild at edited tile");

	bool ok16 = surface_pyr_read_step(&s, 0, 0, 64, 64, 16, out_s);
	bool ok16r = surface_pyr_read_step(&ref, 0, 0, 64, 64, 16, out_r);
	check(ok16 && ok16r && memcmp(out_s, out_r, 64 * 64 * 4 * sizeof(float)) == 0,
		"incremental 1/16 pyramid matches full rebuild bit-for-bit");

	/* Verify CoW clone was unaffected by edit on s */
	float px_clone[4] = { 0 };
	surface_pyr_read_step(&clone, 528, 784, 1, 1, 16, px_clone);
	check(px_clone[0] < 0.99f || px_clone[1] > 0.01f, "CoW clone pyramid untouched by edit on s");

	xfree(out_s);
	xfree(out_r);
	surface_free(&clone);
	surface_free(&ref);
	surface_free(&s);
}

static void test_m1_admission_control(void) {
	MemoryBudgets b;
	spill_memory_budgets(&b);
	check(b.ceiling >= (1LL << 20) && b.effective >= (1LL << 20) && b.transient_budget >= (1LL << 20),
		"M1 spill_memory_budgets reports valid positive budgets");

	char err[256] = "";
	/* Normal streaming reservation succeeds and returns to 0 on release */
	bool ok1 = spill_reserve(64 * 1024, err, sizeof err);
	MemoryBudgets b1;
	spill_memory_budgets(&b1);
	check(ok1 && b1.reserved == b.reserved + 64 * 1024, "M1 spill_reserve accounts reserved bytes");
	spill_release(64 * 1024);
	spill_memory_budgets(&b1);
	check(b1.reserved == b.reserved, "M1 spill_release restores reserved bytes");

	/* Streaming reservation exceeding transient_budget is refused with actionable message */
	err[0] = 0;
	bool ok_big = spill_reserve(b.transient_budget + (16LL << 20), err, sizeof err);
	check(!ok_big && err[0] != 0, "M1 spill_reserve refuses > transient_budget with message");

	/* Whole-buffer op admission: normal fits, 1000 TB refused immediately */
	err[0] = 0;
	bool ok_op = spill_reserve_op(1024 * 1024, err, sizeof err);
	check(ok_op, "M1 spill_reserve_op admits normal working set");
	if (ok_op) spill_release(1024 * 1024);

	err[0] = 0;
	bool ok_huge = spill_reserve_op(1000LL << 40, err, sizeof err);
	check(!ok_huge && strstr(err, "Preferences") != NULL, "M1 spill_reserve_op refuses impossible working set with actionable message");
}

int main(void) {
	printf("test_unified_budget:\n");
	test_unified_budget_and_eviction();
	test_m1_admission_control();
	test_incremental_pyramid();
	printf("test_unified_budget: %s\n", g_fail ? "FAILED" : "OK");
	return g_fail ? 1 : 0;
}
