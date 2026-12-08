/* Gate: layer effects against Photoshop (docs/ENGINE-LARGE-DOCS.md E4).
 *
 * Each fixture is a photo plus one filled rectangle carrying a single layer style, made by
 * Photoshop (tools/ps-adjust/make-fx.ps1, E:\ps-fx\out or %CPHOTO_FX_FIXTURES%). Photoshop's
 * saved composite is the oracle: the document opened through the real door (session_open_path)
 * must compose to it within the difference measured when the effect was ported, with at least the
 * measured fraction of exact samples. The numbers are a ratchet: lower them when the math gets
 * closer, never raise them.
 *
 * Also: every fixture must open with no effect left out (rep.fx_skipped == 0), and hiding the
 * rectangle must make the comparison fail (self-check, LEZIONI V3). A missing fixture fails the
 * gate, it is never skipped. */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "io.h"
#include "psd.h"
#include "psd_fx.h"
#include "psd_fx_dist.h"
#include "psd_fx_map.h"
#include "plat.h"
#include "trace/trace.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static int g_fail;
typedef struct { int d, x, y, c, v, ref; } Worst; /* the biggest misses, printed per fixture */
static Worst g_worst[6];

static void check(bool ok, const char *what) {
	printf("  %-78s %s\n", what, ok ? "ok" : "FAIL");
	if (!ok) g_fail++;
}

typedef struct { int maxd; double exact; int x0, y0, x1, y1; } Diff; /* x0..y1: where they differ */

static Diff compare(Session *s, const uint8_t *ref) {
	cache_invalidate_all(&s->cache);
	while (!rect_is_empty(cache_update(&s->cache, s->doc))) {}
	int w = s->doc->w, h = s->doc->h;
	size_t n = (size_t)w * h;
	Diff r = { 0, 0, w, h, 0, 0 };
	long long exact = 0;
	for (int y = 0; y < h; y++)
		for (int x = 0; x < w; x++) {
			size_t i = (size_t)y * w + x;
			const uint8_t *p = s->cache.lvl[0] + i * 4, *q = ref + i * 4;
			for (int c = 0; c < 3; c++) {
				int v = imin(255, (p[c] * 255 + (255 - p[3]) * 255 + 127) / 255);
				int d = abs(v - q[c]);
				if (d > r.maxd) r.maxd = d;
				exact += d == 0;
				if (d != 0) {
					for (int k = 0; k < 6; k++)
						if (d > g_worst[k].d) {
							for (int j = 5; j > k; j--) g_worst[j] = g_worst[j - 1];
							g_worst[k] = (Worst){ d, x, y, c, v, q[c] };
							break;
						}
					if (x < r.x0) r.x0 = x;
					if (y < r.y0) r.y0 = y;
					if (x + 1 > r.x1) r.x1 = x + 1;
					if (y + 1 > r.y1) r.y1 = y + 1;
				}
			}
		}
	r.exact = 100.0 * exact / (3.0 * n);
	return r;
}

static void fixture(const wchar_t *dir, const wchar_t *file, int maxd, double min_exact) {
	wchar_t path[520];
	swprintf(path, 520, L"%s\\%s", dir, file);
	char name[260];
	plat_utf16_to_utf8(file, name, sizeof name);
	printf(" %s\n", name);
	char err[256] = "", what[200];
	PsdFile *p = psd_open(path, err, sizeof err);
	snprintf(what, sizeof what, "%s is there and its structure reads", name);
	check(p != NULL, what);
	if (!p) { printf("    %s\n", err); return; }
	uint8_t *ref = xmalloc((size_t)p->w * p->h * 4);
	/* The oracle is the flattened copy Photoshop saved beside the layered fixture: a layered save's
	 * own merged image is not always recomposited after the style is set. */
	wchar_t fpath[520];
	wcscpy(fpath, path);
	size_t fl = wcslen(fpath);
	if (fl > 4) wcscpy(fpath + fl - 4, L"-flat.psd");
	PsdFile *fp = psd_open(fpath, err, sizeof err);
	check(fp != NULL, "its flattened copy (the oracle) is there");
	bool got = fp && fp->w == p->w && fp->h == p->h && psd_read_merged(fp, ref, err, sizeof err);
	if (fp) psd_close(fp);
	check(got, "its composite image reads");
	if (!got) { xfree(ref); psd_close(p); return; }
	PsdReport rep;
	Document *d = psd_to_document(p, name, &rep, err, sizeof err);
	printf("    effects: %d drawn as %d planes, %d left out", rep.fx_applied, rep.fx_layers, rep.fx_skipped);
	for (int k = 0; k < 3 && rep.fx_why[k][0]; k++) printf(", %d %s", rep.fx_why_n[k], rep.fx_why[k]);
	printf("\n");
	check(d != NULL && rep.fx_skipped == 0, "it opens with every effect drawn");
	if (d) doc_free(d);
	psd_close(p);

	Session s;
	session_init(&s, (Services){ 0 });
	check(session_open_path(&s, path), "it opens through the real door (session_open_path)");
	if (s.doc) {
		memset(g_worst, 0, sizeof g_worst);
		Diff df = compare(&s, ref);
		for (int k = 0; k < 6 && g_worst[k].d; k++)
			printf("    worst (%d,%d) c%d ours %d, Photoshop %d (%d levels)\n", g_worst[k].x, g_worst[k].y, g_worst[k].c, g_worst[k].v, g_worst[k].ref, g_worst[k].d);
		printf("    vs Photoshop: max %d, exact %.3f%%, differ in %d,%d..%d,%d\n", df.maxd, df.exact, df.x0, df.y0, df.x1, df.y1);
		snprintf(what, sizeof what, "the composite equals Photoshop's within %d level(s), %.1f%% exact", maxd, min_exact);
		check(df.maxd <= maxd && df.exact >= min_exact, what);
		int hide = s.doc->nlayers - 1;
		while (hide > 0 && !s.doc->layers[hide]->visible) hide--;
		doc_layer_mut(s.doc, hide)->visible = false;
		Diff bad = compare(&s, ref);
		check(bad.maxd > maxd || bad.exact < min_exact, "self-check: hiding the top layer fails the comparison");
		session_close_document(&s);
	}
	xfree(ref);
}

/* The legacy `lrFX` block has no fixture of its own (Photoshop writes `lfx2` now, and the one file
 * that still has them is a 3 GB PSB no gate can carry), so its offsets are pinned here instead:
 * three records written by hand plus a block that ends mid-record. */
static void put16(uint8_t *p, unsigned v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void put32(uint8_t *p, uint32_t v) {
	p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}
static void put_fixed(uint8_t *p, float v) { put32(p, (uint32_t)(int32_t)lroundf(v * 65536.0f)); }
static void put_colour(uint8_t *p, float r, float g, float b) {
	put16(p, 1); /* RGB colour space */
	put16(p + 2, (unsigned)lroundf(r * 255.0f) << 8);
	put16(p + 4, (unsigned)lroundf(g * 255.0f) << 8);
	put16(p + 6, (unsigned)lroundf(b * 255.0f) << 8);
}
static uint8_t *rec(uint8_t *p, const char *key, uint32_t size) {
	memcpy(p, "8BIM", 4);
	memcpy(p + 4, key, 4);
	put32(p + 8, size);
	return p + 12;
}

/* fxmap_dist_exact starts the outside field from the coverage of the nearest shape pixel, as
 * PhotoCraft's dist_outside does. On a hard edge that correction is zero, which is why no fixture
 * moved when it was added; on a half-covered edge it pushes the field out by that half pixel. */
static void distance_seed(void) {
	int w = 24, h = 4;
	FxMap hard = fxmap_new(w, h, 0.0f), soft = fxmap_new(w, h, 0.0f);
	char msg[200];
	for (int y = 0; y < h; y++) {
		hard.v[y * w + 12] = 1.0f;
		soft.v[y * w + 12] = 0.5f; /* covered halfway: the edge sits half a pixel further right */
	}
	FxMap a = fxmap_dist_exact(&hard, true), b = fxmap_dist_exact(&soft, true);
	float da = a.v[1 * w + 4], db = b.v[1 * w + 4]; /* both eight pixels from column 12 */
	snprintf(msg, sizeof msg, "8 px from a full edge is 7.5, got %.3f", (double)da);
	check(fabsf(da - 7.5f) < 1e-3f, msg);
	snprintf(msg, sizeof msg, "8 px from a half-covered one is 8.0, got %.3f", (double)db);
	check(fabsf(db - 8.0f) < 1e-3f, msg);
	printf("  distance seed: full edge %.2f, half-covered %.2f (same 8 px)\n", (double)da, (double)db);
	fxmap_free(&a);
	fxmap_free(&b);
	fxmap_free(&hard);
	fxmap_free(&soft);
}

static void legacy_effects(void) {
	uint8_t b[256];
	memset(b, 0, sizeof b);
	put16(b + 2, 3);
	uint8_t *p = b + 4, *q = rec(p, "dsdw", 41);
	put32(q, 0);
	put_fixed(q + 4, 12.5f);
	put_fixed(q + 12, 120.0f);
	put_fixed(q + 16, 18.0f);
	put_colour(q + 20, 0.5f, 0.25f, 0.0f);
	memcpy(q + 30, "8BIM", 4);
	memcpy(q + 34, "mul ", 4);
	q[38] = 1;
	q[40] = 191;
	p += 12 + 41;
	q = rec(p, "oglw", 32);
	put32(q, 0);
	put_fixed(q + 4, 18.0f);
	put_colour(q + 12, 1.0f, 0.0f, 0.5f);
	memcpy(q + 22, "8BIM", 4);
	memcpy(q + 26, "scrn", 4);
	q[30] = 1;
	q[31] = 204;
	p += 12 + 32;
	q = rec(p, "sofi", 24);
	put32(q, 0);
	memcpy(q + 4, "8BIM", 4);
	memcpy(q + 8, "norm", 4);
	put_colour(q + 12, 0.9f, 0.1f, 0.2f);
	q[22] = 255;
	q[23] = 1;
	p += 12 + 24;
	Fx fx;
	FxStats st;
	bool ok = psd_fx_parse_legacy(b, (uint32_t)(p - b), &fx, &st);
	check(ok && fx.n == 3 && st.skipped == 0, "a legacy lrFX block reads its three effects");
	if (fx.n == 3) {
		bool sh = fx.e[0].kind == FX_DROP_SHADOW && fx.e[0].blend == BLEND_MULTIPLY && fabsf(fx.e[0].size - 12.5f) < 0.01f
			&& fabsf(fx.e[0].angle - 120.0f) < 0.01f && fabsf(fx.e[0].distance - 18.0f) < 0.01f
			&& fabsf(fx.e[0].opacity - 191.0f / 255.0f) < 0.01f && fabsf(fx.e[0].rgb[0] - 0.5f) < 0.01f;
		check(sh, "its drop shadow keeps blur, angle, distance, colour, mode and opacity");
		bool gl = fx.e[1].kind == FX_OUTER_GLOW && fx.e[1].blend == BLEND_SCREEN && fabsf(fx.e[1].size - 18.0f) < 0.01f;
		check(gl, "its outer glow keeps its blur and screen mix");
		bool fi = fx.e[2].kind == FX_COLOR_OVERLAY && fabsf(fx.e[2].rgb[2] - 0.2f) < 0.02f;
		check(fi, "its solid fill keeps its colour");
	}
	memset(&fx, 0, sizeof fx);
	check(!psd_fx_parse_legacy(b, 20, &fx, &st) && fx.n == 0, "a block that ends mid-record reads nothing");
	memset(&fx, 0, sizeof fx);
	check(!psd_fx_parse_legacy(NULL, 0, &fx, &st) && fx.n == 0, "a missing block is no effects, not a crash");
}

static void live_style_ops(void) {
	Session s;
	session_init(&s, (Services){ 0 });
	session_new_document(&s, 64, 64, 0, "fx"); /* white background */
	cmd_run(&s, "layer.new");
	const Layer *l = doc_active(s.doc);
	float blue[4] = { 0.0f, 0.0f, 1.0f, 1.0f };
	surface_fill_rect(&l->pixels, rect_make(20, 20, 44, 44), blue);
	cache_invalidate_all(&s.cache);
	while (!rect_is_empty(cache_update(&s.cache, s.doc))) {}
	uint8_t base_r = s.cache.lvl[0][(32 * 64 + 32) * 4];

	Fx fx = l->fx ? *l->fx : (Fx){ 0 };
	FxEffect *ce = fx_ensure_kind(&fx, FX_COLOR_OVERLAY);
	ce->rgb[0] = 1.0f; ce->rgb[1] = 0.0f; ce->rgb[2] = 0.0f;
	ce->opacity = 1.0f;
	FxEffect *drop = fx_ensure_kind(&fx, FX_DROP_SHADOW);
	drop->distance = 6.0f; drop->size = 0.0f; drop->angle = 180.0f; drop->opacity = 1.0f;
	int idx = fx_find_kind(&fx, FX_COLOR_OVERLAY);
	layer_fx_set(&s, 1, &fx, true);
	while (!rect_is_empty(cache_update(&s.cache, s.doc))) {}
	check(s.cache.lvl[0][(32 * 64 + 32) * 4] > 250 && base_r == 0, "live Color Overlay paints the layer red");
	check(s.cache.lvl[0][(32 * 64 + 46) * 4] < 200, "live Drop Shadow darkens pixels outside the layer");

	layer_fx_toggle_one(&s, 1, idx);
	while (!rect_is_empty(cache_update(&s.cache, s.doc))) {}
	check(s.cache.lvl[0][(32 * 64 + 32) * 4] == 0, "toggling one effect off restores original fill while keeping shadow");

	layer_fx_toggle_all(&s, 1);
	while (!rect_is_empty(cache_update(&s.cache, s.doc))) {}
	check(s.cache.lvl[0][(32 * 64 + 46) * 4] == 255, "toggling all effects off hides the drop shadow too");

	history_undo(&s);
	history_undo(&s);
	while (!rect_is_empty(cache_update(&s.cache, s.doc))) {}
	check(s.cache.lvl[0][(32 * 64 + 32) * 4] > 250, "undo restores the active Color Overlay");

	const wchar_t *tmp = L"test_fx_roundtrip.pcc";
	char err[128] = "";
	check(io_save(s.doc, tmp, 90, err, sizeof err), ".pcc saves a document with layer effects");
	Document *loaded = io_open(tmp, err, sizeof err);
	check(loaded && loaded->nlayers == 2 && fx_equal(loaded->layers[1]->fx, s.doc->layers[1]->fx) && loaded->layers[1]->fx_stack && loaded->layers[1]->fx_stack->nover == 1,
		".pcc round-trip preserves layer effects and rebuilds fx_stack");
	if (loaded) doc_free(loaded);
	_wremove(tmp);

	{
		Fx bfx = { 0 };
		FxEffect *bv = fx_ensure_kind(&bfx, FX_BEVEL);
		bv->bevel_style = FX_BEVEL_STROKE;
		FxEffect *st = fx_ensure_kind(&bfx, FX_STROKE);
		st->size = 4.0f;
		layer_fx_set(&s, 1, &bfx, true);
		const wchar_t *psd_tmp = L"test_stroke_emboss.psd";
		check(io_save(s.doc, psd_tmp, 90, err, sizeof err), ".psd saves a document with Stroke Emboss");
		Document *psd_doc = io_open(psd_tmp, err, sizeof err);
		int bidx = psd_doc && psd_doc->nlayers >= 2 && psd_doc->layers[1]->fx ? fx_find_kind(psd_doc->layers[1]->fx, FX_BEVEL) : -1;
		check(bidx >= 0 && psd_doc->layers[1]->fx->e[bidx].bevel_style == FX_BEVEL_STROKE,
			".psd round-trip preserves FX_BEVEL_STROKE");
		if (psd_doc) doc_free(psd_doc);
		_wremove(psd_tmp);
	}

	layer_fx_clear(&s, 1);
	while (!rect_is_empty(cache_update(&s.cache, s.doc))) {}
	check(!s.doc->layers[1]->fx && s.cache.lvl[0][(32 * 64 + 32) * 4] == 0, "Clear Layer Style removes effects and updates canvas");
	session_close_document(&s);
}

static void group_fx_psd_test(void) {
	Session s;
	Services sv = { 0 };
	session_init(&s, sv);
	session_new_document(&s, 64, 64, 2, "group_fx_test");
	cmd_run(&s, "layer.new");
	Layer *c = doc_layer_mut(s.doc, 1);
	float col[4] = { 0.8f, 0.2f, 0.1f, 1.0f };
	surface_fill_rect(&c->pixels, rect_make(16, 16, 40, 40), col);
	session_invalidate_layer(&s, c);
	history_push(&s, "Paint");
	int gidx = layer_new_group(&s, "FXGroup", BLEND_PASS_THROUGH, 1.0f, true);
	check(gidx >= 0 && s.doc->layers[gidx]->kind == LAYER_GROUP, "created group over child");
	Fx fx = { 0 };
	fx.refs = 1; fx.on = true;
	FxEffect *ds = fx_ensure_kind(&fx, FX_DROP_SHADOW);
	ds->rgb[0] = 0.0f; ds->rgb[1] = 0.0f; ds->rgb[2] = 0.0f;
	ds->opacity = 1.0f; ds->distance = 6.0f; ds->angle = 135.0f; ds->size = 4.0f; ds->use_global_light = false;
	layer_fx_set(&s, gidx, &fx, true);
	check(s.doc->layers[gidx]->fx_stack && s.doc->layers[gidx]->fx_stack->next > 0,
		"group fx builds non-empty external shadow stack from group composite");
	while (!rect_is_empty(cache_update(&s.cache, s.doc))) {}
	/* Shadow cast down-right (+4,+4) from 40x40 leaves non-zero alpha outside [16,40) at (43,43) */
	check(s.cache.lvl[0][(43 * 64 + 43) * 4 + 3] > 0, "group drop shadow renders around child shape");

	char err[128] = "";
	const wchar_t *psd_tmp = L"test_group_fx.psd";
	check(io_save(s.doc, psd_tmp, 90, err, sizeof err), ".psd saves a group with effects");
	Document *psd_doc = io_open(psd_tmp, err, sizeof err);
	int rgi = -1;
	if (psd_doc) {
		for (int i = 0; i < psd_doc->nlayers; i++)
			if (psd_doc->layers[i]->kind == LAYER_GROUP) { rgi = i; break; }
	}
	check(rgi >= 0 && psd_doc->layers[rgi]->fx && psd_doc->layers[rgi]->fx_stack &&
		psd_doc->layers[rgi]->fx_stack->next > 0, ".psd load builds non-empty group fx_stack");
	if (psd_doc) doc_free(psd_doc);
	_wremove(psd_tmp);
	session_close_document(&s);
}

static void default_fx_values_test(void) {
	FxEffect og = fx_effect_default(FX_OUTER_GLOW);
	check(og.blend == BLEND_NORMAL && fabsf(og.opacity - 0.68f) < 1e-4f, "outer glow default blend=Normal opacity=68%");
	check(!og.has_grad && !og.precise, "outer glow default fill=Color technique=Softer");
	check(fabsf(og.rgb[0] - 178.0f / 255.0f) < 1e-4f && fabsf(og.rgb[1] - 3.0f / 255.0f) < 1e-4f &&
		fabsf(og.rgb[2] - 108.0f / 255.0f) < 1e-4f, "outer glow default color=#B2036C");
	check(fabsf(og.spread - 0.22f) < 1e-4f && fabsf(og.size - 31.0f) < 1e-4f &&
		fabsf(og.range - 0.5f) < 1e-4f && og.noise == 0.0f && og.jitter == 0.0f,
		"outer glow default spread=22% size=31px range=50% noise=0 jitter=0");

	FxEffect ds = fx_effect_default(FX_DROP_SHADOW);
	check(ds.blend == BLEND_MULTIPLY && fabsf(ds.opacity - 0.75f) < 1e-4f, "drop shadow default blend=Multiply opacity=75%");
	check(ds.rgb[0] == 0.0f && ds.rgb[1] == 0.0f && ds.rgb[2] == 0.0f && ds.use_global_light,
		"drop shadow default color=#000000 global_light=true");
	check(fabsf(ds.angle - 120.0f) < 1e-4f && fabsf(ds.distance - 26.0f) < 1e-4f &&
		fabsf(ds.spread - 0.14f) < 1e-4f && fabsf(ds.size - 33.0f) < 1e-4f && ds.noise == 0.0f,
		"drop shadow default angle=120 distance=26px spread=14% size=33px noise=0");
}

static void imported_fx_parity_test(void) {
	/* 1. Spline contour smoothness & Satin invert order */
	FxContour smooth = { 3, { 0.0f, 0.5f, 1.0f }, { 0.0f, 0.8f, 1.0f }, { 0, 0, 0 }, "Custom" };
	float *lut = xmalloc(sizeof(float) * FX_LUT_LEN);
	check(fx_contour_lut(&smooth, lut) == 1 && fabsf(fx_lut(lut, 0.5f) - 0.8f) < 0.01f && fx_lut(lut, 0.25f) > 0.44f,
		"natural spline contour curves smoothly between points");
	xfree(lut);

	/* 2. Noise dropout + Shape Burst monotonicity */
	FxMap nm = fxmap_new(64, 4, 0.45f);
	fxmap_noise(&nm, 0.5f, 0, 0);
	int zeros = 0, highs = 0;
	for (size_t i = 0; i < (size_t)nm.w * nm.h; i++) { if (nm.v[i] == 0.0f) zeros++; if (nm.v[i] > 0.55f) highs++; }
	check(zeros > 0 && highs > 0, "effect noise produces probabilistic dropouts and boosts on falloff");
	fxmap_free(&nm);
	check(fx_shape_burst_t(0.5f, 20.0f, false) < 0.01f && fx_shape_burst_t(19.5f, 20.0f, false) > 0.90f,
		"shape_burst_t ramps from outer border inward");

	/* 3. Flat contour on Outer Glow clamps zero outside reach + box_line resets drift */
	FxEffect og = fx_effect_default(FX_OUTER_GLOW);
	og.spread = 0.0f; og.size = 10.0f; og.range = 0.5f;
	og.contour = (FxContour){ 2, { 0.0f, 1.0f }, { 1.0f, 1.0f }, { 0, 0 }, "Flat" };
	float *glut = xmalloc(sizeof(float) * FX_LUT_LEN);
	check(fx_lut_glow(&og, false, glut) == 1 && glut[0] == 0.0f && glut[FX_LUT_LEN - 1] > 0.99f,
		"outer glow flat contour zeros unreachable pixels via reach-edge cap");
	xfree(glut);

	/* 4. Satin invert order, Size=1 falloff, Knockout & Blend Interior, Gradient Glow, Shape Burst PSD */
	Session s;
	session_init(&s, (Services){ 0 });
	session_new_document(&s, 64, 64, 0, "fx_parity");
	uint8_t mid = 128;
	Surface *bg = &doc_layer_mut(s.doc, 0)->pixels;
	float g50[4] = { mid / 255.0f, mid / 255.0f, mid / 255.0f, 1.0f };
	surface_fill_rect(bg, doc_bounds(s.doc), g50);
	cmd_run(&s, "layer.new");
	float col[4] = { 0.8f, 0.4f, 0.2f, 1.0f };
	surface_fill_rect(&doc_layer_mut(s.doc, 1)->pixels, rect_make(20, 20, 44, 44), col);
	history_push(&s, "Paint");

	/* Blend Interior off vs on with Soft Light Color Overlay at Fill 0% */
	Fx fx = { 0 };
	FxEffect *co = fx_ensure_kind(&fx, FX_COLOR_OVERLAY);
	co->blend = BLEND_SOFT_LIGHT; co->rgb[0] = 1.0f; co->rgb[1] = 1.0f; co->rgb[2] = 1.0f; co->opacity = 1.0f;
	doc_layer_mut(s.doc, 1)->fill_opacity = 0.0f;
	doc_layer_mut(s.doc, 1)->blend_interior = false;
	layer_fx_set(&s, 1, &fx, true);
	while (!rect_is_empty(cache_update(&s.cache, s.doc))) {}
	uint8_t soft_px = s.cache.lvl[0][(32 * 64 + 32) * 4];
	doc_layer_mut(s.doc, 1)->blend_interior = true;
	session_invalidate_layer(&s, doc_layer_mut(s.doc, 1));
	while (!rect_is_empty(cache_update(&s.cache, s.doc))) {}
	uint8_t grouped_px = s.cache.lvl[0][(32 * 64 + 32) * 4];
	check(soft_px > mid + 15 && abs((int)grouped_px - mid) <= 1,
		"blend_interior=false blends Soft Light overlay into backdrop; true hides at Fill 0%");

	/* Drop Shadow Layer Knocks Out Drop Shadow at Fill 0% */
	doc_layer_mut(s.doc, 1)->blend_interior = false;
	fx.n = 0;
	FxEffect *ds = fx_ensure_kind(&fx, FX_DROP_SHADOW);
	ds->distance = 0.0f; ds->spread = 0.0f; ds->size = 4.0f; ds->opacity = 1.0f; ds->knocks_out = true;
	layer_fx_set(&s, 1, &fx, true);
	while (!rect_is_empty(cache_update(&s.cache, s.doc))) {}
	uint8_t ko_in = s.cache.lvl[0][(32 * 64 + 32) * 4], ko_edge = s.cache.lvl[0][(32 * 64 + 19) * 4];
	ds = fx_ensure_kind(&fx, FX_DROP_SHADOW); ds->knocks_out = false;
	layer_fx_set(&s, 1, &fx, true);
	while (!rect_is_empty(cache_update(&s.cache, s.doc))) {}
	uint8_t noko_in = s.cache.lvl[0][(32 * 64 + 32) * 4];
	check(abs((int)ko_in - mid) <= 1 && ko_edge < mid - 10 && noko_in < 20,
		"Drop Shadow knocks_out hides inside Fill 0% layer while showing outside");

	/* Size=1 Inner Shadow & Satin Invert on solid 1.0 fill */
	doc_layer_mut(s.doc, 1)->fill_opacity = 1.0f;
	fx.n = 0;
	FxEffect *ish = fx_ensure_kind(&fx, FX_INNER_SHADOW);
	ish->distance = 0.0f; ish->size = 1.0f; ish->spread = 0.0f; ish->opacity = 1.0f;
	ish->rgb[0] = 0.0f; ish->rgb[1] = 0.0f; ish->rgb[2] = 0.0f; ish->blend = BLEND_NORMAL;
	layer_fx_set(&s, 1, &fx, true);
	while (!rect_is_empty(cache_update(&s.cache, s.doc))) {}
	uint8_t edge_r = s.cache.lvl[0][(20 * 64 + 32) * 4];
	check(edge_r < (uint8_t)(0.8f * 255.0f * 0.85f), "Size=1 Inner Shadow renders 1 px inward edge falloff");

	/* Satin Invert order */
	fx.n = 0;
	FxEffect *sa = fx_ensure_kind(&fx, FX_SATIN);
	sa->distance = 2.0f; sa->size = 3.0f; sa->opacity = 1.0f; sa->blend = BLEND_NORMAL;
	sa->rgb[0] = sa->rgb[1] = sa->rgb[2] = 1.0f; sa->invert = false;
	layer_fx_set(&s, 1, &fx, true);
	while (!rect_is_empty(cache_update(&s.cache, s.doc))) {}
	uint8_t s0 = s.cache.lvl[0][(32 * 64 + 32) * 4], sout0 = s.cache.lvl[0][(32 * 64 + 10) * 4];
	sa = fx_ensure_kind(&fx, FX_SATIN); sa->invert = true;
	layer_fx_set(&s, 1, &fx, true);
	while (!rect_is_empty(cache_update(&s.cache, s.doc))) {}
	uint8_t s1 = s.cache.lvl[0][(32 * 64 + 32) * 4], sout1 = s.cache.lvl[0][(32 * 64 + 10) * 4];
	check(sout0 == mid && sout1 == mid && s0 < 210 && s1 > 245,
		"Satin Invert flips after contour lookup and stays clipped to shape");

	/* Gradient Outer Glow & Shape Burst Stroke round-trip through PSD */
	fx.n = 0;
	FxEffect *gg = fx_ensure_kind(&fx, FX_OUTER_GLOW);
	gg->has_grad = true; gg->grad = fx_effect_default(FX_GRADIENT_OVERLAY).grad; gg->size = 4.0f; gg->range = 0.5f;
	FxEffect *sb = fx_ensure_kind(&fx, FX_STROKE);
	sb->has_grad = true; sb->fill_type = 1; sb->grad = fx_effect_default(FX_GRADIENT_OVERLAY).grad;
	sb->grad.style = FX_GRAD_SHAPE_BURST; sb->size = 6.0f;
	layer_fx_set(&s, 1, &fx, true);
	char err[128] = "";
	const wchar_t *psd_tmp = L"test_fx_parity.psd";
	check(io_save(s.doc, psd_tmp, 90, err, sizeof err), ".psd saves gradient glow and Shape Burst stroke");
	Document *pd = io_open(psd_tmp, err, sizeof err);
	int gi = pd && pd->nlayers >= 2 && pd->layers[1]->fx ? fx_find_kind(pd->layers[1]->fx, FX_OUTER_GLOW) : -1;
	int si = pd && pd->nlayers >= 2 && pd->layers[1]->fx ? fx_find_kind(pd->layers[1]->fx, FX_STROKE) : -1;
	check(gi >= 0 && pd->layers[1]->fx->e[gi].has_grad && si >= 0 && pd->layers[1]->fx->e[si].grad.style == FX_GRAD_SHAPE_BURST,
		".psd round-trip preserves Gradient Outer Glow and Shape Burst Stroke");
	if (pd) doc_free(pd);
	_wremove(psd_tmp);
	session_close_document(&s);
}

int main(void) {
	par_init();
	io_init();
	trace_init();
	wchar_t dir[260] = L"E:\\ps-fx\\out";
	const wchar_t *env = _wgetenv(L"CPHOTO_FX_FIXTURES");
	if (env && env[0]) wcsncpy(dir, env, 259);
	printf("test_psd_fx: layer effects against Photoshop's own composite\n");
	static const struct { const wchar_t *file; int maxd; double exact; } FX[] = {
		/* Measured on the fixtures as they stand (2026-11-14). A ratchet: tighten, never loosen. */
		{ L"overlay.psd", 0, 100.0 },
		{ L"shadow.psd", 1, 98.9 },
		{ L"innershadow.psd", 3, 97.8 },
		{ L"satin.psd", 1, 99.0 },
		/* The stroke's corners follow the 5 x 5 chamfer now, as Photoshop's do (they were 42 with the
		 * exact transform, whose joins are rounder: a corner was off by a whole pixel). */
		{ L"stroke.psd", 1, 99.7 },
		/* The same stroke on a blurred layer speckled with scattered pixels (fx.jsx -soft, Rob's heart):
		 * 85.9 % exact, max 245, while the stroke stopped where the layer's alpha began; the stroke
		 * shows under the layer's transparency now, as Photoshop's does (psd_fx_paint.c map_stroke). */
		{ L"stroke-soft.psd", 1, 99.9 },
		{ L"glow.psd", 8, 96.0 },
		{ L"innerglow.psd", 7, 95.4 },
		{ L"bevel.psd", 10, 96.7 },
		{ L"emboss.psd", 19, 94.8 },
		/* The same two styles over a rectangle turned 20 degrees: oblique edges, which is where a
		 * chisel's ramps follow the pixel staircase unless the edge is placed by its coverage
		 * (psd_fx_dist.c). The rectangle also runs off the bottom of the canvas, which is what the
		 * 160s were: the effect map was clipped to the canvas, so the bevel read the canvas edge as
		 * the layer's (psd_fx_paint.c, psd_fx_build). They are now in line with the straight ones. */
		{ L"bevel-rot.psd", 10, 96.4 },
		{ L"emboss-rot.psd", 22, 95.0 },
		/* The chiselled techniques: their ramps read the distance to the edge, so these are the
		 * fixtures that exercise psd_fx_dist.c (sharp edges, bevel_dist_*). */
		/* Soften runs over the signed distance, which continues across the shape's edge, rather than
		 * over the height, which is 0 all round it (psd_fx_paint.c bevel_height): 55 -> 34. Chisel
		 * Soft keeps the height blur it was measured with; where the rest sits is in E4. */
		{ L"bevel-chisel.psd", 34, 98.4 },
		{ L"bevel-chisel-soft.psd", 28, 97.2 },
		{ L"bevel-chisel-rot.psd", 38, 95.6 },
	};
	distance_seed();
	legacy_effects();
	live_style_ops();
	default_fx_values_test();
	group_fx_psd_test();
	imported_fx_parity_test();
	for (size_t i = 0; i < sizeof FX / sizeof *FX; i++) fixture(dir, FX[i].file, FX[i].maxd, FX[i].exact);
	if (g_fail) { printf("test_psd_fx: %d failure(s)\n", g_fail); return 1; }
	printf("test_psd_fx: OK\n");
	return 0;
}
