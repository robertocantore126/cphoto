/* Gate: Filter > Stylize > Visual Kei Poster (filters_vkei.c). Skin turns pale tint and bright,
 * saturated reds stay red, greys keep their order with a crushed black, alpha is kept, and a
 * rectangle filtered on its own (with the halo) matches the same rectangle of a whole pass, so
 * tiles, the selection and the preview agree. test_vkei.exe out.ppm writes the chart. */
#define PC_MEM_TAG MEM_MISC
#include "filters.h"
#include "plat.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fail;

static void check(bool ok, const char *what) {
	printf("  %-66s %s\n", what, ok ? "ok" : "FAIL");
	if (!ok) g_fail++;
}

/* one pixel through the filter, no glow or grain */
static void one(const FilterExParams *p0, const float in[4], float out[4]) {
	FilterExParams p = *p0;
	p.amp_max = 0.0f; p.noise = 0.0f;
	float i4[4], o4[4];
	memcpy(i4, in, sizeof i4);
	FilterPass f = { i4, o4, 1, 1, 0, 0, 0, 0, 1, 1 };
	filter_ex_apply(&p, &f, 1, 1, 0, 0);
	memcpy(out, o4, sizeof o4);
}

#define W 240
#define H 160

static void chart(float *px) {
	for (int y = 0; y < H; y++)
		for (int x = 0; x < W; x++) {
			float *p = px + ((size_t)y * W + x) * 4, t = (float)x / (W - 1);
			int band = y / 40;
			static const float base[4][3] = { { 0.95f, 0.80f, 0.70f }, { 0.60f, 0.40f, 0.30f }, { 0.85f, 0.20f, 0.10f }, { 1, 1, 1 } };
			for (int k = 0; k < 3; k++) p[k] = fminf(base[band][k] * (0.2f + t), 1.0f);
			p[3] = (x / 20 + y / 20) % 7 == 0 ? 0.5f : 1.0f;
		}
}

static void run(const FilterExParams *p, const float *in, float *out, Rect r) {
	int grow = filter_ex_halo(p);
	Rect g = rect_isect(rect_make(r.x0 - grow, r.y0 - grow, r.x1 + grow, r.y1 + grow), rect_make(0, 0, W, H));
	int gw = rect_w(g), gh = rect_h(g);
	float *bi = malloc((size_t)gw * gh * 16), *bo = malloc((size_t)gw * gh * 16);
	for (int y = 0; y < gh; y++) memcpy(bi + (size_t)y * gw * 4, in + ((size_t)(g.y0 + y) * W + g.x0) * 4, (size_t)gw * 16);
	FilterPass f = { bi, bo, gw, gh, g.x0, g.y0, r.x0 - g.x0, r.y0 - g.y0, rect_w(r), rect_h(r) };
	filter_ex_apply(p, &f, W, H, 0, 0);
	for (int y = 0; y < rect_h(r); y++)
		memcpy(out + ((size_t)(r.y0 + y) * W + r.x0) * 4, bo + ((size_t)(f.ry + y) * gw + f.rx) * 4, (size_t)rect_w(r) * 16);
	free(bi); free(bo);
}

/* Visual Kei Acid at two sizes of the same picture: n pixels a side, dark left, light right, a red disc */
static void acid_at(int n, const FilterExParams *p, float at[4][4]) {
	float *in = malloc((size_t)n * n * 16), *out = malloc((size_t)n * n * 16);
	for (int y = 0; y < n; y++)
		for (int x = 0; x < n; x++) {
			float *q = in + ((size_t)y * n + x) * 4, u = (float)x / n - 0.5f, v = (float)y / n - 0.75f;
			float g = x < n / 4 ? 0.0f : x < n / 2 ? 0.12f : 0.9f;
			q[0] = g; q[1] = g * 0.97f; q[2] = g * 0.94f; q[3] = 0.5f;
			if (u * u + v * v < 0.02f) { q[0] = 0.85f; q[1] = 0.2f; q[2] = 0.1f; }
		}
	FilterPass f = { in, out, n, n, 0, 0, 0, 0, n, n };
	filter_ex_apply(p, &f, n, n, 0, 0);
	static const float P[4][2] = { { 0.12f, 0.3f }, { 0.37f, 0.3f }, { 0.8f, 0.3f }, { 0.5f, 0.75f } };
	for (int i = 0; i < 4; i++) memcpy(at[i], out + ((size_t)(P[i][1] * n) * n + (size_t)(P[i][0] * n)) * 4, 16);
	free(in); free(out);
}

static void acid_checks(void) {
	FilterExParams p;
	filter_ex_defaults(FILTER_VKEI_ACID, &p);
	p.noise = 0.0f;
	float a[4][4], b[4][4], worst = 0.0f;
	acid_at(160, &p, a);
	acid_at(480, &p, b);
	for (int i = 0; i < 4; i++) {
		printf("    acid %d: %.0f %.0f %.0f\n", i, b[i][0] * 255, b[i][1] * 255, b[i][2] * 255);
		for (int k = 0; k < 4; k++) worst = fmaxf(worst, fabsf(a[i][k] - b[i][k]));
	}
	float sp = fmaxf(b[0][0], fmaxf(b[0][1], b[0][2])) - fminf(b[0][0], fminf(b[0][1], b[0][2]));
	check(b[0][1] > 0.8f && sp < 0.05f, "Acid: black turns white and stays neutral");
	check(fmaxf(b[2][0], fmaxf(b[2][1], b[2][2])) < b[1][0], "Acid: light areas come out darker than dark ones");
	check(b[3][0] > b[3][1] + 0.2f && b[0][3] == 0.5f, "Acid: red stays red and alpha is kept");
	check(worst < 0.06f, "Acid: the same picture at three times the size gets the same colours");
	p.base.amount = 0.0f;
	acid_at(160, &p, a);
	check(fabsf(a[2][0] - 0.9f) < 1e-5f, "Acid: Strength 0 leaves the image unchanged");
}

int main(int argc, char **argv) {
	par_init();
	printf("test_vkei: Visual Kei Poster\n");
	FilterExParams p;
	filter_ex_defaults(FILTER_VKEI, &p);
	check(filter_ex_halo(&p) >= 24, "the glow's halo covers its Gaussian (3 x size)");
	float o[4];
	one(&p, (float[4]){ 0.85f, 0.62f, 0.50f, 1 }, o);
	printf("    skin 217,158,128 -> %.0f %.0f %.0f\n", o[0] * 255, o[1] * 255, o[2] * 255);
	check(o[1] > o[0] && o[2] > o[0] && o[0] > 0.6f, "mid skin turns pale mint (green, blue above red) and bright");
	p.mode = 1;
	one(&p, (float[4]){ 0.85f, 0.62f, 0.50f, 1 }, o);
	check(o[2] > o[1] && o[1] > o[0], "Ice Blue: blue above green above red");
	p.mode = 0;
	one(&p, (float[4]){ 0.85f, 0.20f, 0.10f, 1 }, o);
	printf("    red 217,51,26 -> %.0f %.0f %.0f\n", o[0] * 255, o[1] * 255, o[2] * 255);
	check(o[0] > 0.75f && o[1] < 0.2f && o[2] < 0.2f, "a saturated red stays a deep, saturated red");
	float g1[4], g2[4], k0[4];
	one(&p, (float[4]){ 0.3f, 0.3f, 0.3f, 1 }, g1);
	one(&p, (float[4]){ 0.6f, 0.6f, 0.6f, 1 }, g2);
	one(&p, (float[4]){ 0.06f, 0.06f, 0.06f, 0.4f }, k0);
	check(g1[1] < g2[1] && g2[1] < 0.8f && k0[1] < 0.03f, "greys keep their order; near-black crushes");
	check(k0[3] == 0.4f, "alpha is kept");
	p.base.amount = 0.0f;
	one(&p, (float[4]){ 0.85f, 0.62f, 0.50f, 1 }, o);
	check(fabsf(o[0] - 0.85f) < 1e-6f && fabsf(o[2] - 0.5f) < 1e-6f, "Strength 0 leaves the image unchanged");
	p.base.amount = 100.0f;

	float *in = malloc(W * H * 16), *whole = malloc(W * H * 16), *tiled = malloc(W * H * 16);
	chart(in);
	run(&p, in, whole, rect_make(0, 0, W, H));
	for (int ty = 0; ty < H; ty += 64)
		for (int tx = 0; tx < W; tx += 64) run(&p, in, tiled, rect_make(tx, ty, tx + 64 < W ? tx + 64 : W, ty + 64 < H ? ty + 64 : H));
	float worst = 0.0f;
	for (int i = 0; i < W * H * 4; i++) worst = fmaxf(worst, fabsf(whole[i] - tiled[i]));
	printf("    tiled vs whole: max difference %.6f\n", worst);
	check(worst < 1e-3f, "64-px tiles with the halo match one whole pass (glow, grain)");
	if (argc > 1) {
		FILE *fp = fopen(argv[1], "wb");
		fprintf(fp, "P6 %d %d 255\n", W * 2, H);
		for (int y = 0; y < H; y++)
			for (int half = 0; half < 2; half++)
				for (int x = 0; x < W; x++) {
					const float *s = (half ? whole : in) + ((size_t)y * W + x) * 4;
					for (int k = 0; k < 3; k++) fputc((int)lroundf(fminf(fmaxf(s[k], 0), 1) * 255), fp);
				}
		fclose(fp);
	}
	free(in); free(whole); free(tiled);
	acid_checks();
	printf(g_fail ? "test_vkei: %d FAILED\n" : "test_vkei: OK\n", g_fail);
	return g_fail ? 1 : 0;
}
