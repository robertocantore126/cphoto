/* Probe: what a fixture's effects parse to, and what the chiselled height does at the bottom-right
 * corner of a rectangle like the fixture's (the pixels the bevel-chisel gate is worst on).
 *   probe_fx_params.exe file.psd [size depth] */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "io.h"
#include "psd.h"
#include "psd_fx.h"
#include "psd_fx_dist.h"
#include "psd_fx_map.h"
#include "plat.h"
#include "trace/trace.h"
#include <math.h>
#include <stdio.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

static const char *KIND[] = { "drop shadow", "inner shadow", "outer glow", "inner glow", "color overlay",
	"gradient overlay", "stroke", "satin", "bevel" };

int main(int argc, char **argv) {
	par_init();
	io_init();
	trace_init();
	if (argc < 2) { printf("usage: probe_fx_params file.psd [size depth]\n"); return 1; }
	wchar_t path[520];
	MultiByteToWideChar(CP_UTF8, 0, argv[1], -1, path, 520);
	char err[256] = "";
	PsdFile *p = psd_open(path, err, sizeof err);
	if (!p) { printf("open: %s\n", err); return 1; }
	for (int i = 0; i < p->nlayers; i++) {
		Fx fx;
		FxStats st;
		memset(&st, 0, sizeof st);
		if (!psd_fx_parse(&p->layers[i], &fx, &st)) continue;
		for (int j = 0; j < fx.n; j++) {
			const FxEffect *e = &fx.e[j];
			printf("layer %d %s: %s size %.2f depth %.3f soften %.2f spread %.3f range %.3f "
				"noise %.3f tech %d style %d up %d angle %.1f alt %.1f precise %d\n",
				i, p->layers[i].name, KIND[e->kind], (double)e->size, (double)e->depth, (double)e->soften,
				(double)e->spread, (double)e->range, (double)e->noise, e->tech, e->bevel_style,
				(int)e->bevel_up, (double)e->angle, (double)e->altitude, (int)e->precise);
			printf("    contour n %d:", e->contour.n);
			for (int q = 0; q < e->contour.n && q < 6; q++) printf(" (%.3f,%.3f)", (double)e->contour.in[q], (double)e->contour.out[q]);
			printf("\n    gloss n %d:", e->gloss.n);
			for (int q = 0; q < e->gloss.n && q < 6; q++) printf(" (%.3f,%.3f)", (double)e->gloss.in[q], (double)e->gloss.out[q]);
			printf("\n");
		}
	}
	psd_close(p);

	/* The fixture's rectangle: 320 x 230, its bottom-right corner at (330, 240) on this map. */
	float size = argc > 2 ? (float)atof(argv[2]) : 10.0f /* , depth */;
	float depth_pct = argc > 3 ? (float)atof(argv[3]) : 1.5f;
	int w = 340, h = 250, x0 = 10, y0 = 10, x1 = 330, y1 = 240;
	FxMap s = fxmap_new(w, h, 0.0f);
	for (int y = 0; y < h; y++)
		for (int x = 0; x < w; x++)
			s.v[(size_t)y * w + x] = (x >= x0 && x < x1 && y >= y0 && y < y1) ? 1.0f : 0.0f;
	FxSharp sh = fxsharp_find(&s);
	printf("\nsharp edges: %d (a binary edge has none, distance.rs sharp_edges)\n", sh.n);
	FxMap din = fxmap_bevel_dist(&s, &sh, true, size);
	float ramp = size + 1.0f, depth = depth_pct * size * 0.5f;
	float a = 120.0f * 3.14159265f / 180.0f, al = 30.0f * 3.14159265f / 180.0f;
	float L[3] = { cosf(a) * cosf(al), -sinf(a) * cosf(al), sinf(al) }, se = L[2];
	printf("size %.1f ramp %.1f depth %.2f light %.3f %.3f %.3f\n", (double)size, (double)ramp,
		(double)depth, (double)L[0], (double)L[1], (double)L[2]);
	for (int y = y1 - 4; y < y1; y++) {
		for (int x = x1 - 4; x < x1; x++) {
			float hv = din.v[(size_t)y * w + x] > 0.0f ? fminf(fmaxf((din.v[(size_t)y * w + x] + 0.5f) / ramp, 0.0f), 1.0f) : 0.0f;
			printf("  (%d,%d) din %5.2f h %.4f", x, y, (double)din.v[(size_t)y * w + x], (double)hv);
		}
		printf("\n");
	}
	printf("shade and shadow coverage (0 = no shadow, 1 = full):\n");
	for (int y = y1 - 4; y < y1; y++) {
		for (int x = x1 - 4; x < x1; x++) {
			float h1 = fxmap_at(&din, x + 1, y) > 0.0f ? fminf((fxmap_at(&din, x + 1, y) + 0.5f) / ramp, 1.0f) : 0.0f;
			float h2 = fxmap_at(&din, x - 1, y) > 0.0f ? fminf((fxmap_at(&din, x - 1, y) + 0.5f) / ramp, 1.0f) : 0.0f;
			float h3 = fxmap_at(&din, x, y + 1) > 0.0f ? fminf((fxmap_at(&din, x, y + 1) + 0.5f) / ramp, 1.0f) : 0.0f;
			float h4 = fxmap_at(&din, x, y - 1) > 0.0f ? fminf((fxmap_at(&din, x, y - 1) + 0.5f) / ramp, 1.0f) : 0.0f;
			float gx = (h1 - h2) * 0.5f * depth, gy = (h3 - h4) * 0.5f * depth;
			float len = sqrtf(gx * gx + gy * gy + 1.0f);
			float shade = (-gx * L[0] - gy * L[1] + L[2]) / len;
			float k = shade - se, cov = k > 0.0f ? 0.0f : fminf(-k / (se > 1e-3f ? se : 1e-3f), 1.0f);
			printf("  (%d,%d) gx %+5.2f gy %+5.2f shade %+5.3f shadow %.3f\n", x, y, (double)gx, (double)gy,
				(double)shade, (double)cov);
		}
	}
	/* Does the tent keep a constant where it is flat? (A glow's coverage is scaled by it.) */
	FxMap flat = fxmap_new(200, 200, 1.0f);
	fxmap_tent(&flat, 15.3f);
	printf("\ntent 15.3 over a constant 1.0: centre %.4f, 1 px inside the border %.4f\n",
		(double)fxmap_at(&flat, 100, 100), (double)fxmap_at(&flat, 1, 100));
	fxmap_tent(&flat, 15.3f);
	printf("twice: %.4f\n", (double)fxmap_at(&flat, 100, 100));
	fxmap_free(&flat);
	fxmap_free(&din);
	fxsharp_free(&sh);
	fxmap_free(&s);
	return 0;
}
