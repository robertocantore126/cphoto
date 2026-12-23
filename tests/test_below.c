/* Gate: the pictures kept of sections of the stack (compose_below.c). Random stacks with every blend mode, groups,
 * clipping, masks, effects and adjustments are changed one layer at a time; a tile put together from the sections is
 * the tile drawn layer by layer, but for the last step of rounding. */
#define PC_MEM_TAG MEM_MISC
#include "compose_gpu_int.h"
#include "doc.h"
#include "engine.h"
#include "job.h"
#include "plat.h"
#include "psd_fx.h"
#include "raster.h"
#include "spill.h"
#include "trace/trace.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { W = 700, H = 500, TW = (W + 255) / 256, TH = (H + 255) / 256, NT = TW * TH, TILE = 256 * 256 * 4 };
static uint32_t g_seed;
static int rnd(int n) { g_seed = g_seed * 1664525u + 1013904223u; return (int)((g_seed >> 8) % (uint32_t)n); }
static float unit(void) { return (float)rnd(1001) / 1000.0f; }

static void paint(Surface *s, Rect r) {
	for (int ty = r.y0 >> 8; ty <= (r.y1 - 1) >> 8; ty++) for (int tx = r.x0 >> 8; tx <= (r.x1 - 1) >> 8; tx++) {
		uint8_t *p = tile_pin_mut(surface_tile_mut(s, tx, ty));
		int a = rnd(256), b = rnd(256), c = rnd(256), soft = rnd(3);
		for (int y = 0; y < 256; y++) for (int x = 0; x < 256; x++, p += 4) {
			int X = tx * 256 + x, Y = ty * 256 + y;
			if (X < r.x0 || X >= r.x1 || Y < r.y0 || Y >= r.y1) continue;
			p[0] = (uint8_t)(a + x / 3); p[1] = (uint8_t)(b + y / 2); p[2] = (uint8_t)(c + (x ^ y) / 4); p[3] = (uint8_t)(soft ? 255 : 40 + (x + y) / 3);
		}
		tile_unpin_mut(surface_tile_get(s, tx, ty));
	}
}

static Rect somewhere(void) { int x = rnd(W - 60), y = rnd(H - 60); return rect_make(x, y, imin(W, x + 40 + rnd(500)), imin(H, y + 40 + rnd(400))); }

/* plain: 0 only Normal, 1 what can be put together, 2 anything, 3 one in thirty of anything among the others */
static BlendMode mode(int plain) {
	static const BlendMode MIX[] = { BLEND_MULTIPLY, BLEND_SCREEN };
	if (plain == 0 || rnd(3)) return BLEND_NORMAL;
	if (plain == 1 || (plain == 3 && rnd(10))) return MIX[rnd(2)];
	for (;;) { BlendMode m = (BlendMode)rnd(BLEND_COUNT); if (m != BLEND_PASS_THROUGH) return m; }
}

static void build(Session *s, int nlayers, int plain, bool base) {
	Document *d = doc_new(W, H, MODE_RGB, SAMPLE_U8, base ? (float[4]){ 1, 1, 1, 1 } : (float[4]){ 0, 0, 0, 0 }, "below");
	uint64_t gid = 0; int left = 0;
	for (int i = 0; i < nlayers; i++) {
		Layer l; layer_init(&l, d, "l");
		if (gid && left-- == 0) {
			l.kind = LAYER_GROUP; l.id = gid; gid = 0;
			l.blend = rnd(2) ? BLEND_PASS_THROUGH : mode(plain);
			if (!rnd(4)) l.opacity = unit();
			doc_insert_layer(d, d->nlayers, &l); continue;
		}
		if (!gid && i + 12 < nlayers && !rnd(8)) { gid = next_id(); left = 2 + rnd(6); }
		l.parent_id = gid; l.blend = mode(plain);
		if (!rnd(3)) l.opacity = unit();
		if (!rnd(9)) l.fill_opacity = unit();
		if (!rnd(12)) l.visible = false;
		if (i && !rnd(7) && d->nlayers && d->layers[d->nlayers - 1]->parent_id == gid) l.clipped = true;
		if (plain >= 2 && !rnd(plain == 2 ? 15 : 60)) { l.kind = LAYER_ADJUSTMENT; l.adjust = adjust_default(ADJ_INVERT); l.clipped = false; doc_insert_layer(d, d->nlayers, &l); continue; }
		paint(&l.pixels, somewhere());
		if (i && !rnd(8)) { l.has_mask = l.mask_enabled = true; surface_init(&l.mask, pf_make(MODE_GRAYSCALE, SAMPLE_U8, false), (float[MAX_CHANNELS]){ 1 }); surface_fill_rect(&l.mask, somewhere(), (float[4]){ unit(), 0, 0, 1 }); }
		if (i && !rnd(9)) { Fx fx = { 0 }; fx.on = true; fx.n = 1; fx.e[0] = fx_effect_default(rnd(2) ? FX_DROP_SHADOW : FX_STROKE); fx.e[0].enabled = true; layer_fx_assign(&l, &fx); }
		doc_insert_layer(d, d->nlayers, &l);
		if (l.fx) layer_rebuild_fx(d, doc_layer_mut(d, d->nlayers - 1));
	}
	session_set_document(s, d, "Open");
}

static void change(Session *s) {
	Layer *l = doc_layer_mut(s->doc, 1 + rnd(s->doc->nlayers - 1));
	switch (rnd(3)) { case 0: l->visible = !l->visible; break; case 1: l->opacity = unit(); break; default: if (l->kind == LAYER_RASTER) { l->ox += rnd(61) - 30; l->oy += rnd(61) - 30; } else l->visible = !l->visible; }
}

static int64_t g_kept, g_mix;
/* Largest difference, how many samples differ. */
static int compare(CompGpu *cg, uint64_t **fp, int *cap, const Document *d, int end, int step, long *ndiff) {
	uint32_t tiles[NT]; GpuCpuJob with[NT], plain[NT];
	compose_kids_ensure(d);
	for (int i = 0; i < NT; i++) tiles[i] = (uint32_t)i;
	compose_gpu_build_tree(&cg->tree, d);
	compose_gpu_build_masks(&cg->tree, d, tiles, NT, TW, TH, 0);
	gpu_cp_update_prefix_fp(d, &cg->tree, fp, cap);
	compose_below_cuts(cg, d);
	for (int i = 0; i < NT; i++) {
		with[i] = plain[i] = (GpuCpuJob){ i % TW, i / TW, 0, end, step, tiles[i], false };
		compose_below_parts(cg, d, &with[i], 1ULL << i);
		for (int k = 0; k < with[i].npart; k++) { g_kept += with[i].part[k].use == BELOW_ALONE && !with[i].part[k].few; g_mix += with[i].part[k].use == BELOW_MIX && !with[i].part[k].few; }
	}
	uint8_t *a = malloc((size_t)NT * TILE), *b = malloc((size_t)NT * TILE);
	compose_gpu_run_cpu_jobs_bg(d, plain, NT, b); /* whole groups are kept in 8 bits once drawn: both ways are to read them */
	if (rnd(3)) { cg->prefix_end = end; cg->route = GPU_ROUTE_PARTIAL; compose_gpu_warm_below(cg, d, tiles, NT, TW, step); }
	compose_gpu_run_cpu_jobs_bg(d, with, NT, a);
	compose_gpu_run_cpu_jobs_bg(d, plain, NT, b);
	int worst = 0;
	for (size_t i = 0; i < (size_t)NT * TILE; i++) {
		/* the colour of what is hardly there says nothing */
		size_t al = i | 3; int v = abs((int)a[i] - (int)b[i]);
		if ((i & 3) != 3) v = v * b[al] / 255;
		if (v) { ++*ndiff; if (v > worst) worst = v; }
	}
	free(a); free(b);
	return worst;
}

static int test_h12_knockout_and_passthrough(void) {
	int bad = 0; long ndiff = 0;
	uint32_t tiles[NT];
	for (int i = 0; i < NT; i++) tiles[i] = (uint32_t)i;
	/* 1. Opaque non-background base -> knockout section (BELOW_READS) -> Multiply + Normal section (BELOW_MIX) */
	{
		Document *d = doc_new(W, H, MODE_RGB, SAMPLE_U8, (float[4]){ 1, 1, 1, 1 }, "h12_ko");
		doc_layer_mut(d, 0)->is_background = false;
		for (int i = 0; i < 64; i++) {
			Layer l; layer_init(&l, d, "l");
			if (i == 24) { l.knockout = 2; l.fill_opacity = 0.0f; }
			else if (i >= 44) { l.blend = (i == 44) ? BLEND_MULTIPLY : BLEND_NORMAL; }
			surface_fill_rect(&l.pixels, rect_make(0, 0, W, H), (float[4]){ 0.2f, 0.4f, 0.9f, 1.0f });
			doc_insert_layer(d, d->nlayers, &l);
		}
		CompGpu *cg = calloc(1, sizeof *cg); uint64_t *fp = NULL; int cap = 0;
		cg->prefix_end = d->nlayers; cg->route = GPU_ROUTE_PARTIAL;
		int w1 = compare(cg, &fp, &cap, d, d->nlayers, 1, &ndiff);
		compose_gpu_warm_below(cg, d, tiles, NT, TW, 1);
		/* Edit a lower layer so section 2 reuses its cached PIC_MIX over the knocked-out backdrop */
		doc_layer_mut(d, 1)->opacity = 0.5f;
		int w2 = compare(cg, &fp, &cap, d, d->nlayers, 1, &ndiff);
		if (w1 > 1 || w2 > 1) { printf("  FAIL H12 knockout below PIC_MIX: off by %d / %d\n", w1, w2); bad++; }
		compose_below_drop(); compose_gpu_tree_free(&cg->tree); pc_free(cg->cuts.use); pc_free(fp); free(cg); doc_free(d);
	}
	/* 2. Pass-Through group with disabled FX (fx->on == false, non-NULL fx_stack) containing Threshold */
	{
		Document *d = doc_new(W, H, MODE_RGB, SAMPLE_U8, (float[4]){ 0.4f, 0.4f, 0.4f, 1.0f }, "h12_pt");
		for (int i = 0; i < 32; i++) {
			Layer l; layer_init(&l, d, "l");
			surface_fill_rect(&l.pixels, rect_make(0, 0, W, H), (float[4]){ 0.4f, 0.4f, 0.4f, 0.5f });
			doc_insert_layer(d, d->nlayers, &l);
		}
		uint64_t gid = next_id();
		Layer adj; layer_init(&adj, d, "Thresh");
		adj.kind = LAYER_ADJUSTMENT; adj.adjust = adjust_default(ADJ_THRESHOLD); adj.parent_id = gid;
		doc_insert_layer(d, d->nlayers, &adj);
		Layer grp; layer_init(&grp, d, "PT");
		grp.kind = LAYER_GROUP; grp.id = gid; grp.blend = BLEND_PASS_THROUGH;
		Fx fx = { 0 }; fx.on = false; fx.n = 1; fx.e[0] = fx_effect_default(FX_DROP_SHADOW); fx.e[0].enabled = true;
		layer_fx_assign(&grp, &fx);
		grp.fx_stack = pc_calloc(1, sizeof(FxStack), MEM_DOC);
		grp.fx_stack->refs = 1;
		doc_insert_layer(d, d->nlayers, &grp);
		for (int i = 0; i < 24; i++) {
			Layer l; layer_init(&l, d, "m");
			l.blend = BLEND_MULTIPLY;
			surface_fill_rect(&l.pixels, rect_make(0, 0, W, H), (float[4]){ 0.8f, 0.8f, 0.8f, 0.8f });
			doc_insert_layer(d, d->nlayers, &l);
		}
		CompGpu *cg = calloc(1, sizeof *cg); uint64_t *fp = NULL; int cap = 0;
		cg->prefix_end = d->nlayers; cg->route = GPU_ROUTE_PARTIAL;
		int w1 = compare(cg, &fp, &cap, d, d->nlayers, 1, &ndiff);
		compose_gpu_warm_below(cg, d, tiles, NT, TW, 1);
		doc_layer_mut(d, 1)->opacity = 0.5f;
		int w2 = compare(cg, &fp, &cap, d, d->nlayers, 1, &ndiff);
		if (w1 > 1 || w2 > 1) { printf("  FAIL H12 Pass-Through group with disabled fx_stack: off by %d / %d\n", w1, w2); bad++; }
		compose_below_drop(); compose_gpu_tree_free(&cg->tree); pc_free(cg->cuts.use); pc_free(fp); free(cg); doc_free(d);
	}
	return bad;
}

static int test_m9_spatial_look_neighbor(void) {
	int bad = 0; long ndiff = 0;
	/* Layer 1 touches ONLY tile 1 (x >= 256); spatial Photo Look above it bleeds halo into tile 0 (x < 256). */
	Document *d = doc_new(W, H, MODE_RGB, SAMPLE_U8, (float[4]){ 0.5f, 0.5f, 0.5f, 1.0f }, "m9_look");
	Layer n1; layer_init(&n1, d, "Neighbor");
	surface_fill_rect(&n1.pixels, rect_make(256, 0, 512, 256), (float[4]){ 0.0f, 0.0f, 0.0f, 1.0f });
	doc_insert_layer(d, d->nlayers, &n1);
	for (int i = 0; i < 16; i++) {
		Layer l; layer_init(&l, d, "pad");
		surface_fill_rect(&l.pixels, rect_make(0, 0, 256, 256), (float[4]){ 0.5f, 0.5f, 0.5f, 0.2f });
		doc_insert_layer(d, d->nlayers, &l);
	}
	Layer lk; layer_init(&lk, d, "Look");
	lk.kind = LAYER_ADJUSTMENT;
	lk.adjust = adjust_default(ADJ_PHOTO_LOOK);
	adj_look_init_defaults(&lk.adjust);
	lk.adjust.look_sharp_amt = 300.0f; lk.adjust.look_sharp_rad = 8.0f; lk.adjust.look_sharp_detail = 100.0f;
	doc_insert_layer(d, d->nlayers, &lk);
	CompGpu *cg = calloc(1, sizeof *cg); uint64_t *fp = NULL; int cap = 0;
	cg->prefix_end = d->nlayers; cg->route = GPU_ROUTE_PARTIAL;
	int w1 = compare(cg, &fp, &cap, d, d->nlayers, 1, &ndiff);
	/* Edit Neighbor (only in tile 1) from black to white -> tile 0's halo at x=255 must update! */
	surface_fill_rect(&doc_layer_mut(d, 1)->pixels, rect_make(256, 0, 512, 256), (float[4]){ 1.0f, 1.0f, 1.0f, 1.0f });
	int w2 = compare(cg, &fp, &cap, d, d->nlayers, 1, &ndiff);
	if (w1 > 1 || w2 > 1) { printf("  FAIL M9 spatial Photo Look neighbor edit stale PIC_ALL: off by %d / %d\n", w1, w2); bad++; }
	compose_below_drop(); compose_gpu_tree_free(&cg->tree); pc_free(cg->cuts.use); pc_free(fp); free(cg); doc_free(d);
	return bad;
}

int main(void) {
	par_init(); trace_init();
	int bad = 0, runs = 0; long ndiff = 0;
	bad += test_h12_knockout_and_passthrough();
	bad += test_m9_spatial_look_neighbor();
	for (int c = 0; c < 24; c++) {
		g_seed = 77u + (uint32_t)c * 1013u;
		int plain = c % 4; bool base = c % 8 < 6;
		Session s; session_init(&s, (Services){ 0 });
		build(&s, 90 + rnd(200), plain, base);
		CompGpu *cg = calloc(1, sizeof *cg); uint64_t *fp = NULL; int cap = 0;
		int step = 1 << rnd(3);
		for (int q = 0; q < 10; q++) {
			if (q) change(&s);
			int worst = compare(cg, &fp, &cap, s.doc, s.doc->nlayers, step, &ndiff);
			runs++;
			/* kind 2: modes like Hard Mix or Color Dodge anywhere in the stack make a rounding step larger */
			if (worst > (plain == 2 ? 3 : 1)) { bad++; printf("  FAIL stack %d (kind %d, base %d, step %d), change %d: off by %d\n", c, plain, base, step, q, worst); }
		}
		compose_below_drop();
		compose_gpu_tree_free(&cg->tree); pc_free(cg->cuts.use); pc_free(fp); free(cg);
		session_close_document(&s);
	}
	printf("test_below: %d sets of tiles, %lld sections by themselves, %lld to put together; %.4f%% of the samples off by one; %d failures\n", runs, (long long)g_kept, (long long)g_mix, 100.0 * (double)ndiff / ((double)runs * NT * TILE), bad);
	if (!g_kept || !g_mix) { printf("  FAIL nothing was kept\n"); bad++; }
	return bad ? 1 : 0;
}
