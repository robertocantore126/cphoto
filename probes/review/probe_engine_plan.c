/* Review probe for perf/engine-plan (2026-12-15).
 * 1) P4.1 frozen-group GPU path over several tiles: compare GPU vs CPU per tile.
 * 2) X1 hot table: a query between doc_layer_mut and the field write. */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "compose.h"
#include "job.h"
#include "trace/trace.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static void fill_rect(Surface *s, int x0, int y0, int x1, int y1, const float *c) {
	for (int y = y0; y < y1; y++) for (int x = x0; x < x1; x++) surface_write_pixel(s, x, y, c);
}

static int frozen_group_probe(void) {
	PlatGpu *g = plat_gpu_create();
	if (!g) { printf("frozen: no GPU\n"); return 0; }
	CompGpu *cg = compose_gpu_create(g);
	const int W = 768, H = 256;
	Document *d = doc_new(W, H, MODE_RGB, SAMPLE_U8, NULL, "froz3");
	Layer grp; layer_init(&grp, d, "G"); grp.kind = LAYER_GROUP; grp.blend = BLEND_NORMAL; grp.opacity = 0.8f;
	int gi = doc_insert_layer(d, 1, &grp); uint64_t gid = d->layers[gi]->id;
	float red[4] = { 1, 0, 0, 1 }, grn[4] = { 0, 1, 0, 1 }, blu[4] = { 0, 0, 1, 1 };
	Layer c1; layer_init(&c1, d, "C1"); c1.parent_id = gid;
	fill_rect(&c1.pixels, 20, 20, 236, 236, red);      /* tile 0 */
	fill_rect(&c1.pixels, 256, 0, 512, 256, grn);      /* tile 1 */
	fill_rect(&c1.pixels, 600, 40, 700, 200, blu);     /* tile 2 */
	doc_insert_layer(d, 2, &c1);
	Layer c2; layer_init(&c2, d, "C2"); c2.parent_id = gid;
	fill_rect(&c2.pixels, 100, 100, 700, 140, blu);
	doc_insert_layer(d, 3, &c2);

	CompCache cc = { 0 }; cache_init(&cc, W, H);
	cache_update(&cc, d);
	uint8_t *tmp = xmalloc(256 * 256 * 4);
	for (int tx = 0; tx < 3; tx++) {
		uint64_t st = 0;
		bool ok = gpu_frozen_group_unpack(&cc.tree, gid, tx, 0, &st, tmp);
		printf("frozen: tile %d unpack=%d stamp=%llu\n", tx, ok, (unsigned long long)st);
	}
	xfree(tmp);
	uint32_t tiles[3] = { 0, 1, 2 };
	bool ok = compose_gpu_sync_view(cg, &cc, d, tiles, 3, 1);
	uint8_t *gpu_px = xmalloc((size_t)W * H * 4);
	float *cpu_f = xmalloc((size_t)W * H * 4 * sizeof(float));
	ok = ok && compose_gpu_read_rect(cg, d, rect_make(0, 0, W, H), gpu_px, W);
	compose_region(d, rect_make(0, 0, W, H), cpu_f);
	int bad = 0;
	for (int tx = 0; tx < 3; tx++) {
		int maxd = 0; long nbad = 0;
		for (int y = 0; y < H; y++) for (int x = tx * 256; x < tx * 256 + 256; x++) for (int c = 0; c < 4; c++) {
			size_t i = ((size_t)y * W + x) * 4 + c;
			int cv = (int)(fminf(fmaxf(cpu_f[i], 0.0f), 1.0f) * 255.0f + 0.5f);
			int df = abs((int)gpu_px[i] - cv);
			if (df > maxd) maxd = df;
			if (df > 2) nbad++;
		}
		printf("frozen: sync ok=%d tile %d max diff %d, %ld values > 2/255\n", ok, tx, maxd, nbad);
		if (maxd > 2) bad = 1;
	}
	xfree(gpu_px); xfree(cpu_f);
	cache_free(&cc); doc_free(d); compose_gpu_destroy(cg); plat_gpu_destroy(g);
	return bad;
}

static int hot_window_probe(void) {
	Document *d = doc_new(64, 64, MODE_RGB, SAMPLE_U8, NULL, "hotwin");
	Layer g1; layer_init(&g1, d, "G1"); g1.kind = LAYER_GROUP;
	int gi = doc_insert_layer(d, 1, &g1); uint64_t gid = d->layers[gi]->id;
	Layer c1; layer_init(&c1, d, "C1"); c1.parent_id = gid;
	int ci = doc_insert_layer(d, 2, &c1);
	bool v0 = doc_layer_ancestors_visible(d, ci);
	Layer *gm = doc_layer_mut(d, gi);
	bool v1 = doc_layer_ancestors_visible(d, ci); /* a query between mut and write */
	gm->visible = false;
	bool v2 = doc_layer_ancestors_visible(d, ci);
	printf("hot: before %d, between mut and write %d, after hiding the group %d (expected 0)\n", v0, v1, v2);
	doc_free(d);
	return v2 ? 1 : 0;
}

int main(void) {
	trace_init();
	job_init();
	int a = frozen_group_probe();
	int b = hot_window_probe();
	printf("probe_engine_plan: frozen=%s hot=%s\n", a ? "WRONG" : "ok", b ? "STALE" : "ok");
	return a | b;
}
