/* Every frame the canvas shows during an action, not only the last one: each is the whole picture of one state of the
 * document, never tiles of two states, never other colors; it follows the pointer; and undo gives the same picture
 * back. The app's own order of calls (app_canvas.c), with its drag pictures (app_drag_view.c). */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "compose.h"
#include "engine_fx_later.h"
#include "plat.h"
#include "raster_defer.h"
#include <stdio.h>
#include <stdlib.h>
#include <math.h>

static PlatGpu *G;
static PlatGpuViewParams V;
#include "app_drag_view.c"
PlatGpu *plat_present_gpu(void) { return G; }

enum { W = 2400, H = 1900, VW = 960, VH = 768, B = 32, STEPS = 12, LAYERS = 120, L = 40 };
static App A;
#define S A.s
static int g_fail;
static uint8_t *g_ref[STEPS + 1];
static float *g_px;
static uint32_t g_rnd = 77;
static float rf(void) { g_rnd ^= g_rnd << 13; g_rnd ^= g_rnd >> 17; g_rnd ^= g_rnd << 5; return (float)(g_rnd & 1023) / 1023.0f; }

static void noise(Surface *sf, Rect r, float a) {
	size_t n = (size_t)rect_w(r) * (size_t)rect_h(r);
	float *p = malloc(n * 16), tint[3] = { rf(), rf(), rf() };
	for (size_t i = 0; i < n; i++) { for (int c = 0; c < 3; c++) p[i * 4 + c] = 0.6f * tint[c] + 0.4f * rf(); p[i * 4 + 3] = a; }
	surface_write_rgba_region(sf, r, p);
	free(p);
}

static void document(bool look) {
	Document *d = doc_new(W, H, MODE_RGB, SAMPLE_U8, (float[4]){ 1, 1, 1, 1 }, "frames");
	noise(&doc_layer_mut(d, 0)->pixels, rect_make(0, 0, W, H), 1);
	for (int i = 0; i < LAYERS; i++) {
		Layer l;
		layer_init(&l, d, "layer");
		noise(&l.pixels, rect_xywh((int)(rf() * 1700), (int)(rf() * 1300), 420, 360), 0.8f);
		if (i % 5 == 0) l.blend = BLEND_MULTIPLY;
		doc_insert_layer(d, d->nlayers, &l);
	}
	session_set_document(&S, d, "Open");
	if (!look) return;
	layer_select(&S, d->nlayers - 1);
	layer_new_adjustment(&S, ADJ_PHOTO_LOOK);
	Adjust a = adjust_default(ADJ_PHOTO_LOOK);
	adj_look_init_defaults(&a);
	a.look_exposure = 0.8f; a.look_vig_amount = -50.0f;
	layer_adjust_set(&S, S.doc->active, &a, true);
}

static void zoom(double z) {
	V = (PlatGpuViewParams){ .dst_w = VW, .dst_h = VH, .doc_w = W, .doc_h = H, .inv_zoom = 1.0 / z, .bg_argb = 0xFF202020u, .checker_sz = 8 };
	S.cache.view_rect = rect_make(0, 0, (int)(VW / z) + 1, (int)(VH / z) + 1);
	S.cache.preview_level = z < 1.0 ? iclamp((int)floor(log2(1.0 / z)), 0, S.cache.levels - 1) : 0;
	S.cache.progressive = true;
}

static bool frame(void) { /* app_tick, try_gpu_resident_view */
	bool more = session_fx_later_poll(&S);
	if (more) app_drag_view_keep(&A);
	int how = app_drag_view_before(&A, &V);
	if (how == DRAG_VIEW_DRAWN) return true;
	if (how == DRAG_VIEW_WHOLE) compose_gpu_view_whole();
	compose_gpu_view_budget(how == DRAG_VIEW_HOLD ? 0.0 : S.dragging || app_drag_view_pending() ? 8.0 : 14.0);
	if (compose_gpu_view_frame(G, &S.cache, S.doc, &V)) app_drag_view_after(&A, &V);
	return more || compose_gpu_view_behind() || compose_gpu_view_pending(&S.cache) || session_fx_later_pending() || defer_fill_busy() || app_drag_view_busy();
}

static uint8_t *shot(void) {
	uint8_t *o = malloc(VW * VH * 3);
	if (!plat_gpu_read_view_rgba(G, VW, VH, g_px)) { printf("FAIL: the view cannot be read\n"); g_fail++; memset(o, 0, VW * VH * 3); return o; }
	for (int i = 0; i < VW * VH; i++) for (int c = 0; c < 3; c++) o[i * 3 + c] = (uint8_t)(fclamp(g_px[i * 4 + c], 0, 1) * 255.0f + 0.5f);
	return o;
}

static uint8_t *settled(void) {
	int calm = 0;
	for (int n = 0; n < 3000 && calm < 6; n++) { calm = frame() ? 0 : calm + 1; plat_sleep(1); }
	if (calm < 6) { printf("FAIL: the canvas does not come to rest\n"); g_fail++; }
	return shot();
}

static int differ(const uint8_t *a, const uint8_t *b) { /* squares of B x B */
	int n = 0;
	for (int by = 0; by < VH; by += B) for (int bx = 0; bx < VW; bx += B) {
		int m = 0;
		for (int y = by; y < by + B; y++) for (int x = bx * 3; x < (bx + B) * 3; x++) m += abs(a[y * VW * 3 + x] - b[y * VW * 3 + x]) > 6;
		n += m > B * B * 3 / 50;
	}
	return n;
}

typedef struct { const char *name; void (*step)(int k); void (*end)(void); void (*back)(void); } Action;

static void move_step(int k) {
	if (!k) { S.tool = TOOL_MOVE; A.ui.down = true; tool_down(&S, 1000, 900, 1, 0); app_drag_view_pressed(&A); }
	tool_move(&S, 1000 + k * 23 + 7, 900 + k * 13 + 3, 1, 0);
}
static void move_end(void) {
	uint64_t serial = S.edit_serial;
	A.ui.down = false;
	tool_up(&S, 1000 + (STEPS - 1) * 23 + 7, 900 + (STEPS - 1) * 13 + 3, 0);
	app_drag_view_released(&A, serial);
}
static void undo(void) { history_undo(&S); }
static void many_step(int k) {
	if (!k) for (int i = L + 1; i < L + 70; i++) layer_select_toggle(&S, i);
	move_step(k);
}
static void opacity_step(int k) { A.ui.down = true; layer_set_opacity(&S, L, 1.0f - (float)(k + 1) * 0.07f, false); }
static void opacity_end(void) { A.ui.down = false; layer_set_opacity(&S, L, 1.0f - STEPS * 0.07f, true); }
static void show_step(int k) { layer_set_visible(&S, L, k & 1); }
static void nothing(void) { }

/* late_ok: frames that may show an older state; the newest is one step behind at most half of the time. */
static void run(const Action *a, const char *doc, double z, int late_ok) {
	layer_select(&S, L);
	zoom(z);
	free(settled());
	g_ref[0] = settled();
	for (int k = 0; k < STEPS; k++) { a->step(k); g_ref[k + 1] = settled(); }
	a->end();
	free(settled());
	a->back();
	layer_select(&S, L);
	uint8_t *f = settled();
	int n = differ(f, g_ref[0]);
	if (n) { printf("FAIL: %s, %s, 1/%.1f: undone, %d squares are not as before\n", doc, a->name, 1 / z, n); g_fail++; }
	free(f);
	int wrong = 0, late = 0, worst = 0;
	for (int k = 0; k < STEPS; k++) {
		uint64_t t = plat_ticks();
		a->step(k);
		frame();
		f = shot();
		int at = -1, least = 1 << 30;
		for (int q = k + 1; q >= 0 && least; q--) { int m = differ(f, g_ref[q]); if (m < least) { least = m; at = q; } }
		free(f);
		wrong += least > 0;
		if (least > worst) worst = least;
		late += at < k + 1;
		double ms = (double)(plat_ticks() - t) * 1000.0 / (double)plat_tick_freq();
		if (ms < 16.0) plat_sleep((int)(16.0 - ms));
	}
	a->end();
	f = settled();
	if (differ(f, g_ref[STEPS])) { printf("FAIL: %s, %s, 1/%.1f: the last picture is not the one of the document\n", doc, a->name, 1 / z); g_fail++; }
	free(f);
	a->back();
	bool bad = wrong > 0 || late > late_ok;
	printf("%s: %s, %s, 1/%.1f: %d of %d frames show no state of the document (up to %d squares), %d late\n", bad ? "FAIL" : "ok", doc, a->name, 1 / z, wrong, STEPS, worst, late);
	g_fail += bad;
	for (int k = 0; k <= STEPS; k++) free(g_ref[k]);
}

static void opacity_back(void) { layer_set_opacity(&S, L, 1.0f, true); }
static void show_back(void) { layer_set_visible(&S, L, true); }

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	par_init();
	trace_init();
	g_px = malloc((size_t)VW * VH * 16);
	G = plat_gpu_create();
	if (!G) { printf("SKIP: no graphics card\n"); return 0; }
	compose_set_mip_gpu(G);
	session_init(&S, (Services){ 0 });
	S.sv.polls = true;
	A.gpu_canvas_active = true;
	static const Action move = { "move a layer", move_step, move_end, undo }, many = { "move 70 layers", many_step, move_end, undo },
		opacity = { "opacity", opacity_step, opacity_end, opacity_back }, show = { "hide and show", show_step, nothing, show_back };
	static const double zooms[] = { 0.4, 1.0, 0.2 };
	for (int look = 1; look >= 0; look--) {
		document(look);
		const char *doc = look ? "Photo Look" : "plain";
		for (int z = 0; z < 3; z++) {
			run(&move, doc, zooms[z], STEPS / 2);
			run(&opacity, doc, zooms[z], STEPS / 2);
			run(&show, doc, zooms[z], STEPS / 2);
			run(&many, doc, zooms[z], STEPS);
		}
	}
	printf(g_fail ? "%d FAILED\n" : "all good\n", g_fail);
	return g_fail != 0;
}
