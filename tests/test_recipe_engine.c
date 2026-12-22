/* Gate & Benchmark: Demand-driven, GPU-accelerated, multiresolution LayerRecipe engine.
 * Proves:
 *  1. 30,000^2 zoomed-out GPU evaluation for Invert, Fill, Levels, Gaussian Blur, Free Transform
 *  2. Live editing of earlier nodes in a chained recipe (and toggle enable/disable)
 *  3. Exact 100% zoom GPU & materialized pixel parity vs independent non-recipe reference
 *  4. Instant O(1) Undo/Redo on 30,000^2 recipes
 *  5. Brush painting on a 30,000^2 recipe realizes ONLY tiles under the brush (<< 13,924)
 *  6. Long chain (> RECIPE_MAX_NODES) auto-checkpointing
 *  7. Bounded VRAM cache eviction & trace counters (C_RECIPE_HIT/MISS/EVICT)
 *  8. Self-check comparator detects injected mismatch (RULES 6) */
#define PC_MEM_TAG MEM_MISC
#include "compose.h"
#include "compose_gpu_recipe.h"
#include "compose_ref.h"
#include "doc_recipe.h"
#include "ops_recipe.h"
#include "engine.h"
#include "plat.h"
#include "spill.h"
#include "trace/trace.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_checks, g_fail;

static void check(bool ok, const char *msg) {
	g_checks++;
	if (!ok) { printf("  FAIL: %s\n", msg); g_fail++; }
	else printf("  %-68s ok\n", msg);
}

static double ticks_ms(uint64_t dt) {
	return (double)dt * 1000.0 / (double)plat_tick_freq();
}

/* Build a non-uniform 256x256 RGBA8 tile with rich gradients and hard color blocks (RULES 3.3). */
static Tile *make_pattern_tile(int variant) {
	Tile *t = tile_new((size_t)TILE_SIZE * TILE_SIZE * 4u);
	uint8_t *p = tile_pin_mut(t);
	for (int y = 0; y < TILE_SIZE; y++) for (int x = 0; x < TILE_SIZE; x++) {
		int bx = (x >> 5) + variant, by = (y >> 5) + (variant >> 1);
		uint8_t r = (uint8_t)(((x * 2 + bx * 37) & 255));
		uint8_t g = (uint8_t)(((y * 2 + by * 53) & 255));
		uint8_t b = (uint8_t)((((bx ^ by) & 1) ? 210 : 45) + ((x + y) >> 4));
		uint8_t *o = p + ((size_t)y * TILE_SIZE + (size_t)x) * 4u;
		o[0] = r; o[1] = g; o[2] = b; o[3] = 255;
	}
	tile_unpin_mut(t);
	(void)tile_mini(t);
	return t;
}

static void populate_nonuniform_layer(Layer *l, int w, int h) {
	Tile *pat[16];
	for (int i = 0; i < 16; i++) pat[i] = make_pattern_tile(i);
	int tw = (w + TILE_SIZE - 1) / TILE_SIZE, th = (h + TILE_SIZE - 1) / TILE_SIZE;
	for (int ty = 0; ty < th; ty++) for (int tx = 0; tx < tw; tx++) {
		Tile *pt = pat[((tx * 3 + ty * 5) & 15)];
		tile_retain(pt);
		surface_put_tile(&l->pixels, tx, ty, pt);
	}
	for (int i = 0; i < 16; i++) tile_release(pat[i]);
	surface_bounds_set(&l->pixels, rect_make(0, 0, w, h));
}

static bool settle_view_timed(PlatGpu *g, Session *s, const PlatGpuViewParams *vp, int *out_frames, double *out_ms) {
	uint64_t t0 = plat_ticks();
	int frames = 0;
	for (int f = 0; f < 64; f++) {
		compose_gpu_view_whole();
		compose_gpu_view_budget(50.0);
		if (!compose_gpu_view_frame(g, &s->cache, s->doc, vp)) return false;
		plat_gpu_timer_frame_end(g);
		frames++;
		if (!compose_gpu_view_behind()) break;
	}
	if (out_frames) *out_frames = frames;
	if (out_ms) *out_ms = ticks_ms(plat_ticks() - t0);
	return !compose_gpu_view_behind();
}

static int compare_rgba_f32(const float *a, const float *b, size_t n) {
	int md = 0;
	for (size_t i = 0; i < n * 4u; i++) {
		int da = (int)(fclamp(a[i], 0.0f, 1.0f) * 255.0f + 0.5f);
		int db = (int)(fclamp(b[i], 0.0f, 1.0f) * 255.0f + 0.5f);
		int d = abs(da - db);
		if (d > md) md = d;
	}
	return md;
}

static int compare_100_vs_ref(const Document *d, const PlatGpuViewParams *vp, const float *view_rgba) {
	int dw = vp->dst_w, dh = vp->dst_h;
	int px0 = (int)floor(vp->pan_x + 0.5), py0 = (int)floor(vp->pan_y + 0.5);
	Rect r = rect_make(imax(px0, 0), imax(py0, 0), imin(px0 + dw, d->w), imin(py0 + dh, d->h));
	int rw = rect_w(r), rh = rect_h(r);
	float *ref = (float *)pc_alloc((size_t)rw * (size_t)rh * 4u * sizeof(float), MEM_SCRATCH);
	compose_ref_region(d, r, 0, ref);
	int md = 0, cs = vp->checker_sz > 0 ? vp->checker_sz : 8;
	for (int sy = 0; sy < dh; sy++) {
		int dy = (int)floor(vp->pan_y + (sy + 0.5) * vp->inv_zoom);
		if (dy < r.y0 || dy >= r.y1) continue;
		for (int sx = 0; sx < dw; sx++) {
			int dx = (int)floor(vp->pan_x + (sx + 0.5) * vp->inv_zoom);
			if (dx < r.x0 || dx >= r.x1) continue;
			const float *rp = ref + ((size_t)(dy - r.y0) * (size_t)rw + (size_t)(dx - r.x0)) * 4u;
			float chk = (((sx / cs) + (sy / cs)) & 1) ? 0.80f : 0.96f;
			const float *gp = view_rgba + ((size_t)sy * (size_t)dw + (size_t)sx) * 4u;
			for (int c = 0; c < 3; c++) {
				float ev = rp[c] * rp[3] + chk * (1.0f - rp[3]);
				int dch = abs((int)(fclamp(ev, 0.0f, 1.0f) * 255.0f + 0.5f) -
				              (int)(fclamp(gp[c], 0.0f, 1.0f) * 255.0f + 0.5f));
				if (dch > md) md = dch;
			}
		}
	}
	pc_free(ref);
	return md;
}

static Homography make_rot_scale(double cx, double cy, double deg, double sc) {
	double rad = deg * 3.14159265358979323846 / 180.0;
	double ca = cos(rad) * sc, sa = sin(rad) * sc;
	double tx = cx - ca * cx + sa * cy;
	double ty = cy - sa * cx - ca * cy;
	return (Homography){{ ca, -sa, tx, sa, ca, ty, 0.0, 0.0, 1.0 }};
}

static void test_30k_benchmarks(PlatGpu *g) {
	printf("\n--- 1. 30,000^2 Zoomed-Out GPU Recipe Benchmarks & Live Editing ---\n");
	Session s = { 0 };
	session_init(&s, (Services){ 0 });
	session_new_document(&s, 30000, 30000, 0, "bench-30k");
	cmd_run(&s, "layer.new");
	int li = s.doc->active;
	populate_nonuniform_layer(doc_layer_mut(s.doc, li), 30000, 30000);
	session_invalidate(&s, doc_bounds(s.doc));
	history_push(&s, "populate-30k");

	const int vw = 1024, vh = 768;
	float *fb = (float *)pc_alloc((size_t)vw * (size_t)vh * 4u * sizeof(float), MEM_SCRATCH);
	PlatGpuViewParams vp = { vw, vh, 30000, 30000, 0.0, 0.0, 32.0, 0xFF1E1E1Eu, 8, 0, false };
	/* Force synchronous view settling to measure exact wall-clock GPU time cleanly. */
	compose_gpu_view_whole();
	int fr = 0; double ms = 0.0;
	bool ok = settle_view_timed(g, &s, &vp, &fr, &ms) && plat_gpu_read_view_rgba(g, vw, vh, fb);
	float base_r = fb[(300 * vw + 300) * 4 + 0];
	check(ok, "30,000^2 baseline zoomed-out 1/32 view settled");

	/* A. Invert on 30,000^2 */
	uint64_t t0 = plat_ticks();
	cmd_run(&s, "image.adjustments.invert");
	double cmd_ms = ticks_ms(plat_ticks() - t0);
	compose_gpu_view_whole();
	ok = settle_view_timed(g, &s, &vp, &fr, &ms) && plat_gpu_read_view_rgba(g, vw, vh, fb);
	float inv_r = fb[(300 * vw + 300) * 4 + 0];
	char msg[160];
	snprintf(msg, sizeof msg, "30,000^2 Invert: cmd=%.2f ms, GPU view=%.2f ms (%d fr, r %.2f->%.2f)", cmd_ms, ms, fr, base_r, inv_r);
	check(ok && engine_recipe_count(&s, li) == 1 && ms < 80.0 && fabsf((1.0f - base_r) - inv_r) < 0.05f, msg);

	/* B. Levels on 30,000^2 */
	Adjust lvl = adjust_default(ADJ_LEVELS);
	lvl.levels[0].gamma = 1.8f; lvl.levels[0].in_black = 0.1f; lvl.levels[0].in_white = 0.9f;
	t0 = plat_ticks();
	bool adj_ok = engine_adjust_pixels(&s, &lvl, "Levels", NULL, 0);
	cmd_ms = ticks_ms(plat_ticks() - t0);
	compose_gpu_view_whole();
	ok = adj_ok && settle_view_timed(g, &s, &vp, &fr, &ms) && plat_gpu_read_view_rgba(g, vw, vh, fb);
	float lvl_r = fb[(300 * vw + 300) * 4 + 0];
	snprintf(msg, sizeof msg, "30,000^2 Levels: cmd=%.2f ms, GPU view=%.2f ms (%d fr, r=%.2f)", cmd_ms, ms, fr, lvl_r);
	check(ok && engine_recipe_count(&s, li) == 2 && ms < 80.0 && fabsf(lvl_r - inv_r) > 0.02f, msg);

	/* C. Solid Fill (40% Normal) on 30,000^2 */
	float fill_c[4] = { 0.1f, 0.9f, 0.2f, 1.0f };
	t0 = plat_ticks();
	engine_fill_advanced(&s, 2, fill_c, 0.4f, BLEND_NORMAL, false, 1.0f, 0.0f);
	cmd_ms = ticks_ms(plat_ticks() - t0);
	compose_gpu_view_whole();
	ok = settle_view_timed(g, &s, &vp, &fr, &ms) && plat_gpu_read_view_rgba(g, vw, vh, fb);
	float fill_g = fb[(300 * vw + 300) * 4 + 1];
	snprintf(msg, sizeof msg, "30,000^2 Fill:   cmd=%.2f ms, GPU view=%.2f ms (%d fr, g=%.2f)", cmd_ms, ms, fr, fill_g);
	check(ok && engine_recipe_count(&s, li) == 3 && ms < 80.0, msg);

	/* D. Gaussian Blur (r=20) on 30,000^2 */
	FilterExParams fp = { .base = { .kind = FILTER_GAUSSIAN_BLUR, .radius = 20.0f } };
	t0 = plat_ticks();
	bool bl_ok = engine_filter_apply(&s, &fp, true, NULL, 0);
	cmd_ms = ticks_ms(plat_ticks() - t0);
	compose_gpu_view_whole();
	ok = bl_ok && settle_view_timed(g, &s, &vp, &fr, &ms) && plat_gpu_read_view_rgba(g, vw, vh, fb);
	snprintf(msg, sizeof msg, "30,000^2 Blur20: cmd=%.2f ms, GPU view=%.2f ms (%d fr)", cmd_ms, ms, fr);
	check(ok && engine_recipe_count(&s, li) == 4 && ms < 120.0, msg);

	/* E. Free Transform (rot 12 deg, scale 0.85) on 30,000^2 */
	Homography h = make_rot_scale(15000.0, 15000.0, 12.0, 0.85);
	t0 = plat_ticks();
	Rect tr = engine_transform_warp_layer(s.doc, doc_layer_mut(s.doc, li), &h, INTERP_BILINEAR, false, NULL);
	session_invalidate(&s, tr);
	history_push(&s, "Free Transform");
	cmd_ms = ticks_ms(plat_ticks() - t0);
	compose_gpu_view_whole();
	ok = settle_view_timed(g, &s, &vp, &fr, &ms) && plat_gpu_read_view_rgba(g, vw, vh, fb);
	float xf_r = fb[(300 * vw + 300) * 4 + 0];
	snprintf(msg, sizeof msg, "30,000^2 Xform:  cmd=%.2f ms, GPU view=%.2f ms (%d fr, r=%.2f)", cmd_ms, ms, fr, xf_r);
	check(ok && engine_recipe_count(&s, li) == 5 && ms < 120.0, msg);

	/* F. Live edit of an EARLIER node (node 1 = Levels gamma 1.8 -> 0.45) under Fill + Blur + Xform */
	RecipeNode rn;
	bool got = engine_recipe_get(&s, li, 1, &rn);
	rn.adj.levels[0].gamma = 0.45f;
	t0 = plat_ticks();
	bool upd = got && engine_recipe_update(&s, li, 1, &rn, false, "Levels Live");
	cmd_ms = ticks_ms(plat_ticks() - t0);
	compose_gpu_view_whole();
	ok = upd && settle_view_timed(g, &s, &vp, &fr, &ms) && plat_gpu_read_view_rgba(g, vw, vh, fb);
	float live_r = fb[(300 * vw + 300) * 4 + 0];
	snprintf(msg, sizeof msg, "30,000^2 Live edit earlier Levels: upd=%.2f ms, GPU=%.2f ms (r %.2f->%.2f)", cmd_ms, ms, xf_r, live_r);
	check(ok && ms < 120.0 && fabsf(live_r - xf_r) > 0.05f, msg);

	/* G. Toggle earlier node 0 (Invert) off and verify instant update */
	bool tog = engine_recipe_set_enabled(&s, li, 0, false);
	compose_gpu_view_whole();
	ok = tog && settle_view_timed(g, &s, &vp, &fr, &ms) && plat_gpu_read_view_rgba(g, vw, vh, fb);
	float tog_r = fb[(300 * vw + 300) * 4 + 0];
	snprintf(msg, sizeof msg, "30,000^2 Toggle earlier Invert off: GPU=%.2f ms (r %.2f->%.2f)", ms, live_r, tog_r);
	check(ok && fabsf(tog_r - live_r) > 0.05f, msg);

	/* H. Instant Undo on 30,000^2 */
	t0 = plat_ticks();
	bool un = history_undo(&s);
	cmd_ms = ticks_ms(plat_ticks() - t0);
	compose_gpu_view_whole();
	ok = un && settle_view_timed(g, &s, &vp, &fr, &ms) && plat_gpu_read_view_rgba(g, vw, vh, fb);
	snprintf(msg, sizeof msg, "30,000^2 Undo recipe step: undo=%.2f ms, GPU=%.2f ms", cmd_ms, ms);
	check(ok && cmd_ms < 20.0, msg);

	/* I. Painting on a 30,000^2 layer with pending recipe realizes ONLY tiles under the brush */
	s.tool = TOOL_BRUSH;
	s.brush.size = 24.0f;
	s.brush.hardness = 1.0f;
	s.fg[0] = 1.0f; s.fg[1] = 0.0f; s.fg[2] = 0.0f; s.fg[3] = 1.0f;
	t0 = plat_ticks();
	tool_down(&s, 15000.0, 15000.0, 1.0f, 0);
	tool_up(&s, 15000.0, 15000.0, 0);
	double paint_ms = ticks_ms(plat_ticks() - t0);
	const Layer *pl = s.doc->layers[li];
	int total_t = pl->pixels.count, realized_t = 0;
	for (int k = 0; k < pl->pixels.cap; k++) {
		if (pl->pixels.slots[k].t && !tile_is_deferred(pl->pixels.slots[k].t)) realized_t++;
	}
	snprintf(msg, sizeof msg, "30,000^2 Brush on recipe: %.2f ms, realized %d / %d tiles", paint_ms, realized_t, total_t);
	check(pl->recipe == NULL && realized_t > 0 && realized_t <= 16, msg);

	pc_free(fb);
	compose_gpu_view_drop();
	session_close_document(&s);
}

static void test_exact_differential_and_long_chain(PlatGpu *g) {
	printf("\n--- 2. Exact 100%% Differential, Materialize Parity & Long Chain ---\n");
	Session s_rec = { 0 }, s_ref = { 0 };
	session_init(&s_rec, (Services){ 0 });
	session_init(&s_ref, (Services){ 0 });
	const int W = 512, H = 512;
	session_new_document(&s_rec, W, H, 0, "rec-exact");
	session_new_document(&s_ref, W, H, 0, "ref-exact");
	cmd_run(&s_rec, "layer.new");
	cmd_run(&s_ref, "layer.new");
	int li = s_rec.doc->active;
	populate_nonuniform_layer(doc_layer_mut(s_rec.doc, li), W, H);
	populate_nonuniform_layer(doc_layer_mut(s_ref.doc, li), W, H);

	/* Apply chain to s_rec via live recipes: Blur(r=4) -> Levels(gamma=1.4) -> Invert -> Fill(30%) -> Xform(5 deg) */
	FilterExParams fp = { .base = { .kind = FILTER_GAUSSIAN_BLUR, .radius = 4.0f } };
	engine_filter_apply(&s_rec, &fp, true, NULL, 0);
	Adjust lvl = adjust_default(ADJ_LEVELS); lvl.levels[0].gamma = 1.4f; lvl.levels[0].in_black = 0.08f;
	engine_adjust_pixels(&s_rec, &lvl, "Levels", NULL, 0);
	cmd_run(&s_rec, "image.adjustments.invert");
	float fc[4] = { 0.2f, 0.4f, 0.9f, 1.0f };
	engine_fill_advanced(&s_rec, 2, fc, 0.3f, BLEND_NORMAL, false, 1.0f, 0.0f);
	Homography h = make_rot_scale(256.0, 256.0, 5.0, 0.92);
	engine_transform_warp_layer(s_rec.doc, doc_layer_mut(s_rec.doc, li), &h, INTERP_BILINEAR, false, NULL);
	session_invalidate(&s_rec, doc_bounds(s_rec.doc));

	/* Check 100% GPU view matches compose_ref_region */
	float *fb = (float *)pc_alloc((size_t)W * (size_t)H * 4u * sizeof(float), MEM_SCRATCH);
	PlatGpuViewParams vp100 = { W, H, W, H, 0.0, 0.0, 1.0, 0xFF1E1E1Eu, 8, 0, false };
	int fr = 0; double ms = 0.0;
	bool gok = settle_view_timed(g, &s_rec, &vp100, &fr, &ms) && plat_gpu_read_view_rgba(g, W, H, fb);
	int md100 = gok ? compare_100_vs_ref(s_rec.doc, &vp100, fb) : 255;
	char msg[160];
	snprintf(msg, sizeof msg, "Exact 100%% GPU view vs compose_ref (5-op chain): max_diff=%d/255", md100);
	check(gok && md100 <= 2, msg);

	/* Apply the exact same 5 operations directly to s_ref WITHOUT recipes (materialize after each step) */
	engine_filter_apply(&s_ref, &fp, true, NULL, 0); ops_recipe_materialize_layer(doc_layer_mut(s_ref.doc, li));
	engine_adjust_pixels(&s_ref, &lvl, "Levels", NULL, 0); ops_recipe_materialize_layer(doc_layer_mut(s_ref.doc, li));
	cmd_run(&s_ref, "image.adjustments.invert"); ops_recipe_materialize_layer(doc_layer_mut(s_ref.doc, li));
	engine_fill_advanced(&s_ref, 2, fc, 0.3f, BLEND_NORMAL, false, 1.0f, 0.0f); ops_recipe_materialize_layer(doc_layer_mut(s_ref.doc, li));
	engine_transform_warp_layer(s_ref.doc, doc_layer_mut(s_ref.doc, li), &h, INTERP_BILINEAR, false, NULL);
	ops_recipe_materialize_layer(doc_layer_mut(s_ref.doc, li));

	/* Materialize s_rec and compare against s_ref */
	ops_recipe_materialize_layer(doc_layer_mut(s_rec.doc, li));
	float *buf_a = (float *)pc_alloc((size_t)W * (size_t)H * 4u * sizeof(float), MEM_SCRATCH);
	float *buf_b = (float *)pc_alloc((size_t)W * (size_t)H * 4u * sizeof(float), MEM_SCRATCH);
	surface_read_rgba_region(&s_rec.doc->layers[li]->pixels, doc_bounds(s_rec.doc), buf_a);
	surface_read_rgba_region(&s_ref.doc->layers[li]->pixels, doc_bounds(s_ref.doc), buf_b);
	int md_mat = compare_rgba_f32(buf_a, buf_b, (size_t)W * (size_t)H);
	snprintf(msg, sizeof msg, "Materialized 5-op recipe vs step-by-step exact: max_diff=%d/255", md_mat);
	check(md_mat <= 2, msg);

	/* Self-check (RULES 6): inject a 5/255 error and verify comparator detects it */
	buf_a[1000] = fclamp(buf_a[1000] + 6.0f / 255.0f, 0.0f, 1.0f);
	check(compare_rgba_f32(buf_a, buf_b, (size_t)W * (size_t)H) > 2, "self-check: differential comparator catches injected mismatch");

	/* Long chain auto-checkpointing (> RECIPE_MAX_NODES = 8): 12 inverts == identity */
	surface_read_rgba_region(&s_rec.doc->layers[li]->pixels, doc_bounds(s_rec.doc), buf_b);
	for (int k = 0; k < 12; k++) cmd_run(&s_rec, "image.adjustments.invert");
	check(engine_recipe_count(&s_rec, li) == 4, "long chain (12 ops > 8) auto-checkpoints cleanly to depth 4");
	ops_recipe_materialize_layer(doc_layer_mut(s_rec.doc, li));
	surface_read_rgba_region(&s_rec.doc->layers[li]->pixels, doc_bounds(s_rec.doc), buf_a);
	int md_long = compare_rgba_f32(buf_a, buf_b, (size_t)W * (size_t)H);
	snprintf(msg, sizeof msg, "long chain (12 inverts == identity): max_diff=%d/255", md_long);
	check(md_long == 0, msg);

	pc_free(buf_b); pc_free(buf_a); pc_free(fb);
	compose_gpu_view_drop();
	session_close_document(&s_rec);
	session_close_document(&s_ref);
}

static void test_bounded_memory_cache(PlatGpu *g) {
	printf("\n--- 3. Bounded-Memory GpuRecipeCache LRU Eviction & Counters ---\n");
	PlatGpuRes *res = plat_gpu_res_create(g);
	GpuLutSlot *luts = (GpuLutSlot *)pc_calloc(CG_LUT_SLOTS, sizeof(GpuLutSlot), MEM_CACHE);
	GpuRecipeCache *rc = gpu_recipe_cache_create(8);
	Session s = { 0 };
	session_init(&s, (Services){ 0 });
	session_new_document(&s, 8192, 8192, 0, "cache-cap");
	cmd_run(&s, "layer.new");
	int li = s.doc->active;
	populate_nonuniform_layer(doc_layer_mut(s.doc, li), 8192, 8192);
	cmd_run(&s, "image.adjustments.invert");

	int64_t ev0 = trace_counter_total(C_RECIPE_EVICT), h0 = trace_counter_total(C_RECIPE_HIT);
	const Layer *l = s.doc->layers[li];
	for (int ty = 0; ty < 4; ty++) for (int tx = 0; tx < 5; tx++) {
		uint32_t b = 0, sl = 0;
		bool ok = gpu_recipe_eval_doc_tile(rc, res, l, tx, ty, &b, &sl);
		if (!ok) { check(false, "cache eval tile succeeded"); break; }
	}
	uint32_t b = 0, sl = 0;
	bool hit_ok = gpu_recipe_eval_doc_tile(rc, res, l, 4, 3, &b, &sl);
	trace_frame_end();
	int used = gpu_recipe_cache_used(rc);
	int64_t ev = trace_counter_total(C_RECIPE_EVICT) - ev0;
	int64_t hi = trace_counter_total(C_RECIPE_HIT) - h0;
	char msg[160];
	snprintf(msg, sizeof msg, "bounded cache (cap=8): used=%d (<=8), evicts=%lld (>=12), hits=%lld (>=1)", used, (long long)ev, (long long)hi);
	check(hit_ok && used <= 8 && ev >= 12 && hi >= 1, msg);

	gpu_recipe_cache_destroy(rc, res);
	pc_free(luts);
	plat_gpu_res_destroy(res);
	session_close_document(&s);
}

int main(void) {
	trace_init();
	trace_set_enabled(true);
	PlatGpu *g = plat_gpu_create();
	if (!g) { printf("SKIP: no D3D11 GPU\n"); return 0; }
	test_30k_benchmarks(g);
	test_exact_differential_and_long_chain(g);
	test_bounded_memory_cache(g);
	plat_gpu_destroy(g);
	printf("\ntest_recipe_engine: %d checks, %d failed\n", g_checks, g_fail);
	return g_fail ? 1 : 0;
}
