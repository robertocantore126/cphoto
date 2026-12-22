/* Gate: work budget per gesture (docs/RULES.md 6). Wasted work hides behind caches and short
 * timings, so this gate counts instead of timing, through the tracer's own counters:
 *
 *   idle        a frame with no input composes 0 tiles and allocates nothing
 *   view read   reading the composite for any view rect (what the canvas does each frame) composes 0
 *   dab         one dab composes at most the tiles the brush footprint covers, and at least one
 *   command     during a command and its update, composed tiles == tiles that were dirty before the
 *               update (a command that composes on its own and then invalidates again fails), and a
 *               second update composes 0
 *
 * Each check is first run with the bug injected and must fail (docs/RULES.md 6: a gate that
 * cannot fail verifies nothing). Pan and zoom of the real window live in app_canvas.c (L6) and are
 * not covered here. For each command the gate also prints how many dirty tiles really changed:
 * that ratio is over-invalidation, reported, not asserted. */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "raster_defer.h"
#include "plat.h"
#include "plat.h"
#include "trace/trace.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static Session g_s;
static int g_fail;
static bool g_quiet; /* self-check: a violation is the expected outcome, do not report it */

typedef struct { int64_t composed, allocs, miss; } Work;

static bool expect(bool ok, const char *fmt, const char *what, long long a, long long b) {
	if (!ok && !g_quiet) {
		printf("test_work_budget: FAIL ");
		printf(fmt, what, a, b);
		printf("\n");
		g_fail++;
	}
	return ok;
}

/* Recompose until nothing is dirty, then close the frame so the next one starts at zero. */
static void settle(void) {
	while (defer_fill_busy()) plat_sleep(1); /* the last command's pixels, computed in the background: not this gesture's work */
	while (!rect_is_empty(cache_update(&g_s.cache, g_s.doc))) {}
	trace_frame_end();
}

static Work frame_work(void) {
	trace_frame_end();
	Work w = { trace_counter_last(C_TILES_COMPOSED), trace_counter_last(C_ALLOCS), trace_counter_last(C_COMP_CACHE_MISS) };
	return w;
}

static Rect whole(void) { return rect_make(0, 0, g_s.doc->w, g_s.doc->h); }

static int tiles_in(Rect r) {
	r = rect_isect(r, whole());
	if (rect_is_empty(r)) return 0;
	return (tile_of(r.x1 - 1) - tile_of(r.x0) + 1) * (tile_of(r.y1 - 1) - tile_of(r.y0) + 1);
}

/* ---------------- the four checks; mutate injects the bug each one must catch ---------------- */

static bool check_idle(bool mutate) {
	settle();
	bool ok = true;
	for (int f = 0; f < 60 && ok; f++) {
		if (mutate && f == 30) cache_invalidate_all(&g_s.cache);
		cache_update(&g_s.cache, g_s.doc);
		Work w = frame_work();
		ok = expect(w.composed == 0, "%s: %lld tiles composed, %lld allowed", "idle frame", w.composed, 0)
			&& expect(w.allocs == 0, "%s: %lld allocations, %lld allowed", "idle frame", w.allocs, 0);
	}
	return ok;
}

static bool check_view_read(bool mutate) {
	settle();
	Rect views[] = { whole(), rect_make(0, 0, 300, 200), rect_make(700, 300, 1900, 1200), rect_make(255, 255, 257, 257) };
	bool ok = true;
	for (int i = 0; i < 4 && ok; i++) {
		if (mutate && i == 2) cache_invalidate(&g_s.cache, views[1]);
		cache_count_visible(&g_s.cache, views[i]);
		cache_update(&g_s.cache, g_s.doc);
		Work w = frame_work();
		ok = expect(w.composed == 0, "%s: %lld tiles composed, %lld allowed", "view read", w.composed, 0);
	}
	return ok;
}

static bool check_dab(double x, double y, bool mutate) {
	settle();
	session_set_tool(&g_s, TOOL_BRUSH);
	float size = g_s.brush.size;
	tool_down(&g_s, x, y, 1.0f, 0);
	tool_up(&g_s, x, y, 0);
	if (mutate) cache_invalidate_all(&g_s.cache);
	cache_update(&g_s.cache, g_s.doc);
	Work w = frame_work();
	int r = (int)(size * 0.5f) + 2;
	int allowed = tiles_in(rect_make((int)x - r, (int)y - r, (int)x + r + 1, (int)y + r + 1));
	return expect(w.composed >= 1, "%s: %lld tiles composed, at least %lld expected (the dab painted nothing)", "dab", w.composed, 1)
		&& expect(w.composed <= allowed, "%s: %lld tiles composed, %lld covered by the brush", "dab", w.composed, allowed);
}

/* Move Tool drag of the whole active layer: a pointer step creates no tile and allocates nothing
 * (the layer is shown shifted, translated once on release), and after release the cached composite
 * equals a composite rebuilt from scratch. A plain raster layer keeps its offset on release
 * (CPHOTO_LIVE_MOVE): its pixel tiles are not rewritten. mutate 1 does the old per-step rewrite
 * (op_move on the pixels); mutate 2 leaves a stale offset on the layer before the fresh rebuild;
 * mutate 3 simulates the old release that bakes the offset into the pixels. */
static bool check_move(uint8_t *snap, int mutate) {
	settle();
	session_set_tool(&g_s, TOOL_MOVE);
	Layer *l = doc_active_mut(g_s.doc);
	Surface pre;
	if (mutate == 1) surface_clone(&pre, &l->pixels);
	int ox0 = l->ox, oy0 = l->oy;
	uint64_t ver0 = l->pixels.ver;
	tool_down(&g_s, 900, 600, 1.0f, 0);
	trace_frame_end();
	bool ok = true;
	for (int i = 1; i <= 12 && ok; i++) {
		tool_move(&g_s, 900 + i * 13, 600 + i * 5, 1.0f, 0);
		if (mutate == 1) session_invalidate(&g_s, op_move(&l->pixels, &pre, NULL, i * 13, i * 5, whole()));
		cache_update(&g_s.cache, g_s.doc);
		trace_frame_end();
		ok = expect(trace_counter_last(C_TILE_CREATED) == 0, "%s: %lld tiles created in one step, %lld allowed", "move step", trace_counter_last(C_TILE_CREATED), 0)
			&& expect(trace_counter_last(C_ALLOCS) == 0, "%s: %lld allocations in one step, %lld allowed", "move step", trace_counter_last(C_ALLOCS), 0);
	}
	tool_up(&g_s, 900 + 12 * 13, 600 + 12 * 5, 0);
	if (mutate == 1) surface_free(&pre);
	if (mutate == 3) { l->ox = ox0; l->oy = oy0; }
	ok = expect(l->ox == ox0 + 156 && l->oy == oy0 + 60, "%s: offset %lld, %lld expected (layer moved with no retained offset)", "move retained", l->ox, ox0 + 156)
		&& expect(l->pixels.ver == ver0, "%s: surface ver changed to %llu from %llu (release rewrote pixels)", "move retained", (long long)l->pixels.ver, (long long)ver0) && ok;
	cache_update(&g_s.cache, g_s.doc);
	size_t bytes = (size_t)g_s.doc->w * g_s.doc->h * 4;
	memcpy(snap, g_s.cache.lvl[0], bytes);
	int sox = l->ox, soy = l->oy;
	if (mutate == 2) l->ox = sox + 1;
	cache_invalidate_all(&g_s.cache);
	cache_update(&g_s.cache, g_s.doc);
	l->ox = sox; l->oy = soy;
	long long diff = 0;
	for (size_t i = 0; i < bytes; i++) diff += snap[i] != g_s.cache.lvl[0][i];
	ok = expect(diff == 0, "%s: %lld bytes differ from a fresh composite, %lld allowed", "after move", diff, 0) && ok;
	if (mutate == 2) { cache_invalidate_all(&g_s.cache); settle(); }
	return ok;
}

/* Tiles of the level-0 composite that differ between two snapshots. */
static int changed_tiles(const uint8_t *a, const uint8_t *b) {
	const CompCache *c = &g_s.cache;
	int n = 0;
	for (int t = 0; t < c->tw * c->th; t++) {
		Rect r = rect_isect(tile_rect(t % c->tw, t / c->tw), whole());
		for (int y = r.y0; y < r.y1; y++) {
			size_t o = ((size_t)y * c->w + r.x0) * 4;
			if (memcmp(a + o, b + o, (size_t)rect_w(r) * 4)) { n++; break; }
		}
	}
	return n;
}

static bool check_command(const char *id, uint8_t *before, bool mutate, bool must_change) {
	settle();
	size_t bytes = (size_t)g_s.doc->w * g_s.doc->h * 4;
	memcpy(before, g_s.cache.lvl[0], bytes);
	if (mutate) { /* a command that composes on its own, then invalidates */
		cache_invalidate_all(&g_s.cache);
		cache_update(&g_s.cache, g_s.doc);
	}
	cmd_run(&g_s, id);
	if (!g_s.doc) return true;
	if (g_s.doc->w * g_s.doc->h * 4 != (int)bytes) return true; /* size changed: no tile comparison */
	cache_count_visible(&g_s.cache, whole());
	cache_update(&g_s.cache, g_s.doc);
	Work w = frame_work();
	bool ok = expect(w.composed == w.miss, "%s: %lld tiles composed, %lld were dirty", id, w.composed, w.miss);
	if (mutate) cache_invalidate(&g_s.cache, rect_make(0, 0, 1, 1));
	cache_update(&g_s.cache, g_s.doc);
	Work again = frame_work();
	ok = expect(again.composed == 0, "%s: second update composed %lld tiles, %lld allowed", id, again.composed, 0) && ok;
	if (mutate || g_quiet) return ok;
	int changed = changed_tiles(before, g_s.cache.lvl[0]);
	printf("  %-30s dirty %3lld  changed %3d\n", id, (long long)w.miss, changed);
	/* a command that should change pixels and changed none means the fixture no longer tests it */
	return expect(!must_change || changed > 0, "%s: %lld tiles changed, at least %lld expected (fixture too uniform?)", id, changed, 1) && ok;
}

/* ---------------- fixture: built through the real commands, varied where tiles matter ---------------- */

static void stroke(double x0, double y0, double x1, double y1, float r, float g, float b) {
	session_set_tool(&g_s, TOOL_BRUSH);
	g_s.fg[0] = r; g_s.fg[1] = g; g_s.fg[2] = b; g_s.fg[3] = 1;
	tool_down(&g_s, x0, y0, 1.0f, 0);
	for (int i = 1; i <= 24; i++) tool_move(&g_s, x0 + (x1 - x0) * i / 24.0, y0 + (y1 - y0) * i / 24.0, 1.0f, 0);
	tool_up(&g_s, x1, y1, 0);
}

static void build_document(void) {
	session_new_document(&g_s, 2000, 1300, 0, "work-budget");
	cmd_run(&g_s, "layer.new");
	stroke(40, 60, 1900, 1250, 0.9f, 0.2f, 0.1f);
	stroke(1950, 40, 300, 900, 0.1f, 0.5f, 0.9f);
	cmd_run(&g_s, "layer.new");
	stroke(500, 650, 1500, 700, 0.2f, 0.8f, 0.3f);
	g_s.brush.size = 40;
}

static void select_rect(double x0, double y0, double x1, double y1) {
	session_set_tool(&g_s, TOOL_RECT_MARQUEE);
	tool_down(&g_s, x0, y0, 1.0f, 0);
	tool_move(&g_s, x1, y1, 1.0f, 0);
	tool_up(&g_s, x1, y1, 0);
}

/* Order matters: an opaque full-layer fill early would hide everything below and every later
 * command would change nothing. "@sel" is not a command: it selects a rectangle with the marquee. */
static const struct { const char *id; bool must_change; } COMMANDS_TESTED[] = {
	{ "image.adjustments.invert", true }, { "edit.undo", true }, { "edit.redo", true },
	{ "image.adjustments.desaturate", true }, { "image.flipCanvasHorizontal", true },
	{ "image.flipCanvasVertical", true }, { "layer.duplicate", false }, { "layer.sendBackward", false },
	{ "layer.bringForward", false }, { "layer.clippingMask", false }, { "layer.clippingMask", false },
	{ "layer.new", false }, { "layer.mergeDown", false }, { "@sel", false },
	{ "edit.fillForeground", true }, { "edit.clear", true }, { "select.inverse", false },
	{ "select.deselect", false }, { "select.all", false }, { "select.deselect", false },
	{ "layer.delete", false }, { "color.swap", false }, { "edit.fillBackground", true },
	{ "layer.mask.hideAll", true }, { "layer.mask.toggle", true }, { "layer.mask.apply", true },
	{ "layer.adjustment.invert", true }, { "layer.adjustment.levels", false },
	{ "layer.flatten", false },
};

/* Every check must catch its own injected bug; otherwise the gate verifies nothing. */
static void self_check(uint8_t *buf) {
	g_quiet = true;
	struct { const char *name; bool caught; } r[] = {
		{ "idle", !check_idle(true) },
		{ "view read", !check_view_read(true) },
		{ "dab", !check_dab(1000, 640, true) },
		{ "command", !check_command("image.adjustments.invert", buf, true, false) },
		{ "move step", !check_move(buf, 1) },
		{ "move result", !check_move(buf, 2) },
		{ "move retained", !check_move(buf, 3) },
	};
	g_quiet = false;
	for (int i = 0; i < 7; i++)
		if (!r[i].caught) { printf("test_work_budget: FAIL the %s check did not catch its injected bug\n", r[i].name); g_fail++; }
}

int main(void) {
	_putenv_s("CPHOTO_LIVE_MOVE", "1"); /* the GUI default: a plain raster layer keeps its Move offset */
	par_init();
	trace_init();
	trace_set_enabled(true);
	session_init(&g_s, (Services){ 0 });
	build_document();
	uint8_t *buf = xmalloc((size_t)g_s.doc->w * g_s.doc->h * 4);
	self_check(buf);
	check_idle(false);
	check_view_read(false);
	check_dab(1000, 640, false);  /* inside one tile */
	check_dab(256, 256, false);   /* on a four-tile corner */
	check_dab(1999, 1299, false); /* on the document's last pixel */
	check_move(buf, 0);
	int ran = 0;
	printf("test_work_budget: per command (dirty tiles composed, tiles whose pixels changed)\n");
	for (size_t i = 0; i < sizeof COMMANDS_TESTED / sizeof *COMMANDS_TESTED; i++) {
		const char *id = COMMANDS_TESTED[i].id;
		if (strcmp(id, "@sel") == 0) { select_rect(300, 200, 1400, 1000); continue; }
		if (!cmd_enabled(&g_s, id)) { printf("  %-30s skipped (disabled)\n", id); continue; }
		check_command(id, buf, false, COMMANDS_TESTED[i].must_change);
		ran++;
	}
	if (ran < 15) { printf("test_work_budget: FAIL only %d commands ran; the fixture no longer exercises them\n", ran); g_fail++; }
	xfree(buf);
	if (g_fail) { printf("test_work_budget: %d failure(s)\n", g_fail); return 1; }
	printf("test_work_budget: OK, %d commands, 3 dabs and a move within budget, 7 injected bugs caught\n", ran);
	return 0;
}
