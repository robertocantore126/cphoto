/* Gate: deterministic performance counter ratchet on the 1200-layer mixed fixture (M0 P0.2, rule 5).
 * Asserts counter ceilings (tiles composed, layer-tile visits, pixels blended, refine layers) from
 * tools/perf-counters-baseline.txt. Ceilings are shrink-only; pass --write-baseline to regenerate. */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "io.h"
#include "plat.h"
#include "trace/trace.h"
#include "fixture_large.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static Session g_s;

typedef struct {
	char name[32];
	int64_t tiles, visits, px_blended, refine_layers;
} CounterRow;

#define MAX_CROWS 20
static CounterRow g_rows[MAX_CROWS];
static int g_nrows;

typedef struct { int64_t c[C_COUNT]; } Snap;

static Snap snap_begin(void) {
	trace_frame_end();
	Snap s;
	for (int i = 0; i < C_COUNT; i++) s.c[i] = trace_counter_total((CounterId)i);
	return s;
}

static void snap_end(const char *name, const Snap *b) {
	trace_frame_end();
	CounterRow *r = &g_rows[g_nrows++];
	snprintf(r->name, sizeof r->name, "%s", name);
	r->tiles = trace_counter_total(C_TILES_COMPOSED) - b->c[C_TILES_COMPOSED];
	r->visits = trace_counter_total(C_LAYER_TILE_VISITS) - b->c[C_LAYER_TILE_VISITS];
	r->px_blended = trace_counter_total(C_PIXELS_BLENDED) - b->c[C_PIXELS_BLENDED];
	r->refine_layers = trace_counter_total(C_REFINE_LAYERS) - b->c[C_REFINE_LAYERS];
}

static void settle_sync(Session *s) {
	/* Pin progressive=false and tile_ms=0 so edit_level is deterministic (independent of CPU speed). */
	s->cache.progressive = false;
	s->cache.tile_ms = 0.0f;
	s->cache.preview_level = 0;
	while (!rect_is_empty(cache_update(&s->cache, s->doc))) {}
}

static int find_raster(const Document *d, int target, bool want_group, bool want_clipped) {
	int best = -1, best_d = 1 << 30;
	for (int i = 1; i < d->nlayers; i++) {
		const Layer *l = d->layers[i];
		if (l->kind != LAYER_RASTER || !l->visible || l->locks.pixels || l->locks.all) continue;
		if (want_group && l->parent_id == 0) continue;
		if (!want_group && !want_clipped && l->parent_id != 0) continue;
		if (want_clipped && !l->clipped) continue;
		if (!want_clipped && l->clipped) continue;
		int dist = abs(i - target);
		if (dist < best_d) { best_d = dist; best = i; }
	}
	if (best < 0) {
		for (int i = 1; i < d->nlayers; i++) {
			const Layer *l = d->layers[i];
			if (l->kind == LAYER_RASTER && l->visible && !l->locks.pixels && !l->locks.all) {
				int dist = abs(i - target);
				if (dist < best_d) { best_d = dist; best = i; }
			}
		}
	}
	return best >= 0 ? best : 0;
}

static void meas_stroke(Session *s, const char *name, Tool tool, int layer) {
	s->doc->active = layer;
	session_set_tool(s, tool);
	s->brush.size = 24.0f;
	s->fg[0] = 0.8f; s->fg[1] = 0.3f; s->fg[2] = 0.2f; s->fg[3] = 1.0f;
	Snap b = snap_begin();
	tool_down(s, 180, 300, 1.0f, 0);
	settle_sync(s);
	for (int k = 1; k <= 4; k++) {
		tool_move(s, 180 + k * 20, 300 + k * 10, 1.0f, 0);
		settle_sync(s);
	}
	tool_up(s, 260, 340, 0);
	settle_sync(s);
	snap_end(name, &b);
}

static void meas_move(Session *s, const char *name, int layer) {
	s->doc->active = layer;
	s->move_auto_select = false;
	session_set_tool(s, TOOL_MOVE);
	Snap b = snap_begin();
	tool_down(s, 250, 500, 1.0f, 0);
	settle_sync(s);
	for (int k = 1; k <= 4; k++) {
		tool_move(s, 250 + k * 10, 500 + k * 5, 1.0f, 0);
		settle_sync(s);
	}
	tool_up(s, 290, 520, 0);
	settle_sync(s);
	snap_end(name, &b);
}

static void run_all_scenarios(void) {
	session_init(&g_s, (Services){ .rasterize_text = fix_rasterize_text });
	fixture_build_mixed(&g_s, 512, 1024, 1200, 0x9e3779b9u);
	g_s.cache.progressive = false;
	g_s.cache.tile_ms = 0.0f;
	g_s.cache.preview_level = 0;

	/* 1. First full composite (cold chunks) */
	cache_invalidate_all(&g_s.cache);
	Snap b = snap_begin();
	settle_sync(&g_s);
	snap_end("first_composite", &b);

	int n = g_s.doc->nlayers;
	int l_top = find_raster(g_s.doc, n - 2, false, false);
	int l_mid = find_raster(g_s.doc, n / 2, false, false);
	int l_bot = find_raster(g_s.doc, 2, false, false);
	int l_grp = find_raster(g_s.doc, n / 2, true, false);
	int l_clp = find_raster(g_s.doc, n / 2, false, true);

	meas_stroke(&g_s, "brush_top", TOOL_BRUSH, l_top);
	meas_stroke(&g_s, "brush_mid", TOOL_BRUSH, l_mid);
	meas_stroke(&g_s, "brush_bot", TOOL_BRUSH, l_bot);
	meas_stroke(&g_s, "brush_group", TOOL_BRUSH, l_grp);
	meas_stroke(&g_s, "brush_clipped", TOOL_BRUSH, l_clp);
	/* the counters depend on the dab size: pinned, so a new default eraser does not move them */
	g_s.eraser.size = 20.0f; g_s.eraser.hardness = 1.0f;
	meas_stroke(&g_s, "eraser_top", TOOL_ERASER, l_top);
	meas_move(&g_s, "move_drag", l_mid);

	b = snap_begin();
	layer_set_visible(&g_s, l_mid, false);
	settle_sync(&g_s);
	layer_set_visible(&g_s, l_mid, true);
	settle_sync(&g_s);
	snap_end("hide_show", &b);

	b = snap_begin();
	layer_set_opacity(&g_s, l_mid, 0.5f, false);
	settle_sync(&g_s);
	layer_set_opacity(&g_s, l_mid, 1.0f, true);
	settle_sync(&g_s);
	snap_end("opacity_drag", &b);

	/* H5 keeps a state's display when history leaves it (restore), so the first undo recomposes;
	 * the ratchet measures toggling between two states already visited (A/B comparison), with the
	 * per-edit cost gate off (on this fixture a recompose is cheaper than the copies) */
	cache_hist_set_cost_gate(0);
	cmd_run(&g_s, "edit.undo");
	settle_sync(&g_s);
	cmd_run(&g_s, "edit.redo");
	settle_sync(&g_s);
	b = snap_begin();
	cmd_run(&g_s, "edit.undo");
	settle_sync(&g_s);
	cmd_run(&g_s, "edit.redo");
	settle_sync(&g_s);
	snap_end("undo_redo", &b);
	cache_hist_set_cost_gate(-1);

	/* Deterministic refine scenario: mark 2 tiles pending at level 1 and refine them */
	if (g_s.cache.pending) {
		g_s.cache.pending[0] = 1;
		g_s.cache.pending[1] = 1;
		b = snap_begin();
		cache_refine_all(&g_s.cache, g_s.doc);
		snap_end("refine_2tiles", &b);
	}
	session_close_document(&g_s);

	/* 16-bit scenario */
	Session s16;
	session_init(&s16, (Services){ .rasterize_text = fix_rasterize_text });
	fixture_build_16bit(&s16, 512, 512, 64, 0x16b17u);
	settle_sync(&s16);
	meas_stroke(&s16, "bit16_brush", TOOL_BRUSH, s16.doc->nlayers - 1);
	session_close_document(&s16);
}

static bool write_baseline(const char *path) {
	FILE *f = fopen(path, "wb");
	if (!f) return false;
	fprintf(f, "# Deterministic counter ceilings for tests/test_perf_counters.c (1200-layer mixed + 16-bit).\n");
	fprintf(f, "# Format: <name> <tiles> <visits> <px_blended> <refine_layers>\n");
	fprintf(f, "# Shrink-only ratchet: regenerate with test_perf_counters.exe --write-baseline.\n");
	for (int i = 0; i < g_nrows; i++) {
		const CounterRow *r = &g_rows[i];
		fprintf(f, "%s %lld %lld %lld %lld\n", r->name,
			(long long)r->tiles, (long long)r->visits, (long long)r->px_blended, (long long)r->refine_layers);
	}
	return fclose(f) == 0;
}

static int check_baseline(const char *path) {
	FILE *f = fopen(path, "rb");
	if (!f) { printf("test_perf_counters: FAIL missing %s (run with --write-baseline)\n", path); return 1; }
	CounterRow base[MAX_CROWS];
	int nb = 0;
	char line[256];
	while (fgets(line, sizeof line, f) && nb < MAX_CROWS) {
		if (line[0] == '#' || line[0] == '\n' || line[0] == '\r') continue;
		long long t, v, p, rl;
		if (sscanf(line, "%31s %lld %lld %lld %lld", base[nb].name, &t, &v, &p, &rl) == 5) {
			base[nb].tiles = t; base[nb].visits = v; base[nb].px_blended = p; base[nb].refine_layers = rl;
			nb++;
		}
	}
	fclose(f);
	int fail = 0;
	for (int i = 0; i < g_nrows; i++) {
		const CounterRow *r = &g_rows[i];
		int bi = -1;
		for (int j = 0; j < nb; j++) if (!strcmp(base[j].name, r->name)) { bi = j; break; }
		if (bi < 0) { printf("  FAIL %s: missing from baseline\n", r->name); fail++; continue; }
		const CounterRow *b = &base[bi];
		bool over = r->tiles > b->tiles || r->visits > b->visits || r->px_blended > b->px_blended || r->refine_layers > b->refine_layers;
		bool better = r->tiles < b->tiles || r->visits < b->visits || r->px_blended < b->px_blended || r->refine_layers < b->refine_layers;
		if (over) {
			printf("  FAIL %-16s tiles %lld/%lld  visits %lld/%lld  px %lld/%lld  ref_ly %lld/%lld\n",
				r->name, (long long)r->tiles, (long long)b->tiles, (long long)r->visits, (long long)b->visits,
				(long long)r->px_blended, (long long)b->px_blended, (long long)r->refine_layers, (long long)b->refine_layers);
			fail++;
		} else if (better) {
			printf("  better %-14s tiles %lld/%lld  visits %lld/%lld  px %lld/%lld  ref_ly %lld/%lld\n",
				r->name, (long long)r->tiles, (long long)b->tiles, (long long)r->visits, (long long)b->visits,
				(long long)r->px_blended, (long long)b->px_blended, (long long)r->refine_layers, (long long)b->refine_layers);
		}
	}
	return fail;
}

int main(int argc, char **argv) {
	bool write_mode = argc > 1 && !strcmp(argv[1], "--write-baseline");
	par_init(); io_init(); trace_init(); trace_set_enabled(true);
	compose_set_tile_bands(false); /* keep layer-tile visit counters independent of core count */
	run_all_scenarios();
	const char *path = "tools/perf-counters-baseline.txt";
	if (write_mode) {
		if (!write_baseline(path)) { printf("test_perf_counters: failed to write %s\n", path); return 1; }
		printf("test_perf_counters: wrote %d scenario ceilings to %s\n", g_nrows, path);
		return 0;
	}
	int fail = check_baseline(path);
	printf("test_perf_counters: %s (%d scenarios)\n", fail ? "FAILED" : "OK", g_nrows);
	return fail ? 1 : 0;
}
