/* The tracer keeps a slow UI zone and its children after the ring has been overwritten many times,
 * attaches its note, and sums gfx.* zones per frame. Writes obj\probe_trace.json. */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "plat.h"
#include "trace/trace.h"
#include <stdio.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

static void busy_ms(int ms) {
	uint64_t t = plat_ticks(), n = plat_tick_freq() * ms / 1000;
	while (plat_ticks() - t < n) {}
}

static void ui_frame(int ngfx) {
	PC_ZONE_BEGIN("ui.frame", CAT_UI);
	for (int i = 0; i < ngfx; i++) {
		PC_ZONE_BEGIN_ID(g, "gfx.text", CAT_UI);
		PC_ZONE_END_ID(g);
	}
	PC_ZONE_END();
	trace_frame_end();
}

int main(void) {
	trace_init();
	trace_set_enabled(true);
	for (int i = 0; i < 10; i++) ui_frame(200);
	{ /* the hitch: a click that takes 60 ms, with two children */
		PC_ZONE_BEGIN("tool.down", CAT_CPU);
		PC_ZONE_NOTE("Move on layer %d of %d", 2048, 4097);
		PC_ZONE_BEGIN_ID(a, "compose.update", CAT_CPU);
		PC_ZONE_NOTE_ID(a, "%d dirty tiles", 256);
		busy_ms(40);
		PC_ZONE_END_ID(a);
		PC_ZONE_BEGIN_ID(b, "history.push", CAT_CPU);
		busy_ms(20);
		PC_ZONE_END_ID(b);
		PC_ZONE_END();
	}
	/* then 3000 normal frames: 30 non-gfx zones each would be 90k events, more than the ring */
	for (int i = 0; i < 3000; i++) {
		PC_ZONE_BEGIN("ui.frame", CAT_UI);
		for (int k = 0; k < 30; k++) { PC_ZONE_BEGIN_ID(p, "ui.panels", CAT_UI); PC_ZONE_END_ID(p); }
		for (int k = 0; k < 200; k++) { PC_ZONE_BEGIN_ID(g, "gfx.text", CAT_UI); PC_ZONE_END_ID(g); }
		PC_ZONE_END();
		trace_frame_end();
	}
	char summary[200];
	bool ok = trace_export_json(L"obj\\probe_trace.json", summary, sizeof summary);
	printf("%s: %s\n", ok ? "written" : "FAILED", summary);
	return 0;
}
