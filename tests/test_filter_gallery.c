#include "engine.h"
#include "filters_gallery.h"
#include "gui_live.h"
#include "trace/trace.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static int g_fail = 0;
static void check(bool ok, const char *msg) {
	if (!ok) { printf("  FAIL: %s\n", msg); g_fail++; }
}

static void fill_test_pattern(float *buf, int w, int h, float alpha) {
	for (int y = 0; y < h; y++) {
		for (int x = 0; x < w; x++) {
			size_t i = ((size_t)y * (size_t)w + (size_t)x) * 4u;
			float fx = (float)x / (float)w, fy = (float)y / (float)h;
			bool block = (x >= 6 && x < 22 && y >= 4 && y < 18);
			buf[i + 0] = block ? 0.85f : (0.1f + 0.7f * fx);
			buf[i + 1] = block ? 0.25f : (0.2f + 0.6f * fy);
			buf[i + 2] = block ? 0.15f : (0.8f - 0.5f * fx * fy);
			buf[i + 3] = alpha;
		}
	}
}

static void test_all_47_filters(void) {
	enum { W = 32, H = 24 };
	float in[W * H * 4], out[W * H * 4];
	fill_test_pattern(in, W, H, 0.75f);
	check(FG_FILTER_COUNT == 47, "catalog has 47 filters");
	check(!strcmp(filter_ex_name(FILTER_GALLERY), "Filter Gallery"), "FILTER_GALLERY name");
	check(filter_ex_has_dialog(FILTER_GALLERY), "FILTER_GALLERY has dialog");

	int finite_ok = 0, alpha_ok = 0, changed_ok = 0;
	for (int k = 0; k < FG_FILTER_COUNT; k++) {
		const GalleryFilterDef *def = fg_filter_def((GalleryFilterKind)k);
		check(fg_filter_by_key(def->key) == def, def->key);
		GalleryEffect e;
		fg_effect_default(&e, (GalleryFilterKind)k);
		memset(out, 0, sizeof out);
		FilterPass fp = { in, out, W, H, 0, 0, 0, 0, W, H };
		bool ok = fg_apply_effect(&e, &fp, 0, 0, W, H);
		bool fin = ok, aok = ok;
		double diff = 0.0;
		for (int i = 0; i < W * H; i++) {
			for (int c = 0; c < 4; c++) {
				float v = out[i * 4 + c];
				if (!isfinite(v) || v < -1e-4f || v > 1.0001f) fin = false;
			}
			if (fabsf(out[i * 4 + 3] - 0.75f) > 1e-5f) aok = false;
			diff += fabs((double)out[i * 4 + 0] - (double)in[i * 4 + 0]) +
			        fabs((double)out[i * 4 + 1] - (double)in[i * 4 + 1]) +
			        fabs((double)out[i * 4 + 2] - (double)in[i * 4 + 2]);
		}
		if (fin) finite_ok++;
		if (aok) alpha_ok++;
		if (diff > 0.01) changed_ok++;
	}
	check(finite_ok == FG_FILTER_COUNT, "all 47 filters output finite [0,1] values");
	check(alpha_ok == FG_FILTER_COUNT, "all 47 filters preserve source alpha");
	check(changed_ok == FG_FILTER_COUNT, "all 47 filters modify textured image");
	printf("  %-58s ok (%d/%d)\n", "all 47 Filter Gallery effects verified", finite_ok, FG_FILTER_COUNT);
}

static void test_tiling_and_stack(void) {
	enum { W = 48, H = 48 };
	static float full_in[W * H * 4], full_out[W * H * 4], tile_out[W * H * 4];
	fill_test_pattern(full_in, W, H, 1.0f);

	GalleryFilterKind tiled_kinds[] = {
		FG_COLORED_PENCIL, FG_PAINT_DAUBS, FG_POSTER_EDGES,
		FG_HALFTONE_PATTERN, FG_MOSAIC_TILES, FG_STAINED_GLASS
	};
	for (size_t ti = 0; ti < sizeof tiled_kinds / sizeof tiled_kinds[0]; ti++) {
		GalleryEffect e;
		fg_effect_default(&e, tiled_kinds[ti]);
		FilterPass full_fp = { full_in, full_out, W, H, 0, 0, 0, 0, W, H };
		fg_apply_effect(&e, &full_fp, 0, 0, W, H);

		int reach = fg_effect_reach(&e);
		int rx = 16, ry = 16, rw = 16, rh = 16;
		int gx0 = iclamp(rx - reach, 0, W), gy0 = iclamp(ry - reach, 0, H);
		int gx1 = iclamp(rx + rw + reach, 0, W), gy1 = iclamp(ry + rh + reach, 0, H);
		int gw = gx1 - gx0, gh = gy1 - gy0;
		float tin[W * H * 4];
		for (int y = 0; y < gh; y++)
			memcpy(tin + (size_t)y * (size_t)gw * 4u, full_in + ((size_t)(gy0 + y) * W + (size_t)gx0) * 4u, (size_t)gw * 4u * sizeof(float));
		FilterPass tile_fp = { tin, tile_out, gw, gh, gx0, gy0, rx - gx0, ry - gy0, rw, rh };
		fg_apply_effect(&e, &tile_fp, 0, 0, W, H);

		float max_diff = 0.0f;
		for (int y = 0; y < rh; y++) {
			for (int x = 0; x < rw; x++) {
				const float *pf = full_out + ((size_t)(ry + y) * W + (size_t)(rx + x)) * 4u;
				const float *pt = tile_out + ((size_t)(tile_fp.ry + y) * (size_t)gw + (size_t)(tile_fp.rx + x)) * 4u;
				for (int c = 0; c < 4; c++) {
					float d = fabsf(pf[c] - pt[c]);
					if (d > max_diff) max_diff = d;
				}
			}
		}
		check(max_diff < 1e-4f, fg_filter_def(tiled_kinds[ti])->name);
	}
	printf("  %-58s ok\n", "tiled vs full-frame consistency (reached Halo)");
}

static void test_engine_and_smart_filters(void) {
	GalleryStack st = {0};
	st.n_effects = 3;
	fg_effect_default(&st.effects[0], FG_COLORED_PENCIL);
	fg_effect_default(&st.effects[1], FG_NEON_GLOW);
	st.effects[1].visible = false;
	st.effects[1].color[0] = 0.2f; st.effects[1].color[1] = 0.8f; st.effects[1].color[2] = 0.9f;
	fg_effect_default(&st.effects[2], FG_TEXTURIZER);

	SmartGalleryBlob blob;
	fg_smart_pack(&st, &blob);
	GalleryStack rt;
	fg_smart_unpack(&blob, &rt);
	check(rt.n_effects == 3 && rt.effects[0].filter == FG_COLORED_PENCIL && !rt.effects[1].visible &&
	      rt.effects[2].filter == FG_TEXTURIZER, "SmartGalleryBlob pack/unpack round-trip");

	Services sv = {0};
	static Session s;
	session_init(&s, sv);
	session_new_document(&s, 32, 32, 0, "GalleryDoc");
	char err[128] = {0};
	check(engine_filter_apply_gallery(&s, &st, true, err, sizeof err), "engine_filter_apply_gallery on raster layer");
	check(history_undo(&s), "Filter Gallery undo succeeds");

	check(layer_convert_to_smart(&s, 0), "convert layer to Smart Object");
	check(engine_filter_apply_gallery(&s, &st, true, err, sizeof err), "Filter Gallery adds Smart Filter");
	const Layer *sl = doc_active(s.doc);
	check(sl->smart && sl->smart->n_filters == 1 && sl->smart->filters[0].kind == FILTER_GALLERY,
	      "Smart Filter entry records FILTER_GALLERY");
	Surface below;
	check(smart_render_below_filter(s.doc, sl, 0, &below), "smart_render_below_filter renders base layer");
	surface_free(&below);
	session_close_document(&s);

	/* Live menu wiring checks */
	check(cmd_live("filter.filterGallery"), "menu filter.filterGallery is live");
	check(cmd_live("filter.video.deInterlace"), "menu filter.video.deInterlace is live");
	check(cmd_live("filter.video.ntscColors"), "menu filter.video.ntscColors is live");
	printf("  %-58s ok\n", "engine + Smart Filter + menu wiring verified");
}

int main(void) {
	trace_init();
	test_all_47_filters();
	test_tiling_and_stack();
	test_engine_and_smart_filters();
	printf("test_filter_gallery: %s\n", g_fail ? "FAILED" : "OK");
	return g_fail ? 1 : 0;
}
