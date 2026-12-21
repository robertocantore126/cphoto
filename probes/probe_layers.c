/* Probe (not a gate): how cphoto behaves as a document grows to many large layers, the baseline
 * for the large-document engine work. Adds pixel layers of w x h, each filled through the real
 * Gradient tool with dither (content that varies in every tile, docs/RULES.md 3.3), and records per step
 * the time of the edit and of the composite catch-up, the process private bytes and the bytes the
 * allocator holds per category. Stops at max layers or at the private-memory limit, so it never
 * pushes the PC into paging (15.8 GB machine). Then: one undo, a full recompose, a .pcc save to
 * E: and its reopen.
 *   probe_layers.exe [w h max_layers limit_mb out.pcc budget_mb]
 * budget_mb > 0 turns the scratch disk on (E:\cphoto-scratch) with that tile budget. */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "spill.h"
#include "io.h"
#include "plat.h"
#include "trace/trace.h"
#include <stdio.h>
#include <stdlib.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

static Session g_s;

static double ms_since(uint64_t t0) { return (double)(plat_ticks() - t0) * 1000.0 / (double)plat_tick_freq(); }

static void mem_line(const char *what, double ms) {
	PlatMemory pm;
	plat_process_memory(&pm);
	MemStats tile, doc, cache;
	pc_mem_stats(MEM_TILE, &tile);
	pc_mem_stats(MEM_DOC, &doc);
	pc_mem_stats(MEM_CACHE, &cache);
	SpillStats ss;
	spill_stats(&ss);
	trace_frame_end(); /* rolls the counters into their totals */
	printf("%-26s %8.1f ms  private %6.0f MB  tiles %6.0f MB (resident %6.0f, scratch %6.0f)  cache %5.0f MB  covered %lld\n", what, ms,
		pm.private_bytes / 1048576.0, tile.live / 1048576.0, ss.resident / 1048576.0, ss.scratch_used / 1048576.0,
		cache.live / 1048576.0, (long long)trace_counter_total(C_LAYERS_COVERED));
	(void)doc; /* kept for the header line's categories; the document structures stay small */
	fflush(stdout);
}

static uint64_t private_mb(void) {
	PlatMemory pm;
	plat_process_memory(&pm);
	return pm.private_bytes >> 20;
}

int main(int argc, char **argv) {
	int w = argc > 2 ? atoi(argv[1]) : 4096, h = argc > 2 ? atoi(argv[2]) : 4096;
	int max_layers = argc > 3 ? atoi(argv[3]) : 400;
	uint64_t limit_mb = argc > 4 ? (uint64_t)atoll(argv[4]) : 6000;
	const char *out = argc > 5 ? argv[5] : "E:\\cphoto-stress\\probe_layers.pcc";
	int64_t budget_mb = argc > 6 ? atoll(argv[6]) : 0;
	par_init();
	io_init();
	if (budget_mb > 0) {
		CreateDirectoryW(L"E:\\cphoto-scratch", NULL); /* may exist; spill_configure reports a real failure */
		if (!spill_configure(L"E:\\cphoto-scratch", budget_mb << 20)) { SpillStats ss; spill_stats(&ss); printf("scratch: %s\n", ss.last_error); }
	}
	trace_init();
	trace_set_enabled(true);
	session_init(&g_s, (Services){ 0 });
	session_new_document(&g_s, w, h, 0, "probe-layers");
	while (!rect_is_empty(cache_update(&g_s.cache, g_s.doc))) {}
	printf("probe_layers: %dx%d, up to %d layers, stop above %llu MB private\n", w, h, max_layers, (unsigned long long)limit_mb);
	mem_line("empty document", 0);
	g_s.grad.dither = true;
	int n = 0;
	double edit_sum = 0, comp_sum = 0;
	for (; n < max_layers && private_mb() < limit_mb; n++) {
		uint64_t t0 = plat_ticks();
		cmd_run(&g_s, "layer.new");
		session_set_tool(&g_s, TOOL_GRADIENT);
		g_s.fg[0] = (float)(n % 7) / 7.0f; g_s.fg[1] = (float)(n % 5) / 5.0f; g_s.fg[2] = (float)(n % 3) / 3.0f; g_s.fg[3] = 1;
		double a = n * 0.37;
		tool_down(&g_s, w / 2.0 - cos(a) * w / 2, h / 2.0 - sin(a) * h / 2, 1.0f, 0);
		tool_up(&g_s, w / 2.0 + cos(a) * w / 2, h / 2.0 + sin(a) * h / 2, 0);
		double edit = ms_since(t0);
		uint64_t t1 = plat_ticks();
		cache_update(&g_s.cache, g_s.doc);
		double comp = ms_since(t1);
		edit_sum += edit;
		comp_sum += comp;
		if ((n + 1) % 10 == 0 || n < 3) {
			char what[64];
			snprintf(what, sizeof what, "layer %d (edit %.0f ms)", n + 1, edit);
			mem_line(what, comp);
		}
	}
	printf("added %d layers: edit %.1f ms, composite %.1f ms per layer on average\n", n, edit_sum / imax(n, 1), comp_sum / imax(n, 1));
	uint64_t t = plat_ticks();
	history_undo(&g_s);
	cache_update(&g_s.cache, g_s.doc);
	mem_line("one undo + composite", ms_since(t));
	t = plat_ticks();
	cache_invalidate_all(&g_s.cache);
	cache_update(&g_s.cache, g_s.doc);
	mem_line("full recompose", ms_since(t));
	wchar_t wout[520];
	MultiByteToWideChar(CP_UTF8, 0, out, -1, wout, 520);
	t = plat_ticks();
	bool saved = session_save_path(&g_s, wout);
	mem_line(saved ? "save .pcc" : "save .pcc FAILED", ms_since(t));
	session_close_document(&g_s);
	mem_line("closed", 0);
	t = plat_ticks();
	bool opened = saved && session_open_path(&g_s, wout);
	if (opened) while (!rect_is_empty(cache_update(&g_s.cache, g_s.doc))) {}
	mem_line(opened ? "reopen .pcc + composite" : "reopen FAILED", ms_since(t));
	return 0;
}
