/* Document census probe (M0 P0.3): inspects a .pcc (or synthetic mixed doc) and prints
 * layer breakdown, effects/planes, masks, clipping, group depth, blend modes, Normal-run lengths (C4),
 * per-tile touching layers (min/med/max), and per-tile content bbox coverage / opacity / uniformity (K1/K3/K6).
 *
 * Usage: probe_census.exe <path.pcc> [budget_mb] */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "io.h"
#include "spill.h"
#include "plat.h"
#include "trace/trace.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

static Session g_s;

static int cmp_int(const void *a, const void *b) { return *(const int *)a - *(const int *)b; }
static int cmp_dbl(const void *a, const void *b) {
	double x = *(const double *)a, y = *(const double *)b;
	return x < y ? -1 : x > y ? 1 : 0;
}

static int layer_depth(const Document *d, const Layer *l) {
	int depth = 0;
	uint64_t pid = l->parent_id;
	while (pid != 0 && depth < 32) {
		int p = doc_find_layer_by_id(d, pid);
		if (p < 0) break;
		depth++;
		pid = d->layers[p]->parent_id;
	}
	return depth;
}

static bool root_clipped_into(const Document *d, int li) {
	for (int j = li + 1; j < d->nlayers; j++) {
		if (d->layers[j]->parent_id == 0) return d->layers[j]->clipped;
	}
	return false;
}

static bool is_run_safe(const Document *d, int li) {
	const Layer *l = d->layers[li];
	if (l->parent_id != 0 || !l->visible) return false;
	if (l->kind == LAYER_ADJUSTMENT || l->kind == LAYER_GROUP) return false;
	if (l->blend != BLEND_NORMAL) return false;
	if (l->clipped || root_clipped_into(d, li)) return false;
	if (!layer_blend_if_is_default(l) || l->knockout != 0) return false;
	if (l->fx && l->fx->on && l->fx_stack && (l->fx_stack->next + l->fx_stack->nover > 0)) return false;
	return true;
}

static void inspect_tile_u8(const uint8_t *px, const uint8_t def[4], int ch,
	double *cov_out, bool *empty_out, bool *opaque_out, bool *uniform_out) {
	int x0 = TILE_SIZE, y0 = TILE_SIZE, x1 = -1, y1 = -1;
	bool opaque = (ch == 4);
	bool uniform = true;
	uint8_t first[4] = { px[0], ch > 1 ? px[1] : 0, ch > 2 ? px[2] : 0, ch > 3 ? px[3] : 255 };
	for (int y = 0; y < TILE_SIZE; y++) {
		const uint8_t *row = px + (size_t)y * TILE_SIZE * ch;
		for (int x = 0; x < TILE_SIZE; x++) {
			const uint8_t *p = row + x * ch;
			if (ch == 4) {
				if (p[3] != 255) opaque = false;
				if (p[0] != first[0] || p[1] != first[1] || p[2] != first[2] || p[3] != first[3]) uniform = false;
				if (p[3] != def[3] || (p[3] != 0 && (p[0] != def[0] || p[1] != def[1] || p[2] != def[2]))) {
					if (x < x0) x0 = x;
					if (x > x1) x1 = x;
					if (y < y0) y0 = y;
					if (y > y1) y1 = y;
				}
			} else {
				if (p[0] != first[0]) uniform = false;
				if (p[0] != def[0]) {
					if (x < x0) x0 = x;
					if (x > x1) x1 = x;
					if (y < y0) y0 = y;
					if (y > y1) y1 = y;
				}
			}
		}
	}
	*empty_out = (x1 < x0);
	*opaque_out = opaque;
	*uniform_out = uniform;
	*cov_out = (x1 < x0) ? 0.0 : (double)(x1 - x0 + 1) * (double)(y1 - y0 + 1) / (double)(TILE_SIZE * TILE_SIZE);
}

static void census_doc(const Document *d, const char *label) {
	int by_kind[8] = { 0 };
	int visible = 0, roots = 0, max_depth = 0;
	int with_fx = 0, fx_ext = 0, fx_over = 0, fx_shades = 0, fx_solid = 0, fx_nopx = 0;
	int with_mask = 0, mask_def0 = 0, mask_def255 = 0, clipped = 0;
	int blend_normal = 0, blend_pass = 0, blend_other = 0;

	for (int i = 0; i < d->nlayers; i++) {
		const Layer *l = d->layers[i];
		by_kind[l->kind]++;
		if (l->visible) visible++;
		if (l->parent_id == 0) roots++;
		int dep = layer_depth(d, l);
		if (dep > max_depth) max_depth = dep;
		if (l->fx && l->fx->on && l->fx_stack && (l->fx_stack->next + l->fx_stack->nover > 0)) {
			with_fx++;
			fx_ext += l->fx_stack->next;
			fx_over += l->fx_stack->nover;
			for (int k = 0; k < l->fx_stack->next; k++) {
				if (l->fx_stack->ext[k].is_solid) fx_solid++;
				if (l->fx_stack->ext[k].no_pixels) fx_nopx++;
			}
			for (int k = 0; k < l->fx_stack->nover; k++) {
				if (l->fx_stack->over[k].shades_composite) fx_shades++;
				if (l->fx_stack->over[k].is_solid) fx_solid++;
				if (l->fx_stack->over[k].no_pixels) fx_nopx++;
			}
		}
		if (l->has_mask && l->mask_enabled) {
			with_mask++;
			if (l->mask.def[0] == 0) mask_def0++; else mask_def255++;
		}
		if (l->clipped) clipped++;
		if (l->blend == BLEND_NORMAL) blend_normal++;
		else if (l->blend == BLEND_PASS_THROUGH) blend_pass++;
		else blend_other++;
	}

	/* C4: Normal-run lengths among root layers */
	int run_len = 0, runs_ge8 = 0, layers_in_ge8 = 0, max_run = 0;
	for (int i = 0; i < d->nlayers; i++) {
		if (d->layers[i]->parent_id != 0) continue;
		if (is_run_safe(d, i)) {
			run_len++;
		} else {
			if (run_len >= 8) { runs_ge8++; layers_in_ge8 += run_len; }
			if (run_len > max_run) max_run = run_len;
			run_len = 0;
		}
	}
	if (run_len >= 8) { runs_ge8++; layers_in_ge8 += run_len; }
	if (run_len > max_run) max_run = run_len;

	/* Per-tile touching layers (sample up to 256 tiles if giant) */
	int tw = (d->w + TILE_SIZE - 1) / TILE_SIZE;
	int th = (d->h + TILE_SIZE - 1) / TILE_SIZE;
	int total_tiles = tw * th;
	int step_t = total_tiles > 256 ? total_tiles / 256 : 1;
	int *touches = xcalloc((size_t)(total_tiles / step_t + 2), sizeof(int));
	int nsamples = 0;
	for (int t = 0; t < total_tiles; t += step_t) {
		int tx = t % tw, ty = t / tw, cnt = 0;
		for (int i = 0; i < d->nlayers; i++) {
			const Layer *l = d->layers[i];
			if (!l->visible) continue;
			if (l->kind == LAYER_ADJUSTMENT || l->kind == LAYER_FILL) { cnt++; continue; }
			if (l->kind == LAYER_GROUP) continue;
			if (l->pixels.def[3] > 0 || surface_has_tile(&l->pixels, tx, ty)) cnt++;
		}
		touches[nsamples++] = cnt;
	}
	qsort(touches, (size_t)nsamples, sizeof(int), cmp_int);

	/* K1/K3/K6: per-tile content bbox coverage, opacity, uniformity (sample up to 2000 tiles) */
	int total_stored = 0;
	for (int i = 0; i < d->nlayers; i++)
		if (d->layers[i]->visible && d->layers[i]->kind != LAYER_GROUP && d->layers[i]->kind != LAYER_ADJUSTMENT)
			total_stored += d->layers[i]->pixels.count;
	int stride_px = total_stored > 2000 ? total_stored / 2000 : 1;
	double *covs = xcalloc(2500, sizeof(double));
	int ncov = 0, nempty = 0, nopaque = 0, nuniform = 0, seen = 0;
	for (int i = 0; i < d->nlayers && ncov < 2500; i++) {
		const Layer *l = d->layers[i];
		if (!l->visible || l->kind == LAYER_GROUP || l->kind == LAYER_ADJUSTMENT || l->pixels.fmt.mode != MODE_RGB || l->pixels.fmt.sample != SAMPLE_U8 || !l->pixels.fmt.alpha) continue;
		const Surface *s = &l->pixels;
		for (int k = 0; k < s->cap && ncov < 2500; k++) {
			if (!s->slots[k].t) continue;
			if ((seen++ % stride_px) != 0) continue;
			const uint8_t *px = tile_pin(s->slots[k].t);
			if (!px) continue;
			double cov = 0;
			bool em = false, op = false, un = false;
			inspect_tile_u8(px, s->defbytes, 4, &cov, &em, &op, &un);
			tile_unpin(s->slots[k].t);
			covs[ncov++] = cov;
			if (em) nempty++;
			if (op) nopaque++;
			if (un) nuniform++;
		}
	}
	double cov_sum = 0;
	for (int i = 0; i < ncov; i++) cov_sum += covs[i];
	qsort(covs, (size_t)ncov, sizeof(double), cmp_dbl);

	printf("=== Census: %s ===\n", label);
	printf("  size: %dx%d (%dx%d = %d tiles), depth: %d-bit, layers: %d (visible %d, roots %d, max_depth %d)\n",
		d->w, d->h, tw, th, total_tiles, d->depth == SAMPLE_U16 ? 16 : d->depth == SAMPLE_F32 ? 32 : 8,
		d->nlayers, visible, roots, max_depth);
	printf("  kinds: raster %d, group %d, adj %d, fill %d, text %d, shape %d, smart %d\n",
		by_kind[LAYER_RASTER], by_kind[LAYER_GROUP], by_kind[LAYER_ADJUSTMENT],
		by_kind[LAYER_FILL], by_kind[LAYER_TEXT], by_kind[LAYER_SHAPE], by_kind[LAYER_SMART]);
	printf("  fx: %d layers (ext %d, over %d, shades %d, is_solid %d, no_pixels %d)\n",
		with_fx, fx_ext, fx_over, fx_shades, fx_solid, fx_nopx);
	printf("  masks: %d (def=0: %d, def=255: %d) | clipped: %d\n", with_mask, mask_def0, mask_def255, clipped);
	printf("  blends: Normal %d, PassThrough %d, Other %d\n", blend_normal, blend_pass, blend_other);
	printf("  Normal runs (C4): runs>=8: %d (%d layers, %.1f%% of roots), max_run %d\n",
		runs_ge8, layers_in_ge8, roots ? 100.0 * layers_in_ge8 / roots : 0.0, max_run);
	printf("  layers touching tile (n=%d): min %d, median %d, max %d\n",
		nsamples, nsamples ? touches[0] : 0, nsamples ? touches[nsamples / 2] : 0, nsamples ? touches[nsamples - 1] : 0);
	printf("  stored pixel tiles: %d (sampled %d): mean bbox cov %.1f%%, median %.1f%% | empty %.1f%%, opaque %.1f%%, uniform %.1f%%\n",
		total_stored, ncov,
		ncov ? 100.0 * cov_sum / ncov : 0.0,
		ncov ? 100.0 * covs[ncov / 2] : 0.0,
		ncov ? 100.0 * nempty / ncov : 0.0,
		ncov ? 100.0 * nopaque / ncov : 0.0,
		ncov ? 100.0 * nuniform / ncov : 0.0);

	xfree(touches);
	xfree(covs);
}

int main(int argc, char **argv) {
	if (argc < 2) { printf("usage: probe_census.exe <path.pcc> [budget_mb]\n"); return 1; }
	int64_t budget_mb = argc > 2 ? atoll(argv[2]) : 2000;
	par_init(); io_init(); trace_init();
	if (budget_mb > 0) {
		CreateDirectoryW(L"E:\\cphoto-scratch", NULL);
		spill_configure(L"E:\\cphoto-scratch", budget_mb << 20);
	}
	session_init(&g_s, (Services){ 0 });
	wchar_t wpath[512];
	MultiByteToWideChar(CP_UTF8, 0, argv[1], -1, wpath, 512);
	if (!session_open_path(&g_s, wpath)) {
		fprintf(stderr, "open %s failed: %s\n", argv[1], g_s.status);
		return 1;
	}
	census_doc(g_s.doc, argv[1]);
	session_close_document(&g_s);
	return 0;
}
