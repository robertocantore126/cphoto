/* Port of PhotoCraft's puppet.rs regression test suite (puppet.rs:1235-1515):
 * mesh outline/density (#3105), stored-mesh affine accuracy & malformed mesh refusals,
 * identity, empty-mesh (#951), absurdly-far pin (#1019), linked mask (#4910),
 * single-pin translation & 90-deg rotation, ARAP energy monotonicity, and pin depth ordering. */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "ops_puppet_int.h"
#include "trace/trace.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static int g_fail;
static void check(bool ok, const char *msg) {
	printf("  %-66s %s\n", msg, ok ? "ok" : "FAIL");
	if (!ok) g_fail++;
}

static void make_l_blob(Surface *s, SampleType st) {
	PixelFormat fmt = { MODE_RGB, st, true };
	surface_init(s, fmt, NULL);
	float px[4];
	for (int y = 10; y < 70; y++) {
		for (int x = 20; x < 36; x++) {
			px[0] = (float)((x + y) % 7) / 6.0f; px[1] = 0.5f; px[2] = (float)y / 80.0f; px[3] = 1.0f;
			surface_write_rgba_region(s, rect_make(x, y, x + 1, y + 1), px);
		}
	}
	for (int y = 56; y < 70; y++) {
		for (int x = 36; x < 70; x++) {
			px[0] = 0.2f; px[1] = (float)((x * 3) % 5) / 4.0f; px[2] = 0.8f; px[3] = 1.0f;
			surface_write_rgba_region(s, rect_make(x, y, x + 1, y + 1), px);
		}
	}
}

static bool in_mesh(const PuppetMesh *m, double x, double y) {
	double p[2] = { x, y };
	for (int t = 0; t < m->ntris; t++) {
		const double *a = m->verts[m->tris[t][0]], *b = m->verts[m->tris[t][1]], *c = m->verts[m->tris[t][2]];
		double d0 = puppet_orient(a, b, p), d1 = puppet_orient(b, c, p), d2 = puppet_orient(c, a, p);
		if ((d0 >= 0.0 && d1 >= 0.0 && d2 >= 0.0) || (d0 <= 0.0 && d1 <= 0.0 && d2 <= 0.0)) return true;
	}
	return false;
}

static void test_mesh_shape_and_outline(void) {
	Surface s; make_l_blob(&s, SAMPLE_U8);
	Rect b = surface_content_bounds(&s);
	PuppetMesh m = op_puppet_build_mesh(&s, b, PUPPET_DENSITY_NORMAL, 2.0);
	check(m.ntris > 20, "L-shape mesh has > 20 triangles");
	check(in_mesh(&m, 28.0, 30.0) && in_mesh(&m, 60.0, 62.0), "L-shape mesh covers both bars");
	check(!in_mesh(&m, 60.0, 20.0), "L-shape empty corner has no mesh");
	PuppetMesh more = op_puppet_build_mesh(&s, b, PUPPET_DENSITY_MORE, 2.0);
	PuppetMesh fewer = op_puppet_build_mesh(&s, b, PUPPET_DENSITY_FEWER, 2.0);
	check(more.ntris > m.ntris && m.ntris > fewer.ntris, "Density orders triangle counts (More > Normal > Fewer)");
	op_puppet_mesh_free(&m); op_puppet_mesh_free(&more); op_puppet_mesh_free(&fewer);

	/* #3105: disc outline radius & area within 3% */
	PixelFormat u8f = { MODE_RGB, SAMPLE_U8, true };
	Surface disc; surface_init(&disc, u8f, NULL);
	float col[4] = { 0.3f, 0.6f, 0.9f, 1.0f };
	for (int y = 40; y < 160; y++)
		for (int x = 40; x < 160; x++)
			if (hypot(x + 0.5 - 100.0, y + 0.5 - 100.0) <= 60.0)
				surface_write_rgba_region(&disc, rect_make(x, y, x + 1, y + 1), col);
	PuppetMesh dm = op_puppet_build_mesh(&disc, surface_content_bounds(&disc), PUPPET_DENSITY_NORMAL, 2.0);
	bool all_in = true; int on_rim = 0; double area = 0.0;
	for (int i = 0; i < dm.nverts; i++) {
		double r = hypot(dm.verts[i][0] - 100.0, dm.verts[i][1] - 100.0);
		if (r > 63.0) all_in = false;
		if (r > 61.0) on_rim++;
	}
	for (int t = 0; t < dm.ntris; t++)
		area += fabs(puppet_orient(dm.verts[dm.tris[t][0]], dm.verts[dm.tris[t][1]], dm.verts[dm.tris[t][2]])) * 0.5;
	double want_area = 3.14159265358979323846 * 62.0 * 62.0;
	check(all_in && on_rim >= 40, "#3105: disc vertices follow grown outline");
	check(fabs(area / want_area - 1.0) < 0.03, "#3105: disc mesh area within 3% of pi*62^2");
	op_puppet_mesh_free(&dm); surface_free(&disc);

	/* Every opaque pixel of L-shape inside mesh at expansion 0 */
	PuppetMesh lm = op_puppet_build_mesh(&s, b, PUPPET_DENSITY_FEWER, 0.0);
	bool all_cov = true;
	for (int y = 10; y < 70 && all_cov; y++)
		for (int x = 20; x < 36 && all_cov; x++)
			if (!in_mesh(&lm, x + 0.5, y + 0.5)) all_cov = false;
	for (int y = 56; y < 70 && all_cov; y++)
		for (int x = 36; x < 70 && all_cov; x++)
			if (!in_mesh(&lm, x + 0.5, y + 0.5)) all_cov = false;
	check(all_cov && !in_mesh(&lm, 40.0, 50.0) && !in_mesh(&lm, 60.0, 20.0),
		"Every L-shape opaque pixel inside mesh at exp=0, empty corner outside");
	op_puppet_mesh_free(&lm); surface_free(&s);
}

static void test_stored_mesh_and_guards(void) {
	PixelFormat f32 = { MODE_RGB, SAMPLE_F32, true };
	Surface s; surface_init(&s, f32, NULL);
	float wht[4] = { 1, 1, 1, 1 }, blk[4] = { 0, 0, 0, 1 };
	for (int y = 0; y < 48; y++)
		for (int x = 0; x < 48; x++)
			surface_write_rgba_region(&s, rect_make(x, y, x + 1, y + 1),
				hypot(x + 0.5 - 12.0, y + 0.5 - 20.0) <= 2.0 ? wht : blk);
	double v[4][2] = { { 0, 0 }, { 40, 0 }, { 40, 40 }, { 0, 40 } };
	int tr[2][3] = { { 0, 1, 2 }, { 0, 2, 3 } };
	double def[4][2];
	for (int i = 0; i < 4; i++) { def[i][0] = v[i][0] + 0.25 * v[i][1] + 3.0; def[i][1] = v[i][1] + 5.0; }
	PuppetMesh mesh = { v, 4, tr, 2, 20.0 };
	Surface out = { 0 };
	Rect b = surface_content_bounds(&s);
	check(op_puppet_warp_with_mesh(&s, b, &mesh, def, INTERP_BILINEAR, &out), "Stored sheared mesh draws");
	Rect ob = surface_content_bounds(&out);
	double sw = 0, sx = 0, sy = 0;
	for (int y = ob.y0; y < ob.y1; y++)
		for (int x = ob.x0; x < ob.x1; x++) {
			float p[4]; surface_read_rgba(&out, x, y, p);
			double w = (double)p[0] * p[3];
			sw += w; sx += w * (x + 0.5); sy += w * (y + 0.5);
		}
	double wx = 12.0 + 0.25 * 20.0 + 3.0, wy = 20.0 + 5.0;
	check(fabs(sx / sw - wx) < 0.05 && fabs(sy / sw - wy) < 0.05 && ob.x1 <= 54 && ob.y1 <= 45,
		"Stored mesh lands dot within 0.05 px and drops outside pixels");
	surface_free(&out);

	/* Malformed meshes refused */
	int bad_tr[1][3] = { { 0, 1, 4 } };
	PuppetMesh bad = { v, 4, bad_tr, 1, 20.0 };
	check(!op_puppet_warp_with_mesh(&s, b, &bad, def, INTERP_BILINEAR, &out), "Out-of-range vertex index refused");
	double far[4][2]; memcpy(far, def, sizeof far); far[2][0] = NAN;
	check(!op_puppet_warp_with_mesh(&s, b, &mesh, far, INTERP_BILINEAR, &out), "NaN coordinate refused");
	far[2][0] = 1e6; far[2][1] = 1e6;
	check(!op_puppet_warp_with_mesh(&s, b, &mesh, far, INTERP_BILINEAR, &out), "1e6 coordinate refused");
	int stacked_tr[80][3];
	for (int i = 0; i < 80; i++) memcpy(stacked_tr[i], tr[i & 1], sizeof tr[0]);
	PuppetMesh stacked = { v, 4, stacked_tr, 80, 20.0 };
	check(!op_puppet_warp_with_mesh(&s, b, &stacked, def, INTERP_BILINEAR, &out), "40x stacked-triangle bomb refused");
	surface_free(&s);
}

static void test_identity_empty_far_and_mask(void) {
	Surface s; make_l_blob(&s, SAMPLE_U8);
	Rect b = surface_content_bounds(&s);
	PuppetPin unmoved[2] = { { 28, 20, 28, 20, false, 0, 0 }, { 60, 62, 60, 62, false, 0, 0 } };
	PuppetWarpParams wp = { unmoved, 2, PUPPET_NORMAL, PUPPET_DENSITY_NORMAL, 2.0 };
	Surface out = { 0 };
	check(op_puppet_warp_surface(&s, b, &wp, INTERP_BICUBIC, NULL, &out, NULL), "Unmoved pins warp succeeds");
	float worst = 0.0f;
	for (int y = b.y0; y < b.y1; y++)
		for (int x = b.x0; x < b.x1; x++) {
			float a[4], c[4]; surface_read_rgba(&s, x, y, a); surface_read_rgba(&out, x, y, c);
			for (int k = 0; k < 4; k++) worst = fmaxf(worst, fabsf(a[k] - c[k]));
		}
	check(worst <= 1.0f / 255.0f + 1e-4f, "Unmoved pins are identity within 1/255");
	surface_free(&out);

	/* #951: empty mesh warps nothing */
	PuppetPin one = { 28, 30, 38, 25, false, 0, 0 };
	PuppetWarpParams emp = { &one, 1, PUPPET_NORMAL, PUPPET_DENSITY_NORMAL, -200.0 };
	check(op_puppet_warp_surface(&s, b, &emp, INTERP_BILINEAR, NULL, &out, NULL), "#951: empty mesh returns original");
	float p0[4], p1[4]; surface_read_rgba(&s, 28, 30, p0); surface_read_rgba(&out, 28, 30, p1);
	check(fabsf(p0[0] - p1[0]) < 1e-5f && fabsf(p0[3] - p1[3]) < 1e-5f, "#951: pixels preserved when mesh empty");
	surface_free(&out);

	/* #1019: pin dragged absurdly far refused before rendering */
	PuppetPin far_pins[2] = { { 28, 20, 28, 20, false, 0, 0 }, { 60, 62, 1048576.0, 1048576.0, false, 0, 0 } };
	PuppetWarpParams fwp = { far_pins, 2, PUPPET_NORMAL, PUPPET_DENSITY_NORMAL, 2.0 };
	check(!op_puppet_warp_surface(&s, b, &fwp, INTERP_BILINEAR, NULL, &out, NULL), "#1019: absurdly far pin refused");

	/* #4910: linked mask moves with mesh and leaves default behind */
	PixelFormat g8 = { MODE_GRAYSCALE, SAMPLE_U8, false };
	float def0[1] = { 0.0f };
	Surface mask; surface_init(&mask, g8, def0);
	float m1[1] = { 1.0f }, m5[1] = { 0.5f };
	for (int y = 10; y < 30; y++)
		for (int x = 20; x < 36; x++) surface_write_mask_region(&mask, rect_make(x, y, x + 1, y + 1), m1);
	for (int y = 90; y < 94; y++)
		for (int x = 90; x < 94; x++) surface_write_mask_region(&mask, rect_make(x, y, x + 1, y + 1), m5);
	PuppetPin shift = { 28, 30, 28, 38, false, 0, 0 };
	PuppetWarpParams mwp = { &shift, 1, PUPPET_RIGID, PUPPET_DENSITY_NORMAL, 2.0 };
	Surface out_m = { 0 };
	check(op_puppet_warp_surface(&s, b, &mwp, INTERP_BILINEAR, &mask, &out, &out_m), "#4910: warp with linked mask succeeds");
	check(surface_sample0(&out_m, 28, 20) > 0.99f && surface_sample0(&out_m, 28, 36) > 0.99f &&
		surface_sample0(&out_m, 28, 15) < 0.01f && fabsf(surface_sample0(&out_m, 91, 91) - 0.5f) <= 1.0f / 255.0f,
		"#4910: mask moved down 8px, vacated top reset, distant mask untouched");
	surface_free(&out); surface_free(&out_m); surface_free(&mask); surface_free(&s);
}

static void test_single_pin_energy_and_depth(void) {
	Surface s; make_l_blob(&s, SAMPLE_U8);
	Rect b = surface_content_bounds(&s);
	/* Single pin rigid translation & 90-deg rotation */
	PuppetPin tp = { 28, 30, 38, 25, false, 0, 0 };
	PuppetWarpParams twp = { &tp, 1, PUPPET_RIGID, PUPPET_DENSITY_NORMAL, 2.0 };
	PuppetMesh m = { 0 }; double (*v)[2] = NULL; int *ord = NULL;
	op_puppet_deform(&s, b, &twp, 40, &m, &v, &ord, NULL);
	bool rigid_ok = m.nverts > 0;
	for (int i = 0; i < m.nverts; i++)
		if (fabs(v[i][0] - m.verts[i][0] - 10.0) > 1e-3 || fabs(v[i][1] - m.verts[i][1] + 5.0) > 1e-3) rigid_ok = false;
	check(rigid_ok, "Single pin translates all vertices rigidly (+10, -5)");
	op_puppet_mesh_free(&m); xfree(v); xfree(ord);

	PuppetPin rp = { 28, 30, 28, 30, true, 90.0, 0 };
	PuppetWarpParams rwp = { &rp, 1, PUPPET_RIGID, PUPPET_DENSITY_NORMAL, 2.0 };
	op_puppet_deform(&s, b, &rwp, 40, &m, &v, &ord, NULL);
	int best_i = 0;
	for (int i = 1; i < m.nverts; i++) if (m.verts[i][0] > m.verts[best_i][0]) best_i = i;
	double dx = m.verts[best_i][0] - 28.0, dy = m.verts[best_i][1] - 30.0;
	check(fabs(v[best_i][0] - (28.0 - dy)) < 1.0 && fabs(v[best_i][1] - (30.0 + dx)) < 1.0,
		"Single pin with rotate=90 deg rotates mesh rigidly");
	op_puppet_mesh_free(&m); xfree(v); xfree(ord);

	/* ARAP energy decreases monotonically & modes differ */
	PuppetPin pins[3] = {
		{ 28, 14, 10, 30, false, 0, 1 },
		{ 64, 62, 70, 50, false, 0, 0 },
		{ 28, 62, 28, 62, false, 0, 0 },
	};
	PuppetWarpParams ewp = { pins, 3, PUPPET_RIGID, PUPPET_DENSITY_NORMAL, 2.0 };
	double en[30];
	op_puppet_deform(&s, b, &ewp, 30, &m, &v, &ord, en);
	bool mono = true;
	for (int i = 1; i < 30; i++) if (en[i] > en[i - 1] * (1.0 + 1e-6) + 1e-9) mono = false;
	check(mono && en[29] < en[0], "ARAP energy decreases monotonically across 30 rounds");

	PuppetMesh md = { 0 }; double (*vd)[2] = NULL; int *ordd = NULL;
	ewp.mode = PUPPET_DISTORT;
	op_puppet_deform(&s, b, &ewp, 30, &md, &vd, &ordd, NULL);
	double diff = 0.0;
	for (int i = 0; i < imin(m.nverts, md.nverts); i++) diff += hypot(v[i][0] - vd[i][0], v[i][1] - vd[i][1]);
	check(diff > 1.0, "Rigid and Distort ARAP modes produce distinct deformations");

	/* Depth orders triangles: pin 0 has depth 1, pins 1,2 have depth 0 */
	int first_raised = -1;
	bool depth_ok = true;
	for (int k = 0; k < m.ntris; k++) {
		int t = ord[k];
		double cx = (m.verts[m.tris[t][0]][0] + m.verts[m.tris[t][1]][0] + m.verts[m.tris[t][2]][0]) / 3.0;
		double cy = (m.verts[m.tris[t][0]][1] + m.verts[m.tris[t][1]][1] + m.verts[m.tris[t][2]][1]) / 3.0;
		double d0 = (cx - 28) * (cx - 28) + (cy - 14) * (cy - 14);
		double d1 = (cx - 64) * (cx - 64) + (cy - 62) * (cy - 62);
		double d2 = (cx - 28) * (cx - 28) + (cy - 62) * (cy - 62);
		bool near0 = (d0 < d1 && d0 < d2);
		if (near0 && first_raised < 0) first_raised = k;
		if (!near0 && first_raised >= 0) depth_ok = false;
	}
	check(first_raised > 0 && depth_ok, "Depth draws triangles nearest raised pin last (on top)");
	op_puppet_mesh_free(&m); xfree(v); xfree(ord);
	op_puppet_mesh_free(&md); xfree(vd); xfree(ordd);
	surface_free(&s);
}

int main(void) {
	trace_init();
	printf("test_puppet_arap:\n");
	test_mesh_shape_and_outline();
	test_stored_mesh_and_guards();
	test_identity_empty_far_and_mask();
	test_single_pin_energy_and_depth();
	printf("test_puppet_arap: %s\n", g_fail ? "FAIL" : "OK");
	return g_fail ? 1 : 0;
}
