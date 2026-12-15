/* Which layers keep the GPU compositor on the CPU (route partial / cpu jobs) in a real document.
 * Usage: probe_gpu_fallback.exe <doc.pcc> */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "compose.h"
#include "io.h"
#include "job.h"
#include "trace/trace.h"
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

int main(int argc, char **argv) {
	trace_init(); job_init();
	if (argc < 2) { printf("usage: probe_gpu_fallback doc.pcc\n"); return 2; }
	wchar_t path[600]; mbstowcs(path, argv[1], 600);
	char err[256] = { 0 };
	uint64_t t0 = plat_ticks();
	Document *d = io_open(path, err, sizeof err);
	if (!d) { printf("open failed: %s\n", err); return 1; }
	printf("open %.0f ms, %dx%d, %d layers\n", trace_ticks_ms(plat_ticks() - t0), d->w, d->h, d->nlayers);
	GpuTreeState ts = { 0 };
	compose_gpu_build_tree(&ts, d);
	printf("cpu layers: %d\n", ts.ncpu_layers);
	int hist[16] = { 0 }; int lo = d->nlayers, hi = -1;
	for (int k = 0; k < ts.ncpu_layers; k++) {
		int i = ts.cpu_layers[k]; const Layer *l = d->layers[i];
		bool fx = l->fx && l->fx->on && l->fx_stack && (l->fx_stack->next + l->fx_stack->nover > 0);
		int why = l->knockout ? 1 : !layer_blend_if_is_default(l) ? 2 : (l->blend_interior && fx) ? 3 :
			l->kind == LAYER_ADJUSTMENT ? 4 : (l->kind == LAYER_GROUP && fx) ? 5 : l->kind == LAYER_GROUP ? 6 : 7;
		hist[why]++; if (i < lo) lo = i; if (i > hi) hi = i;
		if (k < 25) printf("  layer %5d kind %d adj %d ko %d bif_def %d interior %d fx %d blend %d parent %llu -> reason %d\n",
			i, l->kind, l->adjust.kind, l->knockout, layer_blend_if_is_default(l), l->blend_interior, fx, l->blend,
			(unsigned long long)l->parent_id, why);
	}
	printf("reasons: ko=%d blendif=%d interior=%d adj(equalize/spatial look)=%d group_fx=%d pass_base=%d other=%d; index range %d..%d\n",
		hist[1], hist[2], hist[3], hist[4], hist[5], hist[6], hist[7], lo, hi);
	int groups = 0, pass = 0, fxl = 0, adj = 0;
	for (int i = 0; i < d->nlayers; i++) {
		const Layer *l = d->layers[i];
		groups += l->kind == LAYER_GROUP; pass += l->kind == LAYER_GROUP && l->blend == BLEND_PASS_THROUGH;
		fxl += l->fx && l->fx->on && l->fx_stack && (l->fx_stack->next + l->fx_stack->nover > 0); adj += l->kind == LAYER_ADJUSTMENT;
	}
	printf("doc: groups %d (pass-through %d), layers with fx %d, adjustments %d\n", groups, pass, fxl, adj);
	compose_gpu_tree_free(&ts);
	doc_free(d);
	return 0;
}
