/* Gate: changes of layers in a document that does not fit on the card (compose_gpu_split.c).
 * The same edits are made twice: with a card too small for the document, where the lower layers come from the processor and
 * the line between the two moves to the layer that is edited, and with one that holds everything. After every edit both must
 * show the same picture (2/255: the processor's part is rounded once more), and the line must really have moved. Zoomed out the
 * two never were the same, with the line where it always was neither: the processor makes the finished picture smaller, the card
 * draws smaller layers, which differs at the edges of clipped and multiplied ones. There the mean is held as well. */
#define PC_MEM_TAG MEM_MISC
#include "compose_gpu_int.h"
#include "compose_gpu_thread.h"
#include "engine.h"
#include "io.h"
#include "job.h"
#include "plat.h"
#include "spill.h"
#include "trace/trace.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { VW = 768, VH = 512, DOC = 1024, LAYERS = 90, EDITS = 72, SAME = 3 };
static PlatGpu *g_gpu;
static uint32_t g_seed;
static int g_moved, g_warm, g_part;
static double g_mean; /* of the worst picture */
static float *g_buf;
static int rnd(int n) { g_seed = g_seed * 1664525u + 1013904223u; return (int)((g_seed >> 8) % (uint32_t)n); }

static bool settle(Session *s, const PlatGpuViewParams *vp, bool warm) {
	uint64_t t0 = plat_ticks();
	while ((double)(plat_ticks() - t0) < 20.0 * (double)plat_tick_freq()) {
		if (!compose_gpu_view_frame(g_gpu, &s->cache, s->doc, vp)) return false;
		if (!compose_gpu_view_behind() && !compose_gpu_view_pending(&s->cache) && !(warm && compose_gpu_thread_busy())) return true;
		plat_sleep(1);
	}
	return false;
}

static void blob(Layer *l, int x, int y, int w, int h, int soft) {
	float c[3] = { rnd(100) / 99.0f, rnd(100) / 99.0f, rnd(100) / 99.0f };
	float *px = malloc((size_t)w * h * 4 * sizeof(float));
	for (int j = 0; j < h; j++) for (int i = 0; i < w; i++) {
		float dx = (i + .5f) / w * 2 - 1, dy = (j + .5f) / h * 2 - 1, a = fclamp((1.0f - sqrtf(dx * dx + dy * dy)) * (float)soft, 0, 1), *p = px + ((size_t)j * w + i) * 4;
		p[0] = c[0]; p[1] = c[1]; p[2] = fclamp(c[2] + dx * .2f, 0, 1); p[3] = a;
	}
	surface_write_rgba_region(&l->pixels, rect_xywh(x, y, w, h), px);
	free(px);
}

static void build(Session *s) {
	session_init(s, (Services){ 0 });
	session_new_document(s, DOC, DOC, 0, "split");
	uint64_t gid = 0;
	for (int i = 0; i < LAYERS; i++) {
		Layer l;
		char nm[16];
		snprintf(nm, sizeof nm, "L%d", i);
		layer_init(&l, s->doc, nm);
		if (i % 15 == 5) gid = next_id();
		if (i % 15 == 9) { l.kind = LAYER_GROUP; l.id = gid; l.blend = i % 30 == 9 ? BLEND_NORMAL : BLEND_PASS_THROUGH; gid = 0; doc_insert_layer(s->doc, s->doc->nlayers, &l); continue; }
		l.parent_id = gid;
		int w = 200 + rnd(500), h = 200 + rnd(500);
		blob(&l, rnd(DOC - w), rnd(DOC - h), w, h, 1 + rnd(8));
		if (i % 9 == 4) l.blend = BLEND_MULTIPLY;
		if (i % 15 == 12) l.clipped = true;
		l.opacity = i % 4 ? 1.0f : 0.6f;
		doc_insert_layer(s->doc, s->doc->nlayers, &l);
	}
	s->doc->active = s->doc->nlayers - 1;
	session_invalidate(s, doc_bounds(s->doc));
}

static int pick_raster(const Document *d, int from, int to) {
	for (;;) { int i = from + rnd(to - from); if (d->layers[i]->kind == LAYER_RASTER) return i; }
}

/* Edit e of the run; step 0..SAME-1 of the same kind on the same layer, as a slider or a drag makes them. */
static void edit(Session *s, int e, int step, int *li) {
	Document *d = s->doc;
	int kind = e % 8;
	if (step == 0) { *li = pick_raster(d, 1, e % 3 == 2 ? d->nlayers : d->nlayers / 2); if (e % 2) s->doc->active = *li; }
	int i = *li;
	if (kind == 5 && step == 0) { doc_remove_layer(d, i); *li = pick_raster(d, 1, d->nlayers / 2); }
	else if (kind == 6 && step == 0) {
		Layer l;
		layer_init(&l, d, "new");
		blob(&l, rnd(400), rnd(300), 400, 300, 3);
		doc_insert_layer(d, i, &l);
		doc_layer_mut(d, i)->parent_id = d->layers[i + 1]->parent_id;
	} else {
		Layer *l = doc_layer_mut(d, i);
		if (kind == 1) { l->ox += 17 + step; l->oy -= 9; }
		else if (kind == 2) l->visible = !l->visible;
		else if (kind == 3) l->blend = step == 1 ? BLEND_NORMAL : step ? BLEND_SCREEN : BLEND_MULTIPLY;
		else if (kind == 4) blob(l, 200 + step * 60, 200, 160, 160, 4);
		else l->opacity = 0.25f + 0.2f * (float)step;
	}
	if (d->active >= d->nlayers) d->active = d->nlayers - 1;
	session_invalidate(s, doc_bounds(d));
}

/* All edits; the picture after each into (small) or against shots. The largest difference, -1: a view was never finished. */
static int run(bool small, int zoom, uint8_t *shots) {
	Session s = { 0 };
	g_seed = 5;
	build(&s);
	compose_gpu_view_drop();
	PlatGpuViewParams vp = { .dst_w = VW, .dst_h = VH, .doc_w = DOC, .doc_h = DOC, .inv_zoom = zoom, .bg_argb = 0xFF202020u, .checker_sz = 8 };
	s.cache.view_rect = rect_make(0, 0, imin(DOC, VW * zoom), imin(DOC, VH * zoom));
	compose_gpu_view_frame(g_gpu, &s.cache, s.doc, &vp);
	int uniq = 0, most = 0, li = 0;
	if (!compose_gpu_view_cg()) return -1;
	compose_gpu_thread_wait_idle();
	if (small) compose_gpu_set_vram_for_test(compose_gpu_view_cg(), compose_gpu_census(s.doc, &uniq) / (zoom > 1 ? 10 : 1)); /* the small copies take less */
	session_invalidate(&s, doc_bounds(s.doc));
	bool ok = settle(&s, &vp, true);
	for (int e = 0; ok && e < EDITS / SAME; e++) for (int k = 0; ok && k < SAME; k++) {
		edit(&s, e, k, &li);
		ok = settle(&s, &vp, k == 0) && plat_gpu_read_view_rgba(g_gpu, VW, VH, g_buf);
		compose_gpu_thread_wait_idle();
		const CompGpu *cg = compose_gpu_view_cg();
		if (small) { g_part += cg->route == GPU_ROUTE_PARTIAL; g_moved += cg->split.on && cg->split.hi < cg->prefix_end; for (int q = 0; q < cg->split.ntile; q++) if (cg->split.ready[q]) { g_warm++; break; } }
		uint8_t *shot = shots + (size_t)(e * SAME + k) * VW * VH * 3;
		double sum = 0;
		for (int i = 0; ok && i < VW * VH; i++) for (int c = 0; c < 3; c++) {
			int v = (int)(g_buf[i * 4 + c] * 255.0f + 0.5f);
			if (small) shot[i * 3 + c] = (uint8_t)v;
			else { int df = abs(v - shot[i * 3 + c]); sum += df; if (df > most) most = df; }
		}
		sum /= VW * VH * 3;
		if (sum > g_mean) g_mean = sum;
	}
	compose_gpu_view_drop();
	session_close_document(&s);
	return ok ? most : -1;
}

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	par_init(); trace_init(); io_init(); spill_set_ui_thread();
	g_gpu = plat_gpu_create();
	if (!g_gpu) { printf("test_edit_split: no D3D11 GPU, nothing to check\n"); return 0; }
	g_buf = malloc((size_t)VW * VH * 4 * sizeof(float));
	uint8_t *shots = malloc((size_t)EDITS * VW * VH * 3);
	int fail = 0;
	/* zoomed out the card averages a layer's pixels and the CPU takes every 4th: single pixels at an edge differ, the picture as a whole must not */
	for (int zoom = 1; zoom <= 4; zoom *= 4) {
		g_moved = g_warm = g_part = 0; g_mean = 0;
		int a = run(true, zoom, shots), b = a < 0 ? -1 : run(false, zoom, shots);
		bool ok = a >= 0 && b >= 0 && b <= (zoom > 1 ? 64 : 2) && g_mean < 0.5 && g_part > EDITS / 2 && g_moved > EDITS / (zoom > 1 ? 16 : 4) && g_warm > EDITS / 16;
		printf("  1/%d: %d edits, card too small in %d, line moved down in %d, prepared ahead in %d, largest difference %d/255, mean %.3f  %s\n", zoom, EDITS, g_part, g_moved, g_warm, b, g_mean, ok ? "ok" : "FAIL");
		fail += !ok;
	}
	plat_gpu_destroy(g_gpu);
	printf("test_edit_split: %s\n", fail ? "FAIL" : "ok");
	return fail != 0;
}
