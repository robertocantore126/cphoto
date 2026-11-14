/* Probe (not a gate): where a PSD/PSB composite disagrees with Photoshop's own composite, and what
 * sits on top of the stack there. Walks the layer records from the top of the file down for every
 * cell of a coarse grid and stops at the first thing that shapes the picture: the topmost opaque
 * layer ('.'), an adjustment cphoto computes ('A'), an adjustment it drops ('g' gradient map,
 * 'a' anything else), a smart object, text or fill layer shown as stored pixels ('s'), or a group
 * it can only flatten ('G'). Content whose layer carries effects is reported as 'e', an upper
 * bound for the effects' own share (an effect only paints a band around the edge).
 *   probe_psd_attrib.exe [--budget-mb N] file.psd
 * The attribution is a proxy: a layer's rectangle stands in for its pixels, so a shape that does
 * not fill its rectangle lends its cells to the layer underneath. */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "psd.h"
#include "spill.h"
#include "plat.h"
#include "trace/trace.h"
#include <stdio.h>
#include <stdlib.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#define COLS 40
#define ROWS 50

enum { F_CONTENT, F_EFFECTS, F_ADJ, F_GRAD, F_DROPPED, F_SMART, F_GROUP, F_COUNT };
static const char KINDC[F_COUNT] = { '.', 'e', 'A', 'g', 'a', 's', 'G' };
static const char *FNAME[F_COUNT] = {
	"content we draw", "content whose layer has effects", "adjustment we compute",
	"gradient map, dropped", "another adjustment, dropped", "smart object, text or fill layer",
	"group flattened approximately",
};

static bool inside(const PsdLayer *l, int x0, int y0, int x1, int y1) {
	return l->left < x1 && l->right > x0 && l->top < y1 && l->bottom > y0;
}

/* An opaque layer hides everything under it; opacity and masks are per pixel, so this is the
 * coarse "surely covers" test the attribution leans on. */
static bool covers(const PsdLayer *l) {
	return l->opacity >= 200 && l->fill >= 200 && !l->has_mask && l->clipping == 0;
}

static int classify(const PsdFile *p, int x0, int y0, int x1, int y1) {
	for (int i = p->nlayers - 1; i >= 0; i--) {
		const PsdLayer *l = &p->layers[i];
		if (l->flags & 2) continue; /* hidden */
		if (!inside(l, x0, y0, x1, y1)) continue;
		if (l->section == 1) { /* a group start: pass-through at 100 % is transparent to the walk */
			bool passthrough = memcmp(l->blend, "pass", 4) == 0 && l->opacity == 255;
			if (!passthrough) return F_GROUP;
			continue;
		}
		if (l->section != 0) continue;
		if (l->adj[0]) {
			Adjust a;
			char why[64];
			if (psd_map_adjust(l, &a, why, sizeof why)) return F_ADJ;
			return memcmp(l->adj, "grdm", 4) == 0 ? F_GRAD : F_DROPPED;
		}
		if (l->smart || l->text || l->fill_layer) return F_SMART;
		if (covers(l)) return (l->fx_len || l->lrfx_len) ? F_EFFECTS : F_CONTENT;
	}
	return F_CONTENT;
}

int main(int argc, char **argv) {
	par_init();
	trace_init();
	int i = 1;
	if (argc > 2 && strcmp(argv[1], "--budget-mb") == 0) {
		CreateDirectoryW(L"E:\\cphoto-scratch", NULL);
		spill_configure(L"E:\\cphoto-scratch", (int64_t)atoll(argv[2]) << 20);
		i = 3;
	}
	/* --at X,Y: dump the stack of the composite at one pixel, to see which layer shapes it. */
	int at_x = -1, at_y = -1;
	if (i + 1 < argc && strcmp(argv[i], "--at") == 0) {
		sscanf(argv[i + 1], "%d,%d", &at_x, &at_y);
		i += 2;
	}
	if (i >= argc) { printf("usage: probe_psd_attrib [--budget-mb N] [--at X,Y] file.psd\n"); return 1; }
	wchar_t path[520];
	MultiByteToWideChar(CP_UTF8, 0, argv[i], -1, path, 520);
	char err[256] = "";
	PsdFile *p = psd_open(path, err, sizeof err);
	if (!p) { printf("%s: %s\n", argv[i], err); return 1; }
	PsdReport rep;
	Document *d = psd_to_document(p, "attrib", &rep, err, sizeof err);
	if (!d) { printf("import: %s\n", err); psd_close(p); return 1; }
	/* CPHOTO_ATTRIB_FLIP inverts visibility after the import: if the file's own composite is the one
	 * its layers describe, the correct reading of the visibility bit leaves the smaller error. */
	/* Ablations: switch one mechanism of the base compositor off and see which one carries the gap.
	 * NOMASK: ignore every layer mask; NOBLEND: every layer Normal; NOOPAC: full opacity and fill;
	 * NOCLIP: ignore clipping masks. */
	{
		bool nomask = getenv("CPHOTO_ATTRIB_NOMASK") != NULL, noblend = getenv("CPHOTO_ATTRIB_NOBLEND") != NULL;
		bool noopac = getenv("CPHOTO_ATTRIB_NOOPAC") != NULL, noclip = getenv("CPHOTO_ATTRIB_NOCLIP") != NULL;
		if (nomask || noblend || noopac || noclip) {
			printf("  ablation:%s%s%s%s\n", nomask ? " no masks" : "", noblend ? " all Normal" : "",
				noopac ? " full opacity" : "", noclip ? " no clipping" : "");
			for (int k = 0; k < d->nlayers; k++) {
				Layer *l = &d->layers[k];
				if (nomask) l->mask_enabled = false;
				if (noblend) l->blend = BLEND_NORMAL;
				if (noopac) { l->opacity = 1.0f; l->fill_opacity = 1.0f; }
				if (noclip) l->clipped = false;
			}
		}
	}
	if (getenv("CPHOTO_ATTRIB_FLIP")) {
		int on = 0;
		for (int k = 0; k < d->nlayers; k++) { d->layers[k].visible = !d->layers[k].visible; on += d->layers[k].visible; }
		printf("  flipped visibility: %d of %d layers now visible\n", on, d->nlayers);
	}
	CompCache c;
	cache_init(&c, d->w, d->h);
	cache_update(&c, d);
	uint8_t *ref = xmalloc((size_t)d->w * d->h * 4);
	if (!psd_read_merged(p, ref, err, sizeof err)) { printf("%s\n", err); xfree(ref); cache_free(&c); doc_free(d); psd_close(p); return 1; }
	int cw = (d->w + COLS - 1) / COLS, ch = (d->h + ROWS - 1) / ROWS;
	double cells = 0, err_sum = 0;
	/* The file's own composite can be transparent or premultiplied where the canvas is empty, and
	 * this probe flattens ours over white: keep the difference over opaque reference pixels apart,
	 * or the empty margins are counted as pure error. */
	double opaque_share = 0, opaque_err = 0;
	long long n_opaque = 0;
	/* Signed means tell a global tone difference (ours and the file's average far apart) from local
	 * misses (the averages agree). */
	double sum_ours = 0, sum_ref = 0, sum_diff = 0;
	long long n_all = 0;
	double feature_cells[F_COUNT] = { 0 }, feature_err[F_COUNT] = { 0 };
	static char kind[ROWS][COLS];
	static int band[ROWS][COLS];
	for (int cy = 0; cy < ROWS; cy++)
		for (int cx = 0; cx < COLS; cx++) {
			int x0 = cx * cw, y0 = cy * ch, x1 = imin(x0 + cw, d->w), y1 = imin(y0 + ch, d->h);
			double sum = 0;
			long long n = 0;
			for (int y = y0; y < y1; y++)
				for (int x = x0; x < x1; x++) {
					size_t at = (size_t)y * d->w + x;
					const uint8_t *q = c.lvl[0] + at * 4, *r = ref + at * 4;
					for (int k = 0; k < 3; k++) {
						int a = q[3], v = imin(255, (q[k] * 255 + (255 - a) * 255 + 127) / 255);
						sum += abs(v - r[k]);
						sum_ours += v;
						sum_ref += r[k];
						sum_diff += v - r[k];
						n_all++;
						n++;
						if (r[3] == 255) {
							opaque_err += abs(v - r[k]);
							n_opaque++;
						}
					}
				}
			double e = n ? sum / n : 0;
			int f = classify(p, x0, y0, x1, y1);
			kind[cy][cx] = KINDC[f];
			band[cy][cx] = e < 4 ? 0 : e < 16 ? 1 : e < 40 ? 2 : 3;
			cells++;
			err_sum += e;
			feature_cells[f]++;
			feature_err[f] += e;
		}
	printf("%s: %dx%d, %d records; cell %dx%d px\n", argv[i], d->w, d->h, p->nlayers, cw, ch);
	{
		int fhidden = 0, vis = 0, n = 0;
		for (int k = 0; k < p->nlayers; k++) fhidden += (p->layers[k].flags & 2) != 0;
		for (int k = 0; k < d->nlayers; k++) { n++; vis += d->layers[k].visible; }
		printf("  hidden bit on %d of %d records; %d of %d document layers visible\n", fhidden, p->nlayers, vis, n);
	}
	printf("kind: %s\n", "'.' content, 'e' content with effects, 'A' adjustment we compute, 'g' gradient map dropped, 'a' other dropped, 's' smart/text, 'G' flattened group");
	printf("error: 0 = under 4 levels, 1 = 4-15, 2 = 16-40, 3 = over 40\n");
	for (int cy = 0; cy < ROWS; cy++) {
		printf("  ");
		for (int cx = 0; cx < COLS; cx++) putchar(kind[cy][cx]);
		printf("  ");
		for (int cx = 0; cx < COLS; cx++) putchar('0' + band[cy][cx]);
		putchar('\n');
	}
	if (at_x >= 0 && at_x < d->w && at_y >= 0 && at_y < d->h) {
		size_t at = (size_t)at_y * d->w + at_x;
		const uint8_t *q = c.lvl[0] + at * 4, *r = ref + at * 4;
		printf("  at %d,%d: ours %d,%d,%d,%d (over white %d), file %d,%d,%d,%d\n", at_x, at_y, q[0], q[1], q[2], q[3],
			imin(255, (q[1] * 255 + (255 - q[3]) * 255 + 127) / 255), r[0], r[1], r[2], r[3]);
		for (int k = d->nlayers - 1; k >= 0; k--) {
			Layer *l = &d->layers[k];
			float px[4] = { 0, 0, 0, 0 };
			surface_read_rgba(&l->pixels, at_x, at_y, px);
			if (px[3] <= 0.002f) continue;
			printf("    [%2d] %-28s a=%.2f rgb=%.2f,%.2f,%.2f blend=%d op=%.2f fill=%.2f vis=%d clip=%d kind=%d\n", k, l->name, px[3], px[0], px[1], px[2],
				(int)l->blend, l->opacity, l->fill_opacity, (int)l->visible, (int)l->clipped, (int)l->kind);
		}
	}
	{
		/* Pixel-level error punishes a one-pixel move as hard as a wrong colour. Block means tell the
		 * two apart: a busy collage disagrees everywhere at pixel level and agrees in tone. */
		enum { BS = 8 };
		int bw = (d->w + BS - 1) / BS, bh = (d->h + BS - 1) / BS;
		double *bo = pc_calloc((size_t)bw * bh, sizeof(double), MEM_MISC);
		double *br = pc_calloc((size_t)bw * bh, sizeof(double), MEM_MISC);
		double *bn = pc_calloc((size_t)bw * bh, sizeof(double), MEM_MISC);
		for (int y = 0; y < d->h; y++)
			for (int x = 0; x < d->w; x++) {
				size_t at = (size_t)y * d->w + x, blk = (size_t)(y / BS) * bw + x / BS;
				const uint8_t *q = c.lvl[0] + at * 4, *r = ref + at * 4;
				for (int k = 0; k < 3; k++) {
					bo[blk] += imin(255, (q[k] * 255 + (255 - q[3]) * 255 + 127) / 255);
					br[blk] += r[k];
					bn[blk] += 1;
				}
			}
		double be = 0;
		for (int i = 0; i < bw * bh; i++) if (bn[i] > 0) be += fabs(bo[i] - br[i]) / bn[i];
		double total = (double)d->w * d->h;
		printf("  8x8 block means: mean error %.2f (pixel level %.2f)\n", be / (double)(bw * bh),
			err_sum > 0 && cells > 0 ? err_sum / cells : 0.0);
		xfree(bo); xfree(br); xfree(bn);
		printf("  reference alpha: %.1f%% of the canvas is opaque; over those the mean error is %.2f\n",
			100.0 * (double)n_opaque / (3.0 * total), n_opaque ? opaque_err / (double)n_opaque : 0.0);
		if (n_all > 0)
			printf("  means: ours %.1f, file %.1f, ours-file %+.1f\n", (double)sum_ours / (double)n_all,
				(double)sum_ref / (double)n_all, (double)sum_diff / (double)n_all);
	}
	printf("  %-40s %5s %7s %8s %8s\n", "topmost feature", "cells", "of all", "mean err", "err mass");
	if (!cells) cells = 1;
	if (err_sum <= 0) err_sum = 1e-9;
	for (int f = 0; f < F_COUNT; f++) {
		if (feature_cells[f] <= 0) continue;
		printf("  %-40s %5.0f %6.1f%% %8.2f %7.1f%%\n", FNAME[f], feature_cells[f],
			100.0 * feature_cells[f] / cells, feature_err[f] / feature_cells[f], 100.0 * feature_err[f] / err_sum);
	}
	xfree(ref);
	cache_free(&c);
	doc_free(d);
	psd_close(p);
	return 0;
}
