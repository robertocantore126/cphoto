/* Scenario bench (M0 P0.2): runs named interactive and batch scenarios through the engine API,
 * printing wall time (p50/p95/max), P0.1 counters, per-kind compose time, peak working set
 * (sampled every 4 ms on a background thread), and page faults. Optional --json output for
 * tools/perf.bat and tools/perf_check.py.
 *
 * Usage:
 *   bench_scenarios.exe [--file <doc.pcc>] [--mixed <w> <h> <layers>] [--budget-mb <mb>]
 *                       [--reps <n>] [--json <out.json>] [--only <csv>] */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "io.h"
#include "spill.h"
#include "plat.h"
#include "filters.h"
#include "trace/trace.h"
#include "../tests/fixture_large.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

static Session g_s;

typedef struct {
	volatile long stop;
	volatile int64_t peak_ws;
	HANDLE thread;
} WsSampler;

static DWORD WINAPI ws_sampler_fn(void *arg) {
	WsSampler *ws = arg;
	while (!ws->stop) {
		PlatMemory pm;
		plat_process_memory(&pm);
		plat_max64(&ws->peak_ws, (int64_t)pm.working_set);
		Sleep(4);
	}
	return 0;
}

static void ws_start(WsSampler *ws) {
	memset(ws, 0, sizeof *ws);
	PlatMemory pm;
	plat_process_memory(&pm);
	ws->peak_ws = (int64_t)pm.working_set;
	ws->thread = CreateThread(NULL, 0, ws_sampler_fn, ws, 0, NULL);
}

static void ws_reset(WsSampler *ws) {
	PlatMemory pm;
	plat_process_memory(&pm);
	ws->peak_ws = (int64_t)pm.working_set;
}

static uint64_t ws_peak(WsSampler *ws) {
	PlatMemory pm;
	plat_process_memory(&pm);
	plat_max64(&ws->peak_ws, (int64_t)pm.working_set);
	return (uint64_t)ws->peak_ws;
}

static void ws_stop(WsSampler *ws) {
	ws->stop = 1;
	if (ws->thread) { WaitForSingleObject(ws->thread, 1000); CloseHandle(ws->thread); ws->thread = NULL; }
}

static double ms_since(uint64_t t0) { return (double)(plat_ticks() - t0) * 1000.0 / (double)plat_tick_freq(); }

static int cmp_double(const void *a, const void *b) {
	double da = *(const double *)a, db = *(const double *)b;
	return da < db ? -1 : da > db ? 1 : 0;
}

static double pct(const double *v, int n, double q) {
	if (n <= 0) return 0.0;
	double tmp[256];
	int m = n > 256 ? 256 : n;
	memcpy(tmp, v, (size_t)m * sizeof(double));
	qsort(tmp, (size_t)m, sizeof(double), cmp_double);
	int k = (int)ceil(q * m);
	if (k < 1) k = 1;
	if (k > m) k = m;
	return tmp[k - 1];
}

typedef struct {
	char name[48];
	int n;
	double samples[64];
	double p50, p95, max;
	uint64_t peak_ws, page_faults;
	int64_t tiles, visits, px_blended, chunk_hit, chunk_miss, chunk_put;
	int64_t refine_tiles, refine_layers, evicts, allocs;
	int64_t spill_evict, spill_reload, spill_wait;
	double tree_mb;
	double kind_ms[8]; /* raster, fill, text, shape, smart, adj, group, fx */
} ScenRow;

#define MAX_ROWS 32
static ScenRow g_rows[MAX_ROWS];
static int g_nrows;
static WsSampler g_ws;
static const char *g_only;

static bool want_scenario(const char *name) {
	if (!g_only || !g_only[0]) return true;
	return strstr(g_only, name) != NULL;
}

static double settle_all(Session *s) {
	uint64_t t = plat_ticks();
	while (!rect_is_empty(cache_update(&s->cache, s->doc))) {}
	return ms_since(t);
}

static void fit_view(Session *s) {
	double zoom = fmin(1600.0 / s->doc->w, 1000.0 / s->doc->h);
	s->cache.view_rect = rect_make(0, 0, s->doc->w, s->doc->h);
	s->cache.progressive = cphoto_env_on("CPHOTO_PROGRESSIVE_COMPOSE");
	s->cache.preview_level = zoom < 1.0 ? iclamp((int)floor(log2(1.0 / zoom)), 0, s->cache.levels - 1) : 0;
}

typedef struct {
	int64_t c[C_COUNT];
	uint64_t pf;
} Snap;

static Snap snap_begin(void) {
	trace_frame_end();
	Snap s;
	for (int i = 0; i < C_COUNT; i++) s.c[i] = trace_counter_total((CounterId)i);
	PlatMemory pm;
	plat_process_memory(&pm);
	s.pf = pm.page_faults;
	ws_reset(&g_ws);
	return s;
}

static void snap_finish(const char *name, const Snap *b, const double *samples, int n) {
	if (g_nrows >= MAX_ROWS) return;
	trace_frame_end();
	ScenRow *r = &g_rows[g_nrows++];
	memset(r, 0, sizeof *r);
	snprintf(r->name, sizeof r->name, "%s", name);
	r->n = n > 64 ? 64 : n;
	memcpy(r->samples, samples, (size_t)r->n * sizeof(double));
	r->p50 = pct(samples, n, 0.50);
	r->p95 = pct(samples, n, 0.95);
	r->max = pct(samples, n, 1.00);
	r->peak_ws = ws_peak(&g_ws);
	PlatMemory pm;
	plat_process_memory(&pm);
	r->page_faults = pm.page_faults >= b->pf ? pm.page_faults - b->pf : 0;
	int64_t d[C_COUNT];
	for (int i = 0; i < C_COUNT; i++) d[i] = trace_counter_total((CounterId)i) - b->c[i];
	r->tiles = d[C_TILES_COMPOSED];
	r->visits = d[C_LAYER_TILE_VISITS];
	r->px_blended = d[C_PIXELS_BLENDED];
	r->chunk_hit = d[C_CHUNK_HIT];
	r->chunk_miss = d[C_CHUNK_MISS];
	r->chunk_put = d[C_CHUNK_PUT];
	r->refine_tiles = d[C_REFINE_TILES];
	r->refine_layers = d[C_REFINE_LAYERS];
	r->evicts = d[C_TREE_EVICT_FULL] + d[C_TREE_EVICT_BELOW] + d[C_TREE_EVICT_ABOVE] + d[C_TREE_EVICT_CHUNK];
	r->allocs = d[C_ALLOCS];
	r->spill_evict = d[C_SPILL_EVICT];
	r->spill_reload = d[C_SPILL_RELOAD];
	r->spill_wait = d[C_SPILL_WAIT];
	r->tree_mb = trace_gauge_last(G_TREE_CACHE_BYTES) / 1048576.0;
	static const CounterId kc[8] = {
		C_KIND_RASTER_TICKS, C_KIND_FILL_TICKS, C_KIND_TEXT_TICKS, C_KIND_SHAPE_TICKS,
		C_KIND_SMART_TICKS, C_KIND_ADJ_TICKS, C_KIND_GROUP_TICKS, C_KIND_FX_TICKS
	};
	for (int i = 0; i < 8; i++) r->kind_ms[i] = trace_ticks_ms(d[kc[i]]);
}

static int find_raster_near(const Document *d, int target, bool want_group, bool want_clipped) {
	int best = -1, best_dist = 1 << 30;
	for (int i = 1; i < d->nlayers; i++) {
		const Layer *l = d->layers[i];
		if (l->kind != LAYER_RASTER || !l->visible || l->locks.pixels || l->locks.all) continue;
		if (want_group && l->parent_id == 0) continue;
		if (!want_group && !want_clipped && l->parent_id != 0) continue;
		if (want_clipped && !l->clipped) continue;
		if (!want_clipped && l->clipped) continue;
		int dist = abs(i - target);
		if (dist < best_dist) { best_dist = dist; best = i; }
	}
	if (best < 0) {
		for (int i = 1; i < d->nlayers; i++) {
			const Layer *l = d->layers[i];
			if (l->kind == LAYER_RASTER && l->visible && !l->locks.pixels && !l->locks.all) {
				int dist = abs(i - target);
				if (dist < best_dist) { best_dist = dist; best = i; }
			}
		}
	}
	return best >= 0 ? best : 0;
}

static void run_stroke(Session *s, const char *name, Tool tool, int layer) {
	if (!want_scenario(name)) return;
	s->doc->active = layer;
	session_set_tool(s, tool);
	s->brush.size = 32.0f;
	s->fg[0] = 0.9f; s->fg[1] = 0.2f; s->fg[2] = 0.1f; s->fg[3] = 1.0f;
	double cx = s->doc->w * 0.35, cy = s->doc->h * 0.35, span = fmin(s->doc->w, s->doc->h) * 0.25;
	double samples[16];
	int ns = 0;
	Snap b = snap_begin();
	uint64_t t = plat_ticks();
	tool_down(s, cx, cy, 1.0f, 0);
	samples[ns++] = ms_since(t) + settle_all(s);
	const int steps = 10;
	for (int k = 1; k <= steps; k++) {
		t = plat_ticks();
		tool_move(s, cx + span * k / steps, cy + span * 0.25 * sin(k * 0.4), 1.0f, 0);
		samples[ns++] = ms_since(t) + settle_all(s);
	}
	t = plat_ticks();
	tool_up(s, cx + span, cy, 0);
	samples[ns++] = ms_since(t) + settle_all(s);
	snap_finish(name, &b, samples, ns);
	cache_async_wait(&s->cache);
	cache_refine_all(&s->cache, s->doc);
}

static void run_move(Session *s, const char *name, int layer) {
	if (!want_scenario(name)) return;
	s->doc->active = layer;
	s->move_auto_select = false;
	session_set_tool(s, TOOL_MOVE);
	double cx = s->doc->w * 0.5, cy = s->doc->h * 0.5, d = 12.0;
	double samples[16];
	int ns = 0;
	Snap b = snap_begin();
	uint64_t t = plat_ticks();
	tool_down(s, cx, cy, 1.0f, 0);
	samples[ns++] = ms_since(t) + settle_all(s);
	for (int k = 1; k <= 10; k++) {
		t = plat_ticks();
		tool_move(s, cx + k * d, cy + k * (d * 0.5), 1.0f, 0);
		samples[ns++] = ms_since(t) + settle_all(s);
	}
	t = plat_ticks();
	tool_up(s, cx + 10 * d, cy + 5 * d, 0);
	samples[ns++] = ms_since(t) + settle_all(s);
	snap_finish(name, &b, samples, ns);
	cache_async_wait(&s->cache);
	cache_refine_all(&s->cache, s->doc);
}

static void run_free_transform(Session *s, const char *name, int layer) {
	if (!want_scenario(name)) return;
	s->doc->active = layer;
	Rect br = engine_transform_bounds(s->doc, s->doc->layers[layer]);
	if (rect_is_empty(br)) br = rect_make(0, 0, s->doc->w, s->doc->h);
	double sr[4] = { br.x0, br.y0, br.x1, br.y1 };
	double q[4][2] = {
		{ br.x0 + 10, br.y0 + 5 }, { br.x1 - 5, br.y0 + 10 },
		{ br.x1 - 10, br.y1 - 5 }, { br.x0 + 5, br.y1 - 10 }
	};
	Snap b = snap_begin();
	uint64_t t = plat_ticks();
	engine_transform_apply_quad(s, sr, q, INTERP_BILINEAR, "Free Transform");
	double ms = ms_since(t) + settle_all(s);
	snap_finish(name, &b, &ms, 1);
	cache_refine_all(&s->cache, s->doc);
}

static void run_layer_props(Session *s, int mid_layer) {
	if (want_scenario("hide_show")) {
		double samples[4];
		Snap b = snap_begin();
		for (int k = 0; k < 2; k++) {
			uint64_t t = plat_ticks();
			layer_set_visible(s, mid_layer, false);
			samples[k * 2] = ms_since(t) + settle_all(s);
			t = plat_ticks();
			layer_set_visible(s, mid_layer, true);
			samples[k * 2 + 1] = ms_since(t) + settle_all(s);
		}
		snap_finish("hide_show", &b, samples, 4);
		cache_refine_all(&s->cache, s->doc);
	}
	if (want_scenario("opacity_drag")) {
		double samples[6];
		Snap b = snap_begin();
		float vals[6] = { 0.8f, 0.6f, 0.4f, 0.5f, 0.7f, 1.0f };
		for (int k = 0; k < 6; k++) {
			uint64_t t = plat_ticks();
			layer_set_opacity(s, mid_layer, vals[k], k == 5);
			samples[k] = ms_since(t) + settle_all(s);
		}
		snap_finish("opacity_drag", &b, samples, 6);
		cache_refine_all(&s->cache, s->doc);
	}
	if (want_scenario("blend_change")) {
		double samples[2];
		Snap b = snap_begin();
		uint64_t t = plat_ticks();
		layer_set_blend(s, mid_layer, BLEND_MULTIPLY);
		samples[0] = ms_since(t) + settle_all(s);
		t = plat_ticks();
		layer_set_blend(s, mid_layer, BLEND_NORMAL);
		samples[1] = ms_since(t) + settle_all(s);
		snap_finish("blend_change", &b, samples, 2);
		cache_refine_all(&s->cache, s->doc);
	}
	if (want_scenario("undo_redo")) {
		double samples[2];
		Snap b = snap_begin();
		uint64_t t = plat_ticks();
		cmd_run(s, "edit.undo");
		samples[0] = ms_since(t) + settle_all(s);
		t = plat_ticks();
		cmd_run(s, "edit.redo");
		samples[1] = ms_since(t) + settle_all(s);
		snap_finish("undo_redo", &b, samples, 2);
		cache_refine_all(&s->cache, s->doc);
	}
}

static void run_view_and_filter(Session *s, int top_layer) {
	if (want_scenario("zoom_in_out")) {
		double samples[2];
		int old_lvl = s->cache.preview_level;
		Rect old_vr = s->cache.view_rect;
		Snap b = snap_begin();
		uint64_t t = plat_ticks();
		s->cache.preview_level = 0;
		s->cache.view_rect = rect_make(0, 0, imin(s->doc->w, 800), imin(s->doc->h, 600));
		cache_invalidate(&s->cache, s->cache.view_rect);
		samples[0] = ms_since(t) + settle_all(s);
		t = plat_ticks();
		s->cache.preview_level = imin(2, s->cache.levels - 1);
		s->cache.view_rect = rect_make(0, 0, s->doc->w, s->doc->h);
		cache_invalidate_all(&s->cache);
		samples[1] = ms_since(t) + settle_all(s);
		snap_finish("zoom_in_out", &b, samples, 2);
		s->cache.preview_level = old_lvl;
		s->cache.view_rect = old_vr;
		cache_refine_all(&s->cache, s->doc);
	}
	if (want_scenario("pan")) {
		double samples[4];
		int vw = imin(s->doc->w, 512), vh = imin(s->doc->h, 512);
		Snap b = snap_begin();
		for (int k = 0; k < 4; k++) {
			int ox = (k * 128) % imax(1, s->doc->w - vw + 1);
			int oy = (k * 128) % imax(1, s->doc->h - vh + 1);
			uint64_t t = plat_ticks();
			s->cache.view_rect = rect_make(ox, oy, ox + vw, oy + vh);
			samples[k] = ms_since(t) + settle_all(s);
		}
		snap_finish("pan", &b, samples, 4);
		fit_view(s);
	}
	if (want_scenario("filter_blur")) {
		s->doc->active = top_layer;
		FilterExParams ep;
		filter_ex_defaults(FILTER_GAUSSIAN_BLUR, &ep);
		ep.base.radius = 6.0f;
		char err[128] = { 0 };
		Snap b = snap_begin();
		uint64_t t = plat_ticks();
		engine_filter_apply(s, &ep, true, err, sizeof err);
		double ms = ms_since(t) + settle_all(s);
		snap_finish("filter_blur", &b, &ms, 1);
	}
}

static void run_16bit_scenario(void) {
	if (!want_scenario("bit16_brush")) return;
	Session s16;
	session_init(&s16, (Services){ .rasterize_text = fix_rasterize_text });
	fixture_build_16bit(&s16, 512, 512, 64, 0x16b17u);
	settle_all(&s16);
	run_stroke(&s16, "bit16_brush", TOOL_BRUSH, s16.doc->nlayers - 1);
	session_close_document(&s16);
}

static void print_table(void) {
	printf("\n%-24s %8s %8s %8s | %6s %9s %10s %5s %5s %5s %6s %7s | %6s %7s\n",
		"scenario", "p50 ms", "p95 ms", "max ms", "tiles", "visits", "px_blend", "c_hit", "c_mis", "c_put", "ref_t", "ref_ly", "ws MB", "faults");
	for (int i = 0; i < g_nrows; i++) {
		const ScenRow *r = &g_rows[i];
		printf("%-24s %8.2f %8.2f %8.2f | %6lld %9lld %10lld %5lld %5lld %5lld %6lld %7lld | %6.0f %7llu\n",
			r->name, r->p50, r->p95, r->max,
			(long long)r->tiles, (long long)r->visits, (long long)r->px_blended,
			(long long)r->chunk_hit, (long long)r->chunk_miss, (long long)r->chunk_put,
			(long long)r->refine_tiles, (long long)r->refine_layers,
			r->peak_ws / 1048576.0, (unsigned long long)r->page_faults);
	}
	double ks[8] = { 0 };
	for (int i = 0; i < g_nrows; i++) for (int k = 0; k < 8; k++) ks[k] += g_rows[i].kind_ms[k];
	printf("\nPer-kind compose time (sum across scenarios): raster %.1f ms, fill %.1f, text %.1f, shape %.1f, smart %.1f, adj %.1f, group %.1f, fx %.1f\n",
		ks[0], ks[1], ks[2], ks[3], ks[4], ks[5], ks[6], ks[7]);
	int64_t se = 0, sr = 0, sw = 0;
	for (int i = 0; i < g_nrows; i++) { se += g_rows[i].spill_evict; sr += g_rows[i].spill_reload; sw += g_rows[i].spill_wait; }
	if (se || sr || sw) printf("Spill totals: evict %lld, reload %lld, wait %lld\n", (long long)se, (long long)sr, (long long)sw);
}

static bool write_json(const char *path, const char *doc_label, int w, int h, int nlayers) {
	FILE *f = fopen(path, "wb");
	if (!f) return false;
	fprintf(f, "{\n  \"bench\": \"bench_scenarios\",\n  \"schema\": 1,\n");
	fprintf(f, "  \"context\": { \"doc\": \"%s\", \"w\": %d, \"h\": %d, \"layers\": %d, \"threads\": %d },\n",
		doc_label, w, h, nlayers, par_threads());
	fprintf(f, "  \"rows\": [\n");
	for (int i = 0; i < g_nrows; i++) {
		const ScenRow *r = &g_rows[i];
		fprintf(f, "    { \"name\": \"%s\", \"n\": %d, \"p50_ms\": %.3f, \"p95_ms\": %.3f, \"max_ms\": %.3f, "
			"\"peak_ws_bytes\": %llu, \"page_faults\": %llu, "
			"\"counters\": { \"tiles\": %lld, \"visits\": %lld, \"px_blended\": %lld, "
			"\"chunk_hit\": %lld, \"chunk_miss\": %lld, \"chunk_put\": %lld, "
			"\"refine_tiles\": %lld, \"refine_layers\": %lld, \"evicts\": %lld, \"allocs\": %lld, "
			"\"spill_evict\": %lld, \"spill_reload\": %lld, \"spill_wait\": %lld } }%s\n",
			r->name, r->n, r->p50, r->p95, r->max,
			(unsigned long long)r->peak_ws, (unsigned long long)r->page_faults,
			(long long)r->tiles, (long long)r->visits, (long long)r->px_blended,
			(long long)r->chunk_hit, (long long)r->chunk_miss, (long long)r->chunk_put,
			(long long)r->refine_tiles, (long long)r->refine_layers, (long long)r->evicts, (long long)r->allocs,
			(long long)r->spill_evict, (long long)r->spill_reload, (long long)r->spill_wait,
			i + 1 < g_nrows ? "," : "");
	}
	fprintf(f, "  ]\n}\n");
	return fclose(f) == 0;
}

int main(int argc, char **argv) {
	const char *file = NULL, *json_out = NULL;
	int mw = 512, mh = 1024, mlayers = 1200;
	int64_t budget_mb = 0;
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--file") && i + 1 < argc) file = argv[++i];
		else if (!strcmp(argv[i], "--mixed") && i + 3 < argc) { mw = atoi(argv[++i]); mh = atoi(argv[++i]); mlayers = atoi(argv[++i]); }
		else if (!strcmp(argv[i], "--budget-mb") && i + 1 < argc) budget_mb = atoll(argv[++i]);
		else if (!strcmp(argv[i], "--json") && i + 1 < argc) json_out = argv[++i];
		else if (!strcmp(argv[i], "--only") && i + 1 < argc) g_only = argv[++i];
	}
	par_init(); io_init(); trace_init(); trace_set_enabled(true);
	if (budget_mb > 0) {
		CreateDirectoryW(L"E:\\cphoto-scratch", NULL);
		spill_configure(L"E:\\cphoto-scratch", budget_mb << 20);
	}
	ws_start(&g_ws);
	session_init(&g_s, (Services){ .rasterize_text = fix_rasterize_text });

	Snap b0 = snap_begin();
	uint64_t t0 = plat_ticks();
	if (file) {
		wchar_t wpath[512];
		MultiByteToWideChar(CP_UTF8, 0, file, -1, wpath, 512);
		if (!session_open_path(&g_s, wpath)) {
			fprintf(stderr, "open %s failed: %s\n", file, g_s.status);
			ws_stop(&g_ws);
			return 1;
		}
	} else {
		fixture_build_mixed(&g_s, mw, mh, mlayers, 0x9e3779b9u);
	}
	double open_ms = ms_since(t0);
	if (want_scenario("open")) snap_finish("open", &b0, &open_ms, 1);

	fit_view(&g_s);
	if (want_scenario("first_composite_coarse")) {
		cache_invalidate_all(&g_s.cache);
		Snap b = snap_begin();
		double ms = settle_all(&g_s);
		snap_finish("first_composite_coarse", &b, &ms, 1);
	} else {
		settle_all(&g_s);
	}
	if (want_scenario("first_composite_sharp")) {
		Snap b = snap_begin();
		uint64_t t = plat_ticks();
		cache_async_wait(&g_s.cache);
		cache_refine_all(&g_s.cache, g_s.doc);
		double ms = ms_since(t);
		snap_finish("first_composite_sharp", &b, &ms, 1);
	} else {
		cache_async_wait(&g_s.cache);
		cache_refine_all(&g_s.cache, g_s.doc);
	}

	int n = g_s.doc->nlayers;
	int l_top = find_raster_near(g_s.doc, n - 2, false, false);
	int l_mid = find_raster_near(g_s.doc, n / 2, false, false);
	int l_bot = find_raster_near(g_s.doc, 2, false, false);
	int l_grp = find_raster_near(g_s.doc, n / 2, true, false);
	int l_clp = find_raster_near(g_s.doc, n / 2, false, true);

	run_stroke(&g_s, "brush_top", TOOL_BRUSH, l_top);
	run_stroke(&g_s, "brush_mid", TOOL_BRUSH, l_mid);
	run_stroke(&g_s, "brush_bot", TOOL_BRUSH, l_bot);
	run_stroke(&g_s, "brush_group", TOOL_BRUSH, l_grp);
	run_stroke(&g_s, "brush_clipped", TOOL_BRUSH, l_clp);
	run_stroke(&g_s, "eraser_top", TOOL_ERASER, l_top);
	run_move(&g_s, "move_drag", l_mid);
	run_free_transform(&g_s, "free_transform", l_top);
	run_layer_props(&g_s, l_mid);
	run_view_and_filter(&g_s, l_top);
	run_16bit_scenario();

	print_table();
	if (json_out) write_json(json_out, file ? file : "mixed", g_s.doc->w, g_s.doc->h, g_s.doc->nlayers);

	session_close_document(&g_s);
	ws_stop(&g_ws);
	return 0;
}
