/* Gate: Fotox Feather Eraser & Blend Eraser port tests. */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "plat.h"
#include "trace/trace.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static Session g_s;
static int g_fail;

static void check(bool ok, const char *what) {
	printf("  %-64s %s\n", what, ok ? "ok" : "FAIL");
	if (!ok) g_fail++;
}

static void fill_solid_layer(Session *s, float r, float g, float b, float a) {
	Layer *ml = doc_active_mut(s->doc);
	int w = s->doc->w, h = s->doc->h;
	float *buf = xmalloc((size_t)w * h * 4 * sizeof(float));
	for (int i = 0; i < w * h; i++) {
		buf[i * 4 + 0] = r;
		buf[i * 4 + 1] = g;
		buf[i * 4 + 2] = b;
		buf[i * 4 + 3] = a;
	}
	surface_write_rgba_region(&ml->pixels, doc_bounds(s->doc), buf);
	xfree(buf);
}

static void test_feather_tip_math(void) {
	float reach = paint_feather_reach(20.0f, 30.0f);
	float soft_w = 30.0f, core_r = 10.0f, eff_r = 40.0f, eff_hard = 0.25f;
	float c0 = paint_feather_tip(0.0f, core_r, soft_w, eff_r, eff_hard);
	float c_edge = paint_feather_tip(core_r, core_r, soft_w, eff_r, eff_hard);
	float c_mid = paint_feather_tip(core_r + 15.0f, core_r, soft_w, eff_r, eff_hard);
	float c_far = paint_feather_tip(reach + 1.0f, core_r, soft_w, eff_r, eff_hard);
	float c_hard = paint_feather_tip(5.0f, 5.0f, 0.0f, 5.0f, 1.0f);
	check(fabsf(c0 - 1.0f) < 1e-5f && fabsf(c_edge - 1.0f) < 1e-5f, "feather tip core is solid 1.0");
	check(c_mid > 0.4f && c_mid < 0.8f && c_far == 0.0f, "feather tip falls off smoothly and zeros beyond reach");
	check(fabsf(c_hard - 0.5f) < 1e-5f, "feather=0 uses hard anti-aliased disc edge");
}

static void test_feather_max_accumulation(void) {
	session_new_document(&g_s, 128, 128, 0, "feather-max");
	cmd_run(&g_s, "layer.new");
	fill_solid_layer(&g_s, 0.2f, 0.6f, 0.9f, 1.0f);

	BrushSettings b = g_s.feather_eraser;
	b.size = 20.0f; b.feather = 20.0f; b.flow = 0.50f; b.opacity = 1.0f;
	b.smoothing = 0.0f; b.breakup = 0.0f;

	/* First stroke: scrub 5 times across (30,64)-(98,64) */
	Layer *ml = doc_active_mut(g_s.doc);
	StrokeRenderer sr;
	stroke_begin(&sr, &b, &ml->pixels, NULL, doc_bounds(g_s.doc), false);
	for (int pass = 0; pass < 5; pass++) {
		double x0 = (pass & 1) ? 98.0 : 30.0;
		double x1 = (pass & 1) ? 30.0 : 98.0;
		for (int i = 0; i <= 10; i++) {
			StrokePoint pt = { x0 + (x1 - x0) * (i / 10.0), 64.0, 1.0f, 0, 0, 0, 0 };
			stroke_add(&sr, pt, &ml->pixels);
		}
	}
	stroke_end(&sr);

	float px_core[4], px_mid[4], px_out[4];
	surface_read_rgba(&ml->pixels, 64, 64, px_core);
	surface_read_rgba(&ml->pixels, 64, 84, px_mid);
	surface_read_rgba(&ml->pixels, 64, 120, px_out);
	check(fabsf(px_core[3] - 0.50f) <= 0.015f, "feather 5x scrub inside 1 stroke keeps alpha ~0.50 (Max accum)");
	check(px_mid[3] > 0.60f && px_mid[3] < 0.99f && fabsf(px_out[3] - 1.0f) < 1e-4f, "feather shoulder gradient & outside preserved");

	/* Second separate stroke should stack further to ~0.25 */
	stroke_begin(&sr, &b, &ml->pixels, NULL, doc_bounds(g_s.doc), false);
	stroke_add(&sr, (StrokePoint){ 40.0, 64.0, 1.0f, 0, 0, 0, 0 }, &ml->pixels);
	stroke_add(&sr, (StrokePoint){ 88.0, 64.0, 1.0f, 0, 0, 0, 0 }, &ml->pixels);
	stroke_end(&sr);
	surface_read_rgba(&ml->pixels, 64, 64, px_core);
	check(fabsf(px_core[3] - 0.25f) <= 0.02f, "second feather stroke stacks on top (~0.25 alpha)");
}

static void test_feather_breakup_and_bg(void) {
	/* Breakup adds noise only in 0 < e < 1 band */
	float sum_diff = 0.0f;
	for (int x = 10; x < 40; x++) {
		float e0 = paint_feather_erased(0.5f, 0.0f, 40.0f, x, 25);
		float e1 = paint_feather_erased(0.5f, 100.0f, 40.0f, x, 25);
		sum_diff += fabsf(e1 - e0);
	}
	float e_core = paint_feather_erased(1.0f, 100.0f, 40.0f, 20, 25);
	float e_zero = paint_feather_erased(0.0f, 100.0f, 40.0f, 20, 25);
	check(sum_diff > 1.5f && fabsf(e_core - 1.0f) < 1e-6f && e_zero == 0.0f, "feather breakup modulates fade band only");

	/* Background layer erases to bg color without dropping alpha below 1 */
	session_new_document(&g_s, 64, 64, 0, "feather-bg");
	g_s.bg[0] = 1.0f; g_s.bg[1] = 0.0f; g_s.bg[2] = 0.0f; g_s.bg[3] = 1.0f;
	session_set_tool(&g_s, TOOL_FEATHER_ERASER);
	g_s.feather_eraser.size = 20.0f;
	g_s.feather_eraser.feather = 10.0f;
	g_s.feather_eraser.flow = 1.0f;
	tool_down(&g_s, 32.0, 32.0, 1.0f, 0);
	tool_up(&g_s, 32.0, 32.0, 0);
	const Layer *bg = doc_active(g_s.doc);
	float px[4];
	surface_read_rgba(&bg->pixels, 32, 32, px);
	check(px[0] > 0.98f && px[1] < 0.02f && px[3] > 0.99f, "feather on background paints bg color with alpha 1.0");
}

static void test_blend_eraser_modes(void) {
	session_new_document(&g_s, 128, 64, 0, "blend-modes");
	cmd_run(&g_s, "layer.new");
	Layer *ml = doc_active_mut(g_s.doc);
	float *buf = xmalloc((size_t)128 * 64 * 4 * sizeof(float));
	for (int y = 0; y < 64; y++) for (int x = 0; x < 128; x++) {
		float v = (x < 64) ? 0.1f : 0.9f;
		size_t i = ((size_t)y * 128 + x) * 4;
		buf[i + 0] = v; buf[i + 1] = v; buf[i + 2] = v; buf[i + 3] = 1.0f;
	}
	surface_write_rgba_region(&ml->pixels, doc_bounds(g_s.doc), buf);
	xfree(buf);
	history_push(&g_s, "Init Halves");

	/* Shadows First: dark half erases far more than bright half */
	session_set_tool(&g_s, TOOL_BLEND_ERASER);
	g_s.blend_eraser.size = 40.0f; g_s.blend_eraser.hardness = 1.0f;
	g_s.blend_eraser.opacity = 0.50f; g_s.blend_eraser.flow = 1.0f;
	g_s.blend_eraser.blend_tone = BLEND_TONE_SHADOWS;
	g_s.blend_eraser.blend_softness = 30.0f;
	g_s.blend_eraser.blend_grain = 0.0f;
	g_s.blend_eraser.smoothing = 0.0f;
	tool_down(&g_s, 32.0, 32.0, 1.0f, 0); tool_up(&g_s, 32.0, 32.0, 0);
	tool_down(&g_s, 96.0, 32.0, 1.0f, 0); tool_up(&g_s, 96.0, 32.0, 0);
	float dark_px[4], light_px[4];
	surface_read_rgba(&doc_active(g_s.doc)->pixels, 32, 32, dark_px);
	surface_read_rgba(&doc_active(g_s.doc)->pixels, 96, 32, light_px);
	check(dark_px[3] < 0.05f && light_px[3] > 0.95f, "blend shadows-first erases dark half and leaves light half");

	/* Highlights First after Undo */
	cmd_run(&g_s, "edit.undo"); cmd_run(&g_s, "edit.undo");
	g_s.blend_eraser.blend_tone = BLEND_TONE_HIGHLIGHTS;
	tool_down(&g_s, 32.0, 32.0, 1.0f, 0); tool_up(&g_s, 32.0, 32.0, 0);
	tool_down(&g_s, 96.0, 32.0, 1.0f, 0); tool_up(&g_s, 96.0, 32.0, 0);
	surface_read_rgba(&doc_active(g_s.doc)->pixels, 32, 32, dark_px);
	surface_read_rgba(&doc_active(g_s.doc)->pixels, 96, 32, light_px);
	check(light_px[3] < 0.05f && dark_px[3] > 0.95f, "blend highlights-first erases light half and leaves dark half");

	/* Off mode treats light and dark equally */
	float eo0 = paint_blend_erased(0.55f, 0.1f, BLEND_TONE_OFF, 40.0f, 0.0f, 10, 10);
	float eo1 = paint_blend_erased(0.55f, 0.9f, BLEND_TONE_OFF, 40.0f, 0.0f, 10, 10);
	float e_full = paint_blend_erased(1.0f, 0.95f, BLEND_TONE_SHADOWS, 40.0f, 0.0f, 10, 10);
	float gdiff = 0.0f;
	for (int x = 0; x < 16; x++) gdiff += fabsf(paint_blend_erased(0.5f, 0.5f, BLEND_TONE_SHADOWS, 40.0f, 80.0f, x, 10)
	                                          - paint_blend_erased(0.5f, 0.5f, BLEND_TONE_SHADOWS, 40.0f, 0.0f, x, 10));
	check(fabsf(eo0 - eo1) < 1e-6f && fabsf(e_full - 1.0f) < 1e-6f && gdiff > 0.5f, "blend Off mode, k=1 full erase, and grain jitter work");
}

static void test_masks_and_undo(void) {
	session_new_document(&g_s, 96, 64, 0, "eraser-mask");
	cmd_run(&g_s, "layer.new");
	cmd_run(&g_s, "layer.mask.hideAll");
	Layer *ml = doc_active_mut(g_s.doc);
	/* Paint left half mask to 0.85, right half stays 0.15 */
	float *mb = xmalloc((size_t)96 * 64 * sizeof(float));
	for (int y = 0; y < 64; y++) for (int x = 0; x < 96; x++)
		mb[(size_t)y * 96 + x] = (x < 48) ? 0.15f : 0.85f;
	surface_write_mask_region(&ml->mask, doc_bounds(g_s.doc), mb);
	xfree(mb);
	history_push(&g_s, "Init Mask");

	g_s.mask_edit = true;
	session_set_tool(&g_s, TOOL_BLEND_ERASER);
	g_s.blend_eraser.size = 24.0f; g_s.blend_eraser.hardness = 1.0f;
	g_s.blend_eraser.opacity = 0.50f; g_s.blend_eraser.flow = 1.0f;
	g_s.blend_eraser.blend_tone = BLEND_TONE_SHADOWS; g_s.blend_eraser.blend_softness = 30.0f;
	tool_down(&g_s, 24.0, 32.0, 1.0f, 0); tool_up(&g_s, 24.0, 32.0, 0);
	tool_down(&g_s, 72.0, 32.0, 1.0f, 0); tool_up(&g_s, 72.0, 32.0, 0);
	float ml_val = surface_sample0(&doc_active(g_s.doc)->mask, 24, 32);
	float mr_val = surface_sample0(&doc_active(g_s.doc)->mask, 72, 32);
	check(ml_val > 0.90f && fabsf(mr_val - 0.85f) < 0.05f, "blend eraser respects mask luminance in mask_edit mode");

	check(strcmp(g_s.hist[g_s.hist_pos].label, "Blend Eraser Tool") == 0, "history label records Blend Eraser Tool");
	cmd_run(&g_s, "edit.undo"); cmd_run(&g_s, "edit.undo");
	check(fabsf(surface_sample0(&doc_active(g_s.doc)->mask, 24, 32) - 0.15f) < 0.01f, "undo restores pre-eraser mask state");

	session_set_tool(&g_s, TOOL_FEATHER_ERASER);
	g_s.feather_eraser.size = 12.0f; g_s.feather_eraser.feather = 8.0f; g_s.feather_eraser.flow = 1.0f;
	tool_down(&g_s, 24.0, 32.0, 1.0f, 0); tool_up(&g_s, 24.0, 32.0, 0);
	check(surface_sample0(&doc_active(g_s.doc)->mask, 24, 32) > 0.98f && strcmp(g_s.hist[g_s.hist_pos].label, "Feather Eraser Tool") == 0,
	      "feather eraser reveals mask & pushes history label");
	g_s.mask_edit = false;
}

int main(void) {
	par_init();
	trace_init();
	trace_set_enabled(true);
	_wsystem(L"mkdir obj 2>nul");
	session_init(&g_s, (Services){ 0 });
	printf("test_fotox_erasers: Feather & Blend Eraser port\n");
	test_feather_tip_math();
	test_feather_max_accumulation();
	test_feather_breakup_and_bg();
	test_blend_eraser_modes();
	test_masks_and_undo();
	session_close_document(&g_s);
	printf("test_fotox_erasers: %s\n", g_fail ? "FAILED" : "OK");
	return g_fail ? 1 : 0;
}
