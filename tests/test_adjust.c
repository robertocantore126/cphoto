/* Gate: adjustment layers (docs/RULES.md 6, differential gate). An adjustment layer must composite
 * to the same pixels as the destructive command that computes the same thing, a neutral adjustment
 * must change nothing, and the curves must honour the points Photoshop pins. Every check below
 * carries an injected bug it must catch: the comparison is shown failing on purpose first, so a
 * comparison that cannot fail never counts as green (docs/LEZIONI.md V3). */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "plat.h"
#include "trace/trace.h"
#include <stdio.h>

static Session g_s;
static int g_fail;

static void check(bool ok, const char *what) {
	printf("  %-62s %s\n", what, ok ? "ok" : "FAIL");
	if (!ok) g_fail++;
}

/* The composite of the whole document, straight RGBA. */
static void composite(const Session *s, float *out) {
	compose_region(s->doc, doc_bounds(s->doc), out);
}

static size_t doc_pixels(const Session *s) { return (size_t)s->doc->w * s->doc->h * 4; }

static float max_diff(const float *a, const float *b, size_t n) {
	float m = 0;
	for (size_t i = 0; i < n; i++) {
		float d = fabsf(a[i] - b[i]);
		if (d > m) m = d;
	}
	return m;
}

/* A document with a white background, a coloured layer and a two-colour stroke: content that
 * varies where the adjustments decide, through the commands (RULES 6, fixtures from the real door). */
static void fixture(void) {
	session_new_document(&g_s, 128, 96, 0, "adjust-gate");
	g_s.fg[0] = 0.80f; g_s.fg[1] = 0.25f; g_s.fg[2] = 0.10f; g_s.fg[3] = 1;
	cmd_run(&g_s, "layer.new");
	cmd_run(&g_s, "edit.fillForeground");
	session_set_tool(&g_s, TOOL_BRUSH);
	g_s.brush.size = 40;
	g_s.fg[0] = 0.1f; g_s.fg[1] = 0.45f; g_s.fg[2] = 0.85f; g_s.fg[3] = 1;
	tool_down(&g_s, 8, 12, 1.0f, 0);
	for (int i = 1; i <= 12; i++) tool_move(&g_s, 8 + i * 9, 12 + i * 6, 1.0f, 0);
	tool_up(&g_s, 116, 84, 0);
	cmd_run(&g_s, "select.deselect");
	while (!rect_is_empty(cache_update(&g_s.cache, g_s.doc))) { }
}

/* The same fixture flattened by a destructive command, for the differential comparison. */
static void destructive_fixture(const char *cmd) {
	fixture();
	cmd_run(&g_s, "layer.mergeDown");
	cmd_run(&g_s, cmd);
}

static void test_differential(void) {
	struct { const char *cmd, *adj, *what; } T[] = {
		{ "image.adjustments.invert", "layer.adjustment.invert", "invert" },
		{ "image.adjustments.desaturate", "layer.adjustment.desaturate", "desaturate" },
	};
	for (size_t k = 0; k < sizeof T / sizeof T[0]; k++) {
		destructive_fixture(T[k].cmd);
		size_t n = doc_pixels(&g_s);
		float *want = malloc(n * sizeof *want);
		composite(&g_s, want);

		fixture(); /* same pixels, the adjustment as a live layer */
		float *got = malloc(n * sizeof *got);
		composite(&g_s, got);
		char what[160];

		/* the injected bug: the same fixture without the adjustment. If this also compared equal,
		 * the comparison below could not fail and would verify nothing (LEZIONI V3). */
		snprintf(what, sizeof what, "%s: the comparison catches a missing adjustment (%.3f)", T[k].what, max_diff(got, want, n));
		check(max_diff(got, want, n) > 0.02f, what);
		check(cmd_run(&g_s, T[k].adj), "the adjustment layer command runs");
		composite(&g_s, got);
		float d = max_diff(got, want, n);
		snprintf(what, sizeof what, "%s: adjustment layer == %s, max diff %.5f", T[k].what, T[k].cmd, d);
		check(d <= 1.5f / 255.0f, what);
		trace_frame_end(); /* counters move to "last" at the end of a frame */
		snprintf(what, sizeof what, "%s: the pixels are counted (C_ADJUST_PIXELS)", T[k].what);
		check(trace_counter_last(C_ADJUST_PIXELS) > 0, what);
		free(want);
		free(got);
	}
}

static void test_identity(void) {
	fixture();
	size_t n = doc_pixels(&g_s);
	float *plain = malloc(n * sizeof *plain);
	composite(&g_s, plain);
	cmd_run(&g_s, "layer.adjustment.brightnessContrast");
	Layer *l = doc_active(g_s.doc);
	check(l && l->kind == LAYER_ADJUSTMENT, "a neutral Brightness/Contrast layer is created");
	float *same = malloc(n * sizeof *same);
	composite(&g_s, same);
	float d = max_diff(plain, same, n);
	check(d == 0.0f, "brightness 0 / contrast 0 changes nothing");
	if (d != 0.0f) printf("    max diff %.6f\n", d);
	/* a changed parameter must reach the screen after one invalidate + update */
	Adjust a = l->adjust;
	a.contrast = 40;
	layer_adjust_set(&g_s, g_s.doc->active, &a, true);
	cache_update(&g_s.cache, g_s.doc); /* the setter invalidates; this composes it */
	composite(&g_s, same);
	check(max_diff(plain, same, n) > 0.02f, "contrast 40 changes the composite");
	check(history_undo(&g_s), "one undo returns to the neutral adjustment");
	composite(&g_s, same);
	d = max_diff(plain, same, n);
	check(d <= 1.5f / 255.0f, "undo restores the neutral composite");
	free(plain);
	free(same);
}

static void test_levels(void) {
	AdjustLut identity, levels;
	Adjust a = adjust_default(ADJ_LEVELS);
	adjust_lut_build(&identity, &a, 255);
	a.levels[0].in_black = 44.0f / 255.0f;
	a.levels[0].in_white = 214.0f / 255.0f;
	a.levels[0].gamma = 1.0f;
	check(adjust_lut_build(&levels, &a, 255), "Levels builds per-channel tables");
	bool monotone = true;
	for (int k = 1; k < ADJ_LUT_SIZE; k++) if (levels.ch[0][k] + 1e-6f < levels.ch[0][k - 1]) monotone = false;
	check(monotone, "the Levels curve is monotone (a removed clamp would show)");
	check(adjust_lut_at(&levels, 0, 44.0f / 255.0f) == 0.0f, "the input black point maps to output black");
	check(adjust_lut_at(&levels, 0, 214.0f / 255.0f) == 1.0f, "the input white point maps to output white");
	check(adjust_lut_at(&levels, 0, 0.0f) == 0.0f && adjust_lut_at(&levels, 0, 1.0f) == 1.0f,
		"below input black and above input white stay pinned");
	/* injected bug: the neutral table must differ from this one, or the assertions above are blind */
	check(max_diff(identity.ch[0], levels.ch[0], ADJ_LUT_SIZE) > 0.1f, "the curve differs from the identity (the check can fail)");
	/* whole-level staircase, as Photoshop on an 8-bit document: every step is k/255 */
	bool quantized = true;
	for (int k = 0; k < ADJ_LUT_SIZE; k++) {
		float x = levels.ch[0][k] * 255.0f, r = roundf(x);
		if (fabsf(x - r) > 0.02f) quantized = false;
	}
	check(quantized, "8-bit Levels lands on whole levels");

	/* through the layers: Levels with a real range differs from the plain composite, and an
	 * identity Levels layer does not */
	fixture();
	size_t n = doc_pixels(&g_s);
	float *plain = malloc(n * sizeof *plain), *got = malloc(n * sizeof *got);
	composite(&g_s, plain);
	cmd_run(&g_s, "layer.adjustment.levels");
	composite(&g_s, got);
	check(max_diff(plain, got, n) == 0.0f, "a default Levels layer changes nothing");
	Layer *l = doc_active(g_s.doc);
	Adjust next = l->adjust;
	next.levels[0].in_black = 44.0f / 255.0f;
	next.levels[0].in_white = 214.0f / 255.0f;
	layer_adjust_set(&g_s, g_s.doc->active, &next, true);
	composite(&g_s, got);
	check(max_diff(plain, got, n) > 0.05f, "Levels 44..214 changes the composite");
	free(plain);
	free(got);
}

static void test_hue_saturation(void) {
	fixture();
	size_t n = doc_pixels(&g_s);
	float *plain = malloc(n * sizeof *plain), *got = malloc(n * sizeof *got);
	composite(&g_s, plain);
	cmd_run(&g_s, "layer.adjustment.hueSaturation");
	Layer *l = doc_active(g_s.doc);
	Adjust next = l->adjust;
	next.saturation = -100;
	layer_adjust_set(&g_s, g_s.doc->active, &next, true);
	composite(&g_s, got);
	bool grey = true;
	for (size_t i = 0; i < n; i += 4) {
		if (got[i + 3] <= 0.0f) continue;
		if (fabsf(got[i] - got[i + 1]) > 1.0f / 255.0f || fabsf(got[i + 1] - got[i + 2]) > 1.0f / 255.0f) grey = false;
	}
	check(grey, "saturation -100 turns every covered pixel grey");
	check(max_diff(plain, got, n) > 0.05f, "saturation -100 changes the composite (the check can fail)");
	next.saturation = 0;
	next.hue = 120;
	layer_adjust_set(&g_s, g_s.doc->active, &next, true);
	composite(&g_s, got);
	check(max_diff(plain, got, n) > 0.05f, "a 120 degree hue shift changes the composite");
	free(plain);
	free(got);
}

static void test_clipping(void) {
	/* A clipped adjustment follows the alpha of the layer it clips to: the white background around
	 * the stroke must stay white while the stroke itself is inverted. */
	session_new_document(&g_s, 128, 96, 0, "adjust-clip");
	cmd_run(&g_s, "layer.new"); /* the stroke goes on a transparent layer over the white background */
	session_set_tool(&g_s, TOOL_BRUSH);
	g_s.brush.size = 30;
	g_s.brush.hardness = 1.0f;
	g_s.fg[0] = 0.2f; g_s.fg[1] = 0.3f; g_s.fg[2] = 0.9f; g_s.fg[3] = 1;
	tool_down(&g_s, 64, 48, 1.0f, 0);
	tool_move(&g_s, 65, 48, 1.0f, 0);
	tool_up(&g_s, 65, 48, 0);
	size_t n = doc_pixels(&g_s);
	float *plain = malloc(n * sizeof *plain), *got = malloc(n * sizeof *got);
	composite(&g_s, plain);
	cmd_run(&g_s, "layer.adjustment.invert");
	cmd_run(&g_s, "layer.clippingMask");
	composite(&g_s, got);
	/* the top-left corner is background only: the clipped adjustment must leave it */
	int corner = 3 * 4, centre = ((48 * 128) + 64) * 4;
	check(fabsf(got[corner] - plain[corner]) < 1.5f / 255.0f, "a clipped adjustment leaves the pixels outside its base");
	check(max_diff(got + centre, plain + centre, 4) > 0.05f, "...and inverts the ones inside it (the check can fail)");
	free(plain);
	free(got);
}

/* Writing and reading the parameters back through io keeps them (the .pcc round trip). */
static void test_roundtrip(void) {
	fixture();
	cmd_run(&g_s, "layer.adjustment.levels");
	Adjust next = doc_active(g_s.doc)->adjust;
	next.levels[1].gamma = 1.7f;
	next.levels[2].out_white = 0.6f;
	layer_adjust_set(&g_s, g_s.doc->active, &next, true);
	const wchar_t *path = L"obj\\test_adjust.pcc";
	check(session_save_path(&g_s, path), "the document with an adjustment layer saves");
	Document *before = g_s.doc;
	uint64_t id = before->id;
	check(session_open_path(&g_s, path), "it opens again");
	Layer *l = doc_active(g_s.doc);
	check(g_s.doc->id != id && l && l->kind == LAYER_ADJUSTMENT, "the adjustment layer survives the round trip");
	if (l) {
		check(l->adjust.kind == next.kind && adjust_equal(&l->adjust, &next), "its parameters are identical");
	}
}

int main(void) {
	par_init();
	trace_init();
	trace_set_enabled(true);
	_wsystem(L"mkdir obj 2>nul");
	session_init(&g_s, (Services){ 0 });
	printf("test_adjust: adjustment layers\n");
	test_differential();
	test_identity();
	test_levels();
	test_hue_saturation();
	test_clipping();
	test_roundtrip();
	session_close_document(&g_s);
	printf("test_adjust: %s\n", g_fail ? "FAILED" : "OK");
	return g_fail ? 1 : 0;
}
