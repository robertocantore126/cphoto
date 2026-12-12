/* Gate: no canvas tile loses a layer (bug of 2026-12-12). The resident view hands tiles it cannot
 * compose on the GPU (a Photo Look with a spatial part, say) to CPU jobs at the view's zoom step.
 * Those looked for a covering layer at full size with a zoomed-out rect, so a placed picture solid
 * near the top left hid everything under it in tiles it barely touches: holes after a drop and on every zoom.
 * Also: the first step of a Move marks the tiles the layer leaves, not only those it reaches. */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "compose.h"
#include <stdio.h>
#include <stdlib.h>

enum { D = 2048, T = D / TILE_SIZE };
static int g_fail, g_checks;
static Session s;
static uint8_t g_out[T * T][TILE_SIZE * TILE_SIZE * 4];
static float g_ref[TILE_SIZE * TILE_SIZE * 4], g_now[TILE_SIZE * TILE_SIZE * 4];

static void check(bool ok, const char *what, const char *who) {
	g_checks++;
	if (!ok) { g_fail++; printf("  FAIL %s: %s\n", who, what); }
}

static int add_box(const char *name, Rect r, float red, float green, float blue) {
	Layer l;
	layer_init(&l, s.doc, name);
	float c[4] = { red, green, blue, 1.0f };
	surface_fill_rect(&l.pixels, r, c);
	s.doc->active = doc_insert_above_active(s.doc, &l);
	layer_select(&s, s.doc->active);
	return s.doc->active;
}

static void new_doc(void) {
	session_new_document(&s, D, D, 0, "tiles");
	float red[4] = { 0.9f, 0.1f, 0.1f, 1.0f };
	surface_fill_rect(&doc_layer_mut(s.doc, 0)->pixels, doc_bounds(s.doc), red);
	session_invalidate(&s, doc_bounds(s.doc));
}

/* Every tile from the CPU jobs at every step, against the document composed at that step. */
static void check_jobs(const char *who, bool with_cache) {
	GpuCpuJob jobs[T * T];
	for (int shift = 0; shift <= 3; shift++) {
		int step = 1 << shift, bad = 0;
		for (int i = 0; i < T * T; i++)
			jobs[i] = (GpuCpuJob){ i % T, i / T, 0, s.doc->nlayers, step, (uint32_t)i, true };
		compose_gpu_run_cpu_jobs(with_cache ? &s.cache : NULL, s.doc, jobs, T * T, g_out[0]);
		int n = TILE_SIZE >> shift;
		for (int i = 0; i < T * T; i++) {
			compose_region_shift(s.doc, rect_xywh(i % T * n, i / T * n, n, n), shift, g_ref);
			bool same = true;
			for (int y = 0; same && y < n; y++) for (int x = 0; same && x < n; x++) for (int c = 0; c < 4; c++)
				if (fabsf(g_ref[(y * n + x) * 4 + c] * 255.0f - g_out[i][((y << shift) * TILE_SIZE + (x << shift)) * 4 + c]) > 1.5f) same = false;
			bad += !same;
		}
		char m[96];
		snprintf(m, sizeof m, "step %d%s: %d of %d tiles differ", step, with_cache ? "" : " without a cache", bad, T * T);
		check(bad == 0, m, who);
	}
}

static void check_placed(void) {
	new_doc();
	/* a cut-out: solid in one corner, a few pixels in every other tile */
	int li = add_box("placed", rect_make(0, 0, 768, 768), 0.1f, 0.2f, 0.9f);
	float blue[4] = { 0.1f, 0.2f, 0.9f, 1.0f };
	for (int i = 0; i < T * T; i++)
		surface_fill_rect(&doc_layer_mut(s.doc, li)->pixels, rect_xywh(i % T * TILE_SIZE + 96, i / T * TILE_SIZE + 96, 16, 16), blue);
	session_invalidate(&s, doc_bounds(s.doc));
	check_jobs("placed picture", true);
	check_jobs("placed picture", false);
	layer_new_adjustment(&s, ADJ_PHOTO_LOOK);
	Adjust a = adjust_default(ADJ_PHOTO_LOOK);
	adj_look_init_defaults(&a);
	a.look_sharp_amt = 80.0f;
	layer_adjust_set(&s, s.doc->active, &a, true);
	check(adj_look_has_spatial(&a), "the look has no spatial part: the canvas would not use the jobs", "placed under a look");
	check_jobs("placed under a look", true);
}

/* One tile of the document, as a hash. */
static uint64_t tile_hash(int i) {
	compose_region(s.doc, tile_rect(i % T, i / T), g_now);
	uint64_t h = 0xCBF29CE484222325ULL;
	const uint32_t *p = (const uint32_t *)g_now;
	for (int k = 0; k < TILE_SIZE * TILE_SIZE * 4; k++) h = (h ^ p[k]) * 0x100000001b3ULL;
	return h;
}

/* Each step of a drag, the first one long: a tile that changed is marked for the GPU view. */
static void check_move(const char *who) {
	static const int step[3][2] = { { 700, 600 }, { 650, 640 }, { -437, -311 } };
	uint64_t was[T * T];
	for (int i = 0; i < T * T; i++) was[i] = tile_hash(i);
	session_set_tool(&s, TOOL_MOVE);
	s.move_auto_select = false;
	tool_down(&s, 1000, 1000, 1, 0);
	cache_backdrop_end(&s.cache); /* the resident view opens no backdrop for a drag */
	for (int k = 0; k < 3; k++) {
		memset(s.cache.gpu_dirty, 0, (size_t)T * T);
		tool_move(&s, 1000 + step[k][0], 1000 + step[k][1], 1, 0);
		int missed = 0, changed = 0;
		for (int i = 0; i < T * T; i++) {
			uint64_t h = tile_hash(i);
			if (h != was[i]) { changed++; missed += !s.cache.gpu_dirty[i]; }
			was[i] = h;
		}
		char m[96];
		snprintf(m, sizeof m, "step %d: %d of %d changed tiles not marked", k, missed, changed);
		check(changed > 0 && missed == 0, m, who);
	}
	memset(s.cache.gpu_dirty, 0, (size_t)T * T);
	tool_up(&s, 1000 + step[2][0], 1000 + step[2][1], 0);
	int missed = 0;
	for (int i = 0; i < T * T; i++) missed += tile_hash(i) != was[i] && !s.cache.gpu_dirty[i];
	check(missed == 0, "the release changed tiles it did not mark", who);
}

static void check_moves(void) {
	new_doc();
	add_box("box", rect_make(300, 300, 800, 700), 0.1f, 0.8f, 0.2f);
	check_move("move a layer");
	new_doc();
	add_box("wide", rect_make(0, 0, D, D), 0.1f, 0.8f, 0.2f);
	check_move("move a layer as large as the canvas");
	new_doc();
	int a = add_box("fill", rect_make(0, 0, 0, 0), 0, 0, 0);
	Layer *l = doc_layer_mut(s.doc, a);
	l->kind = LAYER_FILL;
	l->fill_kind = FILL_PATTERN;
	l->fill_pat_scale = 1.3f;
	l->fill_pat_fg[0] = l->fill_pat_fg[3] = l->fill_pat_bg[2] = l->fill_pat_bg[3] = 1.0f;
	session_invalidate_layer(&s, l);
	check_move("move a pattern fill");
	new_doc();
	a = add_box("one", rect_make(0, 0, D, 300), 0.1f, 0.8f, 0.2f);
	int b = add_box("two", rect_make(0, 1500, D, D), 0.1f, 0.2f, 0.8f);
	layer_select(&s, a);
	layer_select_toggle(&s, b);
	check_move("move two layers that span the canvas");
}

int main(void) {
	par_init();
	session_init(&s, (Services){ 0 });
	check_placed();
	check_moves();
	printf("test_canvas_tiles: %d checks, %d failed\n", g_checks, g_fail);
	return g_fail ? 1 : 0;
}
