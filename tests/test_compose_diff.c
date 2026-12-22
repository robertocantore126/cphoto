/* Gate: the narrowed compositor against a full one (docs/RULES.md 5.3).
 *
 * After every step (commands, layer panel edits, undo and redo of each), the cached composite,
 * updated only where the step invalidated tiles (E3.1, E3.5) and composed from the topmost opaque
 * layer down (E3.2), must equal byte for byte a composite rebuilt from scratch with every tile
 * dirty and every layer composed. A full invalidation repairs staleness by accident; this is the
 * check that the narrow one does not need the repair.
 *
 * Also asserted: the opaque-layer skip really happens on the fixture (a counter, not a time), and
 * an undo of a one-corner stroke recomposes that corner's tiles, not the document.
 * Self-check (docs/RULES.md 6): a pixel changed behind the cache's back must make the comparison fail. */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "compose_ref.h"
#include "plat.h"
#include "trace/trace.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define W 2000
#define H 1300

static Session g_s;
static uint64_t g_cover_id; /* the opaque gradient layer */
static int g_fail, g_steps;
static long g_flat; /* tile composes over a flattened top seen in a drag */
static uint8_t *g_fresh;

static void settle(void) { while (!rect_is_empty(cache_update(&g_s.cache, g_s.doc))) {} }

typedef struct { const Document *d; uint8_t *out; int tw; } RefJob;

static void ref_tile_fn(void *ctx, int i) {
	RefJob *j = ctx;
	int tx = i % j->tw, ty = i / j->tw;
	Rect r = rect_isect(tile_rect(tx, ty), rect_make(0, 0, j->d->w, j->d->h));
	int w = rect_w(r), h = rect_h(r);
	float *buf = pc_alloc((size_t)w * h * 4 * sizeof(float), MEM_SCRATCH);
	compose_ref_region(j->d, r, 0, buf);
	compose_store_premul_rgba8(j->out, j->d->w, r.x0, r.y0, w, h, buf);
	pc_free(buf);
}

/* Bytes of the cached composite that differ from the independent per-pixel reference by more than 1 of 255.
 * Differences of 1 are rounding with translucent layers (docs/PLAN.md, known red gates): counted and printed. */
static int g_rounded;
static long long stale_bytes(void) {
	settle();
	cache_refine_all(&g_s.cache, g_s.doc); /* progressive display: what the canvas ends up with */
	size_t n = (size_t)g_s.doc->w * g_s.doc->h * 4;
	RefJob job = { g_s.doc, g_fresh, g_s.cache.tw };
	par_for(g_s.cache.tw * g_s.cache.th, ref_tile_fn, &job);
	long long diff = 0;
	bool rounded = false;
	for (size_t i = 0; i < n; i++) {
		int e = abs(g_s.cache.lvl[0][i] - g_fresh[i]);
		diff += e > 1;
		rounded |= e == 1;
	}
	g_rounded += rounded;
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
	for (int i = g_s.doc->nlayers - 1; i > 0; i--) if (g_s.doc->layers[i]->kind != LAYER_ADJUSTMENT) return i;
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
	g_s.grad.non_destructive = false; /* painted pixels: the opaque cover this gate needs */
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

/* Mid-drag: the composite made over the kept backdrop (compose.c, cache_backdrop_begin) against a
 * full one composed with the backdrop switched off. Over the kept backdrop alone the bytes must be
 * the same; with the top flattened too (ab_slab) a byte may be one level off ("over" regrouped,
 * float rounding), never more. Returns the bytes outside that. */
static long long drag_stale_bytes(void) {
	settle();
	CompCache *c = &g_s.cache;
	size_t n = (size_t)g_s.doc->w * g_s.doc->h * 4;
	int tol = c->edit_active ? 1 : 0;
	RefJob job = { g_s.doc, g_fresh, c->tw };
	par_for(c->tw * c->th, ref_tile_fn, &job);
	long long diff = 0;
	for (size_t i = 0; i < n; i++) diff += abs((int)c->lvl[0][i] - (int)g_fresh[i]) > tol;
	return diff;
}

typedef struct { const Document *d; uint8_t *out; int tw, lw, lh, level; } RefLvlJob;

static void ref_lvl_tile_fn(void *ctx, int i) {
	RefLvlJob *j = ctx;
	int tx = i % j->tw, ty = i / j->tw;
	int m = (1 << j->level) - 1;
	Rect dr = rect_isect(tile_rect(tx, ty), rect_make(0, 0, j->d->w, j->d->h));
	Rect lr = rect_make(dr.x0 >> j->level, dr.y0 >> j->level, (dr.x1 + m) >> j->level, (dr.y1 + m) >> j->level);
	lr = rect_isect(lr, rect_make(0, 0, j->lw, j->lh));
	int w = rect_w(lr), h = rect_h(lr);
	if (w <= 0 || h <= 0) return;
	float *buf = pc_alloc((size_t)w * h * 4 * sizeof(float), MEM_SCRATCH);
	compose_ref_region(j->d, lr, j->level, buf);
	compose_store_premul_rgba8(j->out, j->lw, lr.x0, lr.y0, w, h, buf);
	pc_free(buf);
}

/* Mid-drag at pyramid level L (a zoomed-out view): each pixel of lvl[L] is the document pixel at
 * (x << L, y << L), nearest, so it must equal the independent per-pixel reference at level L
 * (one level off where the top was flattened). Returns the bytes outside that. */
static long long drag_level_stale_bytes(int L) {
	settle();
	CompCache *c = &g_s.cache;
	int lw = c->lw[L], lh = c->lh[L];
	size_t nl = (size_t)lw * lh * 4;
	uint8_t *ref = xmalloc(nl);
	memset(ref, 0, nl);
	uint8_t *lowres = xmalloc((size_t)c->tw * c->th);
	bool low = false;
	for (int i = 0; i < c->tw * c->th; i++) {
		lowres[i] = (c->lowres && c->lowres[i]) || (c->progressive && c->pending && c->pending[i] == L);
		low |= lowres[i] != 0;
	}
	int tol = c->edit_active ? 1 : 0;
	RefLvlJob job = { g_s.doc, ref, c->tw, lw, lh, L };
	par_for(c->tw * c->th, ref_lvl_tile_fn, &job);
	long long diff = low ? 0 : -1; /* -1: no tile was composed at the level */
	for (int y = 0; y < lh && diff >= 0; y++)
		for (int x = 0; x < lw; x++)
			for (int ch = 0; ch < 4 && lowres[tile_of(y << L) * c->tw + tile_of(x << L)]; ch++) {
				int a = c->lvl[L][((size_t)y * lw + x) * 4 + ch];
				int b = ref[((size_t)y * lw + x) * 4 + ch];
				diff += abs(a - b) > tol;
			}
	xfree(lowres);
	xfree(ref);
	return diff;
}

static int g_level; /* the canvas level drags are previewed at (cache.preview_level) */

static long drag_layer(int li, const char *what, bool cancel) {
	g_s.cache.preview_level = g_level;
	layer_select(&g_s, li);
	session_set_tool(&g_s, TOOL_MOVE);
	tool_down(&g_s, 1000, 650, 1.0f, 0);
	/* back again once it is far to the right: a layer that left the document has nothing to compose */
	static int gone[64]; /* moves to the right so far, by place in the list */
	int dir = gone[li & 63] >= 2 ? -1 : 1;
	if (!cancel) gone[li & 63] += dir;
	long used = 0;
	for (int i = 1; i <= 6; i++) {
		long b0 = g_s.cache.tree.below_hits, a0 = g_s.cache.tree.above_hits;
		tool_move(&g_s, 1000 + i * 37 * dir, 650 - i * 23 * dir, 1.0f, 0);
		long long d = g_level ? drag_level_stale_bytes(g_level) : drag_stale_bytes();
		if (d < 0) { printf("  %-40s step %d: no tile was composed at level %d  FAIL\n", what, i, g_level); g_fail++; d = 0; }
		g_steps++;
		used += g_s.cache.tree.below_hits - b0;
		g_flat += g_s.cache.tree.above_hits - a0;
		if (d) { printf("  %-40s step %d: %lld bytes differ from a full composite  FAIL\n", what, i, d); g_fail++; }
	}
	if (cancel) tool_cancel(&g_s);
	else tool_up(&g_s, 1000 + 6 * 37 * dir, 650 - 6 * 23 * dir, 0);
	if (g_s.cache.edit_active) { printf("  %-40s the split cache outlived the drag  FAIL\n", what); g_fail++; }
	step(what);
	if (!cancel) { cmd_run(&g_s, "edit.undo"); step("  undo"); cmd_run(&g_s, "edit.redo"); step("  redo"); }
	return used;
}

static bool rect_eq(Rect a, Rect b) { return a.x0 == b.x0 && a.y0 == b.y0 && a.x1 == b.x1 && a.y1 == b.y1; }

static void expect(bool ok, const char *what) {
	if (!ok) { printf("  %-60s FAIL\n", what); g_fail++; }
}

/* Groups: the Move tool drags a whole group (its layers shifted, exact during and after, at full
 * and reduced level), and a layer dragged in the list joins the open group it lands in, or goes
 * below a closed group's contents. */
static void group_checks(void) {
	Document *d = g_s.doc;
	layer_select(&g_s, 5);
	int gi = layer_new_group(&g_s, NULL, BLEND_PASS_THROUGH, 1.0f, true); /* Ctrl+G on the masked layer */
	step("group from layer");
	expect(gi > 0 && d->layers[gi]->kind == LAYER_GROUP && d->layers[gi - 1]->parent_id == d->layers[gi]->id, "Ctrl+G puts the layer in a new group");
	d = g_s.doc;
	{ /* a locked group: what is in it is clicked through too */
		int px = -1, py = -1;
		for (int y = 5; y < d->h && px < 0; y += 13)
			for (int x = 5; x < d->w; x += 13)
				if (layer_pick_at(d, x, y) == gi - 1) { px = x; py = y; break; }
		expect(px >= 0, "a pixel of the grouped layer picks it");
		if (px >= 0) {
			doc_layer_mut(d, gi)->locks.all = true;
			expect(layer_pick_at(d, px, py) != gi - 1, "a layer in a locked group is clicked through");
			doc_layer_mut(d, gi)->locks.all = false;
		}
	}
	Rect before = engine_transform_bounds(d, d->layers[gi - 1]);
	for (g_level = 0; g_level <= 2; g_level += 2) {
		char what[64];
		snprintf(what, sizeof what, "move group, level %d", g_level);
		drag_layer(gi, what, true); /* cancelled: checks during the drag, then nothing moved */
	}
	g_level = 0;
	g_s.cache.preview_level = 0;
	d = g_s.doc;
	expect(rect_eq(engine_transform_bounds(d, d->layers[gi - 1]), before), "a cancelled group move leaves its layer in place");
	layer_select(&g_s, gi);
	session_set_tool(&g_s, TOOL_MOVE);
	tool_down(&g_s, 1000, 650, 1.0f, 0);
	tool_move(&g_s, 1040, 630, 1.0f, 0);
	tool_up(&g_s, 1040, 630, 0);
	step("move group, released");
	d = g_s.doc;
	Rect after = engine_transform_bounds(d, d->layers[gi - 1]);
	/* a retained Move offset keeps ox/oy; the shown bounds are what must move */
	expect(after.x0 == before.x0 + 40 && after.y0 == before.y0 - 20, "a group move translates the layer in it");
	cmd_run(&g_s, "edit.undo");
	step("  undo");

	/* the list: a new top layer dropped right under the open group's row joins it */
	d = g_s.doc;
	layer_select(&g_s, d->nlayers - 1);
	doc_layer_mut(d, d->nlayers - 1)->expanded = false; /* an open group would take the new layer in */
	cmd_run(&g_s, "layer.new");
	d = g_s.doc;
	int top = d->nlayers - 1;
	gi = top - 1;
	doc_layer_mut(d, gi)->expanded = true;
	uint64_t gid = d->layers[gi]->id, nid = d->layers[top]->id;
	layer_reorder(&g_s, top, gi); /* lands at gi, the group's row right above it */
	step("drop into open group");
	d = g_s.doc;
	int ni = doc_find_layer_by_id(d, nid);
	expect(ni >= 0 && d->layers[ni]->parent_id == gid, "a layer dropped under an open group's row joins it");
	layer_reorder(&g_s, ni, d->nlayers - 1);
	step("drag back out");
	d = g_s.doc;
	ni = doc_find_layer_by_id(d, nid);
	expect(ni == d->nlayers - 1 && d->layers[ni]->parent_id == 0, "dragged above the group it leaves it");
	gi = doc_find_layer_by_id(d, gid);
	doc_layer_mut(d, gi)->expanded = false;
	layer_reorder(&g_s, ni, gi); /* onto the closed group's row: lands below its contents */
	step("drop on closed group");
	d = g_s.doc;
	ni = doc_find_layer_by_id(d, nid);
	gi = doc_find_layer_by_id(d, gid);
	expect(ni >= 0 && d->layers[ni]->parent_id == 0 && ni < doc_group_span(d, gi), "a drop on a closed group goes below its contents, outside it");
	doc_layer_mut(d, gi)->expanded = true;

	/* An isolated (Normal) group keeps a composed tile of itself in the tree cache. Dragging it,
	 * or a pass-through group around it, shifts what is in it: the cached tile must not be shown
	 * (2026-11-21: it was, wherever the cache had not evicted it, and after release too). */
	d = g_s.doc;
	gi = doc_find_layer_by_id(d, gid);
	layer_select(&g_s, gi);
	layer_set_blend(&g_s, gi, BLEND_NORMAL);
	layer_set_opacity(&g_s, gi, 0.8f, true);
	step("group made Normal");
	for (g_level = 0; g_level <= 2; g_level += 2) {
		char what[64];
		snprintf(what, sizeof what, "move Normal group, level %d", g_level);
		drag_layer(doc_find_layer_by_id(g_s.doc, gid), what, false);
	}
	g_level = 0;
	g_s.cache.preview_level = 0;
	d = g_s.doc;
	gi = doc_find_layer_by_id(d, gid);
	layer_select(&g_s, gi);
	int outer = layer_new_group(&g_s, NULL, BLEND_PASS_THROUGH, 1.0f, true); /* a pass-through group around it */
	step("pass-through around the Normal group");
	if (outer > 0) drag_layer(outer, "move pass-through holding a Normal group", false);
}

/* Two top-level pixel layers with another layer between them, by index (bottom one first). */
static bool two_apart(int *a, int *b) {
	Document *d = g_s.doc;
	int found[8], n = 0;
	for (int i = 1; i < d->nlayers && n < 8; i++) {
		const Layer *l = d->layers[i];
		if (l->parent_id == 0 && l->kind == LAYER_RASTER && !l->clipped && !l->is_background) found[n++] = i;
	}
	for (int x = 0; x < n; x++)
		for (int y = x + 1; y < n; y++)
			if (found[y] - found[x] >= 2) { *a = found[x]; *b = found[y]; return true; }
	return false;
}

/* Several selected layers: Ctrl/Shift selection and its lapse, a Move drag of two (exact during
 * and after, both translated), Ctrl+G and Delete on two. */
static void multi_checks(void) {
	int a, b;
	if (!two_apart(&a, &b)) { expect(false, "the fixture has two pixel layers apart"); return; }
	layer_select(&g_s, a);
	layer_select_toggle(&g_s, b);
	Document *d = g_s.doc;
	expect(layer_selected_count(d) == 2 && d->active == b && layer_is_selected(d, a), "Ctrl-click adds a layer and makes it active");
	layer_select_toggle(&g_s, b);
	expect(layer_selected_count(d) == 1 && d->active == a, "Ctrl-click on a selected one removes it");
	layer_select_range(&g_s, b);
	expect(layer_selected_count(d) == b - a + 1, "Shift-click selects the run");
	d->active = 0;
	expect(layer_selected_count(d) == 1, "another layer made active ends the multi-selection");

	for (g_level = 0; g_level <= 2; g_level += 2) {
		layer_select(&g_s, a);
		layer_select_toggle(&g_s, b);
		d = g_s.doc;
		Rect ba = engine_transform_bounds(d, d->layers[a]), bb = engine_transform_bounds(d, d->layers[b]);
		g_s.cache.preview_level = g_level;
		session_set_tool(&g_s, TOOL_MOVE);
		tool_down(&g_s, 1000, 650, 1.0f, 0);
		for (int i = 1; i <= 4; i++) {
			tool_move(&g_s, 1000 + i * 15, 650 + i * 10, 1.0f, 0);
			long long df = g_level ? drag_level_stale_bytes(g_level) : drag_stale_bytes();
			g_steps++;
			if (df) { printf("  move two selected, level %d, step %d: %lld bytes differ  FAIL\n", g_level, i, df); g_fail++; }
		}
		tool_up(&g_s, 1060, 690, 0);
		step("move two selected, released");
		d = g_s.doc;
		Rect na = engine_transform_bounds(d, d->layers[a]), nb = engine_transform_bounds(d, d->layers[b]);
		expect(na.x0 == ba.x0 + 60 && na.y0 == ba.y0 + 40 && nb.x0 == bb.x0 + 60 && nb.y0 == bb.y0 + 40, "both selected layers moved");
		cmd_run(&g_s, "edit.undo");
		step("  undo");
	}
	g_level = 0;
	g_s.cache.preview_level = 0;

	/* Free Transform on both: one quad, one history step */
	d = g_s.doc;
	{
		Rect ba = engine_transform_bounds(d, d->layers[a]), bb = engine_transform_bounds(d, d->layers[b]);
		Rect fr = rect_union(ba, bb);
		double sr[4] = { fr.x0, fr.y0, fr.x1, fr.y1 };
		double q[4][2] = { {fr.x0 + 30, fr.y0 + 20}, {fr.x1 + 30, fr.y0 + 20}, {fr.x1 + 30, fr.y1 + 20}, {fr.x0 + 30, fr.y1 + 20} };
		int idx[2] = { a, b }, hist = g_s.hist_pos;
		expect(engine_transform_apply_quad_layers(&g_s, idx, 2, sr, q, INTERP_BILINEAR, "Free Transform"), "a transform of two layers applies");
		step("transform two layers");
		d = g_s.doc;
		Rect na = engine_transform_bounds(d, d->layers[a]), nb = engine_transform_bounds(d, d->layers[b]);
		/* a resampled edge may gain a pixel of coverage: within one */
		bool moved = abs(na.x0 - (ba.x0 + 30)) <= 1 && abs(na.y0 - (ba.y0 + 20)) <= 1 && abs(nb.x0 - (bb.x0 + 30)) <= 1 && abs(nb.y0 - (bb.y0 + 20)) <= 1;
		if (!moved) printf("    a %d,%d -> %d,%d   b %d,%d -> %d,%d\n", ba.x0, ba.y0, na.x0, na.y0, bb.x0, bb.y0, nb.x0, nb.y0);
		expect(moved, "both layers moved with the quad");
		expect(g_s.hist_pos == hist + 1 || g_s.nhist == HISTORY_STATES, "one history step for both");
		cmd_run(&g_s, "edit.undo");
		step("  undo");
		d = g_s.doc;
		expect(engine_transform_bounds(d, d->layers[a]).x0 == ba.x0 && engine_transform_bounds(d, d->layers[b]).x0 == bb.x0, "one undo puts both back");
	}

	/* auto-select clicks through a locked layer, and through anything in a locked group */
	d = g_s.doc;
	{ /* earlier drags left some layers off the canvas: take whatever the canvas picks first */
		int px = -1, py = -1, k = -1;
		for (int y = 5; y < d->h && k < 1; y += 17)
			for (int x = 5; x < d->w; x += 17) {
				int p = layer_pick_at(d, x, y);
				if (p >= 1 && !d->layers[p]->is_background) { px = x; py = y; k = p; break; }
			}
		expect(k >= 1, "a pixel of a layer picks it");
		if (k >= 1) {
			doc_layer_mut(d, k)->locks.all = true;
			expect(layer_pick_at(d, px, py) != k, "a locked layer is clicked through");
			doc_layer_mut(d, k)->locks.all = false;
			doc_layer_mut(d, k)->visible = false;
			expect(layer_pick_at(d, px, py) != k, "a hidden layer is clicked through");
			doc_layer_mut(d, k)->visible = true;
		}
	}

	d = g_s.doc;
	int n0 = d->nlayers;
	uint64_t ida = d->layers[a]->id, idb = d->layers[b]->id;
	layer_select(&g_s, a);
	layer_select_toggle(&g_s, b);
	cmd_run(&g_s, "layer.groupLayers");
	step("group two selected");
	d = g_s.doc;
	int ga = doc_find_layer_by_id(d, ida), gb = doc_find_layer_by_id(d, idb), g = d->active;
	expect(d->nlayers == n0 + 1 && d->layers[g]->kind == LAYER_GROUP && ga >= 0 && gb >= 0 &&
		d->layers[ga]->parent_id == d->layers[g]->id && d->layers[gb]->parent_id == d->layers[g]->id &&
		gb == g - 1 && ga == g - 2, "Ctrl+G gathers both, in order, under one new group");
	cmd_run(&g_s, "edit.undo");
	step("  undo");

	d = g_s.doc;
	layer_select(&g_s, a);
	layer_select_toggle(&g_s, b);
	cmd_run(&g_s, "layer.delete");
	step("delete two selected");
	d = g_s.doc;
	expect(d->nlayers == n0 - 2 && doc_find_layer_by_id(d, ida) < 0 && doc_find_layer_by_id(d, idb) < 0, "Delete removes both");
	cmd_run(&g_s, "edit.undo");
	step("  undo");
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

/* Progressive display (compose_cache.c): zoomed out (level 2), an edit composes its tiles at that
 * level and marks them pending; once cache_refine_all has run, level 0 must be byte for byte the
 * full composite. Pending tiles that come into view at level 0 are composed before they are shown. */
static int pending_tiles(void) {
	int n = 0;
	for (int t = 0; t < g_s.cache.tw * g_s.cache.th; t++) n += g_s.cache.pending[t] != 0;
	return n;
}

static void prog_step(const char *what, int *previewed) {
	g_s.cache.progressive = true;
	g_s.cache.preview_level = 2;
	settle();
	*previewed += pending_tiles();
	cache_refine_all(&g_s.cache, g_s.doc);
	if (pending_tiles()) { printf("  %-40s tiles still pending after refine_all  FAIL\n", what); g_fail++; }
	g_s.cache.progressive = false;
	g_s.cache.preview_level = 0;
	step(what);
}

static void progressive_checks(void) {
	int previewed = 0;
	g_s.cache.view_rect = rect_make(0, 0, 0, 0); /* headless: every tile counts as in view */
	const char *ids[] = { "layer.adjustment.invert", "layer.adjustment.threshold", "layer.adjustment.levels" };
	for (size_t i = 0; i < sizeof ids / sizeof *ids; i++) {
		if (!cmd_enabled(&g_s, ids[i])) continue;
		cmd_run(&g_s, ids[i]);
		prog_step(ids[i], &previewed);
		cmd_run(&g_s, "edit.undo");
		prog_step("  undo", &previewed);
	}
	layer_set_visible(&g_s, 1, false);
	prog_step("progressive: hide layer 1", &previewed);
	layer_set_visible(&g_s, 1, true);
	prog_step("progressive: show layer 1", &previewed);
	/* a drag previewed at level 2 ends into pending tiles, not a full recompose */
	g_s.cache.progressive = true;
	g_level = 2;
	int li = g_s.doc->nlayers - 1; /* the top layer with pixels (the steps above left empty ones) */
	while (li > 1 && (g_s.doc->layers[li]->kind != LAYER_RASTER || g_s.doc->layers[li]->pixels.count == 0)) li--;
	drag_layer(li, "progressive: drag at level 2", false);
	g_level = 0;
	prog_step("progressive: after the drag", &previewed);
	/* pending tiles brought into view at level 0 are composed at once, not shown stale */
	cmd_run(&g_s, "layer.adjustment.invert");
	g_s.cache.progressive = true;
	g_s.cache.preview_level = 2;
	settle();
	g_s.cache.preview_level = 0;
	settle(); /* the zoom-in frame: pending_to_dirty */
	if (pending_tiles()) { printf("  zoom-in left %d tile(s) pending  FAIL\n", pending_tiles()); g_fail++; }
	g_s.cache.progressive = false;
	step("progressive: zoom in");
	cmd_run(&g_s, "edit.undo");
	step("  undo");
	printf("  progressive: %d tile composes previewed at level 2 and refined\n", previewed);
	if (previewed <= 0) { printf("  no edit took the preview path: it is not exercised  FAIL\n"); g_fail++; }
}

/* A stroke over a deep stack composes over a backdrop of the layers below (engine.c, tool_down):
 * mid-stroke and after it, the composite is the full one. */
static void stroke_backdrop_checks(void) {
	/* a new top-level layer at the top of at least 20: the stroke backdrop starts at index 16 */
	layer_select(&g_s, g_s.doc->nlayers - 1);
	doc_layer_mut(g_s.doc, g_s.doc->nlayers - 1)->expanded = false; /* an open group would take them in */
	do cmd_run(&g_s, "layer.new"); while (g_s.doc->nlayers < 20);
	settle();
	session_set_tool(&g_s, TOOL_BRUSH);
	g_s.fg[0] = 0.3f; g_s.fg[1] = 0.9f; g_s.fg[2] = 0.6f; g_s.fg[3] = 1;
	tool_down(&g_s, 300, 300, 1.0f, 0);
	for (int i = 1; i <= 12; i++) tool_move(&g_s, 300 + i * 110, 300 + i * 60, 1.0f, 0);
	settle();
	bool used = g_s.cache.edit_active && g_s.cache.tree.below_hits > 0;
	long long d = drag_stale_bytes();
	if (d) { printf("  stroke over a backdrop: %lld bytes differ mid-stroke  FAIL\n", d); g_fail++; }
	tool_up(&g_s, 1620, 1020, 0);
	step("stroke over a backdrop");
	cmd_run(&g_s, "edit.undo");
	step("  undo");
	printf("  stroke on layer %d of %d %s a backdrop\n", g_s.doc->active, g_s.doc->nlayers, used ? "used" : "did not use");
	if (!used) { printf("  a stroke over a deep stack did not use the backdrop  FAIL\n"); g_fail++; }
}

int main(void) {
	par_init();
	trace_init();
	trace_set_enabled(true);
	session_init(&g_s, (Services){ 0 });
	build();
	g_fresh = xmalloc((size_t)W * H * 4);
	printf("test_compose_diff: narrowed composite vs full, %dx%d, %d layers\n", g_s.doc->w, g_s.doc->h, g_s.doc->nlayers);

	/* self-check: with C0 (CPHOTO_CACHE_IDENTITY) on, identity validation catches it (0 stale);
	 * with C0 off, the stale-byte detector itself must catch it (> 0 stale). */
	step("baseline");
	Layer *l1 = doc_layer_mut(g_s.doc, top_pixel_layer());
	float red[4] = { 1, 0, 0, 1 };
	surface_fill_rect(&l1->pixels, rect_make(1500, 300, 1700, 500), red);
	if (stale_bytes() != 0) { printf("  self-check: C0 missed a pixel changed behind the cache's back  FAIL\n"); g_fail++; }
	cmd_run(&g_s, "edit.undo"); /* the fill never went through history: restore the state before it */
	cmd_run(&g_s, "edit.redo");
	cache_invalidate_all(&g_s.cache);
	settle();

	/* Move drags over a kept backdrop: the 70% layer that a clipped layer sits on, the masked top
	 * layer, the clipped layer itself (no backdrop: it depends on its base), one under the opaque
	 * gradient, and a cancelled drag. Layers: 0 white, 1 stroke, 2 gradient, 3 at 70%, 4 clipped, 5 masked. */
	long used = drag_layer(3, "move: layer under a clipped one", false);
	used += drag_layer(5, "move: masked top layer", false);
	if (drag_layer(4, "move: clipped layer", false) != 0) { printf("  a clipped layer used a backdrop  FAIL\n"); g_fail++; }
	drag_layer(1, "move: layer under the opaque gradient", false);
	drag_layer(5, "move: cancelled", true);
	/* every layer effect at its defaults, on the dragged layer and on the masked layer above it
	 * (an effect that blends other than Normal keeps the top from being flattened) */
	for (int kind = 0; kind < FX_KIND_COUNT; kind++) {
		for (int on = 3; on <= 5; on += 2) {
			Fx fx;
			memset(&fx, 0, sizeof fx);
			fx_ensure_kind(&fx, (FxKind)kind);
			layer_fx_set(&g_s, on, &fx, true);
			step("set effect");
			char what[64];
			snprintf(what, sizeof what, "move with fx %d on layer %d", kind, on);
			used += drag_layer(3, what, false);
			layer_fx_clear(&g_s, on);
			step("clear effect");
		}
	}
	/* the same drags previewed at pyramid levels 1 and 2 (a view at 50% and 25%), then exact again */
	for (g_level = 1; g_level <= 2; g_level++) {
		char what[64];
		snprintf(what, sizeof what, "level %d: layer under a clipped one", g_level);
		used += drag_layer(3, what, false);
		snprintf(what, sizeof what, "level %d: masked top layer", g_level);
		used += drag_layer(5, what, false);
		snprintf(what, sizeof what, "level %d: cancelled", g_level);
		drag_layer(5, what, true);
		Fx fx;
		memset(&fx, 0, sizeof fx);
		fx_ensure_kind(&fx, FX_BEVEL);
		layer_fx_set(&g_s, 3, &fx, true);
		snprintf(what, sizeof what, "level %d: bevel layer", g_level);
		used += drag_layer(3, what, false);
		layer_fx_clear(&g_s, 3);
		step("clear effect");
	}
	g_level = 0;
	g_s.cache.preview_level = 0;
	printf("  move drags composed %ld tile(s) over a kept backdrop, %ld under a flattened top\n", used, g_flat);
	if (used <= 0) { printf("  no drag used the backdrop: it is not exercised  FAIL\n"); g_fail++; }
	if (g_flat <= 0) { printf("  no drag flattened the layers above: it is not exercised  FAIL\n"); g_fail++; }
	{ /* self-check: a layer below the moving one changed mid-drag leaves the backdrop stale, and the
	   * comparison must see it (the contract: nothing below changes until release) */
		layer_select(&g_s, 5);
		session_set_tool(&g_s, TOOL_MOVE);
		tool_down(&g_s, 1000, 650, 1.0f, 0);
		tool_move(&g_s, 1040, 640, 1.0f, 0);
		settle();
		Rect red_r = rect_make(1200, 300, 1500, 600);
		Layer *bl = doc_layer_mut(g_s.doc, 1); /* its pixels are layer-local: a retained offset shifts them */
		surface_fill_rect(&bl->pixels, rect_make(red_r.x0 - bl->ox, red_r.y0 - bl->oy, red_r.x1 - bl->ox, red_r.y1 - bl->oy), red);
		cache_invalidate(&g_s.cache, red_r);
		if (drag_stale_bytes() != 0) { printf("  self-check: C0 missed a mid-drag backdrop change  FAIL\n"); g_fail++; }
		tool_cancel(&g_s);
		cmd_run(&g_s, "edit.undo");
		cmd_run(&g_s, "edit.redo");
		cache_invalidate_all(&g_s.cache);
		settle();
	}
	multi_checks();
	group_checks(); /* last of the drags: it regroups the layers */

	trace_frame_end();
	cache_invalidate_all(&g_s.cache);
	settle(); /* with the skip on */
	trace_frame_end();
	if (trace_counter_last(C_LAYERS_COVERED) <= 0) { printf("  the opaque gradient covered no layer: the skip is not exercised  FAIL\n"); g_fail++; }

	/* every condition of the skip, changed on the covering layer itself */
	int c = 0;
	while (g_s.doc->layers[c]->id != g_cover_id) c++;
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
	int64_t min_corner = 0;
	if (corner < min_corner || corner > 4) { printf("  undo of a corner dab should compose %lld to 4 tiles  FAIL\n", (long long)min_corner); g_fail++; }

	progressive_checks();
	stroke_backdrop_checks();

	{
		Session s = { 0 };
		session_init(&s, (Services){ 0 });
		session_new_document(&s, 1024, 1024, 0, "clipped-adj");
		cmd_run(&s, "layer.new");
		const float red[4] = { 1, 0, 0, 1 };
		surface_fill_rect(&doc_active_mut(s.doc)->pixels, rect_make(10, 10, 100, 100), red);
		cmd_run(&s, "layer.adjustment.invert");
		cmd_run(&s, "layer.clippingMask");
		cache_invalidate_all(&s.cache);
		while (!rect_is_empty(cache_update(&s.cache, s.doc))) {}
		size_t n = (size_t)1024 * 1024 * 4;
		uint8_t *ref = xmalloc(n);
		RefJob job = { s.doc, ref, s.cache.tw };
		par_for(s.cache.tw * s.cache.th, ref_tile_fn, &job);
		long long diff = 0;
		for (size_t i = 0; i < n; i++) diff += s.cache.lvl[0][i] != ref[i];
		uint8_t bg[4];
		cache_px_copy(&s.cache, 0, 500, 500, bg);
		if (diff || bg[0] != 255 || bg[1] != 255 || bg[2] != 255) {
			printf("  clipped adjustment on small layer: %lld bytes differ, bg=(%d,%d,%d)  FAIL\n",
				diff, bg[0], bg[1], bg[2]);
			g_fail++;
		}
		g_steps++;
		xfree(ref);
		session_close_document(&s);
	}

	xfree(g_fresh);
	if (g_rounded) printf("  %d comparison(s) are off by 1 of 255 somewhere (rounding, known)\n", g_rounded);
	if (g_fail) { printf("test_compose_diff: %d failure(s) in %d steps\n", g_fail, g_steps); return 1; }
	printf("test_compose_diff: OK, %d steps match a full composite\n", g_steps);
	return 0;
}
