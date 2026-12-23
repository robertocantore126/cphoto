/* Test: AI Object Selection (box + point) and Select Subject (ONNX Runtime or CPU Lab fallback). */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "engine_ai_mask.h"
#include "trace/alloc.h"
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

/* One 64 x 64 answer: `in` inside the rectangle, -4 outside. */
static void answer(float *m, Rect r, float in) {
	for (int y = 0; y < 64; y++) for (int x = 0; x < 64; x++)
		m[y * 64 + x] = x >= r.x0 && x < r.x1 && y >= r.y0 && y < r.y1 ? in : -4.0f;
}

/* Choosing and cleaning without any model, so the memory checker sees this code too (it cannot load
 * onnxruntime.dll). The scores are set against the right answer: SAM's own score prefers parts. */
static void choosing(void) {
	PlatSamMasks s = { 3, 64, 64, xmalloc(3 * 64 * 64 * sizeof(float)), { 0.95f, 0.99f, 0.60f } };
	float box[4] = { 16, 16, 48, 48 }, *lo = xmalloc(64 * 64 * sizeof(float));
	answer(s.m, rect_make(28, 28, 34, 34), 4.0f);              /* a part */
	answer(s.m + 64 * 64, rect_make(16, 16, 48, 48), 4.0f);    /* the background: along every side of the box... */
	for (int y = 20; y < 44; y++) for (int x = 20; x < 44; x++) s.m[64 * 64 + y * 64 + x] = -4.0f; /* ...with a hole where the object is */
	answer(s.m + 2 * 64 * 64, rect_make(18, 18, 46, 46), 4.0f); /* the object */
	ai_pick_box(&s, box, lo);
	check(lo[32 * 64 + 19] > 0.0f && lo[32 * 64 + 32] > 0.0f && lo[32 * 64 + 16] < 0.0f, "the object wins over a part and the background");
	answer(s.m + 2 * 64 * 64, rect_make(28, 28, 34, 34), 4.0f);
	ai_pick_box(&s, box, lo);
	check(lo[32 * 64 + 19] < 0.0f, "self-check: without the object that answer is not chosen");
	int n = 256;
	float *rgb = xmalloc((size_t)n * n * 3 * sizeof(float)), *mask = xmalloc((size_t)n * n * sizeof(float));
	static const Rect AT[] = { { 18, 18, 46, 46 }, { 0, 0, 64, 64 }, { 0, 0, 3, 3 }, { 61, 60, 64, 64 }, { 30, 0, 32, 64 }, { 5, 5, 5, 5 } };
	for (int i = 0; i < 6; i++) {
		Rect a = AT[i], b = rect_make(a.x0 * 4, a.y0 * 4, a.x1 * 4, a.y1 * 4);
		for (int k = 0; k < n * n * 3; k++) rgb[k] = 0.9f;
		for (int y = b.y0; y < b.y1; y++) for (int x = b.x0; x < b.x1; x++) for (int k = 0; k < 3; k++) rgb[(y * n + x) * 3 + k] = 0.1f;
		answer(lo, a, 4.0f);
		bool ok = true;
		for (int keep = AI_KEEP_ALL; keep <= AI_KEEP_CLICK; keep++) {
			memset(mask, 0, (size_t)n * n * sizeof(float));
			ai_mask_from_logits(lo, 64, 64, rgb, n, n, rect_make(0, 0, n, n), (AiKeep)keep, b, (b.x0 + b.x1) / 2, (b.y0 + b.y1) / 2, mask);
			double in = 0, out = 0;
			for (int y = 0; y < n; y++) for (int x = 0; x < n; x++) *(x >= b.x0 && x < b.x1 && y >= b.y0 && y < b.y1 ? &in : &out) += mask[y * n + x];
			double area = (double)rect_w(b) * rect_h(b), edge = area > 0 ? rect_w(b) + rect_h(b) : 0; /* half of the outline's pixels: it is soft */
			ok &= in >= area - edge && out <= edge;
		}
		char what[96];
		snprintf(what, sizeof what, "answer %d,%d..%d,%d becomes that rectangle", b.x0, b.y0, b.x1, b.y1);
		check(ok, what);
	}
	xfree(rgb); xfree(mask); xfree(lo); xfree(s.m);
}

int main(void) {
	trace_init();
	printf("test_ai_select: Object Selection & Select Subject (onnx=%s)\n",
	       plat_ai_available() ? "yes" : "cpu-fallback");

	choosing();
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
