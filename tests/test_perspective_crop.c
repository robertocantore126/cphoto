#include "engine.h"
#include "trace/trace.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static int g_fail = 0;
static void check(bool ok, const char *msg) {
	if (!ok) { printf("  FAIL: %s\n", msg); g_fail++; }
	else printf("  %-58s ok\n", msg);
}

static void paint_checker(Surface *sf, int w, int h) {
	for (int y = 0; y < h; y++) {
		for (int x = 0; x < w; x++) {
			bool hi = ((x / 8) + (y / 8)) & 1;
			float px[4] = { hi ? 0.9f : 0.1f, (float)x / (float)w, (float)y / (float)h, 1.0f };
			surface_write_rgba_region(sf, rect_xywh(x, y, 1, 1), px);
		}
	}
}

int main(void) {
	trace_init();
	Services sv = {0};
	static Session s;
	session_init(&s, sv);
	session_new_document(&s, 64, 64, 2, "PerspTest");
	paint_checker(&doc_layer_mut(s.doc, 0)->pixels, 64, 64);

	/* 1. Convex quad & CropBilinearPlan sanity */
	CropBilinearPlan plan = {0};
	double unit_quad[4][2] = { {10.0, 10.0}, {50.0, 10.0}, {50.0, 40.0}, {10.0, 40.0} };
	double ccw_quad[4][2]  = { {10.0, 10.0}, {10.0, 40.0}, {50.0, 40.0}, {50.0, 10.0} };
	check(warp_convex_quad_any_winding(unit_quad), "warp_convex_quad_any_winding accepts CW quad");
	check(warp_convex_quad_any_winding(ccw_quad), "warp_convex_quad_any_winding accepts CCW quad");
	double dst_rect[4] = { 0.0, 0.0, 4.0, 3.0 }; /* 10x downsample triggers exact footprint plan */
	Homography inv;
	check(homography_rect_to_quad(dst_rect, unit_quad, &inv), "homography_rect_to_quad succeeds");
	int pmode = op_crop_bilinear_plan(&inv, 0, 0, rect_make(0, 0, 64, 64), &plan);
	check(pmode == 1, "op_crop_bilinear_plan activates exact footprint for 10x shrink");
	double acc[MAX_CHANNELS] = {0};
	bool sok = (pmode == 1) && op_crop_bilinear_sample(&plan, &doc_layer_mut(s.doc, 0)->pixels, rect_make(0, 0, 64, 64), NULL, false, 4, 3, acc);
	check(sok && isfinite(acc[0]) && acc[3] > 0.99, "op_crop_bilinear_sample samples finite interior pixel");

	/* 2. Refusal check on normal doc */
	check(engine_persp_crop_refusal(s.doc) == NULL, "engine_persp_crop_refusal returns NULL on valid doc");

	/* 3. Degenerate / non-convex quad rejection */
	char err[128] = {0};
	double bowtie[4][2] = { {10.0, 10.0}, {50.0, 50.0}, {50.0, 10.0}, {10.0, 50.0} };
	check(!engine_perspective_crop(&s, bowtie, 0.0, 0.0, 0.0f, INTERP_BICUBIC, err, sizeof err),
	      "bowtie self-intersecting quad is rejected");
	check(s.doc->w == 64 && s.doc->h == 64, "document untouched after rejected quad");

	/* 4. Add SHAPE_RECT vector layer + layer mask, verify rect crop keeps shape vector */
	ShapeData sh = {0};
	sh.kind = SHAPE_RECT;
	sh.x = 12; sh.y = 12; sh.w = 24; sh.h = 18;
	sh.fill_kind = 1;
	sh.fill_rgb[0] = 0.8f; sh.fill_rgb[3] = 1.0f;
	layer_new_shape(&s, &sh, "Rect");
	layer_add_mask(&s, false);

	double rect_c[4][2] = { {10.0, 10.0}, {50.0, 10.0}, {50.0, 40.0}, {10.0, 40.0} };
	check(engine_perspective_crop(&s, rect_c, 0.0, 0.0, 0.0f, INTERP_BICUBIC, err, sizeof err),
	      "axis-aligned crop succeeds");
	check(s.doc->w == 40 && s.doc->h == 30, "axis-aligned crop resizes canvas to 40x30");
	check(s.doc->layers[1]->kind == LAYER_SHAPE && s.doc->layers[1]->shape->kind == SHAPE_RECT,
	      "axis-aligned crop keeps SHAPE_RECT vector layer intact");
	check(fabs(s.doc->layers[1]->shape->x - 2.0) < 1e-3 && fabs(s.doc->layers[1]->shape->y - 2.0) < 1e-3,
	      "axis-aligned crop shifts shape origin by crop offset");

	/* 5. Undo restores 64x64 */
	check(history_undo(&s) && s.doc->w == 64 && s.doc->h == 64, "history_undo restores original 64x64 doc");

	/* 6. Non-rectangular perspective trapezoid crop rectifies and rasterizes shape */
	double trap[4][2] = { {8.0, 10.0}, {52.0, 12.0}, {58.0, 48.0}, {4.0, 46.0} };
	check(engine_perspective_crop(&s, trap, 48.0, 36.0, 0.0f, INTERP_BILINEAR, err, sizeof err),
	      "non-rect perspective trapezoid crop succeeds with target size");
	check(s.doc->w == 48 && s.doc->h == 36, "target dimensions 48x36 applied");
	check(s.doc->layers[1]->kind == LAYER_RASTER, "non-rect crop rasterizes vector shape layer");
	float mid_px[4] = {0};
	surface_read_rgba_region(&s.doc->layers[0]->pixels, rect_xywh(24, 18, 1, 1), mid_px);
	check(isfinite(mid_px[0]) && isfinite(mid_px[1]) && isfinite(mid_px[2]) && mid_px[3] > 0.9f,
	      "perspective-warped raster layer has valid interior pixels");

	session_close_document(&s);
	printf("test_perspective_crop: %s\n", g_fail ? "FAILED" : "OK");
	return g_fail ? 1 : 0;
}
