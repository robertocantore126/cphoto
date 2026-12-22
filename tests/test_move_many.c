/* Gate: moving many layers at once.
 *
 *   release   after any run of moves the document looks as before, only shifted: every kind of layer, with room in
 *             memory and with little; after undo it is the first picture again
 *   edit      a change made on moved layers gives the same pixels as the same change made before the move
 *   picture   the picture shown during the drag (compose_drag.h) is the document's own composite at 100 %
 *   limit     the memory limit follows the free memory: down at once, back slowly, never outside its bounds
 *
 * Self-check: the comparison must see one pixel that is off. */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "compose.h"
#include "compose_drag.h"
#include "io.h"
#include "plat.h"
#include "psd_fx.h"
#include "spill.h"
#include "trace/trace.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

enum { SIDE = 1400, MARGIN = 260, LAYERS = 120 };
static Session g_s;
static int g_fail;
static uint32_t g_seed = 12345;
static uint32_t rnd(void) { g_seed ^= g_seed << 13; g_seed ^= g_seed >> 17; g_seed ^= g_seed << 5; return g_seed; }
static float rf(void) { return (float)(rnd() & 1023) / 1023.0f; }
static void fail(const char *what, int a, int b) { printf("FAIL %s (%d, %d)\n", what, a, b); g_fail++; }

static void blob(Surface *s, Rect r) {
	int w = rect_w(r), h = rect_h(r);
	float *b = xmalloc((size_t)w * (size_t)h * 4 * sizeof(float)), c[3] = { rf(), rf(), rf() };
	for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
		float *p = b + ((size_t)y * w + x) * 4, dx = (x - w * 0.5f) / (w * 0.5f), dy = (y - h * 0.5f) / (h * 0.5f);
		p[0] = c[0] * (float)((x * 3) & 255) / 255.0f; p[1] = c[1] * (float)((y * 5) & 255) / 255.0f; p[2] = c[2];
		p[3] = fclamp((1.0f - dx * dx - dy * dy) * 5.0f, 0.0f, 1.0f);
	}
	surface_write_rgba_region(s, r, b);
	xfree(b);
}

static Document *make_doc(bool plain) {
	Document *d = doc_new(SIDE, SIDE, MODE_RGB, SAMPLE_U8, (float[4]){ 1, 1, 1, 1 }, "move");
	doc_layer_mut(d, 0)->visible = false; /* only what moves is seen */
	uint64_t gid = 0;
	for (int i = 0; i < LAYERS; i++) {
		Layer l;
		char name[16];
		snprintf(name, sizeof name, "L%d", i);
		layer_init(&l, d, name);
		if (i % 30 == 0) gid = next_id();
		if (i % 30 == 29) {
			l.kind = LAYER_GROUP; l.id = gid; l.blend = i % 60 == 29 || plain ? BLEND_NORMAL : BLEND_PASS_THROUGH;
			doc_insert_layer(d, d->nlayers, &l);
			continue;
		}
		l.parent_id = gid;
		int w = 60 + (int)(rf() * 300), h = 60 + (int)(rf() * 300), k = i % 10;
		int x = MARGIN + (int)(rf() * (SIDE - 2 * MARGIN - w)), y = MARGIN + (int)(rf() * (SIDE - 2 * MARGIN - h));
		blob(&l.pixels, rect_xywh(x, y, w, h));
		if (!plain) { l.opacity = i % 7 ? 1.0f : 0.7f; if (i % 11 == 0) l.blend = BLEND_MULTIPLY; }
		if (k < 3) {
			Fx fx = { 0 };
			fx.on = true; fx.n = 2;
			fx.e[0] = fx_effect_default(FX_DROP_SHADOW); fx.e[1] = fx_effect_default(FX_STROKE);
			fx.e[0].enabled = fx.e[1].enabled = true;
			if (plain) fx.e[0].enabled = false; /* it blends with Multiply */
			layer_fx_assign(&l, &fx);
		} else if (k < 6) {
			l.has_mask = l.mask_enabled = true;
			surface_init(&l.mask, pf_make(MODE_GRAYSCALE, SAMPLE_U8, false), (float[MAX_CHANNELS]){ 1 });
			surface_fill_rect(&l.mask, rect_xywh(x + 20, y + 20, 50, 40), (float[4]){ 0, 0, 0, 1 });
		}
		doc_insert_layer(d, d->nlayers, &l);
		if (l.fx) layer_rebuild_fx(d, doc_layer_mut(d, d->nlayers - 1));
	}
	return d;
}

static uint8_t *look(const Document *d, int dx, int dy) { /* the inside of the document, dx, dy further on */
	int n = SIDE - 2 * MARGIN + 100;
	Rect r = rect_xywh(MARGIN - 50 + dx, MARGIN - 50 + dy, n, n);
	float *f = xmalloc((size_t)n * (size_t)n * 4 * sizeof(float));
	uint8_t *o = xmalloc((size_t)n * (size_t)n * 4);
	compose_region_shift(d, r, 0, f);
	for (size_t i = 0; i < (size_t)n * (size_t)n; i++) {
		float a = fclamp(f[i * 4 + 3], 0.0f, 1.0f);
		for (int c = 0; c < 3; c++) o[i * 4 + c] = (uint8_t)(fclamp(f[i * 4 + c], 0.0f, 1.0f) * a * 255.0f + 0.5f);
		o[i * 4 + 3] = (uint8_t)(a * 255.0f + 0.5f);
	}
	xfree(f);
	return o;
}
static int differ(const uint8_t *a, const uint8_t *b, int tol) {
	int n = SIDE - 2 * MARGIN + 100, bad = 0;
	for (size_t i = 0; i < (size_t)n * (size_t)n * 4; i++) bad += abs(a[i] - b[i]) > tol;
	return bad;
}

static void edit_all(Document *d) { /* a stripe through every raster layer, in the layer's own place */
	for (int i = 1; i < d->nlayers; i += 4) {
		if (d->layers[i]->kind != LAYER_RASTER) continue;
		Layer *l = doc_layer_mut(d, i);
		Rect b = layer_tile_bounds(l);
		int cx = 0, cy = 0;
		if (rect_is_empty(b)) continue;
		cx = l->name[1] * 7 % 40; cy = l->name[2] * 5 % 40;
		int x = g_s.ax >= 0 ? (int)g_s.ax : 0, y = (int)g_s.ay; /* set by the caller: how far the layers were moved */
		surface_fill_rect(&l->pixels, rect_xywh(500 + cx + x - l->ox, 600 + cy + y - l->oy, 90, 30), (float[4]){ 1, 0, 0, 1 });
		if (l->fx) layer_rebuild_fx(d, l);
	}
}

static void moves(const char *how, int64_t budget) {
	spill_set_budget(budget);
	Session *s = &g_s;
	session_set_document(s, make_doc(false), "Open");
	uint8_t *first = look(s->doc, 0, 0);
	layer_select(s, 1);
	layer_select_range(s, s->doc->nlayers - 1);
	s->tool = TOOL_MOVE;
	static const int STEP[][2] = { { 37, -21 }, { -90, 64 }, { 256, 0 }, { -3, -200 }, { 1, 1 }, { -120, 130 } };
	int dx = 0, dy = 0, n = (int)(sizeof STEP / sizeof STEP[0]);
	for (int i = 0; i < n; i++) {
		tool_down(s, 700, 700, 1, 0);
		tool_move(s, 700 + STEP[i][0] / 2, 700 + STEP[i][1], 1, 0);
		tool_move(s, 700 + STEP[i][0], 700 + STEP[i][1], 1, 0);
		dx += s->move_dx; dy += s->move_dy;
		tool_up(s, 700 + STEP[i][0], 700 + STEP[i][1], 0);
		if (i == 2) continue; /* two in a row before anything looks */
		uint8_t *now = look(s->doc, dx, dy);
		int bad = differ(first, now, 0);
		if (bad) fail(how, i, bad);
		if (i == 0) { now[4000] ^= 64; if (!differ(first, now, 0)) fail("self-check", 0, 0); }
		xfree(now);
	}
	if (dx == 0 && dy == 0) fail("nothing moved", 0, 0);
	Document *moved = xcalloc(1, sizeof *moved);
	doc_clone_into(moved, s->doc);
	s->ax = dx; s->ay = dy;
	edit_all(moved);
	uint8_t *after = look(moved, dx, dy);
	for (int i = 0; i < n; i++) history_undo(s);
	uint8_t *back = look(s->doc, 0, 0);
	int bad = differ(first, back, 0);
	if (bad) fail("undo", bad, 0);
	s->ax = s->ay = 0;
	edit_all(s->doc);
	uint8_t *before = look(s->doc, 0, 0);
	bad = differ(before, after, 0);
	if (bad) fail("edit", bad, 0);
	if (!differ(first, before, 0)) fail("the edit changed nothing", 0, 0);
	doc_free_fields_later(moved);
	xfree(moved); xfree(first); xfree(after); xfree(back); xfree(before);
	printf("%s: done, moved by %d, %d\n", how, dx, dy);
}

static void picture(void) {
	Document *d = make_doc(true);
	uint8_t *moving = xcalloc((size_t)d->nlayers, 1), *want = look(d, 0, 0);
	int n = SIDE - 2 * MARGIN + 100;
	for (int i = 31; i < 91; i++) moving[i] = 1; /* two whole groups */
	uint8_t *got = xcalloc((size_t)n * (size_t)n, 4);
	for (int part = 0; part < DRAG_PICS; part++) {
		DragPic p;
		if (!drag_pic_build(d, moving, part, rect_xywh(MARGIN - 50, MARGIN - 50, n, n), 0, &p, NULL)) { fail("a picture is missing", part, 0); continue; }
		for (size_t i = 0; i < (size_t)n * (size_t)n * 4; i++) got[i] = (uint8_t)imin(255, p.px[i] + (got[i] * (255 - p.px[i | 3]) + 127) / 255);
		drag_pic_free(&p);
	}
	int bad = differ(want, got, 4);
	if (bad) fail("picture", bad, 0);
	xfree(moving); xfree(want); xfree(got);
	doc_free(d);
	printf("picture: done\n");
}

static void limit(void) {
	const int64_t G = 1LL << 30, budget = 7 * G;
	const uint64_t total = 16ULL << 30;
	int64_t a = spill_follow(budget, budget, 6 * G, 200ULL << 20, total);
	if (a >= 6 * G || a < G) fail("no room: the limit stays", (int)(a >> 20), 0);
	if (spill_follow(budget, budget, 6 * G, 5ULL << 30, total) != budget) fail("room: the limit moved", 0, 0);
	if (spill_follow(2 * G, budget, G, 0, total) != G) fail("below its floor", 0, 0);
	int steps = 0;
	for (int64_t x = a; x < budget && steps < 1000; steps++) x = spill_follow(x, budget, x, 4ULL << 30, total);
	if (steps < 2 || steps > 100) fail("comes back at the wrong pace", steps, 0);
	if (spill_follow(64 << 20, 64 << 20, G, 0, total) != 64 << 20) fail("a small limit is the user's own", 0, 0);
}

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	par_init();
	trace_init();
	io_init();
	if (!spill_configure(L"obj", 4LL << 30)) { printf("FAIL no scratch file\n"); return 1; }
	Services sv = { 0 };
	session_init(&g_s, sv);
	limit();
	picture();
	moves("roomy", 4LL << 30);
	moves("little memory", 24LL << 20);
	printf(g_fail ? "test_move_many: %d FAILED\n" : "test_move_many: ok\n", g_fail);
	return g_fail != 0;
}
