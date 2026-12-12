/* Photo Look's spatial part through the compositor (review of feat/warp-ui-lasso-wheel-color):
 * tiles join without seams, an edit under a look reaches the neighbours that read it, the zoomed-out
 * levels show the whole document's vignette, and a .pcc keeps every parameter. */
#define PC_MEM_TAG MEM_SCRATCH
#include "engine.h"
#include "compose.h"
#include "compose_ref.h"
#include "io.h"
#include "adjust_look_profiles.h"
#include <stdio.h>
#include <stddef.h>

static int g_fail, g_checks;
static Session s;
enum { W = 700, H = 560 };

static void check(bool ok, const char *what, const char *who) {
	g_checks++;
	if (!ok) { g_fail++; printf("  FAIL %s: %s\n", who, what); }
}

static Adjust look(int k) {
	Adjust a = adjust_default(ADJ_PHOTO_LOOK);
	adj_look_init_defaults(&a);
	switch (k) {
	case 0: a.look_opt_dist = 80.0f; break;
	case 1: a.look_opt_dist = -70.0f; a.look_ca_red = 90.0f; a.look_ca_blue = -90.0f; break;
	case 2: a.look_lb_enabled = true; a.look_lb_amount = 100.0f; a.look_lb_boost = 60.0f; a.look_lb_shape = 1; break;
	case 3: a.look_sharp_amt = 120.0f; a.look_sharp_rad = 3.0f; a.look_nr_lum = 60.0f; a.look_nr_color = 70.0f; a.look_nr_outliers = true; break;
	case 4: a.look_vig_amount = -70.0f; a.look_grain_amount = 60.0f; break;
	default: /* all of it, on a graded backdrop */
		adj_look_apply_preset(&a, 2);
		a.look_opt_lens = a.look_opt_ca = true; a.look_opt_vig = -40.0f;
		a.look_sharp_amt = 80.0f; a.look_lb_enabled = true; a.look_lb_amount = 70.0f; a.look_intensity = 60.0f;
		break;
	}
	return a;
}
static const char *LOOK_NAME[6] = { "distortion", "pincushion + CA", "lens blur", "detail", "vignette + grain", "everything at 60%" };

/* a detailed picture with a transparent hole, then a group with a second layer */
static void picture(void) {
	session_new_document(&s, W, H, 0, "tiles");
	Layer *l = doc_layer_mut(s.doc, 0);
	float *px = xmalloc((size_t)W * H * 4 * sizeof(float));
	for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
		float *p = px + ((size_t)y * W + x) * 4;
		p[0] = 0.5f + 0.45f * sinf(x * 0.11f + y * 0.03f); p[1] = ((x / 7 + y / 9) & 1) ? 0.8f : 0.25f; p[2] = (float)((x * 13 + y * 7) % 97) / 96.0f;
		p[3] = (x > 230 && x < 300 && y > 200 && y < 330) ? 0.0f : 1.0f;
	}
	surface_write_rgba_region(&l->pixels, rect_make(0, 0, W, H), px);
	xfree(px);
	session_invalidate(&s, doc_bounds(s.doc));
}

static void add_look(int k) {
	layer_new_adjustment(&s, ADJ_PHOTO_LOOK);
	Adjust a = look(k);
	layer_adjust_set(&s, s.doc->active, &a, true);
}

static long long stale(void) {
	while (!rect_is_empty(cache_update(&s.cache, s.doc))) {}
	cache_refine_all(&s.cache, s.doc);
	size_t n = (size_t)W * H * 4;
	float *f = xmalloc(n * sizeof(float));
	uint8_t *fresh = xmalloc(n);
	compose_ref_region(s.doc, rect_make(0, 0, W, H), 0, f);
	compose_store_premul_rgba8(fresh, W, 0, 0, W, H, f);
	long long bad = 0;
	for (size_t i = 0; i < n; i++) bad += abs((int)fresh[i] - (int)s.cache.lvl[0][i]) > 1; /* 1: a rounding tie */
	xfree(f); xfree(fresh);
	return bad;
}

/* The same pixels from one whole compose and from tiles. */
static void check_parts(const char *who) {
	float *whole = xmalloc((size_t)W * H * 4 * sizeof(float)), *t = xmalloc((size_t)256 * 256 * 4 * sizeof(float));
	compose_region(s.doc, rect_make(0, 0, W, H), whole);
	float worst = 0;
	for (int y0 = 0; y0 < H; y0 += 256) for (int x0 = 0; x0 < W; x0 += 256) {
		Rect r = rect_isect(rect_xywh(x0, y0, 256, 256), rect_make(0, 0, W, H));
		compose_region(s.doc, r, t);
		for (int y = r.y0; y < r.y1; y++) for (int x = r.x0; x < r.x1; x++) for (int c = 0; c < 4; c++)
			worst = fmaxf(worst, fabsf(whole[((size_t)y * W + x) * 4 + c] - t[((size_t)(y - r.y0) * rect_w(r) + x - r.x0) * 4 + c]));
	}
	char m[96]; snprintf(m, sizeof m, "tiles differ from the whole by %.4f", worst);
	check(worst < 1e-4f, m, who);
	xfree(whole); xfree(t);
}

static void dab(int x, int y) { /* a small edit on the bottom layer, next to a tile corner */
	Layer *l = doc_layer_mut(s.doc, 0);
	float red[4] = { 1, 0, 0.1f, 1 };
	Rect r = rect_xywh(x, y, 9, 9);
	surface_fill_rect(&l->pixels, r, red);
	cache_invalidate_layer(&s.cache, s.doc, l, r);
}

static void check_look(int k) {
	char who[96];
	snprintf(who, sizeof who, "%s", LOOK_NAME[k]);
	picture();
	add_look(k);
	check_parts(who);
	check(stale() == 0, "the cached composite differs from the reference", who);
	dab(250, 251); check(stale() == 0, "stale after an edit at a tile corner", who);
	dab(5, 500); check(stale() == 0, "stale after an edit at the border", who);
	dab(400, 270); cmd_run(&s, "edit.undo"); check(stale() == 0, "stale after undo", who);

	/* in groups, masked, clipped, and under another blend mode */
	snprintf(who, sizeof who, "%s, masked, Multiply, in a pass-through group", LOOK_NAME[k]);
	layer_set_blend(&s, s.doc->active, BLEND_MULTIPLY);
	Layer *l = doc_layer_mut(s.doc, s.doc->active);
	float hidden[1] = { 0 }, half[1] = { 0.5f };
	l->has_mask = l->mask_enabled = true;
	surface_free(&l->mask);
	surface_init(&l->mask, pf_make(MODE_GRAYSCALE, SAMPLE_U8, false), hidden);
	surface_fill_rect(&l->mask, rect_make(100, 90, 600, 480), half);
	layer_new_group(&s, "pass", BLEND_PASS_THROUGH, 1.0f, true);
	session_invalidate(&s, doc_bounds(s.doc));
	check_parts(who);
	check(stale() == 0, "the cached composite differs from the reference", who);
	dab(508, 250); check(stale() == 0, "stale after an edit", who);
}

static void check_stack(void) {
	picture();
	for (int k = 0; k < 5; k++) add_look(k);
	check_parts("five looks stacked");
	check(stale() == 0, "the cached composite differs from the reference", "five looks stacked");
	dab(250, 251);
	check(stale() == 0, "stale after an edit", "five looks stacked");
}

/* One colour everywhere is no uniform picture once a vignette is over it. */
static void check_flat_and_levels(void) {
	session_new_document(&s, 2048, 1024, 0, "flat");
	float grey[4] = { 0.6f, 0.6f, 0.6f, 1 };
	surface_fill_rect(&doc_layer_mut(s.doc, 0)->pixels, rect_make(0, 0, 2048, 1024), grey);
	session_invalidate(&s, doc_bounds(s.doc));
	add_look(4);
	Adjust a = s.doc->layers[s.doc->active]->adjust;
	a.look_grain_amount = 0.0f;
	layer_adjust_set(&s, s.doc->active, &a, true);
	float tl[4], mid[4], full[4];
	for (int lv = 0; lv <= 3; lv++) {
		char who[32]; snprintf(who, sizeof who, "vignette at level %d", lv);
		int w = 2048 >> lv, h = 1024 >> lv;
		static const float AT[4][2] = { { 0, 0 }, { 0.999f, 0.999f }, { 0.999f, 0 }, { 0.3f, 0.8f } };
		for (int i = 0; i < 4; i++) {
			int x = (int)(AT[i][0] * w), y = (int)(AT[i][1] * h);
			compose_region_shift(s.doc, rect_make(x, y, x + 1, y + 1), lv, tl);
			compose_region(s.doc, rect_make(x << lv, y << lv, (x << lv) + 1, (y << lv) + 1), full);
			check(fabsf(tl[0] - full[0]) < 1e-4f, "a zoomed-out pixel is not the document's", who);
		}
		compose_region_shift(s.doc, rect_make(w / 2, h / 2, w / 2 + 1, h / 2 + 1), lv, mid);
		check(tl[0] < 0.6f && fabsf(mid[0] - 0.6f) < 1e-3f, "the centre must stay clear", who);
	}
	while (!rect_is_empty(cache_update(&s.cache, s.doc))) {}
	cache_refine_all(&s.cache, s.doc);
	int off = 0;
	for (int x = 0; x < 2048; x += 37) { /* a row through every tile across */
		compose_region(s.doc, rect_xywh(x, 130, 1, 1), tl);
		off += abs((int)s.cache.lvl[0][((size_t)130 * 2048 + x) * 4] - (int)(tl[0] * 255.0f + 0.5f)) > 1;
	}
	check(off == 0, "a one-colour tile was filled with one pixel", "flat document");
}
static void check_pcc(void) {
	picture();
	add_look(5);
	Layer *l = doc_layer_mut(s.doc, s.doc->active);
	Adjust *a = &l->adjust;
	/* every word from look_preset on: the integers and flags below, the rest floats, so a field added
	 * to Adjust and not to io_look.c comes back as its default and fails here */
	static const struct { size_t off, size; } SKIP[] = {
#define K(f) { offsetof(Adjust, f), sizeof(((Adjust *)0)->f) }
		K(look_preset), K(look_bw), K(look_vig_style), K(look_off), K(look_wb_mode), K(look_nr_outliers), K(look_opt_ca),
		K(look_opt_lens), K(look_lb_enabled), K(look_lb_focus), K(look_lb_shape),
	};
	int nf = 0;
	for (size_t o = offsetof(Adjust, look_preset); o + 4 <= sizeof(Adjust); o += 4) {
		bool skip = false;
		for (size_t i = 0; i < sizeof SKIP / sizeof SKIP[0]; i++) if (SKIP[i].off < o + 4 && SKIP[i].off + SKIP[i].size > o) skip = true;
		if (!skip) *(float *)((char *)a + o) = 1.0f + 0.25f * (float)nf++;
	}
	a->look_preset = 123456; a->look_bw = true; a->look_vig_style = 2; a->look_off = 5; a->look_wb_mode = 7; a->look_nr_outliers = true;
	a->look_opt_ca = true; a->look_opt_lens = false; a->look_lb_enabled = true; a->look_lb_focus = 3; a->look_lb_shape = 2;
	doc_layer_mut(s.doc, 0)->color_tag = LCOLOR_VIOLET;
	char err[256] = "";
	const wchar_t *path = L"obj\\test_look_tiles.pcc";
	bool saved = io_save(s.doc, path, 90, err, sizeof err);
	check(saved, err, ".pcc save");
	Document *d = saved ? io_open(path, err, sizeof err) : NULL;
	check(d != NULL, err, ".pcc open");
	if (!d) return;
	const Adjust *x = &s.doc->layers[1]->adjust, *y = &d->layers[1]->adjust;
	check(y->kind == ADJ_PHOTO_LOOK && adj_look_equal(x, y), "parameters changed", ".pcc Photo Look");
	for (size_t o = offsetof(Adjust, look_preset); o + 4 <= sizeof(Adjust); o += 4) {
		float p = *(const float *)((const char *)x + o), q = *(const float *)((const char *)y + o);
		if (p >= 1.0f && p < 1000.0f && p != q) { char m[64]; snprintf(m, sizeof m, "offset %zu: %g read back as %g", o, p, q); check(false, m, ".pcc Photo Look"); }
	}
	check(d->layers[0]->color_tag == LCOLOR_VIOLET && d->layers[1]->color_tag == LCOLOR_NONE, "color tag lost", ".pcc");
	doc_free(d);
}

static void check_profiles(void) {
	const char *tmp = "obj\\test_look_tiles_profiles.dat";
	remove(tmp);
	adj_look_custom_set_path(tmp);
	Adjust a = look(0), on_b = look(0), on_c = look(0);
	adj_look_custom_save("A", &a); adj_look_custom_save("B", &a); adj_look_custom_save("C", &a);
	adj_look_custom_apply(&on_b, 1); adj_look_custom_apply(&on_c, 2);
	adj_look_custom_delete(1);
	check(adj_look_custom_find(on_b.look_preset) == -1, "a deleted profile still has a name", "profiles");
	int c = adj_look_custom_find(on_c.look_preset);
	check(c == 1 && !strcmp(adj_look_custom_name(c), "C"), "a delete renamed another layer's profile", "profiles");
	adj_look_custom_save("D", &a);
	check(adj_look_custom_find(on_b.look_preset) == -1, "a new profile took a deleted one's place", "profiles");
	adj_look_custom_set_path(tmp); /* from disk */
	c = adj_look_custom_find(on_c.look_preset);
	check(c >= 0 && !strcmp(adj_look_custom_name(c), "C"), "ids changed across a reload", "profiles");
	remove(tmp);
}

static void check_defringe_and_lasso(void) {
	Adjust a = look(9 - 9), b;
	adj_look_init_defaults(&a); b = a;
	b.look_def_purple = 20.0f;
	float p[4] = { 0.6f, 0.2f, 0.9f, 1 }, q[4] = { 0.6f, 0.2f, 0.9f, 1 };
	adj_look_buf(p, 1, &b, 1.0f, NULL);
	check(fabsf(p[0] - q[0]) + fabsf(p[2] - q[2]) > 0.1f, "Defringe does nothing to purple", "defringe");

	session_new_document(&s, 6000, 4000, 0, "lasso");
	float ink[4] = { 0, 0, 0, 1 };
	surface_fill_rect(&doc_layer_mut(s.doc, 0)->pixels, rect_make(0, 0, 6000, 2000), ink);
	MemStats m0, m1;
	pc_mem_stats(MEM_SCRATCH, &m0);
	float xy[96];
	int n = op_mag_lasso_trace(s.doc, s.doc->layers[0], 100, 2000, 5900, 3900, 12, 10, xy, 48);
	pc_mem_stats(MEM_SCRATCH, &m1);
	check(n > 2 && xy[(n - 1) * 2] == 5900.0f, "no path", "long lasso segment");
	check(m1.peak - m0.peak < (1 << 20), "a long segment reads its whole box", "long lasso segment");
}

int main(void) {
	par_init();
	session_init(&s, (Services){ 0 });
	for (int k = 0; k < 6; k++) check_look(k);
	check_stack();
	check_flat_and_levels();
	check_pcc();
	check_profiles();
	check_defringe_and_lasso();
	printf("test_look_tiles: %d checks, %d failed\n", g_checks, g_fail);
	return g_fail ? 1 : 0;
}
