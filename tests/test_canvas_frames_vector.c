/* Every frame the canvas shows while a shape of a Vector layer is drawn, moved, scaled, turned, given a gradient, changed
 * point by point or repeated (canvas_frames.h), with the app's own file for it (app_vec.c). */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "plat.h"
static PlatGpu *G;
static PlatGpu *test_present_gpu(void) { if (!G) G = plat_gpu_create(); return G; }
#define plat_present_gpu test_present_gpu
#include "app_drag_view.c"
#include "app_vec.c"
#include "canvas_frames.h"

/* The window's part: nothing of it is seen here. */
void app_scr_to_doc(const App *a, double sx, double sy, double *dx, double *dy) { *dx = app_to_doc_x(a, sx); *dy = app_to_doc_y(a, sy); }
void app_doc_to_scr(const App *a, double dx, double dy, double *sx, double *sy) { *sx = app_to_scr_x(a, dx); *sy = app_to_scr_y(a, dy); }

enum { FLOWER, STAR, RECT_, SHAPES };

static ShapeData shape(ShapeKind k, float x, float y, float w, float h, int sides) {
	ShapeData sd = { .refs = 1, .kind = k, .x = x, .y = y, .w = w, .h = h, .sides = sides, .inner_ratio = 0.5f, .fill_kind = 2, .stroke_kind = 1, .stroke_width = 6 };
	op_gradient_init_preset(&sd.fill_grad, 0, (float[4]){ 1, 0.1f, 0.6f, 1 }, (float[4]){ 0, 0.9f, 1, 1 });
	return sd;
}

/* In place of layer L: three shapes, where the harness puts its subject. */
static void vector_layer(void) {
	doc_remove_layer(S.doc, L);
	layer_select(&S, L - 1);
	const ShapeData v[SHAPES] = { shape(SHAPE_FLOWER, 240, 170, 220, 220, 6), shape(SHAPE_STAR, 430, 300, 200, 200, 5), shape(SHAPE_RECT, 480, 180, 150, 90, 4) };
	for (int i = 0; i < SHAPES; i++) vec_add(&S, &v[i], i == 0, "Shapes");
	cache_invalidate_all(&S.cache);
	if (S.doc->active != L || shape_count(S.doc->layers[L]->shape) != SHAPES) { printf("FAIL: the Vector layer is not where it should be\n"); g_fail++; }
}

/* The pointer, in document pixels: from (x, y), by (dx, dy) more at each step; the first step is as long as from. */
static struct { double x, y, dx, dy; int mods, from; } g_hand = { .from = 1 };
static void drag(int k, Tool t, int item, double x, double y, double dx, double dy, int mods) {
	if (!k) {
		session_set_tool(&S, t);
		app_vec_pick(&A, item);
		g_hand.x = x; g_hand.y = y; g_hand.dx = dx; g_hand.dy = dy; g_hand.mods = mods;
		if (!app_vec_press(&A, x, y, (int)lround(x * A.zoom), (int)lround(y * A.zoom), mods) || g_vec.hold == VH_NONE) { printf("FAIL: the press does nothing\n"); g_fail++; }
	}
	app_vec_motion(&A, g_hand.x + g_hand.dx * (k + g_hand.from), g_hand.y + g_hand.dy * (k + g_hand.from), g_hand.mods);
}
static void handle_drag(int k, int h, double dx, double dy) {
	double sx = 0, sy = 0;
	VecFrame f;
	VecPick p;
	vec_pick_only(&p, FLOWER);
	if (!k && vec_frame_of(S.doc->layers[L]->shape, &p, &f)) vec_handle_at(&A, &f, h, &sx, &sy);
	drag(k, TOOL_PATH_SEL, FLOWER, sx / A.zoom, sy / A.zoom, dx, dy, 0);
	if (!k && g_vec.hold != (h == VEC_TURN ? VH_TURN : VH_SCALE)) { printf("FAIL: handle %d is not held\n", h); g_fail++; }
}

static void draw_step(int k) { g_vec.new_layer = false; g_hand.from = 5; drag(k, TOOL_SHAPE_FLOWER, -1, 210, 140, 34, 30, 0); g_hand.from = 1; }
static void draw_new_step(int k) { g_vec.new_layer = true; g_hand.from = 5; drag(k, TOOL_SHAPE_STAR, -1, 210, 140, 34, 30, 0); g_hand.from = 1; }
static void move_step(int k) { drag(k, TOOL_PATH_SEL, FLOWER, 350, 280, 21, 13, 0); }
static void copy_step(int k) { drag(k, TOOL_PATH_SEL, FLOWER, 350, 280, 21, 13, KMOD_ALT); }
static void scale_step(int k) { handle_drag(k, 4, 24, 15); }
static void turn_step(int k) { handle_drag(k, VEC_TURN, 25, 10); }
static void grad_step(int k) { drag(k, TOOL_GRADIENT, FLOWER, 250, 190, 30, 20, 0); }
static void point_step(int k) { drag(k, TOOL_DIRECT_SEL, RECT_, 630, 270, 22, 16, 0); }
static void repeat_step(int k) {
	if (!k) { session_set_tool(&S, TOOL_PATH_SEL); app_vec_pick(&A, STAR); g_vec.rep = (VecRepeat){ .n = 5, .angle = 360, .scale = 0.9f }; app_vec_repeat(&A, 0); }
	drag(k, TOOL_PATH_SEL, STAR, 520, 480, 14, 9, 0);
}
static void many_step(int k) {
	if (!k) { drag(0, TOOL_PATH_SEL, FLOWER, 350, 280, 21, 13, 0); app_vec_release(&A); history_undo(&S); layer_select(&S, L); for (int i = 0; i < SHAPES; i++) g_vec.pick.on[i] = 1; app_vec_press(&A, 350, 280, (int)(350 * A.zoom), (int)(280 * A.zoom), 0); }
	app_vec_motion(&A, 350 + 21 * (k + 1), 280 + 13 * (k + 1), 0);
}

static void end(void) { app_vec_release(&A); }
static void repeat_end(void) { app_vec_release(&A); app_vec_repeat(&A, 2); }
static void escape(void) { app_vec_key(&A, VK_ESCAPE, 0); }
static void undo(void) { history_undo(&S); layer_select(&S, L); }
static void nothing(void) { layer_select(&S, L); }

int main(int argc, char **argv) {
	if (!frames_start()) return 0;
	A.ui.sc = 1.0f;
	static const Action actions[] = {
		{ "vector: draw a shape", draw_step, end, undo, .late = STEPS / 2 },
		{ "vector: draw on a new layer", draw_new_step, end, undo, .late = STEPS / 2 },
		{ "vector: move", move_step, end, undo, .late = STEPS / 2 },
		{ "vector: move a copy", copy_step, end, undo, .late = STEPS / 2 },
		{ "vector: move three", many_step, end, undo, .late = STEPS / 2 },
		{ "vector: scale", scale_step, end, undo, .late = STEPS / 2 },
		{ "vector: turn", turn_step, end, undo, .late = STEPS / 2 },
		{ "vector: gradient", grad_step, end, undo, .late = STEPS / 2, .seen = 2 },
		{ "vector: move a point", point_step, end, undo, .late = STEPS / 2, .seen = 3 },
		{ "vector: repeat", repeat_step, repeat_end, undo, .late = STEPS / 2 },
		{ "vector: scale, Escape", scale_step, escape, nothing, .cancel = true, .late = STEPS / 2 },
		{ "vector: draw on a new layer, Escape", draw_new_step, escape, nothing, .cancel = true, .late = STEPS / 2 },
	};
	static const double zooms[] = { 0.4, 1.0 };
	int only = argc > 1 ? atoi(argv[1]) : -1, n = (int)(sizeof actions / sizeof *actions); /* -2: each zoom with and without the look, two minutes */
	for (int look = 1; look >= 0; look--) {
		document(look, 8);
		vector_layer();
		for (int z = 0; z < 2; z++) for (int i = 0; i < n; i++) if (only == i || only == -2 || (only == -1 && z != look)) run(&actions[i], look ? "Photo Look" : "plain", zooms[z]);
	}
	self_check(&actions[2]);
	return frames_end();
}
