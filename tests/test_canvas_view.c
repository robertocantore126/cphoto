/* Gate: resident GPU canvas view across zoom levels, pan, zoom, edit, undo, and
 * empty-tile (no-hole) invariants (Plan 2.2 safety net). */
#define PC_MEM_TAG MEM_MISC
#include "compose.h"
#include "compose_view_tiles.h"
#include "compose_ref.h"
#include "engine.h"
#include "plat.h"
#include "trace/trace.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fail, g_checks;

static void check(bool ok, const char *msg) {
	g_checks++;
	if (!ok) { printf("  FAIL: %s\n", msg); g_fail++; }
	else printf("  %-64s ok\n", msg);
}

static void build_test_doc(Session *s, int w, int h) {
	session_new_document(s, w, h, 0, "canvas-view");
	/* Opaque warm terracotta base (far from checker 0.80/0.96 gray so holes stand out). */
	float base[4] = { 0.85f, 0.25f, 0.15f, 1.0f };
	surface_fill_rect(&doc_layer_mut(s->doc, 0)->pixels, doc_bounds(s->doc), base);

	cmd_run(s, "layer.new");
	{
		Layer *l = doc_layer_mut(s->doc, s->doc->active);
		float col[4] = { 0.15f, 0.35f, 0.85f, 0.75f };
		surface_fill_rect(&l->pixels, rect_make(w / 8, h / 8, w * 3 / 4, h * 3 / 4), col);
		layer_set_blend(s, s->doc->active, BLEND_MULTIPLY);
		layer_add_mask(s, false);
		float m[1] = { 0.6f };
		surface_fill_rect(&doc_layer_mut(s->doc, s->doc->active)->mask, rect_make(w / 4, h / 4, w * 7 / 8, h * 7 / 8), m);
	}

	cmd_run(s, "layer.new");
	{
		Layer *l = doc_layer_mut(s->doc, s->doc->active);
		float col[4] = { 0.10f, 0.80f, 0.30f, 0.85f };
		surface_fill_rect(&l->pixels, rect_make(w / 3, h / 6, w * 5 / 6, h * 2 / 3), col);
		layer_set_blend(s, s->doc->active, BLEND_SCREEN);
	}

	cmd_run(s, "layer.adjustment.brightnessContrast");
	{
		Layer *l = doc_layer_mut(s->doc, s->doc->active);
		l->adjust.brightness = 12.0f;
		l->adjust.contrast = 10.0f;
		l->gen++;
	}

	cmd_run(s, "layer.new");
	{
		Layer *l = doc_layer_mut(s->doc, s->doc->active);
		float col[4] = { 0.90f, 0.80f, 0.10f, 1.0f };
		surface_fill_rect(&l->pixels, rect_make(w / 2 - 128, h / 2 - 128, w / 2 + 128, h / 2 + 128), col);
	}
	session_invalidate(s, doc_bounds(s->doc));
	history_push(s, "setup");
}

static bool settle_view(PlatGpu *g, Session *s, const PlatGpuViewParams *vp, int max_frames) {
	int lim = max_frames < 200 ? 200 : max_frames;
	for (int f = 0; f < lim; f++) {
		compose_gpu_view_budget(50.0);
		if (!compose_gpu_view_frame(g, &s->cache, s->doc, vp)) return false;
		plat_gpu_timer_frame_end(g);
		if (!compose_gpu_view_behind()) return true;
		plat_sleep(3);
	}
	return !compose_gpu_view_behind();
}

static int compare_100_vs_ref(const Document *d, const PlatGpuViewParams *vp, const float *view_rgba) {
	int dw = vp->dst_w, dh = vp->dst_h;
	int px0 = (int)floor(vp->pan_x + 0.5), py0 = (int)floor(vp->pan_y + 0.5);
	Rect r = rect_make(imax(px0, 0), imax(py0, 0), imin(px0 + dw, d->w), imin(py0 + dh, d->h));
	if (rect_is_empty(r)) return 0;
	int rw = rect_w(r), rh = rect_h(r);
	float *ref = (float *)pc_alloc((size_t)rw * (size_t)rh * 4u * sizeof(float), MEM_SCRATCH);
	compose_ref_region(d, r, 0, ref);
	int max_diff = 0;
	int cs = vp->checker_sz > 0 ? vp->checker_sz : 8;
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
				float exp_v = rp[c] * rp[3] + chk * (1.0f - rp[3]);
				int dch = abs((int)(fclamp(exp_v, 0.0f, 1.0f) * 255.0f + 0.5f) -
				              (int)(fclamp(gp[c], 0.0f, 1.0f) * 255.0f + 0.5f));
				if (dch > max_diff) max_diff = dch;
			}
		}
	}
	pc_free(ref);
	return max_diff;
}

/* Counts pixels inside the document rect that look like checkerboard gray or black holes
 * (for a document with an opaque saturated base, every document pixel must have chroma). */
static int count_holes(const PlatGpuViewParams *vp, const float *view_rgba) {
	int holes = 0;
	for (int sy = 0; sy < vp->dst_h; sy++) {
		double dy = vp->pan_y + (sy + 0.5) * vp->inv_zoom;
		if (dy < 0.0 || dy >= (double)vp->doc_h) continue;
		for (int sx = 0; sx < vp->dst_w; sx++) {
			double dx = vp->pan_x + (sx + 0.5) * vp->inv_zoom;
			if (dx < 0.0 || dx >= (double)vp->doc_w) continue;
			const float *p = view_rgba + ((size_t)sy * (size_t)vp->dst_w + (size_t)sx) * 4u;
			float mx = fmaxf(p[0], fmaxf(p[1], p[2]));
			float mn = fminf(p[0], fminf(p[1], p[2]));
			/* Checker is neutral gray (0.80 or 0.96, chroma ~0); uninitialized is black (mx ~0). */
			if (mx < 0.02f || (mx - mn < 0.03f && mn > 0.75f)) holes++;
		}
	}
	return holes;
}

static void test_zoom_pan_edit_undo(PlatGpu *g) {
	Session s = { 0 };
	session_init(&s, (Services){ 0 });
	build_test_doc(&s, 2048, 2048);
	const int vw = 512, vh = 512;
	float *fb = (float *)pc_alloc((size_t)vw * (size_t)vh * 4u * sizeof(float), MEM_SCRATCH);

	/* 1. Every zoom level (steps 1, 2, 4, 8, 16, 32, 64). */
	static const double inv_zooms[] = { 1.0, 2.0, 4.0, 8.0, 16.0, 32.0, 64.0 };
	for (int zi = 0; zi < (int)(sizeof inv_zooms / sizeof inv_zooms[0]); zi++) {
		PlatGpuViewParams vp = { vw, vh, s.doc->w, s.doc->h, 0.0, 0.0, inv_zooms[zi], 0xFF1E1E1Eu, 8, 0, false };
		bool ok = settle_view(g, &s, &vp, 64) && plat_gpu_read_view_rgba(g, vw, vh, fb);
		int holes = ok ? count_holes(&vp, fb) : -1;
		char msg[128];
		if (zi == 0) {
			int md = ok ? compare_100_vs_ref(s.doc, &vp, fb) : 255;
			snprintf(msg, sizeof msg, "zoom 100%% (step 1): max_diff=%d/255, holes=%d", md, holes);
			check(ok && md <= 2 && holes == 0, msg);
		} else {
			snprintf(msg, sizeof msg, "zoom 1/%d: settled, holes=%d", (int)inv_zooms[zi], holes);
			check(ok && holes == 0, msg);
		}
	}

	/* 2. Pan to 4 quadrants at 100% and verify exact pixels against reference. */
	static const double pans[4][2] = { { 0, 0 }, { 1536, 0 }, { 0, 1536 }, { 768, 768 } };
	for (int pi = 0; pi < 4; pi++) {
		PlatGpuViewParams vp = { vw, vh, s.doc->w, s.doc->h, pans[pi][0], pans[pi][1], 1.0, 0xFF1E1E1Eu, 8, 0, false };
		bool ok = settle_view(g, &s, &vp, 32) && plat_gpu_read_view_rgba(g, vw, vh, fb);
		int md = ok ? compare_100_vs_ref(s.doc, &vp, fb) : 255;
		char msg[128];
		snprintf(msg, sizeof msg, "pan (%.0f,%.0f) at 100%%: max_diff=%d/255", pans[pi][0], pans[pi][1], md);
		check(ok && md <= 2, msg);
	}

	/* 3. Edit + verify at 100% and zoomed out, then Undo + verify restored. */
	PlatGpuViewParams vp100 = { vw, vh, s.doc->w, s.doc->h, 768.0, 768.0, 1.0, 0xFF1E1E1Eu, 8, 0, false };
	PlatGpuViewParams vp25 = { vw, vh, s.doc->w, s.doc->h, 0.0, 0.0, 4.0, 0xFF1E1E1Eu, 8, 0, false };
	bool pre_ok = settle_view(g, &s, &vp25, 32) && plat_gpu_read_view_rgba(g, vw, vh, fb);
	float pre_center_b = fb[(256 * vw + 256) * 4 + 2];
	check(pre_ok, "pre-edit 1/4 view settled");

	/* Step 5: instant zoom-back: zoom to 100%, then back to 1/4 -> ready in 1 frame (0 behind). */
	bool z100_ok = settle_view(g, &s, &vp100, 32);
	compose_gpu_view_budget(0.0);
	bool zback_ok = z100_ok && compose_gpu_view_frame(g, &s.cache, s.doc, &vp25) && !compose_gpu_view_behind();
	check(zback_ok, "instant zoom-back to cached 1/4 view (1 frame, 0 behind)");

	/* Edit via real command: invert the center yellow layer so blue jumps from 0.1 to 0.9. */
	cmd_run(&s, "image.adjustments.invert");
	bool ed100_ok = settle_view(g, &s, &vp100, 32) && plat_gpu_read_view_rgba(g, vw, vh, fb);
	int ed100_md = ed100_ok ? compare_100_vs_ref(s.doc, &vp100, fb) : 255;
	check(ed100_ok && ed100_md <= 2, "post-edit 100%% matches reference (<= 2/255)");

	/* Before 1/4 recomposes (0 ms budget), clean 100% tiles beat stale 1/4 tiles in the edited center. */
	compose_gpu_view_budget(0.0);
	bool fallback_ok = compose_gpu_view_frame(g, &s.cache, s.doc, &vp25) && plat_gpu_read_view_rgba(g, vw, vh, fb);
	float fb_center_b = fb[(256 * vw + 256) * 4 + 2];
	int fb_holes = fallback_ok ? count_holes(&vp25, fb) : -1;
	check(fallback_ok && fb_holes == 0 && fabsf(fb_center_b - pre_center_b) > 0.5f, "clean-over-stale fallback shows new 100%% pixels before 1/4 recomposes");

	bool ed25_ok = settle_view(g, &s, &vp25, 32) && plat_gpu_read_view_rgba(g, vw, vh, fb);
	float post_center_b = fb[(256 * vw + 256) * 4 + 2];
	check(ed25_ok && fabsf(post_center_b - pre_center_b) > 0.5f, "post-edit 1/4 view reflects edit (multi-zoom invalidation)");

	cmd_run(&s, "edit.undo");
	bool un100_ok = settle_view(g, &s, &vp100, 32) && plat_gpu_read_view_rgba(g, vw, vh, fb);
	int un100_md = un100_ok ? compare_100_vs_ref(s.doc, &vp100, fb) : 255;
	check(un100_ok && un100_md <= 2, "post-undo 100%% matches reference (<= 2/255)");

	bool un25_ok = settle_view(g, &s, &vp25, 32) && plat_gpu_read_view_rgba(g, vw, vh, fb);
	float undo_center_b = fb[(256 * vw + 256) * 4 + 2];
	char umsg[128];
	snprintf(umsg, sizeof umsg, "post-undo 1/4 view restored (pre=%.3f post=%.3f undo=%.3f)", pre_center_b, post_center_b, undo_center_b);
	check(un25_ok && fabsf(undo_center_b - pre_center_b) < 0.03f, umsg);

	/* 4. Self-check (RULES 6): verify hole detector catches an injected hole. */
	fb[(100 * vw + 100) * 4 + 0] = 0.0f;
	fb[(100 * vw + 100) * 4 + 1] = 0.0f;
	fb[(100 * vw + 100) * 4 + 2] = 0.0f;
	check(count_holes(&vp25, fb) == 1, "self-check: hole detector catches injected black hole");

	pc_free(fb);
	compose_gpu_view_drop();
	session_close_document(&s);
}

static void test_empty_tile_probe(PlatGpu *g) {
	Session s = { 0 };
	session_init(&s, (Services){ 0 });
	build_test_doc(&s, 4096, 4096);
	const int vw = 512, vh = 512;
	float *fb = (float *)pc_alloc((size_t)vw * (size_t)vh * 4u * sizeof(float), MEM_SCRATCH);

	/* Settle initial whole-document view at 1/8 zoom. */
	PlatGpuViewParams vp = { vw, vh, s.doc->w, s.doc->h, 0.0, 0.0, 8.0, 0xFF1E1E1Eu, 8, 0, false };
	bool init_ok = settle_view(g, &s, &vp, 64);
	check(init_ok, "empty-tile probe: initial 4096x4096 1/8 view settled");

	/* Now zoom in and out progressively with a tight 1 ms budget; check EVERY frame for holes. */
	static const double seq[] = { 4.0, 2.0, 1.0, 2.0, 4.0, 8.0, 1.0, 8.0 };
	int total_holes = 0, frames_checked = 0;
	for (int si = 0; si < (int)(sizeof seq / sizeof seq[0]); si++) {
		vp.inv_zoom = seq[si];
		vp.pan_x = (s.doc->w - vw * vp.inv_zoom) * 0.5;
		vp.pan_y = (s.doc->h - vh * vp.inv_zoom) * 0.5;
		if (vp.pan_x < 0) vp.pan_x = 0;
		if (vp.pan_y < 0) vp.pan_y = 0;
		for (int f = 0; f < 8; f++) {
			compose_gpu_view_budget(1.0);
			if (!compose_gpu_view_frame(g, &s.cache, s.doc, &vp)) break;
			plat_gpu_timer_frame_end(g);
			if (plat_gpu_read_view_rgba(g, vw, vh, fb)) {
				total_holes += count_holes(&vp, fb);
				frames_checked++;
			}
			if (!compose_gpu_view_behind()) break;
		}
	}
	char msg[128];
	snprintf(msg, sizeof msg, "empty-tile probe: 0 holes across %d progressive zoom frames (got %d)", frames_checked, total_holes);
	check(frames_checked > 0 && total_holes == 0, msg);

	/* Also verify GPU timer and VRAM info API (Plan 2.1). */
	PlatGpuTiming gt;
	plat_gpu_timer_stats(g, &gt);
	uint64_t used = 0, budget = 0, ded = 0;
	bool vram_ok = plat_gpu_vram_info(g, &used, &budget, &ded);
	snprintf(msg, sizeof msg, "GPU telemetry: %llu timed frames, VRAM %.0f/%.0f MB",
		(unsigned long long)gt.frames, (double)used / 1048576.0, (double)budget / 1048576.0);
	check(vram_ok && (budget > 0 || ded > 0), msg);

	pc_free(fb);
	compose_gpu_view_drop();
	session_close_document(&s);
}

static void test_30k_gpu_canvas(PlatGpu *g) {
	Session s = { 0 };
	session_init(&s, (Services){ 0 });
	session_new_document(&s, 30000, 30000, 0, "30k-gpu");
	/* Solid fill base (0 MB tile RAM) + a painted box near the center. */
	cmd_run(&s, "layer.new");
	{
		Layer *l = doc_layer_mut(s.doc, s.doc->active);
		l->kind = LAYER_FILL; l->fill_kind = FILL_SOLID;
		l->fill_rgb[0] = 0.80f; l->fill_rgb[1] = 0.25f; l->fill_rgb[2] = 0.15f; l->fill_rgb[3] = 1.0f;
		l->gen++;
	}
	cmd_run(&s, "layer.new");
	{
		Layer *l = doc_layer_mut(s.doc, s.doc->active);
		float col[4] = { 0.10f, 0.75f, 0.90f, 1.0f };
		surface_fill_rect(&l->pixels, rect_make(14744, 14744, 15256, 15256), col);
	}
	session_invalidate(&s, doc_bounds(s.doc));
	const int vw = 512, vh = 512;
	float *fb = (float *)pc_alloc((size_t)vw * (size_t)vh * 4u * sizeof(float), MEM_SCRATCH);

	/* Whole 30,000^2 document zoomed out at 1/64: must succeed on GPU with <= 64 pool slots. */
	PlatGpuViewParams vp_out = { vw, vh, s.doc->w, s.doc->h, 0.0, 0.0, 64.0, 0xFF1E1E1Eu, 8, 0, false };
	bool ok_out = settle_view(g, &s, &vp_out, 64) && plat_gpu_read_view_rgba(g, vw, vh, fb);
	uint32_t slots_out = compose_gpu_view_cg() ? view_tiles_used_slots(compose_gpu_view_tiles(compose_gpu_view_cg())) : 0;
	int holes_out = ok_out ? count_holes(&vp_out, fb) : -1;
	char msg[128];
	snprintf(msg, sizeof msg, "30,000^2 GPU zoomed-out (1/64): slots=%u (<=64), holes=%d", slots_out, holes_out);
	check(ok_out && compose_gpu_view_active() && slots_out > 0 && slots_out <= 64 && holes_out == 0, msg);

	/* 30,000^2 at 100% zoom near center: must match reference <= 2/255. */
	PlatGpuViewParams vp_100 = { vw, vh, s.doc->w, s.doc->h, 14744.0, 14744.0, 1.0, 0xFF1E1E1Eu, 8, 0, false };
	bool ok_100 = settle_view(g, &s, &vp_100, 32) && plat_gpu_read_view_rgba(g, vw, vh, fb);
	int md = ok_100 ? compare_100_vs_ref(s.doc, &vp_100, fb) : 255;
	snprintf(msg, sizeof msg, "30,000^2 GPU at 100%% center: max_diff=%d/255 (<=2)", md);
	check(ok_100 && md <= 2, msg);

	/* Step 6: checkpoints active at 30,000^2 with >= 60 layers; editing top layer stays exact. */
	for (int k = 0; k < 60; k++) {
		cmd_run(&s, "layer.new");
		Layer *l = doc_layer_mut(s.doc, s.doc->active);
		float col[4] = { (k & 1) ? 0.2f : 0.7f, 0.5f, (k & 2) ? 0.8f : 0.3f, 0.15f };
		surface_fill_rect(&l->pixels, rect_make(14800, 14800, 15100, 15100), col);
	}
	session_invalidate(&s, rect_make(14744, 14744, 15256, 15256));
	bool ok_cp1 = settle_view(g, &s, &vp_100, 32) && plat_gpu_read_view_rgba(g, vw, vh, fb);
	int md_cp1 = ok_cp1 ? compare_100_vs_ref(s.doc, &vp_100, fb) : 255;
	/* Now edit only the top layer to exercise dynamic checkpoint reuse at 30,000^2. */
	layer_set_opacity(&s, s.doc->active, 0.85f, true);
	bool ok_cp2 = settle_view(g, &s, &vp_100, 32) && plat_gpu_read_view_rgba(g, vw, vh, fb);
	int md_cp2 = ok_cp2 ? compare_100_vs_ref(s.doc, &vp_100, fb) : 255;
	snprintf(msg, sizeof msg, "30,000^2 checkpoints (62 layers + top edit): diff1=%d diff2=%d (<=2)", md_cp1, md_cp2);
	check(ok_cp1 && ok_cp2 && md_cp1 <= 2 && md_cp2 <= 2, msg);

	/* Step 9: non-blocking UI frame on 62-layer 30,000^2 edit (composing runs on worker thread). */
	layer_set_opacity(&s, s.doc->active, 0.45f, true);
	uint64_t ut0 = plat_ticks();
	bool nb_ok = compose_gpu_view_frame(g, &s.cache, s.doc, &vp_100);
	double ui_ms = (double)(plat_ticks() - ut0) * 1000.0 / (double)plat_tick_freq();
	bool ok_nb_done = nb_ok && settle_view(g, &s, &vp_100, 200) && plat_gpu_read_view_rgba(g, vw, vh, fb);
	int md_nb = ok_nb_done ? compare_100_vs_ref(s.doc, &vp_100, fb) : 255;
	snprintf(msg, sizeof msg, "async compose thread: UI frame %.2f ms (<15 ms), settled diff=%d/255", ui_ms, md_nb);
	check(ok_nb_done && ui_ms < 15.0 && md_nb <= 2, msg);

	pc_free(fb);
	compose_gpu_view_drop();
	session_close_document(&s);
}

/* Views that do not start at the document's corner and reach over its right and bottom edge, with layers shown at
 * a Move tool offset inside a group. The wanted picture is worked out here from the rectangles alone. */
enum { NPATCH = 40, EDGE_DOC = 4200 };
static Rect g_patch[NPATCH];
static void patch_color(int i, float c[4]) { c[0] = (float)((i * 67) % 200 + 40) / 255.0f; c[1] = (float)((i * 131) % 200 + 20) / 255.0f; c[2] = (float)((i * 29) % 230) / 255.0f; c[3] = 1.0f; }

static int wrong_points(const PlatGpuViewParams *vp, const float *view, int ox, int oy, int *npoints) {
	int wrong = 0, margin = 3 * (int)vp->inv_zoom + 2;
	*npoints = 0;
	for (int sy = 7; sy < vp->dst_h; sy += 16) for (int sx = 7; sx < vp->dst_w; sx += 16) {
		int dx = (int)(vp->pan_x + (sx + 0.5) * vp->inv_zoom), dy = (int)(vp->pan_y + (sy + 0.5) * vp->inv_zoom);
		if (dx >= EDGE_DOC - margin || dy >= EDGE_DOC - margin) continue;
		float want[4] = { 0.85f, 0.25f, 0.15f, 1.0f };
		bool near_edge = false;
		for (int i = 0; i < NPATCH; i++) {
			Rect r = g_patch[i];
			if (i >= NPATCH / 2) r = rect_make(r.x0 + ox, r.y0 + oy, r.x1 + ox, r.y1 + oy);
			if (dx >= r.x0 + margin && dx < r.x1 - margin && dy >= r.y0 + margin && dy < r.y1 - margin) { patch_color(i, want); near_edge = false; }
			else if (dx >= r.x0 - margin && dx < r.x1 + margin && dy >= r.y0 - margin && dy < r.y1 + margin) near_edge = true;
		}
		if (near_edge) continue;
		(*npoints)++;
		const float *p = view + ((size_t)sy * (size_t)vp->dst_w + (size_t)sx) * 4u;
		for (int c = 0; c < 3; c++) if (fabsf(p[c] - want[c]) > 0.02f) { wrong++; break; }
	}
	return wrong;
}

static void test_edges_and_offsets(PlatGpu *g) {
	Session s = { 0 };
	session_init(&s, (Services){ 0 });
	session_new_document(&s, EDGE_DOC, EDGE_DOC, 0, "edges");
	Document *d = s.doc;
	float base[4] = { 0.85f, 0.25f, 0.15f, 1.0f };
	surface_fill_rect(&doc_layer_mut(d, 0)->pixels, doc_bounds(d), base);
	Layer grp;
	layer_init(&grp, d, "group");
	grp.kind = LAYER_GROUP; grp.id = next_id();
	uint64_t gid = grp.id;
	uint32_t seed = 7u;
	for (int i = 0; i < NPATCH; i++) { /* the second half is in the group, on top */
		seed = seed * 1103515245u + 12345u; int x = (int)((seed >> 8) % 3700u);
		seed = seed * 1103515245u + 12345u; int y = (int)((seed >> 8) % 3700u);
		g_patch[i] = rect_make(x, y, x + 300 + i * 7, y + 260 + i * 9);
		if (i >= NPATCH / 2) g_patch[i] = rect_make(x / 2, y / 2, x / 2 + 300 + i * 7, y / 2 + 260 + i * 9); /* these are shown moved */
		Layer l;
		layer_init(&l, d, "patch");
		float c[4]; patch_color(i, c);
		surface_fill_rect(&l.pixels, g_patch[i], c);
		if (i >= NPATCH / 2) l.parent_id = gid;
		doc_insert_layer(d, d->nlayers, &l);
	}
	doc_insert_layer(d, d->nlayers, &grp);
	session_invalidate(&s, doc_bounds(d));
	const int vw = 1280, vh = 720;
	float *fb = (float *)pc_alloc((size_t)vw * (size_t)vh * 4u * sizeof(float), MEM_SCRATCH);
	static const int offs[3][2] = { { 0, 0 }, { 2100, 1100 }, { 512, -300 } };
	static const double pans[5][2] = { { 0, 0 }, { 1500, 800 }, { 2100, 2300 }, { 3500, 0 }, { 1024, 3000 } };
	for (int o = 0; o < 3; o++) {
		for (int i = 0; i < d->nlayers; i++) if (d->layers[i]->parent_id == gid) { Layer *l = doc_layer_mut(d, i); l->ox = offs[o][0]; l->oy = offs[o][1]; }
		session_invalidate(&s, doc_bounds(d));
		for (int st = 1; st <= 8; st *= 2) {
			int wrong = 0, n = 0;
			for (int p = 0; p < 5; p++) {
				PlatGpuViewParams vp = { vw, vh, d->w, d->h, pans[p][0], pans[p][1], (double)st, 0xFF1E1E1Eu, 8, 0, false };
				bool ok = settle_view(g, &s, &vp, 200) && plat_gpu_read_view_rgba(g, vw, vh, fb);
				int np = 0, w = ok ? wrong_points(&vp, fb, offs[o][0], offs[o][1], &np) : 1;
				wrong += w; n += np;
			}
			char msg[128];
			snprintf(msg, sizeof msg, "edges, group shown at %d,%d, zoom 1/%d: %d of %d points wrong", offs[o][0], offs[o][1], st, wrong, n);
			check(wrong == 0 && n > 500, msg);
		}
	}
	pc_free(fb);
	compose_gpu_view_drop();
	session_close_document(&s);
}

int main(void) {
	trace_init();
	par_init();
	PlatGpu *g = plat_gpu_create();
	if (!g) { printf("test_canvas_view: SKIP (no D3D11)\n"); return 0; }
	test_zoom_pan_edit_undo(g);
	test_edges_and_offsets(g);
	test_empty_tile_probe(g);
	test_30k_gpu_canvas(g);
	plat_gpu_timer_shutdown(g);
	plat_gpu_destroy(g);
	printf("test_canvas_view: %d checks, %d failed\n", g_checks, g_fail);
	return g_fail ? 1 : 0;
}
