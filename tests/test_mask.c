/* Gate: layer masks (docs/RULES.md 6, differential gate). A mask must be the same coverage the
 * selection gives when it is created, painting into it must be undoable like pixels, applying it
 * must bake exactly the composite it produced, and a neutral mask must change nothing. Each check
 * that could silently pass carries an injected bug it must catch (docs/LEZIONI.md V3). */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "plat.h"
#include "trace/trace.h"
#include <stdio.h>

static Session g_s;
static int g_fail;

static void check(bool ok, const char *what) {
	printf("  %-64s %s\n", what, ok ? "ok" : "FAIL");
	if (!ok) g_fail++;
}

static void composite(const Session *s, float *out) { compose_region(s->doc, doc_bounds(s->doc), out); }
static size_t doc_floats(const Session *s) { return (size_t)s->doc->w * s->doc->h * 4; }

static float max_diff(const float *a, const float *b, size_t n) {
	float m = 0;
	for (size_t i = 0; i < n; i++) {
		float d = fabsf(a[i] - b[i]);
		if (d > m) m = d;
	}
	return m;
}

/* Every covered pixel the same colour: the "layer hidden" state, with a white background. */
static float max_from_white(const float *buf, size_t n) {
	float m = 0;
	for (size_t i = 0; i < n; i += 4) {
		for (int c = 0; c < 3; c++) m = fmax2(m, fabsf(buf[i + c] - 1.0f));
	}
	return m;
}

/* A white background with a coloured, opaque rectangle painted on a transparent layer: content that
 * varies where a mask decides. Built through the tools and the commands (RULES 6). */
static void fixture(void) {
	session_new_document(&g_s, 128, 96, 0, "mask-gate");
	cmd_run(&g_s, "layer.new");
	session_set_tool(&g_s, TOOL_BRUSH);
	g_s.brush.size = 90;
	g_s.brush.hardness = 1.0f;
	g_s.brush.spacing = 0.05f;
	g_s.fg[0] = 0.15f; g_s.fg[1] = 0.35f; g_s.fg[2] = 0.85f; g_s.fg[3] = 1;
	tool_down(&g_s, 64, 48, 1.0f, 0);
	tool_move(&g_s, 65, 48, 1.0f, 0);
	tool_up(&g_s, 65, 48, 0);
	g_s.fg[0] = 0.9f; g_s.fg[1] = 0.2f; g_s.fg[2] = 0.1f; g_s.fg[3] = 1; /* a second colour, not uniform */
	g_s.brush.size = 30;
	tool_down(&g_s, 40, 40, 1.0f, 0);
	tool_move(&g_s, 88, 60, 1.0f, 0);
	tool_up(&g_s, 88, 60, 0);
	cmd_run(&g_s, "select.deselect");
}

static void stroke(double x0, double y0, double x1, double y1, float v) {
	session_set_tool(&g_s, TOOL_BRUSH);
	g_s.fg[0] = g_s.fg[1] = g_s.fg[2] = v;
	g_s.fg[3] = 1;
	tool_down(&g_s, x0, y0, 1.0f, 0);
	for (int i = 1; i <= 16; i++) tool_move(&g_s, x0 + (x1 - x0) * i / 16.0, y0 + (y1 - y0) * i / 16.0, 1.0f, 0);
	tool_up(&g_s, x1, y1, 0);
}

static void select_rect(double x0, double y0, double x1, double y1) {
	session_set_tool(&g_s, TOOL_RECT_MARQUEE);
	tool_down(&g_s, x0, y0, 1.0f, 0);
	tool_move(&g_s, x1, y1, 1.0f, 0);
	tool_up(&g_s, x1, y1, 0);
}

static void test_neutral_and_hidden(void) {
	fixture();
	size_t n = doc_floats(&g_s);
	float *plain = malloc(n * sizeof *plain);
	composite(&g_s, plain);
	cmd_run(&g_s, "layer.mask.revealAll");
	const Layer *l = doc_active(g_s.doc);
	check(l->has_mask && l->mask_enabled, "Reveal All creates an enabled mask");
	float *got = malloc(n * sizeof *got);
	composite(&g_s, got);
	float d = max_diff(plain, got, n);
	check(d == 0.0f, "a Reveal All mask changes nothing (the check can fail)");
	if (d != 0.0f) printf("    max diff %.6f\n", d);
	cmd_run(&g_s, "layer.mask.toggle"); /* disable: still nothing */
	composite(&g_s, got);
	check(max_diff(plain, got, n) == 0.0f && !doc_active(g_s.doc)->mask_enabled, "disabling it changes nothing either");
	cmd_run(&g_s, "layer.mask.hideAll"); /* already has a mask: the command does nothing */
	composite(&g_s, got);
	check(max_diff(plain, got, n) == 0.0f, "Hide All on a layer that already has a mask is a no-op");
	free(plain);
	free(got);
}

static void test_hide_all(void) {
	fixture();
	cmd_run(&g_s, "layer.mask.hideAll");
	size_t n = doc_floats(&g_s);
	float *got = malloc(n * sizeof *got);
	composite(&g_s, got);
	check(max_from_white(got, n) < 1.5f / 255.0f, "a Hide All mask hides the layer everywhere (white background)");
	/* injected bug: the same comparison must fail without the mask */
	cmd_run(&g_s, "layer.mask.toggle");
	composite(&g_s, got);
	check(max_from_white(got, n) > 0.05f, "disabling the mask brings the layer back (the check can fail)");
	free(got);
}

static void test_from_selection(void) {
	fixture();
	size_t n = doc_floats(&g_s);
	float *plain = malloc(n * sizeof *plain);
	composite(&g_s, plain);
	select_rect(32, 24, 96, 72);
	cmd_run(&g_s, "layer.mask.revealAll"); /* with a selection: Reveal Selection */
	float *got = malloc(n * sizeof *got);
	composite(&g_s, got);
	/* a point covered by the layer but outside the selection: the mask must hide it */
	int outside = ((12 * 128) + 64) * 4, inside = ((48 * 128) + 64) * 4;
	check(fabsf(got[outside] - 1.0f) < 1.5f / 255.0f, "outside the selection the layer is hidden");
	check(max_diff(got + inside, plain + inside, 4) < 1.5f / 255.0f, "inside it the layer is untouched");
	/* the injected bug: that point had content before the mask, so a mask that did nothing shows */
	check(max_diff(plain + outside, got + outside, 4) > 0.05f, "it had content before the mask (the check can fail)");
	free(plain);
	free(got);
}

static void test_paint_and_undo(void) {
	fixture();
	cmd_run(&g_s, "layer.mask.revealAll");
	size_t n = doc_floats(&g_s);
	float *plain = malloc(n * sizeof *plain), *got = malloc(n * sizeof *got);
	composite(&g_s, plain);
	g_s.mask_edit = true;
	g_s.brush.size = 24; /* a band, so the rest of the layer stays visible */
	stroke(10, 48, 118, 48, 0.0f); /* black ink over the mask: hides a band */
	g_s.mask_edit = false;
	composite(&g_s, got);
	int band = ((48 * 128) + 40) * 4, kept = ((16 * 128) + 64) * 4;
	check(fabsf(got[band] - 1.0f) < 1.5f / 255.0f, "painting black on the mask hides that part of the layer");
	check(max_diff(got + kept, plain + kept, 4) < 1.5f / 255.0f, "the rest of the layer is untouched (the check can fail)");
	check(history_undo(&g_s), "the mask stroke is one undo step");
	composite(&g_s, got);
	check(max_diff(plain, got, n) < 1.5f / 255.0f, "undo restores the mask");
	check(history_redo(&g_s), "and redo reapplies it");
	composite(&g_s, got);
	check(fabsf(got[band] - 1.0f) < 1.5f / 255.0f, "redo hides the band again");
	free(plain);
	free(got);
}

static void test_apply(void) {
	fixture();
	cmd_run(&g_s, "layer.mask.revealAll");
	g_s.mask_edit = true;
	g_s.brush.size = 24;
	stroke(10, 40, 118, 40, 0.0f);
	g_s.mask_edit = false;
	size_t n = doc_floats(&g_s);
	float *masked = malloc(n * sizeof *masked), *got = malloc(n * sizeof *got);
	composite(&g_s, masked);
	Rect before = surface_tile_bounds(&doc_active(g_s.doc)->pixels);
	cmd_run(&g_s, "layer.mask.apply");
	const Layer *l = doc_active(g_s.doc);
	check(!l->has_mask, "Apply removes the mask");
	composite(&g_s, got);
	check(max_diff(masked, got, n) < 1.5f / 255.0f, "Apply bakes exactly the composite it produced");
	check(!rect_is_empty(before), "the layer still has its tiles (the check can fail)");
	free(masked);
	free(got);
}

static void test_adjustment_mask(void) {
	/* An adjustment layer has no pixels, so its mask must still cover the whole document: the part
	 * outside the selection must not be adjusted. */
	fixture();
	size_t n = doc_floats(&g_s);
	float *plain = malloc(n * sizeof *plain), *inverted = malloc(n * sizeof *inverted);
	float *got = malloc(n * sizeof *got);
	composite(&g_s, plain);
	cmd_run(&g_s, "layer.adjustment.invert");
	composite(&g_s, inverted);
	select_rect(32, 24, 96, 72);
	cmd_run(&g_s, "layer.mask.revealAll");
	composite(&g_s, got);
	int inside = ((48 * 128) + 64) * 4, outside = ((12 * 128) + 64) * 4;
	check(max_diff(got + inside, inverted + inside, 4) < 1.5f / 255.0f, "inside the mask an adjustment layer applies");
	check(max_diff(got + outside, plain + outside, 4) < 1.5f / 255.0f, "outside it the adjustment is cut (the check can fail)");
	free(plain);
	free(inverted);
	free(got);
}

static void test_roundtrip(void) {
	fixture();
	select_rect(20, 16, 108, 80);
	cmd_run(&g_s, "layer.mask.revealAll");
	g_s.mask_edit = true;
	stroke(0, 8, 128, 8, 0.0f);
	g_s.mask_edit = false;
	const wchar_t *path = L"obj\\test_mask.pcc";
	check(session_save_path(&g_s, path), "the document with a mask saves");
	uint64_t id = g_s.doc->id;
	check(session_open_path(&g_s, path), "it opens again");
	const Layer *l = doc_active(g_s.doc);
	check(g_s.doc->id != id && l && l->has_mask && l->mask_enabled, "the mask survives the round trip");
	if (l && l->has_mask) {
		float m0 = surface_sample0(&l->mask, 64, 40), m1 = surface_sample0(&l->mask, 4, 4);
		check(m0 > 0.5f && m1 < 0.5f, "its coverage is what it was (inside shown, outside hidden)");
	}
}

static void layer_px(const Layer *l, int x, int y, float out[4]) { surface_read_rgba_region(&l->pixels, rect_make(x, y, x + 1, y + 1), out); }

/* With the mask targeted, Fill, Invert and Clear go to the mask and leave the pixels alone, and a
 * canvas flip carries the mask with its layer (all found in the app, 2026-11-14). */
static void test_commands_on_mask(void) {
	fixture();
	size_t n = doc_floats(&g_s);
	float *got = malloc(n * sizeof *got);
	cmd_run(&g_s, "layer.mask.revealAll"); /* targets the mask, as clicking its thumbnail does */
	const Layer *l = doc_active(g_s.doc);
	float before[4], after[4];
	layer_px(l, 64, 48, before);
	composite(&g_s, got);
	check(max_from_white(got, n) > 0.1f, "the layer shows before the fill (the check can fail)");
	g_s.fg[0] = g_s.fg[1] = g_s.fg[2] = 0; g_s.fg[3] = 1;
	cmd_run(&g_s, "edit.fillForeground");
	l = doc_active(g_s.doc);
	layer_px(l, 64, 48, after);
	check(memcmp(before, after, sizeof before) == 0, "Fill with the mask targeted leaves the pixels alone");
	check(surface_sample0(&l->mask, 64, 48) == 0.0f, "...and fills the mask black");
	composite(&g_s, got);
	check(max_from_white(got, n) < 1.0f / 255.0f, "...which hides the layer");
	cmd_run(&g_s, "image.adjustments.invert");
	l = doc_active(g_s.doc);
	check(surface_sample0(&l->mask, 64, 48) == 1.0f, "Invert with the mask targeted inverts the mask");
	cmd_run(&g_s, "edit.fillForeground");
	select_rect(4, 4, 40, 40);
	g_s.bg[0] = g_s.bg[1] = g_s.bg[2] = 1; g_s.bg[3] = 1;
	cmd_run(&g_s, "edit.clear");
	cmd_run(&g_s, "select.deselect");
	l = doc_active(g_s.doc);
	check(surface_sample0(&l->mask, 20, 20) == 1.0f && surface_sample0(&l->mask, 100, 20) == 0.0f,
		"Clear with the mask targeted fills the selection with the background colour");
	cmd_run(&g_s, "image.flipCanvasHorizontal");
	l = doc_active(g_s.doc);
	check(surface_sample0(&l->mask, 127 - 20, 20) == 1.0f && surface_sample0(&l->mask, 20, 20) == 0.0f,
		"a canvas flip flips the mask with its layer");
	cmd_run(&g_s, "layer.adjustment.invert");
	cmd_run(&g_s, "layer.mask.revealAll");
	check(cmd_enabled(&g_s, "edit.fillForeground"), "an adjustment layer's targeted mask takes a fill");
	g_s.mask_edit = false;
	check(!cmd_enabled(&g_s, "edit.fillForeground"), "...its content does not (the check can fail)");
	check(!cmd_enabled(&g_s, "layer.mask.apply"), "Apply Layer Mask is off on an adjustment layer");
	cmd_run(&g_s, "layer.mask.delete");
	free(got);
}

int main(void) {
	par_init();
	trace_init();
	trace_set_enabled(true);
	_wsystem(L"mkdir obj 2>nul");
	session_init(&g_s, (Services){ 0 });
	printf("test_mask: layer masks\n");
	test_neutral_and_hidden();
	test_hide_all();
	test_from_selection();
	test_paint_and_undo();
	test_apply();
	test_adjustment_mask();
	test_commands_on_mask();
	test_roundtrip();
	session_close_document(&g_s);
	printf("test_mask: %s\n", g_fail ? "FAILED" : "OK");
	return g_fail ? 1 : 0;
}
