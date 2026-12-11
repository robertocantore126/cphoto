/* Gate: invariants every command and every tool must keep, checked by enumerating them from the
 * engine's own tables (COMMANDS, EXTRA_COMMANDS, Tool), so a command or tool added later is covered
 * without anyone remembering to add it here.
 *
 * Why enumerate: the bugs of the 2026-11-21 review were each one site of a rule that holds across
 * many (a setter that pushed history when nothing changed, a cancel that left a layer behind, mask
 * painting that ignored the selection pixel painting honoured, a file format that dropped a field
 * the other format kept). Each was written correct for the function at hand; the rule lived in no
 * one place. A check per rule over every member of the table is that place.
 *
 *  1. a command that changes the document leaves exactly one history step, one that changes nothing
 *     leaves none, and undo / redo of that step give back the document before / after exactly;
 *  2. a tool drag cancelled midway leaves the document as it was, with no history step;
 *  3. no tool changes the target layer's pixels, or its mask when the mask is targeted, outside the
 *     selection (TOOL_MOVE carries the selection's pixels: it is the one exception);
 *  4. a .pcc round trip gives back every layer: each one shown alone composes the same, and its
 *     stored properties read back.
 * Exceptions are listed with their reason; the gate fails on anything else. */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "doc_text.h"
#include "compose_ref.h"
#include "io.h"
#include "psd.h"
#include "plat.h"
#include "plat_dwrite_win32.h"
#include "trace/trace.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define W 160
#define H 120

static Session g_s;
static int g_fail, g_checked;

static void fail(const char *what, const char *who) {
	printf("  %-26s %s  FAIL\n", who, what);
	fflush(stdout);
	g_fail++;
}

/* ---------------- fingerprint of a document ---------------- */

static uint64_t fnv(uint64_t h, const void *p, size_t n) {
	const uint8_t *b = p;
	for (size_t i = 0; i < n; i++) { h ^= b[i]; h *= 0x100000001b3ULL; }
	return h;
}

static uint64_t surface_hash(uint64_t h, const Surface *s, int w, int ht, bool mask) {
	size_t n = (size_t)w * ht;
	float *buf = xmalloc(n * (mask ? 1 : 4) * sizeof(float));
	if (mask) surface_read_mask_region(s, rect_make(0, 0, w, ht), buf);
	else surface_read_rgba_region(s, rect_make(0, 0, w, ht), buf);
	for (size_t i = 0; i < n * (mask ? 1 : 4); i++) {
		uint16_t q = (uint16_t)(buf[i] * 4095.0f + 0.5f);
		h = fnv(h, &q, 2);
	}
	xfree(buf);
	return h;
}

/* Everything a document step can change that the user sees or that is saved. */
static uint64_t doc_fp(const Document *d) {
	uint64_t h = 0xcbf29ce484222325ULL;
	h = fnv(h, &d->w, sizeof d->w);
	h = fnv(h, &d->h, sizeof d->h);
	h = fnv(h, &d->mode, sizeof d->mode);
	h = fnv(h, &d->depth, sizeof d->depth);
	h = fnv(h, &d->nchannels, sizeof d->nchannels);
	h = fnv(h, d->icc_name, strlen(d->icc_name));
	h = fnv(h, &d->icc_size, sizeof d->icc_size);
	h = fnv(h, &d->nlayers, sizeof d->nlayers);
	h = fnv(h, &d->has_selection, sizeof d->has_selection);
	if (d->has_selection) h = surface_hash(h, &d->selection, d->w, d->h, true);
	for (int i = 0; i < d->nlayers; i++) {
		const Layer *l = d->layers[i];
		h = fnv(h, l->name, strlen(l->name));
		h = fnv(h, &l->kind, sizeof l->kind);
		h = fnv(h, &l->blend, sizeof l->blend);
		h = fnv(h, &l->opacity, sizeof l->opacity);
		h = fnv(h, &l->fill_opacity, sizeof l->fill_opacity);
		h = fnv(h, &l->visible, sizeof l->visible);
		h = fnv(h, &l->locks, sizeof l->locks);
		h = fnv(h, &l->clipped, sizeof l->clipped);
		h = fnv(h, &l->has_mask, sizeof l->has_mask);
		h = fnv(h, &l->mask_enabled, sizeof l->mask_enabled);
		h = fnv(h, &l->parent_id, sizeof l->parent_id);
		h = fnv(h, &l->ox, sizeof l->ox);
		h = fnv(h, &l->oy, sizeof l->oy);
		h = surface_hash(h, &l->pixels, d->w, d->h, false);
		if (l->has_mask) h = surface_hash(h, &l->mask, d->w, d->h, true);
	}
	/* Paths are saved and undoable (Make Work Path, Stroke Path...): field by field, no padding. */
	h = fnv(h, &d->npaths, sizeof d->npaths);
	h = fnv(h, &d->active_path, sizeof d->active_path);
	for (int i = 0; i < d->npaths; i++) {
		const PathData *p = d->paths[i];
		if (!p) continue;
		h = fnv(h, p->name, strlen(p->name));
		h = fnv(h, &p->fill_rule, sizeof p->fill_rule);
		h = fnv(h, &p->nsub, sizeof p->nsub);
		for (int k = 0; k < p->nsub; k++) {
			const PathSubpath *sp = &p->subs[k];
			h = fnv(h, &sp->n, sizeof sp->n);
			h = fnv(h, &sp->closed, sizeof sp->closed);
			h = fnv(h, &sp->op, sizeof sp->op);
			for (int j = 0; j < sp->n; j++) {
				const PathAnchor *a = &sp->pts[j];
				float f[6] = { a->ax, a->ay, a->ix, a->iy, a->ox, a->oy };
				bool b[3] = { a->has_in, a->has_out, a->smooth };
				h = fnv(h, f, sizeof f);
				h = fnv(h, b, sizeof b);
			}
		}
	}
	float *c = xmalloc((size_t)d->w * d->h * 4 * sizeof(float));
	compose_region(d, doc_bounds(d), c);
	for (size_t i = 0; i < (size_t)d->w * d->h * 4; i++) {
		uint16_t q = (uint16_t)(c[i] * 4095.0f + 0.5f);
		h = fnv(h, &q, 2);
	}
	xfree(c);
	return h;
}

/* ---------------- fixture ---------------- */

static void select_rect(double x0, double y0, double x1, double y1) {
	Tool t = g_s.tool;
	session_set_tool(&g_s, TOOL_RECT_MARQUEE);
	tool_down(&g_s, x0, y0, 1.0f, 0);
	tool_move(&g_s, x1, y1, 1.0f, 0);
	tool_up(&g_s, x1, y1, 0);
	session_set_tool(&g_s, t);
}

static void settle(void) {
	if (!g_s.doc) return;
	while (!rect_is_empty(cache_update(&g_s.cache, g_s.doc))) {}
}

/* Bytes of the cached composite that differ from an independent from-scratch composite. */
static long long stale_bytes(void) {
	if (!g_s.doc) return 0;
	settle();
	cache_refine_all(&g_s.cache, g_s.doc);
	int w = g_s.doc->w, h = g_s.doc->h;
	if (g_s.cache.w != w || g_s.cache.h != h || !g_s.cache.lvl[0]) return (long long)w * h * 4;
	size_t n = (size_t)w * h * 4;
	float *fbuf = xmalloc(n * sizeof(float));
	uint8_t *fresh = xmalloc(n);
	compose_ref_region(g_s.doc, rect_make(0, 0, w, h), 0, fbuf);
	compose_store_premul_rgba8(fresh, w, 0, 0, w, h, fbuf);
	long long diff = 0;
	for (size_t i = 0; i < n; i++) {
		if (g_s.cache.lvl[0][i] == fresh[i]) continue;
		/* a rounding tie is no staleness: the reference landing on k + 0.5 (59.500004 for blue over
		 * white in a 0.85 group) rounds either way by float order alone; anything else counts */
		float a = fclamp(fbuf[i | 3], 0.0f, 1.0f), v = fclamp(fbuf[i], 0.0f, 1.0f) * ((i & 3) == 3 ? 1.0f : a) * 255.0f;
		bool tie = abs((int)g_s.cache.lvl[0][i] - (int)fresh[i]) == 1 && fabsf(v - floorf(v) - 0.5f) < 1e-3f;
		diff += !tie;
	}
	xfree(fresh);
	xfree(fbuf);
	return diff;
}

static int g_fixture_n;

/* A white background, a pass-through group, a Normal group holding two coloured blocks (with mask)
 * and a clipped layer above it, plus an adjustment layer on top. The blocks layer is active.
 * with_sel leaves the left half selected. */
static void fixture(bool with_sel) {
	if (++g_fixture_n % 50 == 1 && getenv("INVARIANTS_TRACE")) {
		MemStats tot = { 0 }, mdoc = { 0 }, mtile = { 0 };
		PlatMemory pm = { 0 };
		pc_mem_total(&tot);
		pc_mem_stats(MEM_DOC, &mdoc);
		pc_mem_stats(MEM_TILE, &mtile);
		plat_process_memory(&pm);
		printf("  [mem #%d] live=%.1f MB (doc+tile=%.1f MB) private=%.1f MB peak=%.1f MB\n",
			g_fixture_n, tot.live / 1048576.0, (mdoc.live + mtile.live) / 1048576.0,
			pm.private_bytes / 1048576.0, pm.peak_private_bytes / 1048576.0);
		fflush(stdout);
	}
	session_new_document(&g_s, W, H, 0, "invariants");
	/* pass-through group with a painted child */
	cmd_run(&g_s, "layer.new");
	g_s.fg[0] = 0.2f; g_s.fg[1] = 0.7f; g_s.fg[2] = 0.4f; g_s.fg[3] = 1;
	select_rect(5, 70, 55, 115);
	cmd_run(&g_s, "edit.fillForeground");
	cmd_run(&g_s, "select.deselect");
	layer_new_group(&g_s, "PT Group", BLEND_PASS_THROUGH, 1.0f, true);
	/* Normal group with the active blocks layer (masked) and a clipped layer above it */
	cmd_run(&g_s, "layer.new");
	g_s.fg[0] = 0.8f; g_s.fg[1] = 0.2f; g_s.fg[2] = 0.1f; g_s.fg[3] = 1;
	select_rect(10, 10, 110, 60); /* off centre: a flip or rotation must change something */
	cmd_run(&g_s, "edit.fillForeground");
	g_s.fg[0] = 0.1f; g_s.fg[1] = 0.3f; g_s.fg[2] = 0.9f;
	select_rect(60, 50, 140, 100);
	cmd_run(&g_s, "edit.fillForeground");
	cmd_run(&g_s, "select.deselect");
	uint64_t blocks_id = doc_active(g_s.doc)->id;
	layer_add_mask(&g_s, false);
	g_s.mask_edit = false;
	int gi = layer_new_group(&g_s, "Normal Group", BLEND_NORMAL, 0.85f, true);
	if (gi >= 0) {
		uint64_t gid = g_s.doc->layers[gi]->id;
		int bi0 = doc_find_layer_by_id(g_s.doc, blocks_id);
		if (bi0 >= 0) layer_select(&g_s, bi0);
		cmd_run(&g_s, "layer.new");
		g_s.fg[0] = 0.95f; g_s.fg[1] = 0.85f; g_s.fg[2] = 0.1f; g_s.fg[3] = 1;
		select_rect(30, 25, 120, 45);
		cmd_run(&g_s, "edit.fillForeground");
		cmd_run(&g_s, "select.deselect");
		doc_active_mut(g_s.doc)->parent_id = gid;
		cmd_run(&g_s, "layer.clippingMask");
		int gi2 = doc_find_layer_by_id(g_s.doc, gid);
		if (gi2 >= 0) layer_select(&g_s, gi2);
	}
	cmd_run(&g_s, "layer.adjustment.levels");
	int bi = doc_find_layer_by_id(g_s.doc, blocks_id);
	if (bi >= 0) layer_select(&g_s, bi);
	g_s.mask_edit = false;
	g_s.fg[0] = 0.0f; g_s.fg[1] = 0.6f; g_s.fg[2] = 0.2f;
	g_s.bg[0] = 1.0f; g_s.bg[1] = 1.0f; g_s.bg[2] = 0.0f; g_s.bg[3] = 1;
	if (with_sel) select_rect(0, 0, W / 2, H);
	history_push(&g_s, "fixture"); /* undo stops here */
	settle();
	cache_refine_all(&g_s.cache, g_s.doc);
}

/* ---------------- 1. commands and history ---------------- */

/* Commands whose job is history or the session itself, or that need a file or a dialog. */
static bool skip_command(const char *id) {
	static const char *const prefixes[] = { "edit.undo", "edit.redo", "edit.stepBackward", "edit.stepForward",
		"history.", "file.", "window.", "view.", "help.", "edit.preferences" };
	for (size_t k = 0; k < sizeof prefixes / sizeof *prefixes; k++)
		if (!strncmp(id, prefixes[k], strlen(prefixes[k]))) return true;
	return false;
}

/* AI commands (ONNX inference, ~6 s each): keep in the enumeration but run once (without selection). */
static bool is_ai_command(const char *id) {
	return !strcmp(id, "select.subject");
}

static void check_command(const Command *c, bool with_sel) {
	if (skip_command(c->id)) return;
	if (with_sel && is_ai_command(c->id)) {
		printf("  %-26s skipped: AI command (already checked without selection)\n", c->id);
		return;
	}
	fixture(with_sel);
	if (c->enabled && !c->enabled(&g_s)) return;
	char who[96];
	snprintf(who, sizeof who, "%s%s", c->id, with_sel ? " (sel)" : "");
	uint64_t before = doc_fp(g_s.doc);
	int pos = g_s.hist_pos;
	uint64_t t0 = plat_ticks();
	cmd_run(&g_s, c->id);
	double ms = (double)(plat_ticks() - t0) * 1000.0 / (double)plat_tick_freq();
	if (ms > 2000.0) { printf("  %-26s took %.0f ms\n", who, ms); fflush(stdout); }
	if (!g_s.doc) { fail("closed the document", who); return; }
	g_checked++;
	uint64_t after = doc_fp(g_s.doc);
	int pushes = g_s.hist_pos - pos;
	if (after == before && pushes > 0) { fail("changed nothing but left a history step", who); return; }
	if (pushes > 1) { char m[64]; snprintf(m, sizeof m, "left %d history steps for one command", pushes); fail(m, who); return; }
	if (after != before && pushes == 0) { fail("changed the document with no history step (undo cannot reach it)", who); return; }
	long long sb = stale_bytes();
	if (sb) { char m[80]; snprintf(m, sizeof m, "cached composite has %lld stale bytes", sb); fail(m, who); return; }
	if (pushes == 1) {
		history_undo(&g_s);
		if (doc_fp(g_s.doc) != before) { fail("undo does not give back the document before it", who); return; }
		sb = stale_bytes();
		if (sb) { char m[80]; snprintf(m, sizeof m, "after undo, cached composite has %lld stale bytes", sb); fail(m, who); return; }
		history_redo(&g_s);
		if (doc_fp(g_s.doc) != after) { fail("redo does not give back the document after it", who); return; }
		sb = stale_bytes();
		if (sb) { char m[80]; snprintf(m, sizeof m, "after redo, cached composite has %lld stale bytes", sb); fail(m, who); return; }
	}
}

/* ---------------- 2 and 3. tools ---------------- */

static bool tool_is_view_only(Tool t) { return t == TOOL_HAND || t == TOOL_ZOOM || t == TOOL_ROTATE_VIEW; }

/* Tools that commit immediately on mouse-down (as in Photoshop), so a cancel after the press cannot undo them. */
static bool tool_acts_on_press(Tool t) { return t == TOOL_BUCKET || t == TOOL_WAND; }

static bool test_rasterize(void *app, const TextData *td, float doc_dpi,
	uint8_t **out_rgba, int *out_w, int *out_h, int *out_x, int *out_y) {
	(void)app;
	return plat_text_rasterize(td, doc_dpi, out_rgba, out_w, out_h, out_x, out_y);
}

static const char *layer_kind_name(LayerKind k) {
	switch (k) {
	case LAYER_RASTER:     return "raster";
	case LAYER_GROUP:      return "group";
	case LAYER_ADJUSTMENT: return "adjustment";
	case LAYER_FILL:       return "fill";
	case LAYER_TEXT:       return "text";
	case LAYER_SHAPE:      return "shape";
	case LAYER_SMART:      return "smart";
	default:               return "?";
	}
}

/* Fixture with the active layer being of LayerKind k (with a mask so mask_edit can be tested). */
static void fixture_kind(LayerKind k, bool with_sel) {
	fixture(false);
	if (k == LAYER_GROUP) {
		for (int i = 0; i < g_s.doc->nlayers; i++)
			if (g_s.doc->layers[i]->kind == LAYER_GROUP) { layer_select(&g_s, i); break; }
		if (!doc_active(g_s.doc)->has_mask) layer_add_mask(&g_s, false);
	} else if (k == LAYER_ADJUSTMENT) {
		for (int i = 0; i < g_s.doc->nlayers; i++)
			if (g_s.doc->layers[i]->kind == LAYER_ADJUSTMENT) { layer_select(&g_s, i); break; }
		if (!doc_active(g_s.doc)->has_mask) layer_add_mask(&g_s, false);
	} else if (k == LAYER_FILL) {
		layer_select(&g_s, g_s.doc->nlayers - 1);
		float teal[4] = { 0.1f, 0.6f, 0.6f, 1.0f };
		layer_new_fill(&g_s, FILL_SOLID, teal, NULL, 0, 1.0f, 0.0f);
		if (!doc_active(g_s.doc)->has_mask) layer_add_mask(&g_s, false);
	} else if (k == LAYER_TEXT) {
		layer_select(&g_s, g_s.doc->nlayers - 1);
		TextData td;
		text_data_init(&td);
		text_set_plain(&td, "Hi");
		td.x = 20.0f; td.y = 20.0f;
		layer_new_text(&g_s, &td);
		text_data_free(&td);
		if (!doc_active(g_s.doc)->has_mask) layer_add_mask(&g_s, false);
	} else if (k == LAYER_SHAPE) {
		layer_select(&g_s, g_s.doc->nlayers - 1);
		ShapeData sd = { 0 };
		sd.kind = SHAPE_RECT; sd.x = 20.0f; sd.y = 20.0f; sd.w = 100.0f; sd.h = 60.0f;
		sd.fill_kind = 1; sd.fill_rgb[0] = 0.2f; sd.fill_rgb[1] = 0.8f; sd.fill_rgb[2] = 0.3f; sd.fill_rgb[3] = 1.0f;
		layer_new_shape(&g_s, &sd, "Shape");
		if (!doc_active(g_s.doc)->has_mask) layer_add_mask(&g_s, false);
	} else if (k == LAYER_SMART) {
		layer_convert_to_smart(&g_s, g_s.doc->active);
		if (!doc_active(g_s.doc)->has_mask) layer_add_mask(&g_s, false);
	}
	g_s.mask_edit = false;
	if (with_sel) select_rect(0, 0, W / 2, H);
	history_push(&g_s, "fixture");
	settle();
	cache_refine_all(&g_s.cache, g_s.doc);
}

/* down, a few moves across the selection edge, then cancel: nothing may remain */
static void check_cancel(Tool t, LayerKind lk) {
	if (tool_acts_on_press(t)) return;
	fixture_kind(lk, true);
	char who[96];
	snprintf(who, sizeof who, "tool %s [%s]", tool_name(t), layer_kind_name(lk));
	uint64_t before = doc_fp(g_s.doc);
	int pos = g_s.hist_pos, n = g_s.doc->nlayers;
	session_set_tool(&g_s, t);
	tool_down(&g_s, 40, 40, 1.0f, 0);
	for (int k = 1; k <= 4; k++) tool_move(&g_s, 40 + k * 20, 40 + k * 10, 1.0f, 0);
	tool_cancel(&g_s);
	g_checked++;
	if (g_s.hist_pos != pos) fail("a cancelled drag left a history step", who);
	else if (g_s.doc->nlayers != n) fail("a cancelled drag left a layer behind", who);
	else if (doc_fp(g_s.doc) != before) fail("a cancelled drag changed the document", who);
}

/* the layer (or its mask) outside the selection, by id: the tool may make or pick another layer */
static uint64_t outside_fp(uint64_t id, bool mask) {
	int i = doc_find_layer_by_id(g_s.doc, id);
	if (i < 0) return 0;
	const Layer *l = g_s.doc->layers[i];
	Rect out = rect_make(W / 2 + 2, 0, W, H); /* the selection is the left half; 2 px for antialiasing */
	size_t n = (size_t)rect_w(out) * rect_h(out);
	float *buf = xmalloc(n * 4 * sizeof(float));
	uint64_t h = 0xcbf29ce484222325ULL;
	if (mask) surface_read_mask_region(&l->mask, out, buf), n = n * 1;
	else surface_read_rgba_region(&l->pixels, out, buf), n = n * 4;
	for (size_t k = 0; k < n; k++) { uint16_t q = (uint16_t)(buf[k] * 4095.0f + 0.5f); h = fnv(h, &q, 2); }
	xfree(buf);
	return h;
}

static void check_selection(Tool t, LayerKind lk, bool mask) {
	if (t == TOOL_MOVE) return; /* it carries the selected pixels where the drag ends: outside, by design */
	fixture_kind(lk, true);
	g_s.mask_edit = mask;
	uint64_t id = g_s.doc->layers[g_s.doc->active]->id;
	uint64_t before = outside_fp(id, mask);
	char who[96];
	snprintf(who, sizeof who, "tool %s [%s]%s", tool_name(t), layer_kind_name(lk), mask ? " (mask)" : "");
	session_set_tool(&g_s, t);
	/* a drag from inside the selection to well outside it, and a click outside */
	tool_down(&g_s, 30, 60, 1.0f, 0);
	for (int k = 1; k <= 8; k++) tool_move(&g_s, 30 + k * 15, 60 + k * 3, 1.0f, 0);
	tool_up(&g_s, 150, 84, 0);
	if (t != TOOL_CROP && g_s.doc && g_s.doc->w == W) {
		tool_down(&g_s, 120, 30, 1.0f, 0);
		tool_up(&g_s, 120, 30, 0);
	}
	tool_cancel(&g_s);
	if (!g_s.doc || g_s.doc->w != W || g_s.doc->h != H) return; /* crop: the canvas is another one */
	g_checked++;
	if (outside_fp(id, mask) != before) fail(mask ? "changed the mask outside the selection" : "changed pixels outside the selection", who);
}

/* ---------------- 4. filters ---------------- */

static void check_filter(FilterKind k, bool mask) {
	fixture(true);
	g_s.mask_edit = mask;
	uint64_t id = doc_active(g_s.doc)->id;
	uint64_t before_doc = doc_fp(g_s.doc);
	uint64_t before_out = outside_fp(id, mask);
	int pos = g_s.hist_pos;
	FilterExParams p;
	filter_ex_defaults(k, &p);
	char who[96], err[128] = { 0 };
	snprintf(who, sizeof who, "filter %s%s", filter_ex_name(k), mask ? " (mask)" : "");
	bool ok = engine_filter_apply(&g_s, &p, true, err, sizeof err);
	g_checked++;
	if (!ok) { fail(err[0] ? err : "engine_filter_apply returned false", who); return; }
	if (outside_fp(id, mask) != before_out) {
		fail(mask ? "changed the mask outside the selection" : "changed pixels outside the selection", who);
		return;
	}
	if (g_s.hist_pos - pos != 1) {
		char m[64];
		snprintf(m, sizeof m, "pushed %d history steps (expected 1)", g_s.hist_pos - pos);
		fail(m, who);
		return;
	}
	history_undo(&g_s);
	if (doc_fp(g_s.doc) != before_doc) fail("undo does not give back the document before it", who);
}

/* ---------------- 5. .pcc round trip ---------------- */

static void rich_document(void) {
	fixture(false);
	cmd_run(&g_s, "select.deselect");
	/* a mask hidden where it has no tiles, as Select and Mask makes */
	Layer *l = doc_active_mut(g_s.doc);
	float hidden[1] = { 0 }, shown[1] = { 1 };
	surface_free(&l->mask);
	surface_init(&l->mask, pf_make(MODE_GRAYSCALE, SAMPLE_U8, false), hidden);
	surface_fill_rect(&l->mask, rect_make(20, 20, 120, 100), shown);
	layer_set_blend(&g_s, g_s.doc->active, BLEND_MULTIPLY);
	layer_set_fill(&g_s, g_s.doc->active, 0.7f, true);
	/* select top-level layer before adding more top-level layers and groups */
	layer_select(&g_s, g_s.doc->nlayers - 1);
	/* a clipped layer, in a Normal group at reduced opacity */
	cmd_run(&g_s, "layer.new");
	g_s.fg[0] = 0.9f; g_s.fg[1] = 0.9f; g_s.fg[2] = 0.1f;
	select_rect(0, 30, W, 70);
	cmd_run(&g_s, "edit.fillForeground");
	cmd_run(&g_s, "select.deselect");
	cmd_run(&g_s, "layer.clippingMask");
	int gi = layer_new_group(&g_s, NULL, BLEND_NORMAL, 0.6f, true);
	if (gi >= 0) layer_set_blend(&g_s, gi, BLEND_SCREEN);
	/* a hidden layer, a locked one, a fill layer */
	cmd_run(&g_s, "layer.new");
	select_rect(100, 0, W, 40);
	cmd_run(&g_s, "edit.fillForeground");
	cmd_run(&g_s, "select.deselect");
	layer_set_visible(&g_s, g_s.doc->active, false);
	cmd_run(&g_s, "layer.new");
	select_rect(0, 90, 50, H);
	cmd_run(&g_s, "edit.fillBackground");
	cmd_run(&g_s, "select.deselect");
	doc_layer_mut(g_s.doc, g_s.doc->active)->locks.pixels = true;
	float teal[4] = { 0.1f, 0.6f, 0.6f, 1 };
	layer_new_fill(&g_s, FILL_SOLID, teal, NULL, 0, 1.0f, 0.0f);
	layer_set_opacity(&g_s, g_s.doc->active, 0.25f, true);
}

/* the composite of d with only layer i (and the groups around it) visible */
static void solo(Document *d, int i, float *out) {
	bool *was = xmalloc(sizeof(bool) * (size_t)d->nlayers);
	for (int k = 0; k < d->nlayers; k++) was[k] = d->layers[k]->visible;
	for (int k = 0; k < d->nlayers; k++) {
		bool on = k == i || (d->layers[k]->kind == LAYER_GROUP && doc_is_descendant(d, i, d->layers[k]->id));
		if (d->layers[k]->visible != on) doc_layer_mut(d, k)->visible = on;
	}
	compose_region(d, doc_bounds(d), out);
	for (int k = 0; k < d->nlayers; k++)
		if (d->layers[k]->visible != was[k]) doc_layer_mut(d, k)->visible = was[k];
	xfree(was);
}

static void check_pcc_roundtrip(void) {
	rich_document();
	Document *a = doc_clone(g_s.doc);
	const wchar_t *path = L"obj\\test_invariants.pcc";
	char err[256];
	if (!io_save(a, path, 90, err, sizeof err)) { fail(err, ".pcc save"); doc_free(a); return; }
	Document *b = io_open(path, err, sizeof err);
	if (!b) { fail(err, ".pcc open"); doc_free(a); return; }
	if (b->nlayers != a->nlayers) { fail("the layer count changed", ".pcc round trip"); doc_free(a); doc_free(b); return; }
	size_t n = (size_t)W * H * 4;
	float *ca = xmalloc(n * sizeof(float)), *cb = xmalloc(n * sizeof(float));
	for (int i = 0; i < a->nlayers; i++) {
		const Layer *x = a->layers[i], *y = b->layers[i];
		char who[96];
		snprintf(who, sizeof who, ".pcc layer %d \"%s\"", i, x->name);
		g_checked++;
		int px = doc_find_layer_by_id(a, x->parent_id), py = doc_find_layer_by_id(b, y->parent_id);
		if (strcmp(x->name, y->name) || x->kind != y->kind || x->blend != y->blend || x->opacity != y->opacity ||
			x->fill_opacity != y->fill_opacity || x->visible != y->visible || memcmp(&x->locks, &y->locks, sizeof x->locks) ||
			x->clipped != y->clipped || x->has_mask != y->has_mask || x->mask_enabled != y->mask_enabled || px != py ||
			(x->has_mask && x->mask.defbytes[0] != y->mask.defbytes[0])) {
			fail("a stored property reads back different", who);
			continue;
		}
		solo(a, i, ca);
		solo(b, i, cb);
		float worst = 0;
		for (size_t k = 0; k < n; k++) worst = fmax2(worst, fabsf(ca[k] - cb[k]));
		if (worst > 1.5f / 255.0f) { char m[80]; snprintf(m, sizeof m, "shown alone it composes differently (%.3f)", worst); fail(m, who); }
	}
	xfree(ca); xfree(cb);
	doc_free(a); doc_free(b);
}

static void check_psd_roundtrip(bool psb) {
	const char *ext = psb ? ".psb" : ".psd";
	const wchar_t *path = psb ? L"obj\\test_invariants.psb" : L"obj\\test_invariants.psd";
	rich_document();
	Document *a = doc_clone(g_s.doc);
	char err[256];
	if (!psd_save(a, path, psb, err, sizeof err)) { fail(err, ext); doc_free(a); return; }
	Document *b = io_open(path, err, sizeof err);
	if (!b) { fail(err, ext); doc_free(a); return; }
	if (b->nlayers != a->nlayers) { fail("the layer count changed", ext); doc_free(a); doc_free(b); return; }
	size_t n = (size_t)W * H * 4;
	float *ca = xmalloc(n * sizeof(float)), *cb = xmalloc(n * sizeof(float));
	for (int i = 0; i < a->nlayers; i++) {
		const Layer *x = a->layers[i], *y = b->layers[i];
		char who[96];
		snprintf(who, sizeof who, "%s layer %d \"%s\"", ext, i, x->name);
		g_checked++;
		bool rasterized_in_psd = (x->kind == LAYER_TEXT || x->kind == LAYER_SHAPE ||
			x->kind == LAYER_FILL || x->kind == LAYER_SMART);
		int px = doc_find_layer_by_id(a, x->parent_id), py = doc_find_layer_by_id(b, y->parent_id);
		if (strcmp(x->name, y->name) || (!rasterized_in_psd && x->kind != y->kind) ||
			x->blend != y->blend || fabsf(x->opacity - y->opacity) > 1.5f / 255.0f ||
			fabsf(x->fill_opacity - y->fill_opacity) > 1.5f / 255.0f || x->visible != y->visible ||
			memcmp(&x->locks, &y->locks, sizeof x->locks) || x->clipped != y->clipped ||
			x->has_mask != y->has_mask || x->mask_enabled != y->mask_enabled || px != py ||
			(x->has_mask && x->mask.defbytes[0] != y->mask.defbytes[0])) {
			char m[160];
			snprintf(m, sizeof m, "property mismatch (kind %d/%d blend %d/%d op %.2f/%.2f fill %.2f/%.2f vis %d/%d clip %d/%d mask %d/%d/%d/%d parent %d/%d)",
				x->kind, y->kind, x->blend, y->blend, x->opacity, y->opacity, x->fill_opacity, y->fill_opacity,
				x->visible, y->visible, x->clipped, y->clipped, x->has_mask, y->has_mask,
				x->has_mask ? x->mask.defbytes[0] : -1, y->has_mask ? y->mask.defbytes[0] : -1, px, py);
			fail(m, who);
			continue;
		}
		solo(a, i, ca);
		solo(b, i, cb);
		float worst = 0;
		for (size_t k = 0; k < n; k++) worst = fmax2(worst, fabsf(ca[k] - cb[k]));
		if (worst > 1.5f / 255.0f) { char m[80]; snprintf(m, sizeof m, "shown alone it composes differently (%.3f)", worst); fail(m, who); }
	}
	xfree(ca); xfree(cb);
	doc_free(a); doc_free(b);
}

/* Async background refinement: kicking the worker, calling cache_update while it runs (as WM_TIMER
 * repaints do) must not cancel it, must deliver the refined rect, and must match compose_ref_region. */
static void check_async_refine(void) {
	session_new_document(&g_s, 512, 512, 0, "async_refine");
	cmd_run(&g_s, "layer.new");
	g_s.fg[0] = 0.8f; g_s.fg[1] = 0.2f; g_s.fg[2] = 0.1f; g_s.fg[3] = 1.0f;
	select_rect(20, 20, 480, 480);
	cmd_run(&g_s, "edit.fillForeground");
	cmd_run(&g_s, "select.deselect");
	g_s.cache.progressive = true;
	g_s.cache.preview_level = 2;
	g_s.cache.view_rect = rect_make(0, 0, 512, 512);
	cache_invalidate_all(&g_s.cache);
	cache_update(&g_s.cache, g_s.doc);
	g_checked++;
	if (!cache_refine_pending(&g_s.cache)) { fail("expected pending tiles after zoomed-out compose", "async refine"); return; }
	cache_async_kick(&g_s.cache, g_s.doc);
	Rect got = rect_make(0, 0, 0, 0);
	for (int iter = 0; iter < 500; iter++) {
		got = rect_union(got, cache_update(&g_s.cache, g_s.doc));
		if (!cache_async_busy(&g_s.cache) && !cache_refine_pending(&g_s.cache)) break;
		if (!cache_async_busy(&g_s.cache) && cache_refine_pending(&g_s.cache))
			cache_async_kick(&g_s.cache, g_s.doc);
		plat_sleep(2);
	}
	got = rect_union(got, cache_update(&g_s.cache, g_s.doc));
	if (cache_refine_pending(&g_s.cache)) { fail("async worker did not finish refining pending tiles", "async refine"); return; }
	if (rect_is_empty(got)) { fail("cache_update never returned the refined rect", "async refine"); return; }
	long long sb = stale_bytes();
	if (sb) { char m[80]; snprintf(m, sizeof m, "async refined composite has %lld stale bytes", sb); fail(m, "async refine"); }
}

/* Quick Selection on a 512x512 flat two-colour image must finish quickly (< 2 s). */
static void check_quick_select_flat(void) {
	session_new_document(&g_s, 512, 512, 0, "qs_flat");
	float blue[4] = { 0.1f, 0.3f, 0.8f, 1.0f };
	surface_fill_rect(&doc_active_mut(g_s.doc)->pixels, rect_make(0, 0, 256, 512), blue);
	float pts[4] = { 100.0f, 200.0f, 160.0f, 260.0f };
	uint64_t t0 = plat_ticks();
	op_quick_select(g_s.doc, g_s.doc->layers[g_s.doc->active], pts, 2, 24.0f, false, SEL_NEW);
	double ms = (double)(plat_ticks() - t0) * 1000.0 / (double)plat_tick_freq();
	g_checked++;
	if (ms > 2000.0) {
		char m[64];
		snprintf(m, sizeof m, "took %.0f ms (> 2000 ms)", ms);
		fail(m, "quick_select flat 512x512");
	}
}

static int64_t live_doc_tile_bytes(void) {
	MemStats d = { 0 }, t = { 0 };
	pc_mem_stats(MEM_DOC, &d);
	pc_mem_stats(MEM_TILE, &t);
	return d.live + t.live;
}

static void check_filters_par_eq_serial(void) {
	int w = 128, h = 96;
	size_t n = (size_t)w * (size_t)h;
	float *in = xmalloc(n * 4 * sizeof(float));
	float *out_s = xmalloc(n * 4 * sizeof(float));
	float *out_p = xmalloc(n * 4 * sizeof(float));
	for (int y = 0; y < h; y++)
		for (int x = 0; x < w; x++) {
			float *p = in + ((size_t)y * w + x) * 4;
			p[0] = (float)((x * 7 + y * 3) & 255) / 255.0f;
			p[1] = (float)((x * 5 + y * 11) & 255) / 255.0f;
			p[2] = (float)((x * 13 + y * 2) & 255) / 255.0f;
			p[3] = ((x + y) % 17 == 0) ? 0.5f : 1.0f;
		}
	FilterPass fs = { in, out_s, w, h, 0, 0, 0, 0, w, h };
	FilterPass fp = { in, out_p, w, h, 0, 0, 0, 0, w, h };
	for (int k = 0; k < FILTER_KIND_COUNT; k++) {
		FilterExParams ep;
		filter_ex_defaults((FilterKind)k, &ep);
		filter_set_par_override(0);
		filter_ex_apply(&ep, &fs, w, h, 0, 0);
		filter_set_par_override(1);
		filter_ex_apply(&ep, &fp, w, h, 0, 0);
		g_checked++;
		if (memcmp(out_s, out_p, n * 4 * sizeof(float)) != 0)
			fail("parallel filter output differs from serial", filter_ex_name((FilterKind)k));
	}
	LiqField lf;
	liq_field_init(&lf, 0, 0, w, h);
	liq_field_dab(&lf, LIQ_FORWARD_WARP, 64, 48, 12, -8, 40, 50, 80, 50);
	filter_set_par_override(0);
	filter_liquify_apply(&lf, &fs);
	filter_set_par_override(1);
	filter_liquify_apply(&lf, &fp);
	g_checked++;
	if (memcmp(out_s, out_p, n * 4 * sizeof(float)) != 0)
		fail("parallel liquify output differs from serial", "liquify");
	liq_field_free(&lf);
	filter_set_par_override(-1);
	xfree(in); xfree(out_s); xfree(out_p);
}

int main(void) {
	par_init();
	trace_init();
	_wsystem(L"mkdir obj 2>nul");
	Services sv = { 0 };
	sv.rasterize_text = test_rasterize;
	session_init(&g_s, sv);
	fixture(false);
	session_close_document(&g_s);
	int64_t base_mem = live_doc_tile_bytes();
	printf("test_invariants: every command, every tool (all layer kinds), every filter, .pcc/.psd/.psb\n");
	for (int pass = 0; pass < 2; pass++) {
		for (int i = 0; i < COMMAND_COUNT; i++) check_command(&COMMANDS[i], pass == 1);
		for (int i = 0; i < EXTRA_COMMAND_COUNT; i++) check_command(&EXTRA_COMMANDS[i], pass == 1);
	}
	static const LayerKind kinds[] = {
		LAYER_RASTER, LAYER_TEXT, LAYER_SHAPE, LAYER_FILL, LAYER_ADJUSTMENT, LAYER_SMART, LAYER_GROUP
	};
	for (size_t ki = 0; ki < sizeof kinds / sizeof *kinds; ki++) {
		for (int t = 0; t < TOOL_COUNT; t++) {
			if (tool_is_view_only((Tool)t)) continue;
			if (getenv("INVARIANTS_TRACE")) { printf("  .. %s [%s]\n", tool_name((Tool)t), layer_kind_name(kinds[ki])); fflush(stdout); }
			check_cancel((Tool)t, kinds[ki]);
			check_selection((Tool)t, kinds[ki], false);
			check_selection((Tool)t, kinds[ki], true);
		}
	}
	check_quick_select_flat();
	check_async_refine();
	for (int k = 0; k < FILTER_KIND_COUNT; k++) {
		check_filter((FilterKind)k, false);
		check_filter((FilterKind)k, true);
	}
	check_filters_par_eq_serial();
	check_pcc_roundtrip();
	check_psd_roundtrip(false);
	check_psd_roundtrip(true);
	session_close_document(&g_s);
	g_checked++;
	int64_t end_mem = live_doc_tile_bytes();
	if (end_mem > base_mem + 1024 * 1024) {
		char m[96];
		snprintf(m, sizeof m, "MEM_DOC+MEM_TILE grew from %lld to %lld bytes", (long long)base_mem, (long long)end_mem);
		fail(m, "document close leak");
	}
	plat_ai_shutdown();
	printf("test_invariants: %s, %d checks\n", g_fail ? "FAILED" : "OK", g_checked);
	return g_fail ? 1 : 0;
}
