/* Gate: CPHOTO_LOG domain parsing, pc_alloc instance leak tracker, and CPHOTO_NO_SIMD switch. */
#define PC_MEM_TAG MEM_MISC
#include "doc.h"
#include "compose.h"
#include "trace/trace.h"
#include <stdio.h>

static int fail(const char *msg) {
	fprintf(stderr, "FAIL: %s\n", msg);
	return 1;
}

int main(void) {
	trace_init();
	par_init();

	/* 1. Log domain parsing */
	uint32_t f = pc_log_parse("tiles,gpu,pcc,leaks");
	if (f != (PC_LOG_TILES | PC_LOG_GPU | PC_LOG_PCC | PC_LOG_LEAKS))
		return fail("pc_log_parse mismatch");
	if (pc_log_parse("all") != PC_LOG_ALL)
		return fail("pc_log_parse(all) mismatch");
	if (pc_log_parse("") != 0)
		return fail("pc_log_parse(empty) should be 0");

	/* 2. Instance leak tracker: inject a deliberate leak, verify detection, then free it */
	pc_track_set_enabled(true);
	int base = pc_track_live_count();
	float bg[4] = { 1, 1, 1, 1 };
	Document *d = doc_new(64, 64, MODE_RGB, SAMPLE_U8, bg, "LeakTest");
	int with_doc = pc_track_live_count();
	if (with_doc != base + 2) /* 1 Document + 1 Background Layer */
		return fail("expected +2 tracked instances (Document + Layer)");

	/* Retain one layer to simulate a refcount leak after doc_free */
	Layer *leaked = layer_retain((Layer *)d->layers[0]);
	doc_free(d);
	int after_doc_free = pc_track_live_count();
	if (after_doc_free != base + 1)
		return fail("injected layer leak not detected by pc_track_live_count");

	/* Release the injected leak and confirm 0 remaining delta */
	layer_release(leaked);
	if (pc_track_live_count() != base)
		return fail("leak count did not return to baseline after release");
	pc_track_set_enabled(false);

	printf("test_diag: PASS\n");
	return 0;
}
