/* Gate for Step 1 (per-layer CoW history):
 * 1. At 4096 layers (with FX), push (layer.new, hide) and undo/redo stay under 5 ms.
 * 2. Unchanged layers share the exact same const Layer* pointer across history states;
 *    mutating one layer clones only that layer (refs == 1), leaving the other 4095 shared. */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "plat.h"
#include "trace/trace.h"
#include <stdio.h>
#include <stdlib.h>

static int g_fail;

static void check(bool ok, const char *what) {
	printf("  %-68s %s\n", what, ok ? "ok" : "FAIL");
	if (!ok) g_fail++;
}

static double ms_since(uint64_t t0) {
	return (double)(plat_ticks() - t0) * 1000.0 / (double)plat_tick_freq();
}

static int cmp_dbl(const void *a, const void *b) {
	double x = *(const double *)a, y = *(const double *)b;
	return (x > y) - (x < y);
}

static double p95_of(double *v, int n) {
	qsort(v, (size_t)n, sizeof(double), cmp_dbl);
	int idx = (int)(0.95 * (n - 1));
	return v[idx];
}

int main(void) {
	par_init(); trace_init();
	printf("test_history_cow: 4096-layer CoW history\n");

	Session s;
	session_init(&s, (Services){ 0 });
	session_new_document(&s, 256, 256, 0, "cow-4096");
	Document *d = s.doc;

	/* Populate 4095 more layers (total 4096) with FX on every 16th layer. */
	for (int i = 1; i < 4096; i++) {
		Layer l;
		layer_init(&l, d, "L");
		if ((i & 15) == 0) {
			Fx *fx = layer_fx_mut(&l);
			fx->on = true;
			fx->n = 1;
			fx->e[0].kind = FX_DROP_SHADOW;
			fx->e[0].enabled = true;
			fx->e[0].opacity = 0.5f;
		}
		doc_insert_layer(d, d->nlayers, &l);
	}
	d->active = d->nlayers - 1;
	/* Replace initial history state with the 4096-layer document. */
	doc_free_fields(&s.hist[0].doc);
	doc_clone_into(&s.hist[0].doc, d);
	check(d->nlayers == 4096, "fixture has 4096 layers");

	/* CoW layer-list sharing check */
	int shared_before = 0;
	for (int i = 0; i < d->nlayers; i++)
		if (d->layers[i] == s.hist[0].doc.layers[i]) shared_before++;
	printf("  (shared_before=%d, llist.shared=%d)\n", shared_before, d->llist && d->llist == s.hist[0].doc.llist && d->llist->refs >= 2);
	check(shared_before == 4096 && d->llist && d->llist == s.hist[0].doc.llist && d->llist->refs >= 2,
		"all 4096 Layer* pointers and the layer list shared with hist[0]");

	layer_set_visible(&s, 100, false);
	int shared_after = 0;
	for (int i = 0; i < d->nlayers; i++)
		if (d->layers[i] == s.hist[0].doc.layers[i]) shared_after++;
	check(shared_after == 4095 && d->layers[100] != s.hist[0].doc.layers[100] && d->layers[100]->refs == 1 && d->llist != s.hist[0].doc.llist,
		"hiding layer 100 detached the list and cloned only layer 100 (4095 still shared)");

	/* Timing at 4096 layers (5 repetitions) */
	double t_new[5], t_hide[5], t_undo[5], t_redo[5];
	for (int r = 0; r < 5; r++) {
		uint64_t t0 = plat_ticks();
		cmd_run(&s, "layer.new");
		t_new[r] = ms_since(t0);

		t0 = plat_ticks();
		layer_set_visible(&s, 200 + r, false);
		t_hide[r] = ms_since(t0);

		t0 = plat_ticks();
		cmd_run(&s, "edit.undo");
		t_undo[r] = ms_since(t0);

		t0 = plat_ticks();
		cmd_run(&s, "edit.redo");
		t_redo[r] = ms_since(t0);

		cmd_run(&s, "edit.undo");
		cmd_run(&s, "edit.undo");
	}
	double p95_new = p95_of(t_new, 5), p95_hide = p95_of(t_hide, 5);
	double p95_undo = p95_of(t_undo, 5), p95_redo = p95_of(t_redo, 5);
	printf("  4096 layers p95: layer.new=%.3f ms  hide=%.3f ms  undo=%.3f ms  redo=%.3f ms\n",
		p95_new, p95_hide, p95_undo, p95_redo);
	check(p95_new < 5.0, "layer.new (push) p95 < 5.0 ms at 4096 layers");
	check(p95_hide < 5.0, "hide (CoW + push) p95 < 5.0 ms at 4096 layers");
	check(p95_undo < 5.0, "edit.undo p95 < 5.0 ms at 4096 layers");
	check(p95_redo < 5.0, "edit.redo p95 < 5.0 ms at 4096 layers");

	session_close_document(&s);
	printf("test_history_cow: %s\n", g_fail ? "FAILED" : "OK");
	return g_fail ? 1 : 0;
}
