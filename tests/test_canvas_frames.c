/* Every frame the canvas shows while layers are moved, faded, hidden and shown (canvas_frames.h). The app's own order of
 * calls (app_canvas.c), with its drag pictures (app_drag_view.c). */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "plat.h"
/* the drag pictures ask the window for its card: here they get this test's */
static PlatGpu *G;
static PlatGpu *test_present_gpu(void) { if (!G) G = plat_gpu_create(); return G; }
#define plat_present_gpu test_present_gpu
#include "app_drag_view.c"
#include "canvas_frames.h"

static void move_step(int k) {
	if (!k) { S.tool = TOOL_MOVE; A.ui.down = true; tool_down(&S, 400, 300, 1, 0); app_drag_view_pressed(&A); }
	tool_move(&S, 400 + k * 23 + 7, 300 + k * 13 + 3, 1, 0);
}
static void move_end(void) {
	uint64_t serial = S.edit_serial;
	A.ui.down = false;
	tool_up(&S, 400 + (STEPS - 1) * 23 + 7, 300 + (STEPS - 1) * 13 + 3, 0);
	app_drag_view_released(&A, serial);
}
static void undo(void) { history_undo(&S); layer_select(&S, L); }
static void many_step(int k) {
	if (!k) for (int i = L + 1; i < L + 70; i++) layer_select_toggle(&S, i);
	move_step(k);
}
static void opacity_step(int k) { A.ui.down = true; layer_set_opacity(&S, L, k & 1 ? 0.85f : 0.3f, false); }
static void opacity_end(void) { A.ui.down = false; layer_set_opacity(&S, L, 0.85f, true); }
static void opacity_back(void) { layer_set_opacity(&S, L, 1.0f, true); }
static void show_step(int k) { layer_set_visible(&S, L, k & 1); }
static void nothing(void) { }
static void show_back(void) { layer_set_visible(&S, L, true); }

int main(void) {
	if (!frames_start()) return 0;
	static const Action actions[] = {
		{ "move a layer", move_step, move_end, undo, .late = STEPS / 2 },
		{ "opacity", opacity_step, opacity_end, opacity_back, .late = STEPS / 2, .seen = 2 },
		{ "hide and show", show_step, nothing, show_back, .late = STEPS / 2 },
		{ "move 70 layers", many_step, move_end, undo, .late = STEPS },
	};
	static const double zooms[] = { 0.4, 1.0, 0.2 };
	for (int look = 1; look >= 0; look--) {
		document(look, 1);
		for (int z = 0; z < 3; z++) for (int i = 0; i < 4; i++) run(&actions[i], look ? "Photo Look" : "plain", zooms[z]);
	}
	self_check(&actions[0]);
	return frames_end();
}
