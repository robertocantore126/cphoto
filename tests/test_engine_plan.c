/* Regression gate for perf/engine-plan (PLAN-ENGINE-PERF-2026-12-15.md):
 * - P0.5: Document.struct_rev bumps on insert/move/remove/reparent
 * - P5.4: adj_look_set_exact(true) produces exact pixels (no 33^3 LUT error)
 * - P6.4: Hash-based TileInterner shares identical uniform tiles and resets cleanly
 * - P6.5: tile_pin_mut_discard overwrites packed tiles without decompress/reload
 * - X5:   Lock-free atomic par_for fast loop executes every item [0..N) exactly once */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "compose.h"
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

int main(void) {
	trace_init();
	if (test_struct_rev() != 0) return 1;
	if (test_look_exact_mode() != 0) return 1;
	if (test_hash_interner() != 0) return 1;
	if (test_pin_mut_discard() != 0) return 1;
	if (test_par_for_atomic_fast() != 0) return 1;
	printf("test_engine_plan: OK\n");
	return 0;
}
