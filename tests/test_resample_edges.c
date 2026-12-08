/* Gate: resampling edges, ported from PhotoCraft's tests (crates/algo/src/resample/*, upstream
 * d185a08b5). Preserve Details enlarges a hard edge 2x the way Photoshop does, without a halo
 * (#14794); the other methods keep their rows; a white shape on transparency shrinks with the
 * same coverage as a black one and no dark fringe (#10639). */
#define PC_MEM_TAG MEM_MISC
#include "ops.h"
#include "plat.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

static int g_fail;

static void check(bool ok, const char *what) {
	printf("  %-70s %s\n", what, ok ? "ok" : "FAIL");
	if (!ok) g_fail++;
}

/* PhotoCraft's #14794 document: white 400x300, red square at (0,0), blue at (300,200), green at (175,125). */
static void document(Surface *s) {
	float clear[4] = { 0, 0, 0, 0 }, white[4] = { 1, 1, 1, 1 }, red[4] = { 1, 0, 0, 1 }, blue[4] = { 0, 0, 1, 1 }, green[4] = { 0, 1, 0, 1 };
	surface_init(s, pf_make(MODE_RGB, SAMPLE_U8, true), clear);
	surface_fill_rect(s, rect_make(0, 0, 400, 300), white);
	surface_fill_rect(s, rect_make(0, 0, 100, 100), red);
	surface_fill_rect(s, rect_make(300, 200, 400, 300), blue);
	surface_fill_rect(s, rect_make(175, 125, 225, 175), green);
}

static void green_row(const Surface *s, int y, int x0, int n, int *out) {
	float px[4 * 16];
	surface_read_rgba_region(s, rect_make(x0, y, x0 + n, y + 1), px);
	for (int i = 0; i < n; i++) out[i] = (int)lroundf(px[i * 4 + 1] * 255.0f);
}

static void print_row(const char *name, const int *r, int n) {
	printf("    %-22s", name);
	for (int i = 0; i < n; i++) printf(" %3d", r[i]);
	printf("\n");
}

/* A disc of colour v with a hole, alpha antialiased (#10639's glyph). */
static void disc(Surface *s, float v, SampleType st) {
	float clear[4] = { 0, 0, 0, 0 };
	surface_init(s, pf_make(MODE_RGB, st, true), clear);
	float *px = malloc((size_t)512 * 512 * 4 * sizeof(float));
	for (int y = 0; y < 512; y++)
		for (int x = 0; x < 512; x++) {
			float r = hypotf(x - 255.5f, y - 255.5f);
			float a = 0.5f - fminf(fmaxf(r - 180.0f, -0.5f), 0.5f);
			float hole = fminf(fmaxf(fminf(fmaxf(r - 80.0f, -0.5f), 0.5f) + 0.5f, 0.0f), 1.0f);
			float *p = px + ((size_t)y * 512 + x) * 4;
			p[0] = p[1] = p[2] = v;
			p[3] = a * hole;
		}
	surface_write_rgba_region(s, rect_make(0, 0, 512, 512), px);
	free(px);
}

/* A 32x32 opaque square in a 96x96 clear area whose clear pixels store colour v. */
static void blob(Surface *s, float v, SampleType st) {
	float clear[4] = { 0, 0, 0, 0 };
	surface_init(s, pf_make(MODE_RGB, st, true), clear);
	float *px = malloc((size_t)96 * 96 * 4 * sizeof(float));
	for (int y = 0; y < 96; y++)
		for (int x = 0; x < 96; x++) {
			float *p = px + ((size_t)y * 96 + x) * 4;
			p[0] = p[1] = p[2] = v;
			p[3] = (x >= 32 && x < 64 && y >= 32 && y < 64) ? 1.0f : 0.0f;
		}
	surface_write_rgba_region(s, rect_make(0, 0, 96, 96), px);
	free(px);
}

int main(void) {
	par_init();
	printf("test_resample_edges: PhotoCraft's resampling edge cases\n");
	Rect canvas = rect_make(0, 0, 400, 300);
	Surface doc, out;
	document(&doc);
	{
		static const int ref[9] = { 0, 0, 0, 8, 247, 255, 255, 255, 255 };
		op_resize_surface_in_canvas(&out, &doc, 2.0, 2.0, RESAMPLE_PRESERVE_DETAILS, canvas);
		int row[9];
		green_row(&out, 20, 196, 9, row);
		print_row("Preserve Details 2x:", row, 9);
		bool ok = true;
		for (int i = 0; i < 9; i++) ok = ok && abs(row[i] - ref[i]) <= 2;
		check(ok, "Preserve Details enlarges a hard edge 2x like Photoshop (no halo, +-2)");
		surface_free(&out);
	}
	{
		static const struct { ResampleMode m; const char *name; int row[9]; } rows[] = {
			{ RESAMPLE_NEAREST, "Nearest", { 0, 0, 0, 0, 255, 255, 255, 255, 255 } },
			{ RESAMPLE_BILINEAR, "Bilinear", { 0, 0, 0, 64, 191, 255, 255, 255, 255 } },
			{ RESAMPLE_BICUBIC, "Bicubic", { 0, 0, 0, 58, 197, 255, 255, 255, 255 } },
			{ RESAMPLE_BICUBIC_SMOOTHER, "Bicubic Smoother", { 0, 0, 0, 66, 189, 255, 255, 255, 255 } },
			{ RESAMPLE_BICUBIC_SHARPER, "Bicubic Sharper", { 0, 0, 0, 66, 189, 255, 255, 255, 255 } },
			{ RESAMPLE_BICUBIC_AUTOMATIC, "Bicubic Automatic", { 0, 0, 0, 66, 189, 255, 255, 255, 255 } },
			{ RESAMPLE_LANCZOS, "Lanczos", { 8, 0, 0, 54, 201, 255, 255, 247, 253 } },
		};
		int bad = 0;
		for (size_t k = 0; k < sizeof rows / sizeof rows[0]; k++) {
			op_resize_surface_in_canvas(&out, &doc, 2.0, 2.0, rows[k].m, canvas);
			int row[9];
			green_row(&out, 20, 196, 9, row);
			for (int i = 0; i < 9; i++)
				if (row[i] != rows[k].row[i]) { print_row(rows[k].name, row, 9); print_row("  PhotoCraft:", rows[k].row, 9); bad++; break; }
			surface_free(&out);
		}
		check(bad == 0, "the other methods enlarge the edge as PhotoCraft does (7 rows)");
	}
	surface_free(&doc);

	static const ResampleMode shrink[4] = { RESAMPLE_BICUBIC, RESAMPLE_BICUBIC_SHARPER, RESAMPLE_LANCZOS, RESAMPLE_PRESERVE_DETAILS };
	static const SampleType depths[2] = { SAMPLE_F32, SAMPLE_U8 };
	int alpha_diff = 0, fringe = 0, few_opaque = 0;
	double k = 56.0 / 512.0;
	for (int f = 0; f < 4; f++)
		for (int dd = 0; dd < 2; dd++) {
			Surface ws, bs, wo, bo;
			disc(&ws, 1.0f, depths[dd]);
			disc(&bs, 0.0f, depths[dd]);
			op_resize_surface(&wo, &ws, k, k, shrink[f]);
			op_resize_surface(&bo, &bs, k, k, shrink[f]);
			float w[56 * 56 * 4], b[56 * 56 * 4];
			surface_read_rgba_region(&wo, rect_make(0, 0, 56, 56), w);
			surface_read_rgba_region(&bo, rect_make(0, 0, 56, 56), b);
			int opaque = 0;
			for (int i = 0; i < 56 * 56; i++) {
				const float *pw = w + i * 4, *pb = b + i * 4;
				if (fabsf(pw[3] - pb[3]) >= 1e-4f) alpha_diff++;
				if (pw[3] > 1e-3f && (pw[0] <= 0.9f || pw[1] <= 0.9f || pw[2] <= 0.9f || pb[0] >= 0.1f)) fringe++;
				if (pw[3] > 0.99f) opaque++;
			}
			if (opaque <= 100) few_opaque++;
			surface_free(&ws); surface_free(&bs); surface_free(&wo); surface_free(&bo);
		}
	printf("    shrink 512->56: alpha differences %d, fringe pixels %d\n", alpha_diff, fringe);
	check(alpha_diff == 0 && few_opaque == 0, "a white shape on transparency shrinks with a black one's coverage");
	check(fringe == 0, "...and keeps no dark fringe (#10639)");

	static const ResampleMode all[7] = { RESAMPLE_NEAREST, RESAMPLE_BILINEAR, RESAMPLE_BICUBIC, RESAMPLE_BICUBIC_SHARPER,
		RESAMPLE_BICUBIC_AUTOMATIC, RESAMPLE_LANCZOS, RESAMPLE_PRESERVE_DETAILS };
	static const double scales[3][2] = { { 0.25, 0.25 }, { 0.6, 0.6 }, { 0.4, 1.5 } };
	int stored_diff = 0;
	for (int f = 0; f < 7; f++)
		for (int dd = 0; dd < 2; dd++)
			for (int sc = 0; sc < 3; sc++) {
				Surface ws, bs, wo, bo;
				blob(&ws, 1.0f, depths[dd]);
				blob(&bs, 0.0f, depths[dd]);
				op_resize_surface(&wo, &ws, scales[sc][0], scales[sc][1], all[f]);
				op_resize_surface(&bo, &bs, scales[sc][0], scales[sc][1], all[f]);
				Rect win = op_scaled_rect(rect_make(0, 0, 96, 96), scales[sc][0], scales[sc][1]);
				win = rect_make(win.x0 - 8, win.y0 - 8, win.x1 + 8, win.y1 + 8);
				size_t m = (size_t)rect_w(win) * rect_h(win);
				float *w = malloc(m * 4 * sizeof(float)), *b = malloc(m * 4 * sizeof(float));
				surface_read_rgba_region(&wo, win, w);
				surface_read_rgba_region(&bo, win, b);
				for (size_t i = 0; i < m; i++)
					if (fabsf(w[i * 4 + 3] - b[i * 4 + 3]) >= 1e-4f) {
						printf("    differs: %s %s %.2fx%.2f at %d,%d: alpha %.5f vs %.5f\n", resample_name(all[f]), dd ? "8-bit" : "float",
							scales[sc][0], scales[sc][1], win.x0 + (int)(i % (size_t)rect_w(win)), win.y0 + (int)(i / (size_t)rect_w(win)), w[i * 4 + 3], b[i * 4 + 3]);
						stored_diff++;
						break;
					}
				free(w); free(b);
				surface_free(&ws); surface_free(&bs); surface_free(&wo); surface_free(&bo);
			}
	printf("    cases where the clear pixels' stored colour changed the alpha: %d of 42\n", stored_diff);
	check(stored_diff == 0, "transparent pixels' stored colour does not change the alpha (#10639)");
	printf(g_fail ? "test_resample_edges: %d FAILED\n" : "test_resample_edges: OK\n", g_fail);
	return g_fail ? 1 : 0;
}
