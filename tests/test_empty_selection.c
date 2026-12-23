/* Gate: a selection command that leaves nothing selected turns the selection off, also on a picture large enough for
 * its pixels to be computed later. One that stays on with nothing in it is invisible, and every tool then does nothing. */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "ops.h"
#include "raster_defer.h"
#include "trace/trace.h"
#include <stdio.h>
#include <string.h>

enum { W = 2400, H = 2000 };
static Session S;
static Document *g_doc;
static int g_fail;

static void check(bool ok, const char *what) {
	printf("  %-72s %s\n", what, ok ? "ok" : "FAIL");
	if (!ok) g_fail++;
}

/* One red pixel in the corner of a grey picture: a colour range that finds only it has to look at every tile. */
static void make_doc(void) {
	g_doc = doc_new(W, H, MODE_RGB, SAMPLE_U8, NULL, "empty selection");
	Layer l; layer_init(&l, g_doc, "grey");
	float grey[4] = { 0.4f, 0.5f, 0.6f, 1 }, red[4] = { 1, 0, 0, 1 };
	surface_fill_rect(&l.pixels, rect_make(0, 0, W, H), grey);
	surface_write_pixel(&l.pixels, W - 3, H - 3, red);
	doc_insert_layer(g_doc, g_doc->nlayers, &l);
}

static void start(Rect sel) {
	defer_fill_stop();
	session_set_document(&S, doc_clone(g_doc), "Open");
	layer_select(&S, S.doc->nlayers - 1);
	if (rect_is_empty(sel)) return;
	sel_rect(S.doc, sel, SEL_NEW);
	history_push(&S, "Select");
}

/* Does a fill change any pixel? */
static bool fill_works(void) {
	float blue[4] = { 0, 0, 1, 1 };
	Surface before; surface_clone(&before, &doc_active(S.doc)->pixels);
	engine_fill_advanced(&S, 0, blue, 1.0f, BLEND_NORMAL, false, 1.0f, 0.0f);
	const Surface *now = &doc_active(S.doc)->pixels;
	bool changed = false;
	for (int y = 5; y < H && !changed; y += 10) for (int x = 5; x < W && !changed; x += 10) {
		float a[4], b[4];
		surface_read_rgba(&before, x, y, a); surface_read_rgba(now, x, y, b);
		changed = memcmp(a, b, sizeof a) != 0;
	}
	surface_free(&before);
	return changed;
}

static void expect(const char *what, bool active) {
	char msg[96];
	bool on = S.doc->has_selection;
	snprintf(msg, sizeof msg, active ? "%s: stays selected" : "%s: nothing selected, a fill works", what);
	check(active ? on && !rect_is_empty(sel_bounds(S.doc)) : !on && fill_works(), msg);
	if (active) return;
	history_undo(&S); history_undo(&S);
	snprintf(msg, sizeof msg, "%s: undo brings the old selection back", what);
	if (S.hist_pos > 0) check(S.doc->has_selection && !rect_is_empty(sel_bounds(S.doc)), msg);
}

int main(void) {
	printf("test_empty_selection\n");
	par_init(); trace_init();
	session_init(&S, (Services){ 0 });
	S.sv.polls = true;
	make_doc();
	const Rect none = rect_make(0, 0, 0, 0), strip = rect_make(0, 100, W, 130), big = rect_make(100, 100, W - 100, H - 100);
	ColorRangeOptions green = { CR_SAMPLED, { 0, 1, 0 }, 10.0f, false, 100.0f, false };
	ColorRangeOptions red = { CR_SAMPLED, { 1, 0, 0 }, 10.0f, false, 100.0f, false };

	/* the check below sees the fault: a selection that is on with nothing in it */
	start(none);
	S.doc->has_selection = true;
	tile_pin_mut(surface_tile_mut(&S.doc->selection, 0, 0));
	tile_unpin_mut(surface_tile_get(&S.doc->selection, 0, 0));
	check(!fill_works(), "self-check: an empty selection that stays on blocks a fill");

	start(strip); engine_select_contract(&S, 40, false); expect("contract to nothing", false);
	start(strip); engine_select_smooth(&S, 30); expect("smooth to nothing", false);
	start(none); engine_select_color_range(&S, &green); check(!S.doc->has_selection && fill_works(), "color range, no match: nothing selected, a fill works");
	start(big); engine_select_color_range(&S, &green); expect("color range inside a selection, no match", false);
	start(big); engine_select_contract(&S, 12, false); expect("contract", true);
	start(big); engine_select_smooth(&S, 8); expect("smooth", true);
	start(big); engine_select_expand(&S, 12); expect("expand", true);
	start(big); engine_select_border(&S, 10); expect("border", true);
	start(big); engine_select_feather(&S, 20, false); expect("feather", true);
	start(none); engine_select_color_range(&S, &red); expect("color range, one pixel matches", true);

	defer_fill_stop();
	printf(g_fail ? "test_empty_selection: %d FAILED\n" : "test_empty_selection: OK\n", g_fail);
	return g_fail ? 1 : 0;
}
