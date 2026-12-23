/* Gate: every filter, adjustment, scripted operation and menu command, on a 3000 x 3000 layer and with a selection,
 * returns before its pixels are made: a frame or so, never the time of the whole picture. A new command is in
 * those tables, so it is here without being added. When one fails: raster_defer.h (surface_defer_op for a pixel that
 * needs its surroundings, surface_defer_whole for one that needs the picture), docs/RULES.md 4.
 * --all prints the time of each. */
#define PC_MEM_TAG MEM_MISC
#include "private_clipboard.h"
#include "engine.h"
#include "adjust_params.h"
#include "filters_params.h"
#include "io.h"
#include "json.h"
#include "llm.h"
#include "llm_selftest.h"
#include "raster_defer.h"
#include "trace/trace.h"
#include <stdio.h>
#include <string.h>

enum { SIDE = 3000, TRIES = 3 };
static const double SLOW_MS = 25.0; /* what does the whole layer at once takes 60 ms and more here, the others less than 10 */

/* Known to take the time of the whole picture, and why that is left. The list only shrinks: one that no longer does fails too. */
typedef struct { const char *id, *why; } Known;
static const char OUTLINE[] = "a selection: its outline is drawn, and read by the next tool, at once";
static const Known KNOWN[] = {
	{ "select.modify.expand", OUTLINE },
	{ "select.modify.contract", OUTLINE },
	{ "select.modify.border", OUTLINE },
	{ "select.modify.smooth", OUTLINE },
	{ "select.modify.feather", OUTLINE },
	{ "select.colorRange", OUTLINE },
	{ "select.selectAndMask", OUTLINE },
	{ "select.grow", OUTLINE },
	{ "select.similar", OUTLINE },
	{ "select.loadSelection", OUTLINE },
	{ "select.convertToShape", OUTLINE },
	{ "select.makeWorkPath", OUTLINE },
	{ "image.trim", "where the picture ends decides the size of the canvas" },
	{ "edit.paste", "the pixels come from the clipboard, all at once" },
	{ "edit.pasteInPlace", "as edit.paste" },
	{ "edit.pasteSpecial.pasteInPlace", "as edit.paste" },
	{ "edit.pasteSpecial.pasteOutside", "as edit.paste" },
	{ NULL, NULL }
};

static Session S;
static Document *g_base;
static int g_fail, g_ran, g_all;
static bool g_seen[sizeof KNOWN / sizeof KNOWN[0]], g_slow[sizeof KNOWN / sizeof KNOWN[0]];

static double ms_since(uint64_t t) { return (double)(plat_ticks() - t) * 1000.0 / (double)plat_tick_freq(); }

static Document *base_doc(void) {
	float white[4] = { 1, 1, 1, 1 };
	Document *d = doc_new(SIDE, SIDE, MODE_RGB, SAMPLE_U8, white, "fast");
	Layer l;
	layer_init(&l, d, "picture");
	uint32_t r = 1;
	for (int ty = 0; ty <= tile_of(SIDE - 1); ty++)
		for (int tx = 0; tx <= tile_of(SIDE - 1); tx++) {
			uint8_t *p = tile_pin_mut(surface_tile_mut(&l.pixels, tx, ty));
			for (int k = 0; k < TILE_SIZE * TILE_SIZE; k++, p += 4) {
				int x = tx * TILE_SIZE + k % TILE_SIZE, y = ty * TILE_SIZE + k / TILE_SIZE;
				bool in = x >= 40 && y >= 40 && x < SIDE - 40 && y < SIDE - 40;
				r = r * 1664525u + 1013904223u;
				p[0] = in ? (uint8_t)((x >> 4) ^ (r >> 29)) : 0; p[1] = in ? (uint8_t)(y >> 4) : 0; p[2] = in ? (uint8_t)(r >> 26) : 0; p[3] = in ? 255 : 0;
			}
			tile_unpin_mut(surface_tile_get(&l.pixels, tx, ty));
		}
	doc_insert_layer(d, d->nlayers, &l);
	return d;
}

static void fresh(bool sel) {
	defer_fill_stop();
	session_set_document(&S, doc_clone(g_base), "Open");
	layer_select(&S, S.doc->nlayers - 1);
	if (sel) sel_rect(S.doc, rect_make(SIDE / 8, SIDE / 8, SIDE * 7 / 8, SIDE * 7 / 8), SEL_NEW);
}

/* What is tried: it says whether it applied to this document. */
typedef bool (*Try)(const void *ctx, double *ms);

static double best(Try run, const void *ctx, bool *applied) {
	double least = 1e9, ms;
	for (int i = 0; i < TRIES && (i == 0 || least > SLOW_MS); i++) {
		if (i > 0) for (int k = 0; k < 200 && defer_whole_busy(); k++) plat_sleep(20); /* the last one still working on the cores */
		if (!run(ctx, &ms)) { *applied = false; return 0; }
		if (ms < least) least = ms;
	}
	*applied = true;
	return least;
}

static void judge(const char *kind, const char *id, Try run, const void *ctx) {
	bool applied;
	double ms = best(run, ctx, &applied);
	if (!applied) return;
	g_ran++;
	if (g_all) printf("%8.1f ms  %s %s\n", ms, kind, id);
	for (int i = 0; KNOWN[i].id; i++) if (!strcmp(KNOWN[i].id, id)) { g_seen[i] = true; g_slow[i] |= ms > SLOW_MS / 2; return; }
	if (ms <= SLOW_MS) return;
	g_fail++;
	fprintf(stderr, "FAIL: %s %s took %.0f ms before it returned: it made the whole picture (see the head of this file)\n", kind, id, ms);
}

/* ---- the tables ---- */

typedef struct { const char *id, *args; bool sel, smart; } OpTry;

static bool run_op(const void *vp, double *ms) {
	const OpTry *o = vp;
	char err[300] = "";
	fresh(o->sel);
	if (o->smart) layer_convert_to_smart(&S, S.doc->active);
	JsonVal *v = json_parse(o->args, strlen(o->args), err, sizeof err);
	if (!v || !llm_op_find(o->id)) { json_free(v); return false; }
	uint64_t t = plat_ticks();
	bool ok = llm_op_run(&S, o->id, v, err, sizeof err);
	*ms = ms_since(t);
	json_free(v);
	return ok;
}

typedef struct { const char *id; bool sel; } CmdTry;

static bool run_cmd(const void *vp, double *ms) {
	const CmdTry *c = vp;
	fresh(c->sel);
	if (!cmd_enabled(&S, c->id)) return false;
	uint64_t t = plat_ticks();
	cmd_run(&S, c->id);
	*ms = ms_since(t);
	return true;
}

static bool left_out(const char *id) { /* files, windows, the end of the program */
	static const char *const HEAD[] = { "file.", "window", "help" }, *const PART[] = { "quit", "exit", "purge", "ubject" /* runs a model, when one is installed */ };
	for (int i = 0; i < 3; i++) if (!strncmp(id, HEAD[i], strlen(HEAD[i]))) return true;
	for (int i = 0; i < 4; i++) if (strstr(id, PART[i])) return true;
	return false;
}

static void filters(bool sel, bool smart) {
	for (int k = 0; k < FILTER_KIND_COUNT; k++) {
		const FilterSpec *sp = k == FILTER_GALLERY ? NULL : filter_spec((FilterKind)k);
		if (sp) judge(smart ? "smart filter" : sel ? "filter in a selection" : "filter", sp->id, run_op, &(OpTry){ sp->id, "{}", sel, smart });
	}
}

static void adjustments(void) {
	for (int i = 0; i < adjust_spec_count(); i++) {
		char id[96];
		snprintf(id, sizeof id, "image.adjustments.%s", adjust_spec_at(i)->key);
		judge("adjustment", id, run_op, &(OpTry){ id, "{}", i & 1, false });
	}
}

static void operations(void) {
	for (int i = 0; i < ST_NCASES; i++) {
		const StCase *c = &ST_CASES[i];
		if (c->tool || c->fixture == FX_NONE || c->fixture >= FX_FX || strstr(c->args, "%TMP%") || strstr(c->args, "path") || left_out(c->name)) continue;
		judge("operation", c->name, run_op, &(OpTry){ c->name, c->args, c->fixture == FX_SEL, false });
	}
}

static void commands(bool own_clipboard) {
	for (int q = 0; q < 2; q++) {
		const Command *c = q ? EXTRA_COMMANDS : COMMANDS;
		for (int i = 0, n = q ? EXTRA_COMMAND_COUNT : COMMAND_COUNT; i < n; i++) {
			const char *id = c[i].id;
			if (!id || left_out(id) || (!own_clipboard && (strstr(id, "copy") || strstr(id, "cut") || strstr(id, "paste") || strstr(id, "Paste") || strstr(id, "Cut")))) continue;
			for (int sel = 0; sel < 2; sel++) judge(sel ? "command with a selection" : "command", id, run_cmd, &(CmdTry){ id, sel });
		}
	}
}

/* ---- the check itself ---- */

static bool run_whole(const void *ctx, double *ms) { /* a command written the slow way: its result is there when it returns */
	(void)ctx;
	fresh(false);
	uint64_t t = plat_ticks();
	Layer *l = doc_active_mut(S.doc);
	Rect r = doc_bounds(S.doc);
	size_t n = (size_t)rect_area(r) * 4;
	float *px = xmalloc(n * sizeof(float));
	surface_read_rgba_region(&l->pixels, r, px);
	for (size_t i = 0; i < n; i++) px[i] = 1.0f - px[i];
	surface_write_rgba_region(&l->pixels, r, px);
	xfree(px);
	*ms = ms_since(t);
	return true;
}

int main(int argc, char **argv) {
	bool own = private_clipboard(); /* before anything else: Copy and Cut are tried too */
	g_all = argc > 1 && !strcmp(argv[1], "--all");
	par_init(); trace_init(); io_init();
	session_init(&S, (Services){ 0 });
	S.sv.polls = true;
	g_base = base_doc();
	bool applied;
	double slow = best(run_whole, NULL, &applied);
	if (slow <= SLOW_MS) { fprintf(stderr, "FAIL: a command that makes the whole picture took %.0f ms: the limit of %.0f no longer tells it\n", slow, SLOW_MS); return 1; }
	filters(false, false);
	filters(true, false);
	filters(false, true);
	adjustments();
	operations();
	commands(own);
	for (int i = 0; KNOWN[i].id; i++) {
		if (g_seen[i] && g_slow[i]) continue;
		g_fail++;
		fprintf(stderr, "FAIL: %s is in the list of slow commands and %s: take it out\n", KNOWN[i].id, g_seen[i] ? "is quick now" : "no longer exists");
	}
	if (g_ran < 300) { fprintf(stderr, "FAIL: only %d commands were tried\n", g_ran); g_fail++; }
	defer_fill_stop();
	if (g_fail) { fprintf(stderr, "test_fast_path: %d failure(s) of %d\n", g_fail, g_ran); return 1; }
	printf("test_fast_path: PASS (%d tried, the slow way takes %.0f ms)%s\n", g_ran, slow, own ? "" : ", without the clipboard");
	return 0;
}
