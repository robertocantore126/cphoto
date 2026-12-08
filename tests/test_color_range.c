/* Gate: Select > Color Range (ops_select.c) against the Photoshop measurements PhotoCraft made
 * (crates/algo/src/selection/tests.rs, storytold/photocraft d185a08b5): the boxes Photoshop 2024
 * returned after Subtract from Sample, the uneven a/b steps of the 8-bit Lab grid, and the levels
 * of Photoshop 2025's Blues preset. */
#define PC_MEM_TAG MEM_MISC
#include "ops.h"
#include <math.h>
#include <stdio.h>

static int g_fail;

static void check(bool ok, const char *what) {
	printf("  %-64s %s\n", what, ok ? "ok" : "FAIL");
	if (!ok) g_fail++;
}

/* (lo, hi, subtracted value, fuzziness, new lo, new hi) on the a axis */
static const float SUBTRACT_A[][6] = {
	{ 0, 20, 5, 40, 5, 20 }, { 0, 20, 10, 40, 0, 10 }, { 0, 20, 15, 40, 0, 15 }, { 0, 20, 0, 40, 2.68f, 20 },
	{ 0, 20, -2, 40, 0.68f, 20 }, { 0, 20, -3, 40, 2.36f, 20 }, { 0, 20, -8, 40, 0.04f, 20 }, { 0, 20, -11, 40, 2.4f, 20 },
	{ 0, 20, -13, 40, 0.4f, 20 }, { 0, 20, -14, 40, 0, 20 }, { 0, 20, 20, 40, 0, 17.32f }, { 0, 20, 23, 40, 0, 17.64f },
	{ 0, 20, 33, 40, 0, 19.6f }, { 0, 20, 0, 80, 5.35f, 20 }, { 0, 20, -12, 80, 4.05f, 20 }, { 0, 20, -22, 80, 4.76f, 20 },
	{ 0, 20, -30, 80, 0, 20 }, { 0, 6, 4, 40, 0, 4 }, { 0, 2, 0, 40, 2, 2 }, { 0, 2, 3, 40, 0, 0.32f },
};

static float blues_level(uint8_t r, uint8_t g, uint8_t b) {
	ColorRangeOptions o = { 0 };
	o.kind = CR_BLUES;
	uint8_t p[4] = { r, g, b, 255 };
	return op_color_range_pixel(p, 0, 0, 1, 1, &o) * 255.0f;
}

int main(void) {
	printf("test_color_range: Photoshop's Color Range (PhotoCraft's measurements)\n");
	int bad = 0;
	for (size_t i = 0; i < sizeof SUBTRACT_A / sizeof SUBTRACT_A[0]; i++) {
		const float *t = SUBTRACT_A[i];
		float lo[3] = { 50, t[0], 0 }, hi[3] = { 50, t[1], 0 }, m[3] = { 50, t[2], 0 };
		op_color_range_subtract(lo, hi, m, t[3]);
		if (fabsf(lo[1] - t[4]) >= 0.03f || fabsf(hi[1] - t[5]) >= 0.03f) {
			printf("    a [%g, %g] - %g at %g: [%g, %g] vs Photoshop [%g, %g]\n", t[0], t[1], t[2], t[3], lo[1], hi[1], t[4], t[5]);
			bad++;
		}
	}
	check(bad == 0, "Subtract from Sample reshapes the a axis like Photoshop (20 boxes)");
	static const float SUB_L[4][2] = { { 40, 43.14f }, { 34.902f, 41.17f }, { 25.098f, 40.79f }, { 45.098f, 45.1f } };
	bad = 0;
	for (int i = 0; i < 4; i++) {
		float lo[3] = { 40, 0, 0 }, hi[3] = { 60, 0, 0 }, m[3] = { SUB_L[i][0], 0, 0 };
		op_color_range_subtract(lo, hi, m, 40);
		if (fabsf(lo[0] - SUB_L[i][1]) >= 0.05f) bad++;
	}
	check(bad == 0, "...and the lightness axis (4 boxes)");
	{
		float lo[3] = { 53.58f, 0, 0 }, hi[3] = { 59.05f, 30.56f, 25.03f }, m[3] = { 53.33f, -28.71f, 36.45f };
		float wl[3] = { 56.47f, 0, 0 }, wh[3] = { 59.05f, 30.56f, 23.05f };
		op_color_range_subtract(lo, hi, m, 40);
		bool ok = true;
		for (int k = 0; k < 3; k++) ok = ok && fabsf(lo[k] - wl[k]) < 0.05f && fabsf(hi[k] - wh[k]) < 0.05f;
		check(ok, "...and all three axes at once");
	}
	{
		float lo[3] = { 50, 10, -20 }, hi[3] = { 50, 10, -20 };
		float self[3] = { 50, 10, -20 }, up[3] = { 50, 11, -20 }, down[3] = { 50, 9, -20 };
		bool full = true;
		for (int f = 1; f <= 40; f *= 2) full = full && op_color_range_coverage(self, lo, hi, (float)f) == 1.0f;
		check(full, "the sampled colour is fully selected at any fuzziness");
		float w = 40.0f * 256.0f / 255.0f;
		float pu = fminf(floorf((1.0f - 2.0f * (4.5f / w) * (4.5f / w)) * 256.0f), 255.0f) / 255.0f;
		float pd = fminf(floorf((1.0f - 2.0f * (1.5f / w) * (1.5f / w)) * 256.0f), 255.0f) / 255.0f;
		check(op_color_range_coverage(up, lo, hi, 40) == pu && op_color_range_coverage(down, lo, hi, 40) == pd,
			"8-bit grid: a step above counts 1.5 units, one below 0.5 (x3)");
		float l1[3] = { 51, 10, -20 }, l0[3] = { 49, 10, -20 };
		check(op_color_range_coverage(l1, lo, hi, 40) == op_color_range_coverage(l0, lo, hi, 40), "lightness steps are symmetric");
		float far[3] = { 50, 40, -20 };
		check(op_color_range_coverage(far, lo, hi, 40) == 0.0f && op_color_range_coverage(up, lo, hi, 0) == 0.0f,
			"nothing a fuzziness away, exact colours only at fuzziness 0");
	}
	{
		float a = blues_level(0x3d, 0x3f, 0x54), b = blues_level(0, 0, 84), c = blues_level(61, 61, 153);
		printf("    Blues: %.1f %.1f %.1f (Photoshop 35 140 129)\n", a, b, c);
		check(fabsf(a - 35) <= 1 && fabsf(b - 140) <= 1 && fabsf(c - 129) <= 1, "Blues weighs dark colours like Photoshop 2025");
	}
	{
		float rgb[3] = { 1, 0, 0 }, lab[3];
		op_color_range_lab(rgb, lab);
		printf("    sRGB red in Lab D50: %.2f %.2f %.2f\n", lab[0], lab[1], lab[2]);
		check(fabsf(lab[0] - 54.29f) < 0.5f && fabsf(lab[1] - 80.81f) < 1.0f && fabsf(lab[2] - 69.89f) < 1.0f, "sRGB to Lab D50 (ICC)");
	}
	printf(g_fail ? "test_color_range: %d FAILED\n" : "test_color_range: OK\n", g_fail);
	return g_fail ? 1 : 0;
}
