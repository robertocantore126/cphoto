/* Gate: the narrowed compositor against a full one (docs/ENGINE-LARGE-DOCS.md E3, RULES 5.3).
 *
 * After every step (commands, layer panel edits, undo and redo of each), the cached composite,
 * updated only where the step invalidated tiles (E3.1, E3.5) and composed from the topmost opaque
 * layer down (E3.2), must equal byte for byte a composite rebuilt from scratch with every tile
 * dirty and every layer composed. A full invalidation repairs staleness by accident; this is the
 * check that the narrow one does not need the repair.
 *
 * Also asserted: the opaque-layer skip really happens on the fixture (a counter, not a time), and
 * an undo of a one-corner stroke recomposes that corner's tiles, not the document.
 * Self-check (LEZIONI V3): a pixel changed behind the cache's back must make the comparison fail. */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "plat.h"
#include "trace/trace.h"
#include <stdio.h>
#include <string.h>

#define W 2000
#define H 1300

static Session g_s;
static uint64_t g_cover_id; /* the opaque gradient layer */
static int g_fail, g_steps;
static uint8_t *g_fresh;

static void settle(void) { while (!rect_is_empty(cache_update(&g_s.cache, g_s.doc))) {} }

/* Bytes of the cached composite that differ from a from-scratch one. Leaves the cache as it was
 * (the fresh composite equals it when the gate passes, and is put back when it does not). */
static long long stale_bytes(void) {
	settle();
	size_t n = (size_t)g_s.doc->w * g_s.doc->h * 4;
	uint8_t *keep = xmalloc(n);
	memcpy(keep, g_s.cache.lvl[0], n);
	compose_set_cover_skip(false);
	cache_invalidate_all(&g_s.cache);
	settle();
	compose_set_cover_skip(true);
	long long diff = 0;
	for (size_t i = 0; i < n; i++) diff += keep[i] != g_s.cache.lvl[0][i];
	memcpy(g_fresh, g_s.cache.lvl[0], n);
	xfree(keep);
	return diff;
}

static void step(const char *what) {
	if (!g_s.doc || g_s.doc->w != W || g_s.doc->h != H) return;
	long long d = stale_bytes();
	g_steps++;
	if (d) { printf("  %-40s %lld bytes differ from a full composite  FAIL\n", what, d); g_fail++; }
}

static void cmd(const char *id) {
	if (!cmd_enabled(&g_s, id)) { printf("  %-40s skipped (disabled)\n", id); return; }
	cmd_run(&g_s, id);
	step(id);
	cmd_run(&g_s, "edit.undo");
	step("  undo");
	cmd_run(&g_s, "edit.redo");
	step("  redo");
}

static void stroke(double x0, double y0, double x1, double y1, float r, float g, float b) {
	session_set_tool(&g_s, TOOL_BRUSH);
	g_s.fg[0] = r; g_s.fg[1] = g; g_s.fg[2] = b; g_s.fg[3] = 1;
	tool_down(&g_s, x0, y0, 1.0f, 0);
	for (int i = 1; i <= 24; i++) tool_move(&g_s, x0 + (x1 - x0) * i / 24.0, y0 + (y1 - y0) * i / 24.0, 1.0f, 0);
	tool_up(&g_s, x1, y1, 0);
}

static void select_rect(double x0, double y0, double x1, double y1) {
	session_set_tool(&g_s, TOOL_RECT_MARQUEE);
	tool_down(&g_s, x0, y0, 1.0f, 0);
	tool_move(&g_s, x1, y1, 1.0f, 0);
	tool_up(&g_s, x1, y1, 0);
}

static int top_pixel_layer(void) {
	for (int i = g_s.doc->nlayers - 1; i > 0; i--) if (g_s.doc->layers[i].kind != LAYER_ADJUSTMENT) return i;
	return 0;
}

static void gradient(double x0, double y0, double x1, double y1) {
	session_set_tool(&g_s, TOOL_GRADIENT);
	tool_down(&g_s, x0, y0, 1.0f, 0);
	tool_up(&g_s, x1, y1, 0);
}

/* Bottom to top: white background, an opaque dithered gradient over the left half (it covers the
 * strokes below it there), a stroked layer at 70%, a clipped stroke, an adjustment, a masked one. */
static void build(void) {
	session_new_document(&g_s, W, H, 0, "compose-diff");
	g_s.brush.size = 60;
	cmd_run(&g_s, "layer.new");
	stroke(40, 60, 1900, 1250, 0.9f, 0.2f, 0.1f);
	cmd_run(&g_s, "layer.new");
	g_s.grad.dither = true;
	g_s.fg[0] = 0.2f; g_s.fg[1] = 0.4f; g_s.fg[2] = 0.9f; g_s.fg[3] = 1;
	select_rect(0, 0, 900, 1300); /* opaque over the left half only */
	gradient(0, 0, 900, 1300);
	cmd_run(&g_s, "select.deselect");
	g_cover_id = doc_active(g_s.doc)->id;
	cmd_run(&g_s, "layer.new");
	stroke(1950, 40, 300, 900, 0.1f, 0.5f, 0.9f);
	layer_set_opacity(&g_s, g_s.doc->active, 0.7f, true);
	cmd_run(&g_s, "layer.new");
	stroke(200, 1100, 1800, 200, 0.95f, 0.9f, 0.1f);
	cmd_run(&g_s, "layer.clippingMask");
	cmd_run(&g_s, "layer.new");
	stroke(500, 650, 1500, 700, 0.2f, 0.8f, 0.3f);
	cmd_run(&g_s, "layer.mask.revealAll");
	settle();
}

static int64_t composed_by_undo_of_corner_dab(void) {
	settle();
	trace_frame_end();
	layer_select(&g_s, top_pixel_layer());
	session_set_tool(&g_s, TOOL_BRUSH);
	g_s.brush.size = 20;
	tool_down(&g_s, 1980, 1280, 1.0f, 0);
	tool_up(&g_s, 1980, 1280, 0);
	settle();
	trace_frame_end();
	cmd_run(&g_s, "edit.undo");
	settle();
	trace_frame_end();
	return trace_counter_last(C_TILES_COMPOSED);
}

int main(void) {
	par_init();
	trace_init();
	trace_set_enabled(true);
	session_init(&g_s, (Services){ 0 });
	build();
	g_fresh = xmalloc((size_t)W * H * 4);
	printf("test_compose_diff: narrowed composite vs full, %dx%d, %d layers\n", g_s.doc->w, g_s.doc->h, g_s.doc->nlayers);

	/* self-check: a change the cache was not told about must be caught */
	step("baseline");
	Layer *l1 = &g_s.doc->layers[top_pixel_layer()];
	float red[4] = { 1, 0, 0, 1 };
	surface_fill_rect(&l1->pixels, rect_make(1500, 300, 1700, 500), red);
	if (stale_bytes() == 0) { printf("  self-check: a pixel changed behind the cache's back was not caught  FAIL\n"); g_fail++; }
	cmd_run(&g_s, "edit.undo"); /* the fill never went through history: restore the state before it */
	cmd_run(&g_s, "edit.redo");
	cache_invalidate_all(&g_s.cache);
	settle();

	trace_frame_end();
	cache_invalidate_all(&g_s.cache);
	settle(); /* with the skip on */
	trace_frame_end();
	if (trace_counter_last(C_LAYERS_COVERED) <= 0) { printf("  the opaque gradient covered no layer: the skip is not exercised  FAIL\n"); g_fail++; }

	/* every condition of the skip, changed on the covering layer itself */
	int c = 0;
	while (g_s.doc->layers[c].id != g_cover_id) c++;
	layer_set_opacity(&g_s, c, 0.5f, true); step("cover: opacity 50%"); cmd_run(&g_s, "edit.undo"); step("  undo");
	layer_set_fill(&g_s, c, 0.5f, true); step("cover: fill 50%"); cmd_run(&g_s, "edit.undo"); step("  undo");
	layer_set_blend(&g_s, c, BLEND_SCREEN); step("cover: screen"); cmd_run(&g_s, "edit.undo"); step("  undo");
	layer_select(&g_s, c);
	cmd("layer.mask.hideAll");
	cmd_run(&g_s, "edit.undo"); step("  undo");
	layer_select(&g_s, c); /* undo brought back the active layer of that state */
	cmd("layer.clippingMask");
	cmd_run(&g_s, "edit.undo"); step("  undo");
	layer_set_visible(&g_s, c, false); step("cover: hidden"); cmd_run(&g_s, "edit.undo"); step("  undo");

	const char *ids[] = { "image.adjustments.invert", "image.adjustments.desaturate", "layer.duplicate",
		"layer.sendBackward", "layer.bringForward", "layer.clippingMask", "layer.new", "layer.mergeDown",
		"image.flipCanvasHorizontal", "layer.mask.hideAll", "layer.adjustment.invert", "layer.adjustment.levels",
		"layer.delete", "edit.fillForeground" };
	for (size_t i = 0; i < sizeof ids / sizeof *ids; i++) cmd(ids[i]);
	for (int i = 0; i < g_s.doc->nlayers; i++) {
		layer_set_visible(&g_s, i, false);
		step("hide layer");
		layer_set_visible(&g_s, i, true);
		step("show layer");
		layer_set_blend(&g_s, i, BLEND_MULTIPLY);
		step("blend multiply");
		cmd_run(&g_s, "edit.undo");
		step("  undo");
	}
	layer_reorder(&g_s, g_s.doc->nlayers - 1, 1);
	step("reorder top to 1");
	for (int i = 0; i < 6; i++) { cmd_run(&g_s, "edit.undo"); step("undo chain"); }
	for (int i = 0; i < 6; i++) { cmd_run(&g_s, "edit.redo"); step("redo chain"); }

	int64_t corner = composed_by_undo_of_corner_dab();
	printf("  undo of a corner dab composed %lld tile(s)\n", (long long)corner);
	if (corner < 1 || corner > 4) { printf("  undo of a corner dab should compose 1 to 4 tiles  FAIL\n"); g_fail++; }

	xfree(g_fresh);
	if (g_fail) { printf("test_compose_diff: %d failure(s) in %d steps\n", g_fail, g_steps); return 1; }
	printf("test_compose_diff: OK, %d steps identical to a full composite\n", g_steps);
	return 0;
}
