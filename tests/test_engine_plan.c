/* Regression gate for perf/engine-plan (PLAN-ENGINE-PERF-2026-12-15.md):
 * - P0.5: Document.struct_rev bumps on insert/move/remove/reparent
 * - P5.4: adj_look_set_exact(true) produces exact pixels (no 33^3 LUT error)
 * - P6.4: Hash-based TileInterner shares identical uniform tiles and resets cleanly
 * - P6.5: tile_pin_mut_discard overwrites packed tiles without decompress/reload
 * - X5:   Lock-free atomic par_for fast loop executes every item [0..N) exactly once */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "compose.h"
#include "compose_graph.h"
#include "adjust.h"
#include "job.h"
#include "spill.h"
#include "lz4.h"
#include "trace/trace.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static int fail(const char *msg) {
	fprintf(stderr, "FAIL: %s\n", msg);
	return 1;
}

static int test_struct_rev(void) {
	Document *d = doc_new(64, 64, MODE_RGB, SAMPLE_U8, NULL, "rev");
	uint64_t r0 = d->struct_rev;
	Layer l; layer_init(&l, d, "L1");
	int i1 = doc_insert_layer(d, 1, &l);
	if (d->struct_rev == r0) { doc_free(d); return fail("struct_rev did not bump on insert"); }
	uint64_t r1 = d->struct_rev;
	doc_move_layer(d, i1, 0);
	if (d->struct_rev == r1) { doc_free(d); return fail("struct_rev did not bump on move"); }
	uint64_t r2 = d->struct_rev;
	doc_layer_mut(d, 0);
	if (d->struct_rev == r2) { doc_free(d); return fail("struct_rev did not bump on mut"); }
	uint64_t r3 = d->struct_rev;
	doc_remove_layer(d, 0);
	if (d->struct_rev == r3) { doc_free(d); return fail("struct_rev did not bump on remove"); }
	doc_free(d);
	return 0;
}

static int test_look_exact_mode(void) {
	Adjust a = { 0 };
	a.kind = ADJ_PHOTO_LOOK;
	adj_look_init_defaults(&a);
	a.look_contrast = 45.0f;
	a.look_saturation = 35.0f;
	a.look_mixer[0][0] = 60.0f; /* steep colour mixer shift */
	a.look_mixer[2][1] = -50.0f;

	const int N = 4096;
	float *buf = xmalloc((size_t)N * 4 * sizeof(float));
	float *ref = xmalloc((size_t)N * 4 * sizeof(float));
	for (int i = 0; i < N; i++) {
		buf[i * 4 + 0] = (float)(i & 63) / 63.0f;
		buf[i * 4 + 1] = (float)((i >> 6) & 63) / 63.0f;
		buf[i * 4 + 2] = (float)((i * 17) & 63) / 63.0f;
		buf[i * 4 + 3] = 1.0f;
	}
	memcpy(ref, buf, (size_t)N * 4 * sizeof(float));

	adj_look_set_exact(true);
	adj_look_buf(buf, N, &a, 1.0f, NULL);
	adj_look_set_exact(false);
	for (int i = 0; i < N; i++) adj_look_buf(ref + i * 4, 1, &a, 1.0f, NULL);

	float worst = 0.0f;
	for (int i = 0; i < N * 4; i++) {
		float e = fabsf(buf[i] - ref[i]);
		if (e > worst) worst = e;
	}
	xfree(buf); xfree(ref);
	if (worst > 1e-4f) return fail("adj_look_set_exact(true) diverged from exact 1-px evaluation");
	return 0;
}

static int test_hash_interner(void) {
	float def[4] = { 0, 0, 0, 0 };
	Surface s;
	surface_init(&s, pf_make(MODE_RGB, SAMPLE_U8, true), def);
	TileInterner in = { 0 };
	Tile *first[INTERN_MAX];
	for (int i = 0; i < INTERN_MAX; i++) {
		uint8_t px[4] = { (uint8_t)(i * 3), (uint8_t)(i * 7), (uint8_t)(255 - i), 255 };
		first[i] = interner_tile(&in, &s, px);
	}
	for (int i = 0; i < INTERN_MAX; i++) {
		uint8_t px[4] = { (uint8_t)(i * 3), (uint8_t)(i * 7), (uint8_t)(255 - i), 255 };
		Tile *again = interner_tile(&in, &s, px);
		bool same = (again == first[i]);
		tile_release(again);
		tile_release(first[i]);
		if (!same) { interner_free(&in); surface_free(&s); return fail("hash interner failed to share uniform tile"); }
	}
	interner_free(&in);
	if (in.n != 0) { surface_free(&s); return fail("interner_free did not reset count"); }
	surface_free(&s);
	return 0;
}

static int test_pin_mut_discard(void) {
	size_t len = (size_t)TILE_SIZE * TILE_SIZE * 4u;
	uint8_t *raw = xcalloc(len, 1);
	uint8_t *comp = xmalloc(lz4_bound(len));
	size_t clen = lz4_compress(raw, len, comp);
	Tile *t = tile_new_packed(len, comp, (uint32_t)clen);
	xfree(raw); xfree(comp);

	uint64_t seq0 = t->seq;
	uint8_t *p = tile_pin_mut_discard(t);
	if (!p || t->packed != NULL || t->seq == seq0) {
		tile_unpin_mut(t); tile_release(t);
		return fail("tile_pin_mut_discard did not allocate fresh data");
	}
	memset(p, 0x5A, len);
	tile_unpin_mut(t);

	const uint8_t *rd = tile_pin(t);
	bool ok = (rd[0] == 0x5A && rd[len - 1] == 0x5A);
	tile_unpin(t);
	tile_release(t);
	return ok ? 0 : fail("tile_pin_mut_discard bytes mismatch");
}

typedef struct { volatile long counts[1024]; } ParCheck;
static void par_check_fn(void *ctx, int i) {
	ParCheck *pc = (ParCheck *)ctx;
	plat_inc(&pc->counts[i]);
}

static int test_par_for_atomic_fast(void) {
	ParCheck pc;
	memset(&pc, 0, sizeof pc);
	par_for(1024, par_check_fn, &pc);
	for (int i = 0; i < 1024; i++) {
		if (pc.counts[i] != 1) return fail("par_for item did not execute exactly once");
	}
	return 0;
}

static int test_gpu_group_fx(void) {
	PlatGpu *g = plat_gpu_create();
	if (!g) return 0; /* headless without GPU */
	CompGpu *cg = compose_gpu_create(g);
	if (!cg) { plat_gpu_destroy(g); return 0; }
	Session s;
	session_init(&s, (Services){ 0 });
	session_set_document(&s, doc_new(128, 128, MODE_RGB, SAMPLE_U8, NULL, "gpugfx"), "gpugfx");
	Document *d = s.doc;
	Layer g_l; layer_init(&g_l, d, "G"); g_l.kind = LAYER_GROUP; g_l.blend = BLEND_PASS_THROUGH;
	int gi = doc_insert_above_active(d, &g_l);
	uint64_t gid = d->layers[gi]->id;
	Layer c; layer_init(&c, d, "C"); c.parent_id = gid;
	float red[4] = { 1, 0, 0, 1 };
	for (int y = 32; y < 64; y++) for (int x = 32; x < 64; x++) surface_write_pixel(&c.pixels, x, y, red);
	doc_insert_above_active(d, &c);
	Fx fx = { 0 }; fx.on = true; fx.n = 1;
	fx.e[0].kind = FX_DROP_SHADOW; fx.e[0].enabled = true; fx.e[0].blend = BLEND_NORMAL;
	fx.e[0].opacity = 0.8f; fx.e[0].angle = 135.0f; fx.e[0].distance = 12.0f; fx.e[0].size = 4.0f;
	layer_fx_set(&s, gi, &fx, true);

	uint32_t tile0 = 0;
	bool ok = compose_gpu_sync(cg, d, &tile0, 1);
	uint8_t *gpu_px = xmalloc(128 * 128 * 4);
	float *cpu_f = xmalloc(128 * 128 * 4 * sizeof(float));
	ok = ok && compose_gpu_read_rect(cg, d, rect_make(0, 0, 128, 128), gpu_px, 128);
	compose_region(d, rect_make(0, 0, 128, 128), cpu_f);
	int max_diff = 0;
	for (int i = 0; i < 128 * 128 * 4 && ok; i++) {
		int cv = (int)(fclamp(cpu_f[i], 0.0f, 1.0f) * 255.0f + 0.5f);
		int df = abs((int)gpu_px[i] - cv);
		if (df > max_diff) max_diff = df;
	}
	xfree(gpu_px); xfree(cpu_f);
	session_close_document(&s); compose_gpu_destroy(cg); plat_gpu_destroy(g);
	if (!ok || max_diff > 2) return fail("GPU group drop shadow diverged from CPU");
	return 0;
}

static int test_gpu_color_blend_if(void) {
	PlatGpu *g = plat_gpu_create();
	if (!g) return 0;
	CompGpu *cg = compose_gpu_create(g);
	if (!cg) { plat_gpu_destroy(g); return 0; }
	Document *d = doc_new(128, 128, MODE_RGB, SAMPLE_U8, NULL, "gpubif");
	Layer *bg = doc_layer_mut(d, 0);
	Layer fl; layer_init(&fl, d, "FG");
	for (int y = 0; y < 128; y++) for (int x = 0; x < 128; x++) {
		float bc[4] = { (float)(x * 2) / 255.0f, 80.0f / 255.0f, (float)(y * 2) / 255.0f, 1.0f };
		float fc[4] = { (float)(y * 2) / 255.0f, (float)(x * 2) / 255.0f, 200.0f / 255.0f, 1.0f };
		surface_write_pixel(&bg->pixels, x, y, bc);
		surface_write_pixel(&fl.pixels, x, y, fc);
	}
	fl.ox = 13; fl.oy = 7; /* shifted + multi-channel colour blend-if */
	fl.blend_if[1][0] = 40; fl.blend_if[1][1] = 100; /* Red this black ramp */
	fl.blend_if[3][6] = 140; fl.blend_if[3][7] = 220; /* Blue under white ramp */
	doc_insert_layer(d, 1, &fl);
	GpuTreeState ts = { 0 }; compose_gpu_build_tree(&ts, d);
	int ncpu = ts.ncpu_layers; compose_gpu_tree_free(&ts);
	if (ncpu != 0) { doc_free(d); compose_gpu_destroy(cg); plat_gpu_destroy(g); return fail("colour blend-if should stay on GPU"); }
	uint32_t tile0 = 0;
	bool ok = compose_gpu_sync(cg, d, &tile0, 1);
	uint8_t *gpu_px = xmalloc(128 * 128 * 4);
	float *cpu_f = xmalloc(128 * 128 * 4 * sizeof(float));
	ok = ok && compose_gpu_read_rect(cg, d, rect_make(0, 0, 128, 128), gpu_px, 128);
	compose_region(d, rect_make(0, 0, 128, 128), cpu_f);
	int max_diff = 0;
	for (int i = 0; i < 128 * 128 * 4 && ok; i++) {
		int cv = (int)(fclamp(cpu_f[i], 0.0f, 1.0f) * 255.0f + 0.5f);
		int df = abs((int)gpu_px[i] - cv);
		if (df > max_diff) max_diff = df;
	}
	xfree(gpu_px); xfree(cpu_f);
	doc_free(d); compose_gpu_destroy(cg); plat_gpu_destroy(g);
	if (!ok || max_diff > 2) return fail("GPU colour blend-if diverged from CPU");
	return 0;
}

static int test_gpu_mask_cache(void) {
	Document *d = doc_new(512, 512, MODE_RGB, SAMPLE_U8, NULL, "mcache");
	Layer fl; layer_init(&fl, d, "Spot");
	float red[4] = { 1, 0, 0, 1 };
	surface_write_pixel(&fl.pixels, 0, 0, red);
	int li = doc_insert_layer(d, 1, &fl);
	GpuTreeState ts = { 0 }; compose_gpu_build_tree(&ts, d);
	uint32_t dirty[4] = { 0, 1, 2, 3 };
	compose_gpu_build_masks(&ts, d, dirty, 4, 2, 2, 0);
	if (ts.layer_mask[li] != 1ULL || ts.lbox[li].mask_fp == 0ULL) { compose_gpu_tree_free(&ts); doc_free(d); return fail("mask cache not populated"); }
	compose_gpu_build_masks(&ts, d, dirty, 4, 2, 2, 0);
	if (ts.layer_mask[li] != 1ULL) { compose_gpu_tree_free(&ts); doc_free(d); return fail("mask cache hit mismatch"); }
	Layer *l = doc_layer_mut(d, li);
	l->ox = 256; l->gen++;
	compose_gpu_build_masks(&ts, d, dirty, 4, 2, 2, 0);
	uint64_t moved_m = ts.layer_mask[li];
	compose_gpu_tree_free(&ts); doc_free(d);
	if (moved_m != 2ULL) return fail("mask cache did not invalidate on layer move");
	return 0;
}

static int test_spill_shuffle_roundtrip(void) {
	if (!spill_configure(L"obj", 64LL << 20)) return fail("spill_configure failed");
	size_t len = (size_t)TILE_SIZE * TILE_SIZE * 4;
	Tile *t = tile_new(len);
	uint8_t *w = tile_pin_mut(t);
	for (size_t i = 0; i < 65536; i++) {
		w[i * 4 + 0] = (uint8_t)(i & 255);
		w[i * 4 + 1] = (uint8_t)((i >> 8) & 255);
		w[i * 4 + 2] = (uint8_t)((i * 3) & 255);
		w[i * 4 + 3] = 255;
	}
	tile_unpin_mut(t);
	tile_mark_cold(t);
	spill_evict_to(0); /* pack in RAM with X7 shuffle */
	if (t->packed_fmt != 1) { tile_release(t); return fail("X7 shuffle did not activate on RGBA8 tile"); }
	tile_mark_cold(t);
	spill_evict_to(0); /* spill packed shuffled tile to disk */
	const uint8_t *r = tile_pin(t);
	for (size_t i = 0; i < 65536; i++) {
		if (r[i * 4 + 0] != (uint8_t)(i & 255) || r[i * 4 + 1] != (uint8_t)((i >> 8) & 255) ||
			r[i * 4 + 2] != (uint8_t)((i * 3) & 255) || r[i * 4 + 3] != 255) {
			tile_unpin(t); tile_release(t); return fail("X7 shuffled spill reload corrupted pixel");
		}
	}
	tile_unpin(t);
	tile_release(t);
	spill_set_budget(0);
	return 0;
}

static int test_hot_layer_table(void) {
	if (sizeof(HotLayer) != 64) return fail("HotLayer must be 64 bytes");
	Document *d = doc_new(64, 64, MODE_RGB, SAMPLE_U8, NULL, "hot");
	if (doc_has_groups(d)) { doc_free(d); return fail("doc_has_groups should be false initially"); }
	Layer g1; layer_init(&g1, d, "G1"); g1.kind = LAYER_GROUP;
	int gi = doc_insert_layer(d, 1, &g1);
	uint64_t gid = d->layers[gi]->id;
	Layer c1; layer_init(&c1, d, "C1"); c1.parent_id = gid;
	int ci = doc_insert_layer(d, 2, &c1);
	if (!doc_has_groups(d)) { doc_free(d); return fail("doc_has_groups should be true"); }
	if (doc_layer_depth(d, ci) != 1 || !doc_is_descendant(d, ci, gid) || !doc_layer_ancestors_visible(d, ci)) {
		doc_free(d); return fail("hot table initial group query failed");
	}
	doc_layer_mut(d, gi)->visible = false;
	if (doc_layer_ancestors_visible(d, ci)) { doc_free(d); return fail("hot table did not invalidate on group hide"); }
	doc_free(d);
	return 0;
}

static int test_gpu_plan_cache(void) {
	GpuPlanCache *pc = gpu_plan_cache_create();
	GpuResEntry in[2] = { { GPU_OP_RASTER, 1, 2, 0, 1.0f, 0, 0, 0, 0, { 0 } }, { GPU_OP_FILL_SOLID, 0xFF00FF00u, 0, 0, 0.5f, 8u, 0, 0, 0, { 0 } } };
	const GpuResEntry *out = NULL; int n = 0;
	if (gpu_plan_cache_get(pc, 7u, 12345ULL, &out, &n)) { gpu_plan_cache_destroy(pc); return fail("plan cache should miss initially"); }
	gpu_plan_cache_put(pc, 7u, 12345ULL, in, 2);
	if (!gpu_plan_cache_get(pc, 7u, 12345ULL, &out, &n) || n != 2 || out[1].buf != 0xFF00FF00u) {
		gpu_plan_cache_destroy(pc); return fail("plan cache hit mismatch");
	}
	gpu_plan_cache_clear(pc);
	if (gpu_plan_cache_get(pc, 7u, 12345ULL, &out, &n)) { gpu_plan_cache_destroy(pc); return fail("plan cache did not clear"); }
	gpu_plan_cache_destroy(pc);
	return 0;
}

static int test_gpu_ko_and_pass_base(void) {
	PlatGpu *g = plat_gpu_create();
	if (!g) return 0;
	CompGpu *cg = compose_gpu_create(g);
	if (!cg) { plat_gpu_destroy(g); return 0; }
	/* 1) Shallow knockout inside isolated group (non-background layer 0) */
	Document *d = doc_new(128, 128, MODE_RGB, SAMPLE_U8, NULL, "gpuko");
	doc_layer_mut(d, 0)->is_background = false;
	float blue[4] = { 0, 0, 1, 1 }, green[4] = { 0, 1, 0, 1 }, red[4] = { 1, 0, 0, 1 }, yel[4] = { 1, 1, 0, 1 };
	for (int y = 0; y < 128; y++) for (int x = 0; x < 128; x++) surface_write_pixel(&doc_layer_mut(d, 0)->pixels, x, y, blue);
	Layer grp; layer_init(&grp, d, "IsoG"); grp.kind = LAYER_GROUP; grp.blend = BLEND_NORMAL;
	int gi = doc_insert_layer(d, 1, &grp); uint64_t gid = d->layers[gi]->id;
	Layer c1; layer_init(&c1, d, "C1"); c1.parent_id = gid;
	for (int y = 16; y < 112; y++) for (int x = 16; x < 112; x++) surface_write_pixel(&c1.pixels, x, y, green);
	doc_insert_layer(d, 2, &c1);
	Layer ko; layer_init(&ko, d, "KO"); ko.parent_id = gid; ko.knockout = 1; ko.fill_opacity = 0.0f; ko.opacity = 0.75f;
	for (int y = 40; y < 88; y++) for (int x = 40; x < 88; x++) surface_write_pixel(&ko.pixels, x, y, red);
	doc_insert_layer(d, 3, &ko);
	/* 2) Pass-through group with a clipped layer above it */
	Layer pt; layer_init(&pt, d, "PT"); pt.kind = LAYER_GROUP; pt.blend = BLEND_PASS_THROUGH;
	int pi = doc_insert_layer(d, 4, &pt); uint64_t pid = d->layers[pi]->id;
	Layer pc; layer_init(&pc, d, "PC"); pc.parent_id = pid;
	for (int y = 20; y < 60; y++) for (int x = 20; x < 60; x++) surface_write_pixel(&pc.pixels, x, y, red);
	doc_insert_layer(d, 5, &pc);
	Layer cl; layer_init(&cl, d, "Clip"); cl.clipped = true;
	for (int y = 0; y < 128; y++) for (int x = 0; x < 128; x++) surface_write_pixel(&cl.pixels, x, y, yel);
	doc_insert_layer(d, 6, &cl);

	GpuTreeState ts = { 0 }; compose_gpu_build_tree(&ts, d);
	int ncpu = ts.ncpu_layers; compose_gpu_tree_free(&ts);
	if (ncpu != 0) { doc_free(d); compose_gpu_destroy(cg); plat_gpu_destroy(g); return fail("KO + pass-base should stay on GPU"); }
	uint32_t tile0 = 0;
	bool ok = compose_gpu_sync(cg, d, &tile0, 1);
	uint8_t *gpu_px = xmalloc(128 * 128 * 4);
	float *cpu_f = xmalloc(128 * 128 * 4 * sizeof(float));
	ok = ok && compose_gpu_read_rect(cg, d, rect_make(0, 0, 128, 128), gpu_px, 128);
	compose_region(d, rect_make(0, 0, 128, 128), cpu_f);
	int max_diff = 0;
	for (int i = 0; i < 128 * 128 * 4 && ok; i++) {
		int cv = (int)(fclamp(cpu_f[i], 0.0f, 1.0f) * 255.0f + 0.5f);
		int df = abs((int)gpu_px[i] - cv);
		if (df > max_diff) max_diff = df;
	}
	xfree(gpu_px); xfree(cpu_f);
	doc_free(d); compose_gpu_destroy(cg); plat_gpu_destroy(g);
	if (!ok || max_diff > 2) return fail("GPU knockout / pass-through-base diverged from CPU");
	return 0;
}

static int test_gpu_frozen_group(void) {
	PlatGpu *g = plat_gpu_create();
	if (!g) return 0;
	CompGpu *cg = compose_gpu_create(g);
	if (!cg) { plat_gpu_destroy(g); return 0; }
	Document *d = doc_new(256, 256, MODE_RGB, SAMPLE_U8, NULL, "gpufroz");
	Layer grp; layer_init(&grp, d, "IsoG"); grp.kind = LAYER_GROUP; grp.blend = BLEND_NORMAL; grp.opacity = 0.7f;
	int gi = doc_insert_layer(d, 1, &grp); uint64_t gid = d->layers[gi]->id;
	Layer c1; layer_init(&c1, d, "C1"); c1.parent_id = gid;
	float red[4] = { 1, 0.2f, 0.1f, 0.8f }, grn[4] = { 0.1f, 0.9f, 0.2f, 0.6f };
	for (int y = 32; y < 160; y++) for (int x = 32; x < 160; x++) surface_write_pixel(&c1.pixels, x, y, red);
	doc_insert_layer(d, 2, &c1);
	Layer c2; layer_init(&c2, d, "C2"); c2.parent_id = gid;
	for (int y = 96; y < 224; y++) for (int x = 96; x < 224; x++) surface_write_pixel(&c2.pixels, x, y, grn);
	doc_insert_layer(d, 3, &c2);
	CompCache cc = { 0 }; cache_init(&cc, 256, 256);
	/* Populate TreeCache via CPU compose of tile 0 */
	cache_update(&cc, d);
	uint32_t tile0 = 0;
	bool ok = compose_gpu_sync_view(cg, &cc, d, &tile0, 1, 1);
	uint8_t *gpu_px = xmalloc(256 * 256 * 4);
	float *cpu_f = xmalloc(256 * 256 * 4 * sizeof(float));
	ok = ok && compose_gpu_read_rect(cg, d, rect_make(0, 0, 256, 256), gpu_px, 256);
	compose_region(d, rect_make(0, 0, 256, 256), cpu_f);
	int max_diff = 0;
	for (int i = 0; i < 256 * 256 * 4 && ok; i++) {
		int cv = (int)(fclamp(cpu_f[i], 0.0f, 1.0f) * 255.0f + 0.5f);
		int df = abs((int)gpu_px[i] - cv);
		if (df > max_diff) max_diff = df;
	}
	xfree(gpu_px); xfree(cpu_f);
	cache_free(&cc); doc_free(d); compose_gpu_destroy(cg); plat_gpu_destroy(g);
	if (!ok || max_diff > 2) return fail("GPU frozen group diverged from CPU");
	return 0;
}

static int test_cell_maps_and_cull(void) {
	Surface s; surface_init(&s, (PixelFormat){ MODE_RGB, SAMPLE_U8, true }, NULL);
	/* Paint only cell (0,0) opaque [0..32)x[0..32), and cell (7,7) semi-transparent [224..256) */
	float opq[4] = { 1, 0, 0, 1 }, semi[4] = { 0, 1, 0, 0.5f };
	for (int y = 0; y < 32; y++) for (int x = 0; x < 32; x++) surface_write_pixel(&s, x, y, opq);
	surface_write_pixel(&s, 230, 230, semi);
	Tile *t = surface_tile_get(&s, 0, 0);
	TileMeta m; tile_meta_get(&s, t, &m);
	surface_free(&s);
	uint64_t exp_nz = (1ULL << 0) | (1ULL << 63);
	uint64_t exp_op = (1ULL << 0);
	if (m.cell_nonempty != exp_nz || m.cell_opaque != exp_op) return fail("X2 32x32 cell map mismatch");
	return 0;
}

static int test_worker_arena_and_large(void) {
	size_t m0 = job_arena_mark();
	void *a = job_arena_alloc(1024);
	void *b = job_arena_alloc(2048);
	if (!a || !b || ((uintptr_t)a & 15u) != 0 || ((uintptr_t)b & 15u) != 0 || b == a)
		return fail("P6.1 worker arena allocation/alignment failed");
	memset(a, 0x5A, 1024); memset(b, 0xA5, 2048);
	job_arena_reset(m0);
	void *c = job_arena_alloc(1024);
	if (c != a) return fail("P6.1 worker arena reset did not rewind");
	job_arena_reset(m0);
	void *lp = plat_alloc_large(65536);
	if (!lp) return fail("X11 plat_alloc_large returned NULL");
	memset(lp, 1, 65536);
	return 0;
}

static int test_work_budget_gate(void) {
	/* X12: count-based work ceiling on a 40-layer document editing 1 layer */
	Document *d = doc_new(512, 512, MODE_RGB, SAMPLE_U8, NULL, "x12");
	float col[4] = { 0.4f, 0.5f, 0.6f, 1.0f };
	for (int i = 1; i < 40; i++) {
		Layer l; layer_init(&l, d, "L");
		surface_write_pixel(&l.pixels, (i * 7) & 255, (i * 11) & 255, col);
		doc_insert_layer(d, i, &l);
	}
	CompCache cc = { 0 }; cache_init(&cc, 512, 512);
	cache_update(&cc, d);
	/* Edit only the top layer in tile (0,0); narrowed update should touch at most 1 tile */
	trace_set_enabled(true);
	int64_t t0 = trace_counter_total(C_TILES_COMPOSED);
	Layer *top = doc_layer_mut(d, 39);
	float red[4] = { 1, 0, 0, 1 };
	surface_write_pixel(&top->pixels, 10, 10, red);
	cache_invalidate(&cc, rect_make(0, 0, 16, 16));
	cache_update(&cc, d);
	trace_frame_end();
	int64_t composed = trace_counter_total(C_TILES_COMPOSED) - t0;
	trace_set_enabled(false);
	cache_free(&cc); doc_free(d);
	if (composed > 1) return fail("X12 single-tile edit composed > 1 tile");
	return 0;
}

static volatile long g_dl_done;
static void dl_worker(void *ctx, int i) { (void)ctx; (void)i; plat_inc(&g_dl_done); }

static int test_render_graph_and_prewarm(void) {
	Document *d = doc_new(256, 256, MODE_RGB, SAMPLE_U8, NULL, "rg");
	Layer grp; layer_init(&grp, d, "G"); grp.kind = LAYER_GROUP; grp.blend = BLEND_NORMAL;
	int gi = doc_insert_layer(d, 1, &grp); uint64_t gid = d->layers[gi]->id;
	Layer c1; layer_init(&c1, d, "C1"); c1.parent_id = gid;
	float red[4] = { 1, 0, 0, 1 }, blu[4] = { 0, 0, 1, 1 };
	for (int y = 0; y < 128; y++) for (int x = 0; x < 128; x++) surface_write_pixel(&c1.pixels, x, y, red);
	int ci = doc_insert_layer(d, 2, &c1);
	Layer eq; layer_init(&eq, d, "Eq"); eq.kind = LAYER_ADJUSTMENT; eq.adjust.kind = ADJ_EQUALIZE;
	int ei = doc_insert_layer(d, 3, &eq);

	RenderGraph rg; rg_init(&rg);
	TreeCache tc; tree_cache_init(&tc, 8ULL << 20);
	rg_sync(&rg, d);
	if (rg_layer_backend(&rg, ci) != RG_BACKEND_GPU || rg_layer_backend(&rg, ei) != RG_BACKEND_CPU) {
		tree_cache_free(&tc); rg_free(&rg); doc_free(d); return fail("X3 per-node backend selection wrong");
	}
	int warmed = rg_prewarm_view(&rg, &tc, d, rect_make(0, 0, 256, 256), 0, 50.0);
	if (warmed < 1) { tree_cache_free(&tc); rg_free(&rg); doc_free(d); return fail("X9 rg_prewarm_view warmed 0 tiles"); }
	float *out = xmalloc(256 * 256 * 4 * sizeof(float));
	if (!rg_eval_tile(&rg, &tc, d, 0, 0, 0, out)) { xfree(out); tree_cache_free(&tc); rg_free(&rg); doc_free(d); return fail("X3 expected cache hit after prewarm"); }
	/* Cone invalidation on leaf inside group: touches leaf + group + display = 3 nodes */
	int cone = rg_invalidate_layer(&rg, &tc, d, ci, rect_make(0, 0, 256, 256));
	if (cone != 3) { xfree(out); tree_cache_free(&tc); rg_free(&rg); doc_free(d); return fail("X3 cone invalidation count != 3"); }
	surface_write_pixel(&doc_layer_mut(d, ci)->pixels, 0, 0, blu);
	if (rg_eval_tile(&rg, &tc, d, 0, 0, 0, out)) { xfree(out); tree_cache_free(&tc); rg_free(&rg); doc_free(d); return fail("X3 should miss after cone inval"); }
	xfree(out); tree_cache_free(&tc); rg_free(&rg); doc_free(d);
	return 0;
}

static int test_deadline_scheduler(void) {
	job_init();
	g_dl_done = 0;
	JobDesc jd = { JOB_PRIO_REFINE, 16, dl_worker, NULL, NULL, 0, NULL, 0 };
	JobHandle h = job_submit_deadline(&jd, 500.0);
	job_wait(h);
	if (g_dl_done != 16) return fail("X4 deadline job did not complete all 16 items");
	if (!job_deadline_expired(1ULL)) return fail("X4 past deadline should be expired");
	return 0;
}

static int test_gpu_tiled_and_next_probe(void) {
	PlatGpuNextCaps caps = { 0 };
	plat_gpu_probe_next(&caps);
	PlatGpu *g = plat_gpu_create();
	if (!g) return 0;
	int tier = plat_gpu_tiled_tier(g);
	if (tier >= 1) {
		PlatGpuSparse *sp = plat_gpu_sparse_create(g, 8192, 8192, 16);
		if (!sp) { plat_gpu_destroy(g); return fail("X8.1 sparse tiled texture create failed on Tier>=1 GPU"); }
		bool ok = plat_gpu_sparse_map(sp, 0, 0, 0) && plat_gpu_sparse_map(sp, 63, 63, 1) && plat_gpu_sparse_map(sp, 0, 0, -1);
		plat_gpu_sparse_destroy(sp);
		if (!ok) { plat_gpu_destroy(g); return fail("X8.1 UpdateTileMappings failed"); }
	}
	plat_gpu_destroy(g);
	return 0;
}

static int test_gpu_brush_accumulator(void) {
	PlatGpu *g = plat_gpu_create();
	if (!g) return 0;
	PlatGpuBrush *b = plat_gpu_brush_create(g, 128, 128);
	if (!b) { plat_gpu_destroy(g); return fail("X10 plat_gpu_brush_create failed"); }
	bool ok = plat_gpu_brush_dab(b, 64.0f, 64.0f, 30.0f, 0.5f, 0.6f) &&
		plat_gpu_brush_dab(b, 74.0f, 64.0f, 30.0f, 0.5f, 0.6f);
	float *gpu_cov = xmalloc(128 * 128 * sizeof(float));
	ok = ok && plat_gpu_brush_read(b, gpu_cov);
	plat_gpu_brush_destroy(b);
	plat_gpu_destroy(g);
	if (!ok) { xfree(gpu_cov); return fail("X10 GPU brush dab/read failed"); }
	/* Verify against CPU reference */
	float max_err = 0.0f;
	float cxs[2] = { 64.0f, 74.0f };
	for (int y = 0; y < 128; y++) for (int x = 0; x < 128; x++) {
		float acc = 0.0f;
		for (int k = 0; k < 2; k++) {
			float dx = (float)x + 0.5f - cxs[k], dy = (float)y + 0.5f - 64.0f;
			float d = sqrtf(dx * dx + dy * dy) / 30.0f;
			if (d >= 1.0f) continue;
			float a = (d <= 0.5f) ? 1.0f : 1.0f - ((d - 0.5f) / 0.5f) * ((d - 0.5f) / 0.5f) * (3.0f - 2.0f * ((d - 0.5f) / 0.5f));
			float c = fclamp(a * 0.6f, 0.0f, 1.0f);
			acc = acc + c * (1.0f - acc);
		}
		float err = fabsf(gpu_cov[y * 128 + x] - acc);
		if (err > max_err) max_err = err;
	}
	xfree(gpu_cov);
	if (max_err > 1e-3f) return fail("X10 GPU brush coverage diverged from CPU reference");
	return 0;
}

int main(void) {
	trace_init();
	if (test_struct_rev() != 0) return 1;
	if (test_look_exact_mode() != 0) return 1;
	if (test_hash_interner() != 0) return 1;
	if (test_pin_mut_discard() != 0) return 1;
	if (test_par_for_atomic_fast() != 0) return 1;
	if (test_gpu_group_fx() != 0) return 1;
	if (test_gpu_color_blend_if() != 0) return 1;
	if (test_gpu_mask_cache() != 0) return 1;
	if (test_spill_shuffle_roundtrip() != 0) return 1;
	if (test_hot_layer_table() != 0) return 1;
	if (test_gpu_plan_cache() != 0) return 1;
	if (test_gpu_ko_and_pass_base() != 0) return 1;
	if (test_gpu_frozen_group() != 0) return 1;
	if (test_cell_maps_and_cull() != 0) return 1;
	if (test_worker_arena_and_large() != 0) return 1;
	if (test_work_budget_gate() != 0) return 1;
	if (test_render_graph_and_prewarm() != 0) return 1;
	if (test_deadline_scheduler() != 0) return 1;
	if (test_gpu_tiled_and_next_probe() != 0) return 1;
	if (test_gpu_brush_accumulator() != 0) return 1;
	printf("test_engine_plan: OK\n");
	return 0;
}
