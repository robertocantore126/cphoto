/* Gate: Vector path / shape layers — selection-to-path contour tracing (including holes),
 * lossless downscale+upscale transforms, solid + gradient fills, and pen path conversion. */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "ops_vector.h"
#include "trace/trace.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static int fail(const char *msg) {
	fprintf(stderr, "FAIL: %s\n", msg);
	return 1;
}

static void read_px(const Surface *sf, int x, int y, float out[4]) {
	surface_read_rgba_region(sf, rect_xywh(x, y, 1, 1), out);
}

int main(void) {
	trace_init();
	Session s;
	session_init(&s, (Services){ 0 });
	session_set_document(&s, doc_new(256, 256, MODE_RGB, SAMPLE_U8, NULL, "vec"), "vec");
	Document *d = s.doc;

	/* 1. Build a hollow ring selection (outer radius 70, inner hole radius 30) around (128, 128). */
	float *mask = xcalloc(256u * 256u, sizeof(float));
	for (int y = 0; y < 256; y++) {
		for (int x = 0; x < 256; x++) {
			float r = hypotf((float)x + 0.5f - 128.0f, (float)y + 0.5f - 128.0f);
			if (r <= 70.0f && r >= 30.0f) mask[(size_t)y * 256 + x] = 1.0f;
		}
	}
	surface_write_mask_region(&d->selection, rect_xywh(0, 0, 256, 256), mask);
	xfree(mask);
	d->has_selection = true;
	sel_normalize(d);

	/* 2. Convert selection directly into a Vector Shape layer. */
	s.fg[0] = 0.9f; s.fg[1] = 0.2f; s.fg[2] = 0.1f; s.fg[3] = 1.0f;
	if (!selection_to_shape_layer(&s, 1.0f)) return fail("selection_to_shape_layer failed");
	d = s.doc;
	const Layer *sl = doc_active(d);
	if (sl->kind != LAYER_SHAPE || !sl->shape || sl->shape->kind != SHAPE_CUSTOM || !sl->shape->custom_path)
		return fail("active layer is not SHAPE_CUSTOM");
	if (sl->shape->custom_path->nsub < 2)
		return fail("hollow ring should produce >= 2 subpaths (outer + hole)");

	float px[4];
	read_px(&sl->pixels, 128, 128, px);
	if (px[3] > 0.05f) return fail("center hole of ring should be transparent");
	read_px(&sl->pixels, 178, 128, px);
	if (px[3] < 0.95f || fabsf(px[0] - 0.9f) > 0.05f) return fail("ring body should be solid red");

	/* 3. Lossless scaling: scale down to 0.2x around (128,128), then back up 5.0x -> must stay crisp! */
	Homography down = { { 0.2, 0, 128.0 * 0.8, 0, 0.2, 128.0 * 0.8, 0, 0, 1 } };
	Homography up = { { 5.0, 0, -128.0 * 4.0, 0, 5.0, -128.0 * 4.0, 0, 0, 1 } };
	Layer *ml = doc_active_mut(d);
	shape_transform(layer_shape_mut(ml), &down, true);
	layer_shape_rebuild(d, ml);
	shape_transform(layer_shape_mut(ml), &up, true);
	layer_shape_rebuild(d, ml);

	read_px(&ml->pixels, 128, 128, px);
	if (px[3] > 0.05f) return fail("hole lost after 0.2x -> 5x lossless scale roundtrip");
	read_px(&ml->pixels, 178, 128, px);
	if (px[3] < 0.95f || fabsf(px[0] - 0.9f) > 0.05f) return fail("ring body degraded after 0.2x -> 5x scale");
	/* Crisp edge check: 4 px outside outer edge (128+74=202) must still be transparent. */
	read_px(&ml->pixels, 202, 128, px);
	if (px[3] > 0.05f) return fail("outer edge blurred after 0.2x -> 5x scale");

	/* 4. Gradient fill on Vector Shape layer (left=red -> right=blue). */
	ShapeData gsd = *ml->shape;
	gsd.fill_kind = 2;
	float red[4] = { 1, 0, 0, 1 }, blue[4] = { 0, 0, 1, 1 };
	op_gradient_init_preset(&gsd.fill_grad, 0, red, blue);
	gsd.fill_grad.style = FX_GRAD_LINEAR;
	gsd.fill_grad.angle = 0.0f;
	gsd.fill_grad.scale = 1.0f;
	gsd.fill_grad.has_vec = false;
	if (!layer_shape_set(&s, d->active, &gsd, true)) return fail("layer_shape_set gradient failed");
	d = s.doc;
	sl = doc_active(d);
	float left_px[4], right_px[4];
	read_px(&sl->pixels, 76, 128, left_px);
	read_px(&sl->pixels, 180, 128, right_px);
	if (left_px[3] < 0.95f || right_px[3] < 0.95f) return fail("gradient ring pixels missing");
	if (!(left_px[0] > 0.6f && right_px[2] > 0.6f)) return fail("gradient did not span red->blue across vector shape");

	/* 5. Pen path -> Vector Shape layer via path_to_shape_layer. */
	int pi = doc_add_path(&s, "Pen Test");
	if (pi < 0) return fail("doc_add_path failed");
	path_add_anchor(&s, pi, 20, 20, 20, 20, 20, 20, false, false);
	path_add_anchor(&s, pi, 100, 20, 100, 20, 100, 20, false, false);
	path_add_anchor(&s, pi, 100, 100, 100, 100, 100, 100, false, false);
	path_add_anchor(&s, pi, 20, 100, 20, 100, 20, 100, false, false);
	path_close_subpath(&s, pi);
	if (!path_to_shape_layer(&s, pi, 2, "Pen Gradient Shape")) return fail("path_to_shape_layer failed");
	d = s.doc;
	sl = doc_active(d);
	if (sl->kind != LAYER_SHAPE || sl->shape->fill_kind != 2) return fail("pen shape fill_kind != 2");
	read_px(&sl->pixels, 60, 60, px);
	if (px[3] < 0.95f) return fail("pen shape center not filled");

	/* 6. Selection -> Work Path command. */
	if (!selection_to_path(&s, 1.25f)) return fail("selection_to_path failed");
	if (s.doc->npaths < 2 || s.doc->paths[s.doc->active_path]->nsub < 2)
		return fail("Work Path from selection missing subpaths");

	session_close_document(&s);
	printf("PASS: test_vector_shapes (selection->shape, holes, lossless 0.2x->5x scale, gradient fill, pen->shape)\n");
	return 0;
}
