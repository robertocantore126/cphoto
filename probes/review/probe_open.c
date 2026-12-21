/* Review probe: open a document with io_open and print what came in (arg: path). */
#define PC_MEM_TAG MEM_MISC
#include "doc.h"
#include "io.h"
#include "adjust.h"
#include "plat.h"
#include "trace/trace.h"
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

int wmain(int argc, wchar_t **argv) {
	if (argc < 2) return 2;
	par_init();
	trace_init();
	io_init();
	char err[256] = { 0 };
	Document *d = io_open(argv[1], err, sizeof err);
	if (!d) { printf("open FAILED: %s\n", err); return 1; }
	printf("opened %dx%d, %d layers\n", d->w, d->h, d->nlayers);
	for (int i = 0; i < d->nlayers; i++) {
		const Layer *l = d->layers[i];
		Rect b = layer_tile_bounds(l);
		int depth = 0; for (uint64_t pid = l->parent_id; pid && depth < 32; depth++) { int pi = doc_find_layer_by_id(d, pid); if (pi < 0) break; pid = d->layers[pi]->parent_id; }
		printf("  %3d k%d d%d vis%d bl%d op%.2f mask%d fx%d stk%d clip%d tiles%d bb %d,%d-%d,%d '%s'\n", i, (int)l->kind, depth, (int)l->visible, (int)l->blend, l->opacity,
			(int)l->has_mask, (int)(l->fx && l->fx->on && l->fx->n > 0), (int)(l->fx_stack != NULL), (int)l->clipped, l->pixels.count, b.x0, b.y0, b.x1, b.y1, l->name);
	}
	for (int i = 0; i < d->nlayers; i++) {
		const Layer *l = d->layers[i];
		if (l->kind != LAYER_ADJUSTMENT || l->adjust.kind != ADJ_PHOTO_LOOK) continue;
		Adjust e; adj_look_effective(&l->adjust, &e);
		printf("look %d vis%d int %.2f spatial %d: vig %.3f grain %.3f sharp %.3f nr %.3f/%.3f/%d optca %d lens %d dist %.3f ovig %.3f ca %.3f/%.3f lb %d/%.3f\n", i, (int)l->visible,
			l->adjust.look_intensity, (int)adj_look_has_spatial(&l->adjust), e.look_vig_amount, e.look_grain_amount, e.look_sharp_amt, e.look_nr_lum, e.look_nr_color, (int)e.look_nr_outliers,
			(int)e.look_opt_ca, (int)e.look_opt_lens, e.look_opt_dist, e.look_opt_vig, e.look_ca_red, e.look_ca_blue, (int)e.look_lb_enabled, e.look_lb_amount);
	}
	doc_free(d);
	return 0;
}
