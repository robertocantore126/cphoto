/* Every frame the canvas shows during a brush stroke, and while the view is moved and zoomed (canvas_frames.h), also right
 * after an edit, when the other zoom levels still hold the picture before it. */
#define PC_MEM_TAG MEM_MISC
#include "engine_media.h"
#include "plat.h"
static PlatGpu *G;
static PlatGpu *test_present_gpu(void) { if (!G) G = plat_gpu_create(); return G; }
#define plat_present_gpu test_present_gpu
#include "app_drag_view.c"
#include "canvas_frames.h"

static struct { Tool tool; float size, hardness, opacity; } g_brush;
static double g_x, g_y;
static void place(int k) { /* the eraser goes over the layer in rows, the brush along the way */
	bool er = g_brush.tool == TOOL_ERASER;
	int row = k / 4, col = row & 1 ? 3 - k % 4 : k % 4;
	g_x = er ? 275 + col * 110 : 250 + k * 62;
	g_y = er ? 210 + row * 125 : 420 + 210 * (k & 1 ? 1 : -1);
}
static void paint_step(int k) {
	place(k);
	if (!k) {
		session_set_tool(&S, g_brush.tool);
		S.brush.size = g_brush.size; S.brush.hardness = g_brush.hardness; S.brush.opacity = g_brush.opacity;
		S.fg[0] = 0.05f; S.fg[1] = 0.95f; S.fg[2] = 0.2f; S.fg[3] = 1;
		A.ui.down = true;
		tool_down(&S, g_x, g_y, 1, 0);
	} else tool_move(&S, g_x, g_y, 1, 0);
}
static void paint_end(void) { A.ui.down = false; tool_up(&S, g_x, g_y, 0); }
static void undo(void) { history_undo(&S); layer_select(&S, L); }
static void brush_step(int k) { g_brush.tool = TOOL_BRUSH; g_brush.size = 90; g_brush.hardness = 1; g_brush.opacity = 1; paint_step(k); }
static void soft_step(int k) { g_brush.tool = TOOL_BRUSH; g_brush.size = 420; g_brush.hardness = 0; g_brush.opacity = 0.7f; paint_step(k); }
static void eraser_step(int k) { g_brush.tool = TOOL_ERASER; g_brush.size = 120; g_brush.hardness = 0.5f; g_brush.opacity = 1; paint_step(k); }

static void media_step(int m, float size, int k) {
	S.media = m; S.media_brush[m].size = size; S.media_brush[m].opacity = 1;
	g_brush.tool = TOOL_MEDIA; paint_step(k);
}
static void pencil_step(int k) { media_step(MEDIA_PENCIL, 24, k); }
static void water_step(int k) { media_step(MEDIA_WATER, 200, k); }

static void nothing(void) { }
static double g_z0; /* the zoom the action starts from */
static void pan_step(int k) { if (!k) g_z0 = A.zoom; view(g_z0, (k + 1) * 41 / g_z0, (k + 1) * 23 / g_z0); }
static void view_back(void) { view(g_z0, 0, 0); }
static void zoom_at(int k, double by) { /* about the middle of the window, as the wheel does */
	double z = g_z0 * pow(by, k + 1), cx = VW / g_z0 / 2, cy = VH / g_z0 / 2;
	view(z, cx - VW / z / 2, cy - VH / z / 2);
}
static void wheel(void) { compose_gpu_note_zoom(); }
static void zoom_in_step(int k) { if (!k) g_z0 = A.zoom; wheel(); zoom_at(k, 1.13); }
static void zoom_out_step(int k) { if (!k) g_z0 = A.zoom; wheel(); zoom_at(k, 1 / 1.13); }
static void zoom_edit_step(int k) { /* the other zoom levels hold the picture from before each edit */
	if (!k) g_z0 = A.zoom;
	if (k & 1) layer_set_visible(&S, L, (k & 2) != 0);
	else { wheel(); zoom_at(k & 2 ? -1 : 4, 1 / 1.13); }
}
static void zoom_edit_back(void) { layer_set_visible(&S, L, true); view_back(); }

int main(void) {
	if (!frames_start()) return 0;
	plat_image_init();
	media_set_folder(L"assets");
	static const Action actions[] = {
		{ "hard brush", brush_step, paint_end, undo, .late = STEPS / 2, .seen = 3 },
		{ "large soft brush", soft_step, paint_end, undo, .late = STEPS / 2 },
		{ "eraser", eraser_step, paint_end, undo, .late = STEPS / 2, .seen = 1 },
		{ "pencil", pencil_step, paint_end, undo, .late = STEPS / 2, .seen = 1 },
		{ "watercolor", water_step, paint_end, undo, .late = STEPS / 2, .seen = 1 },
		{ "pan", pan_step, nothing, view_back, .late = STEPS / 2 },
		{ "zoom in", zoom_in_step, nothing, view_back, .soft = true, .late = STEPS / 2 },
		{ "zoom out", zoom_out_step, nothing, view_back, .soft = true, .late = STEPS / 2 },
		{ "zoom and edit", zoom_edit_step, nothing, zoom_edit_back, .soft = true, .late = STEPS / 2 },
	};
	static const double zooms[] = { 0.4, 1.0 };
	for (int look = 1; look >= 0; look--) {
		document(look, 4);
		for (int z = 0; z < 2; z++) for (int i = 0; i < 9; i++) run(&actions[i], look ? "Photo Look" : "plain", zooms[z]);
	}
	self_check(&actions[0]);
	return frames_end();
}
