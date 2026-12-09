/* Test: AI Object Selection (box + point) and Select Subject (ONNX Runtime or CPU Lab fallback). */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "plat.h"
#include "trace/trace.h"
#include <stdio.h>

static int g_fail;

static void check(bool ok, const char *what) {
	printf("  %-62s %s\n", what, ok ? "ok" : "FAIL");
	if (!ok) g_fail++;
}

static float sel_at(const Document *d, int x, int y) {
	if (!d->has_selection) return 0.0f;
	float v = 0.0f;
	surface_read_mask_region(&d->selection, rect_make(x, y, x + 1, y + 1), &v);
	return v;
}

int main(void) {
	trace_init();
	printf("test_ai_select: Object Selection & Select Subject (onnx=%s)\n",
	       plat_ai_available() ? "yes" : "cpu-fallback");

	Document *d = doc_new(128, 128, MODE_RGB, SAMPLE_U8, NULL, "test");
	Layer *l = doc_active_mut(d);
	for (int y = 0; y < 128; y++) {
		for (int x = 0; x < 128; x++) {
			float dx = (float)(x - 64) / 26.0f, dy = (float)(y - 64) / 26.0f;
			float r2 = dx * dx + dy * dy;
			if (r2 <= 1.0f) {
				float nz = sqrtf(fmax2(0.0f, 1.0f - r2));
				float lit = fclamp(0.35f + 0.65f * fmax2(0.0f, -0.4f * dx - 0.5f * dy + 0.75f * nz), 0.1f, 1.0f);
				float fg[4] = { 0.95f * lit, 0.25f * lit, 0.15f * lit, 1.0f };
				surface_write_pixel(&l->pixels, x, y, fg);
			} else {
				float bg[4] = { 0.06f, 0.10f + 0.05f * (float)y / 128.0f, 0.32f, 1.0f };
				surface_write_pixel(&l->pixels, x, y, bg);
			}
		}
	}

	op_object_select_box(d, rect_make(30, 30, 98, 98), SEL_NEW, true);
	check(d->has_selection, "object_select_box creates a selection");
	check(sel_at(d, 64, 64) > 0.99f, "object_select_box selects solid object center");
	check(sel_at(d, 10, 10) == 0.0f, "object_select_box has zero background outside boundary");
	check(sel_at(d, 35, 35) == 0.0f, "object_select_box has no ghost contour outside shape");

	sel_none(d);
	op_object_select_box(d, rect_make(38, 38, 91, 91), SEL_NEW, true);
	check(d->has_selection && sel_at(d, 64, 64) > 0.99f, "tight box selects solid object center");
	check(sel_at(d, 10, 10) == 0.0f, "tight box has zero background");

	sel_none(d);
	op_object_select_point(d, 64, 64, SEL_NEW, true);
	check(d->has_selection, "object_select_point creates a selection");
	check(sel_at(d, 64, 64) > 0.99f, "object_select_point selects solid object center");
	check(sel_at(d, 10, 10) == 0.0f, "object_select_point excludes background cleanly");

	sel_none(d);
	op_select_subject(d, SEL_NEW, true);
	float sc = sel_at(d, 64, 64), sb = sel_at(d, 10, 10);
	printf("  (select_subject center=%.3f bg=%.3f)\n", sc, sb);
	check(d->has_selection, "select_subject creates a selection");
	check(sc > 0.99f && sb == 0.0f, "select_subject selects solid object and zero bg");

	/* Two disconnected parts inside one box: both parts must be selected. */
	Document *d2 = doc_new(128, 128, MODE_RGB, SAMPLE_U8, NULL, "two-parts");
	Layer *l2 = doc_active_mut(d2);
	for (int y = 0; y < 128; y++) {
		for (int x = 0; x < 128; x++) {
			float d_a = (float)((x - 40) * (x - 40) + (y - 64) * (y - 64));
			float d_b = (float)((x - 88) * (x - 88) + (y - 64) * (y - 64));
			if (d_a <= 14.0f * 14.0f || d_b <= 14.0f * 14.0f) {
				float fg[4] = { 0.95f, 0.25f, 0.15f, 1.0f };
				surface_write_pixel(&l2->pixels, x, y, fg);
			} else {
				float bg[4] = { 0.06f, 0.12f, 0.35f, 1.0f };
				surface_write_pixel(&l2->pixels, x, y, bg);
			}
		}
	}
	op_object_select_box(d2, rect_make(20, 44, 108, 84), SEL_NEW, true);
	check(sel_at(d2, 40, 64) > 0.99f && sel_at(d2, 88, 64) > 0.99f,
		"two-part box selects both disconnected parts");
	check(sel_at(d2, 64, 64) == 0.0f, "two-part box leaves gap between parts unselected");
	doc_free(d2);

	/* Hollow ring on white background: ring must be selected and interior white hole excluded. */
	Document *d3 = doc_new(128, 128, MODE_RGB, SAMPLE_U8, NULL, "hollow-ring");
	Layer *l3 = doc_active_mut(d3);
	for (int y = 0; y < 128; y++) {
		for (int x = 0; x < 128; x++) {
			float r2 = (float)((x - 64) * (x - 64) + (y - 64) * (y - 64));
			float v = (r2 <= 36.0f * 36.0f && r2 >= 18.0f * 18.0f) ? 0.08f : 1.0f;
			float c[4] = { v, v, v, 1.0f };
			surface_write_pixel(&l3->pixels, x, y, c);
		}
	}
	op_object_select_box(d3, rect_make(20, 20, 108, 108), SEL_NEW, true);
	check(sel_at(d3, 64, 37) > 0.99f, "hollow ring selects dark ring wall");
	check(sel_at(d3, 64, 64) == 0.0f, "hollow ring excludes empty white interior hole");
	doc_free(d3);

	doc_free(d);
	printf("test_ai_select: %s\n", g_fail ? "FAIL" : "OK");
	return g_fail ? 1 : 0;
}
