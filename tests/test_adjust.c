/* Gate: adjustment layers (docs/RULES.md 6, differential gate). An adjustment layer must composite
 * to the same pixels as the destructive command that computes the same thing, a neutral adjustment
 * must change nothing, and the curves must honour the points Photoshop pins. Every check below
 * carries an injected bug it must catch: the comparison is shown failing on purpose first, so a
 * comparison that cannot fail never counts as green (docs/RULES.md 6). */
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
		 * the comparison below could not fail and would verify nothing (docs/RULES.md 6). */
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
	const Layer *l = doc_active(g_s.doc);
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

/* The order the Properties panel sends a slider drag in: every value live without commit, then a
 * commit with the value the layer already holds. The commit must still record one step, and undo
 * must return to where the drag started, not remove the layer (found in the app, 2026-11-14). */
static void test_drag_commit(void) {
	fixture();
	cmd_run(&g_s, "layer.adjustment.brightnessContrast");
	int layers = g_s.doc->nlayers, steps = g_s.hist_pos;
	Adjust a = doc_active(g_s.doc)->adjust;
	for (int v = 5; v <= 75; v += 5) {
		a.brightness = (float)v;
		layer_adjust_set(&g_s, g_s.doc->active, &a, false);
	}
	check(g_s.hist_pos == steps, "a drag in progress records no history");
	layer_adjust_set(&g_s, g_s.doc->active, &a, true);
	check(g_s.hist_pos == steps + 1, "the release records one step though the value did not change");
	layer_adjust_set(&g_s, g_s.doc->active, &a, true);
	check(g_s.hist_pos == steps + 1, "a second commit with nothing new records nothing");
	check(history_undo(&g_s), "undo runs");
	check(g_s.doc->nlayers == layers, "undo keeps the adjustment layer");
	check(doc_active(g_s.doc)->adjust.brightness == 0.0f, "undo returns to the value before the drag");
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
	const Layer *l = doc_active(g_s.doc);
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
	const Layer *l = doc_active(g_s.doc);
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
	const Layer *l = doc_active(g_s.doc);
	check(g_s.doc->id != id && l && l->kind == LAYER_ADJUSTMENT, "the adjustment layer survives the round trip");
	if (l) {
		check(l->adjust.kind == next.kind && adjust_equal(&l->adjust, &next), "its parameters are identical");
	}
}

/* ---- the adjustments ported on 2026-11-14, against Photoshop's own numbers ----
 * Every expected value below is a Photoshop measurement copied from PhotoCraft's tests
 * (compose/src/adjust/tone_tests.rs, compose/src/tests.rs), not a value of ours. */

/* One opaque pixel through adjustment a in a document of the given quantum (255: 8-bit,
 * 65535: 16-bit, 0: 32-bit), returned in 0..255. */
static void apply_255(const Adjust *a, const float in[3], float scale, int quantum, float out[3]) {
	float p[4] = { in[0] / scale, in[1] / scale, in[2] / scale, 1.0f };
	adjust_apply(p, 1, a, 1.0f, NULL, quantum);
	for (int i = 0; i < 3; i++) out[i] = p[i] * 255.0f;
}

static bool near3(const float got[3], const float want[3], float tol) {
	return fabsf(got[0] - want[0]) <= tol && fabsf(got[1] - want[1]) <= tol && fabsf(got[2] - want[2]) <= tol;
}

static void test_threshold_posterize(void) {
	Adjust t = adjust_default(ADJ_THRESHOLD);
	struct { float c[3]; int level; bool white; } t8[] = {
		{ { 87, 51, 31 }, 60, true }, { { 90, 49, 33 }, 60, true }, { { 68, 57, 50 }, 60, true },
		{ { 48, 63, 72 }, 60, false }, { { 131, 109, 99 }, 115, false },
	};
	bool ok = true;
	for (int i = 0; i < 5; i++) {
		float o[3];
		t.threshold = (float)t8[i].level / 255.0f;
		apply_255(&t, t8[i].c, 255.0f, 255, o);
		ok = ok && (o[0] == (t8[i].white ? 255.0f : 0.0f)) && o[0] == o[1] && o[1] == o[2];
	}
	check(ok, "8-bit Threshold splits on the luminosity like Photoshop (5 measured colours)");
	struct { float c[3]; int level; bool white; } t16[] = {
		{ { 8995, 7196, 6425 }, 60, false }, { { 11180, 6554, 3984 }, 60, false },
		{ { 16448, 16448, 16448 }, 128, true }, { { 16447, 16447, 16447 }, 128, false },
	};
	ok = true;
	for (int i = 0; i < 4; i++) {
		float o[3];
		t.threshold = (float)t16[i].level / 255.0f;
		apply_255(&t, t16[i].c, 32768.0f, 65535, o);
		ok = ok && (o[0] == (t16[i].white ? 255.0f : 0.0f));
	}
	check(ok, "16-bit Threshold matches Photoshop (128 splits at 16448)");
	Adjust p = adjust_default(ADJ_POSTERIZE);
	struct { int levels; float x; int want; } p16[] = {
		{ 3, 10794, 0 }, { 3, 10923, 128 }, { 3, 21845, 128 }, { 3, 21974, 255 }, { 13, 2504, 0 },
		{ 13, 2542, 21 }, { 13, 7453, 42 }, { 13, 7582, 64 }, { 21, 3341, 25 },
	};
	ok = true;
	for (int i = 0; i < 9; i++) {
		float in[3] = { p16[i].x, p16[i].x, p16[i].x }, o[3];
		p.posterize = (float)p16[i].levels;
		apply_255(&p, in, 32768.0f, 65535, o);
		ok = ok && fabsf(o[0] - (float)p16[i].want) < 1e-2f;
	}
	check(ok, "16-bit Posterize matches Photoshop (9 measured samples)");
	float mid[3] = { 128, 128, 128 }, o8[3], o16[3];
	p.posterize = 3;
	apply_255(&p, mid, 255.0f, 255, o8);
	float mid16[3] = { 10923, 10923, 10923 };
	apply_255(&p, mid16, 32768.0f, 65535, o16);
	check(o8[0] == 127.0f && o16[0] == 128.0f, "8 and 16 bits keep their own rules (127 vs 128, the check can fail)");
}

static void test_color_balance(void) {
	static const float X[17] = { 0, 16, 32, 48, 64, 80, 96, 112, 128, 144, 160, 176, 192, 208, 224, 240, 255 };
	struct { int tone; float amount; bool preserve; float red[17], green[17]; } m[] = {
		{ 1, 50, false, { 0, 36, 59, 78, 96, 112, 128, 142, 156, 170, 183, 196, 209, 221, 233, 244, 255 }, { 0 } },
		{ 0, -100, false, { 0, 0, 0, 0, 0, 0, 0, 7, 23, 43, 67, 93, 122, 154, 186, 221, 255 }, { 0 } },
		{ 2, 100, false, { 0, 51, 84, 111, 136, 160, 182, 202, 223, 242, 255, 255, 255, 255, 255, 255, 255 }, { 0 } },
		{ 0, 50, true, { 0 }, { 0, 0, 0, 0, 17, 37, 57, 77, 97, 117, 137, 157, 177, 197, 216, 236, 255 } },
		{ 2, -100, true, { 0 }, { 0, 26, 53, 79, 105, 132, 158, 184, 211, 237, 255, 255, 255, 255, 255, 255, 255 } },
	};
	int worst = 0;
	for (int k = 0; k < 5; k++) {
		Adjust a = adjust_default(ADJ_COLOR_BALANCE);
		a.balance_preserve = m[k].preserve;
		a.balance[m[k].tone][0] = m[k].amount;
		for (int i = 0; i < 17; i++) {
			float in[3] = { X[i], X[i], X[i] }, o[3];
			apply_255(&a, in, 255.0f, 255, o);
			/* rows measured for red keep green on the grey; the preserve rows measured green */
			float want_r = m[k].preserve ? X[i] : m[k].red[i], want_g = m[k].preserve ? m[k].green[i] : X[i];
			int dr = abs((int)lroundf(o[0]) - (int)want_r), dg = abs((int)lroundf(o[1]) - (int)want_g);
			if (dr > worst) worst = dr;
			if (dg > worst) worst = dg;
		}
	}
	if (worst > 1) printf("    worst difference %d levels\n", worst);
	check(worst <= 1, "Color Balance matches Photoshop within a level (5 measured ramps)");
	Adjust a = adjust_default(ADJ_COLOR_BALANCE);
	a.balance[0][0] = 50; a.balance[0][2] = 50; /* shadows red and blue +50, Preserve Luminosity */
	float in[3] = { 128, 128, 128 }, o[3];
	apply_255(&a, in, 255.0f, 255, o);
	check(lroundf(o[0]) == 128 && lroundf(o[1]) == 97 && lroundf(o[2]) == 128, "two sliders in one tone darken only green, like Photoshop");
}

static void test_vibrance_exposure_bw(void) {
	Adjust v = adjust_default(ADJ_VIBRANCE);
	v.vibrance_saturation = -100;
	struct { float c[3], g; } grey[] = { { { 251, 201, 0 }, 217 }, { { 255, 0, 0 }, 146 }, { { 0, 255, 0 }, 219.4f }, { { 0, 0, 255 }, 0 }, { { 255, 255, 0 }, 255 } };
	bool ok = true;
	for (int i = 0; i < 5; i++) {
		float o[3], w[3] = { grey[i].g, grey[i].g, grey[i].g };
		apply_255(&v, grey[i].c, 255.0f, 255, o);
		ok = ok && near3(o, w, 0.5f);
	}
	check(ok, "Vibrance's Saturation -100 greys like Photoshop (blue has no weight)");
	struct { float c[3], vib, want[3]; } neg[] = {
		{ { 255, 0, 0 }, -100, { 255, 137, 137 } }, { { 128, 0, 0 }, -100, { 128, 65.7f, 65.7f } },
		{ { 224, 176, 144 }, -100, { 213.2f, 197.4f, 188.8f } }, { { 64, 128, 192 }, -100, { 124.4f, 149.0f, 185.0f } },
		{ { 255, 128, 0 }, -50, { 255, 152, 99.1f } }, { { 251, 201, 0 }, -50, { 251, 208.1f, 97.4f } },
		{ { 32, 96, 64 }, -50, { 50.1f, 91.7f, 68.6f } },
	};
	ok = true;
	for (int i = 0; i < 7; i++) {
		Adjust a = adjust_default(ADJ_VIBRANCE);
		a.vibrance = neg[i].vib;
		float o[3];
		apply_255(&a, neg[i].c, 255.0f, 255, o);
		ok = ok && near3(o, neg[i].want, 0.6f);
	}
	check(ok, "negative Vibrance matches Photoshop (7 measured colours)");
	Adjust e = adjust_default(ADJ_EXPOSURE);
	e.exposure_offset = 0.1738f;
	float in[3] = { 76, 76, 76 }, o[3];
	apply_255(&e, in, 255.0f, 255, o);
	check(lroundf(o[0]) == 134, "Exposure's offset goes through a 2.2 gamma, like Photoshop (76 -> 134)");
	Adjust b = adjust_default(ADJ_BLACK_WHITE);
	float grey50[3] = { 127.5f, 127.5f, 127.5f }, red[3] = { 255, 0, 0 }, yellow[3] = { 255, 255, 0 }, g1[3], g2[3], g3[3];
	apply_255(&b, grey50, 255.0f, 255, g1);
	apply_255(&b, red, 255.0f, 255, g2);
	apply_255(&b, yellow, 255.0f, 255, g3);
	check(fabsf(g1[0] - 127.5f) < 1e-3f && fabsf(g2[0] - 0.4f * 255) < 1e-3f && fabsf(g3[0] - 0.6f * 255) < 1e-3f,
		"Black & White: greys keep their value, red 40%, yellow 60% (defaults)");
}

/* Format 04 carries the new parameters; a default layer of every new kind survives too. */
static void test_roundtrip_v4(void) {
	fixture();
	cmd_run(&g_s, "layer.adjustment.colorBalance");
	Adjust next = doc_active(g_s.doc)->adjust;
	next.balance[2][1] = -35; next.balance_preserve = false;
	layer_adjust_set(&g_s, g_s.doc->active, &next, true);
	const char *kinds[] = { "layer.adjustment.exposure", "layer.adjustment.vibrance", "layer.adjustment.blackWhite",
		"layer.adjustment.posterize", "layer.adjustment.threshold" };
	for (int i = 0; i < 5; i++) check(cmd_run(&g_s, kinds[i]), kinds[i]);
	int bwi = g_s.doc->active - 2; /* Black & White, under Posterize and Threshold */
	Adjust bwa = g_s.doc->layers[bwi]->adjust;
	bwa.bw[3] = 155;
	layer_adjust_set(&g_s, bwi, &bwa, true);
	int n = g_s.doc->nlayers;
	Adjust want[16];
	for (int i = 0; i < n && i < 16; i++) want[i] = g_s.doc->layers[i]->adjust;
	const wchar_t *path = L"obj\\test_adjust_v4.pcc";
	check(session_save_path(&g_s, path) && session_open_path(&g_s, path), "a document with every new kind saves and opens");
	bool same = g_s.doc->nlayers == n;
	for (int i = 0; same && i < n; i++) same = adjust_equal(&g_s.doc->layers[i]->adjust, &want[i]);
	check(same, "every parameter survives the round trip (Color Balance, Black & White edited)");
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
	test_drag_commit();
	test_levels();
	test_hue_saturation();
	test_clipping();
	test_roundtrip();
	test_threshold_posterize();
	test_color_balance();
	test_vibrance_exposure_bw();
	test_roundtrip_v4();
	session_close_document(&g_s);
	printf("test_adjust: %s\n", g_fail ? "FAILED" : "OK");
	return g_fail ? 1 : 0;
}
