/* Probe (not a gate): what the Layers panel cost per frame before gui_thumbs.c, on a real PSD/PSB.
 * Times one "frame" of the old uncached thumbnails (one surface_read_rgba per thumbnail pixel, for
 * the rows a panel shows) and the old row-visibility walk (a linear id lookup per parent, per layer),
 * and counts the scratch reloads those reads cause.
 *   probe_thumbs.exe [--budget-mb N] [--rows N] [--px N] file.psd */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "psd.h"
#include "spill.h"
#include "plat.h"
#include "trace/trace.h"
#include <stdio.h>
#include <stdlib.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h> /* CommandLineToArgvW: without its prototype C truncates the pointer to int */

static double ms_since(uint64_t t0) { return (double)(plat_ticks() - t0) * 1000.0 / (double)plat_tick_freq(); }

static volatile float g_sink;

/* The old draw_thumb loop, minus the frame buffer write. */
static void old_thumb(const Document *d, const Layer *l, int side) {
	double sc = fmin((double)side / d->w, (double)side / d->h);
	int tw = imax(1, (int)(d->w * sc)), th = imax(1, (int)(d->h * sc));
	float acc = 0;
	for (int y = 0; y < th; y++)
		for (int x = 0; x < tw; x++) {
			float px[4];
			surface_read_rgba(&l->pixels, imin((int)((x + 0.5) / sc), d->w - 1), imin((int)((y + 0.5) / sc), d->h - 1), px);
			acc += px[3];
		}
	g_sink = acc;
}

/* The old layer_row_visible, for every layer, as the panel ran it three times a frame. */
static int old_visibility(const Document *d) {
	int shown = 0;
	for (int i = 0; i < d->nlayers; i++) {
		bool v = true;
		uint64_t pid = d->layers[i].parent_id;
		for (int guard = 0; pid != 0 && guard < 32; guard++) {
			int g = doc_find_layer_by_id(d, pid);
			if (g < 0) break;
			if (!d->layers[g].expanded) { v = false; break; }
			pid = d->layers[g].parent_id;
		}
		shown += v;
	}
	return shown;
}

int main(void) {
	int argc = 0;
	wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
	int64_t budget = 0;
	int rows = 15, side = 32;
	const wchar_t *path = NULL;
	for (int i = 1; i < argc; i++) {
		if (!wcscmp(argv[i], L"--budget-mb") && i + 1 < argc) budget = _wtoi64(argv[++i]) << 20;
		else if (!wcscmp(argv[i], L"--rows") && i + 1 < argc) rows = _wtoi(argv[++i]);
		else if (!wcscmp(argv[i], L"--px") && i + 1 < argc) side = _wtoi(argv[++i]);
		else path = argv[i];
	}
	if (!path) { printf("usage: probe_thumbs.exe [--budget-mb N] [--rows N] [--px N] file.psd\n"); return 2; }
	setvbuf(stdout, NULL, _IONBF, 0);
	printf("start\n");
	trace_init();
	printf("trace\n");
	par_init();
	printf("par\n");
	if (budget > 0) { CreateDirectoryW(L"E:\\cphoto-scratch", NULL); spill_configure(L"E:\\cphoto-scratch", budget); }
	printf("init ok\n");
	char err[256] = "";
	uint64_t t0 = plat_ticks();
	PsdFile *p = psd_open(path, err, sizeof err);
	if (!p) { printf("open: %s\n", err); return 1; }
	printf("opened\n");
	PsdReport rep;
	Document *d = psd_to_document(p, "probe", &rep, err, sizeof err);
	if (!d) { printf("import: %s\n", err); return 1; }
	printf("%d x %d, %d layers, loaded in %.0f ms, budget %lld MB, %d rows of %d px\n",
		d->w, d->h, d->nlayers, ms_since(t0), (long long)(budget >> 20), rows, side);

	/* the panel shows the top rows: take the topmost raster layers */
	int pick[256], np = 0;
	for (int i = d->nlayers - 1; i >= 0 && np < rows && np < 256; i--)
		if (d->layers[i].kind == LAYER_RASTER) pick[np++] = i;

	for (int frame = 0; frame < 5; frame++) {
		SpillStats a0;
		spill_stats(&a0);
		uint64_t t = plat_ticks();
		for (int k = 0; k < np; k++) old_thumb(d, &d->layers[pick[k]], side);
		double thumbs = ms_since(t);
		SpillStats a1;
		spill_stats(&a1);
		t = plat_ticks();
		int shown = 0;
		for (int pass = 0; pass < 3; pass++) shown = old_visibility(d);
		double vis = ms_since(t);
		printf("  frame %d: thumbnails %.2f ms (%lld reloads), visibility x3 %.2f ms (%d rows shown)\n",
			frame, thumbs, (long long)(a1.reloads - a0.reloads), vis, shown);
	}
	psd_close(p);
	return 0;
}
