/* Every frame the canvas shows during Free Transform (canvas_frames.h), with the app's own files for it: the drag of the
 * handles, the preview on the card, the pictures for many layers, the commit in the background, cancel and undo. */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "ops.h"
#include "plat.h"
static PlatGpu *G;
static PlatGpu *test_present_gpu(void) { if (!G) G = plat_gpu_create(); return G; }
#define plat_present_gpu test_present_gpu
#include "app_drag_view.c"
#include "app_transform.c"
#include "app_tf_premask.c"
#include "app_tf_flat.c"
#define g g_tf_preview /* the drag pictures have a "g" too */
#include "app_tf_preview.c"
#undef g
#include "canvas_frames.h"

/* The window's part: nothing of it is seen here. */
void app_scr_to_doc(const App *a, double sx, double sy, double *dx, double *dy) { *dx = app_to_doc_x(a, sx); *dy = app_to_doc_y(a, sy); }
void app_doc_to_scr(const App *a, double dx, double dy, double *sx, double *sy) { *sx = app_to_scr_x(a, dx); *sy = app_to_scr_y(a, dy); }
void app_render_canvas(App *a) { (void)a; }
void app_draw_overlays(App *a) { (void)a; }
bool app_later_any(void) { return false; }
void app_job_begin(App *a, const char *label) { (void)a; (void)label; }
void app_job_update(App *a, float progress) { (void)a; (void)progress; }
void app_job_end(App *a) { (void)a; }
void fb_set_clip(Fb *fb, Rect r) { (void)fb; (void)r; }
void fb_reset_clip(Fb *fb) { (void)fb; }
void fill_rect(Fb *fb, Rect r, Color c) { (void)fb; (void)r; (void)c; }
void stroke_rrect(Fb *fb, Rect r, float radius, float width, Color c) { (void)fb; (void)r; (void)radius; (void)width; (void)c; }
void draw_line(Fb *fb, float x0, float y0, float x1, float y1, float width, Color c) { (void)fb; (void)x0; (void)y0; (void)x1; (void)y1; (void)width; (void)c; }
void stroke_circle(Fb *fb, float cx, float cy, float r, float width, Color c) { (void)fb; (void)cx; (void)cy; (void)r; (void)width; (void)c; }
void draw_text(Fb *fb, Rect r, const char *utf8, FontId f, Color c, int align) { (void)fb; (void)r; (void)utf8; (void)f; (void)c; (void)align; }
uint32_t uid(const char *s, int i) { (void)s; return (uint32_t)i; }
bool ui_icon_button(Ui *u, uint32_t id, Rect r, const char *icon, bool selected, bool enabled) { (void)u; (void)id; (void)r; (void)icon; (void)selected; (void)enabled; return false; }
int ui_number(Ui *u, uint32_t id, Rect r, float *v, float lo, float hi, float per_px, const char *suffix, int decimals) { (void)u; (void)id; (void)r; (void)v; (void)lo; (void)hi; (void)per_px; (void)suffix; (void)decimals; return 0; }
bool ui_dropdown(Ui *u, uint32_t id, Rect r, const char **items, int n, int *sel, const bool *sep_before) { (void)u; (void)id; (void)r; (void)items; (void)n; (void)sel; (void)sep_before; return false; }

static bool tick(void) { app_transform_poll(&A); return app_transform_busy(&A); }
static void sync(void) { app_transform_sync(&A); }
static bool refused(void) { return compose_gpu_tf_failed() && tf_preview_to_cpu(&A); }

/* The pointer, in document pixels: from (x, y), by (dx, dy) more at each step. */
enum { CORNER = -1 }; /* the lower right corner of the box */
static double g_box_x, g_box_y;
static struct { TransformMode mode; double x, y, dx, dy; bool many; } g_hand;
static int at_x(int k) { return (int)lround(((g_hand.x == CORNER ? g_box_x : g_hand.x) + g_hand.dx * k) * A.zoom); }
static int at_y(int k) { return (int)lround(((g_hand.y == CORNER ? g_box_y : g_hand.y) + g_hand.dy * k) * A.zoom); }
static void drag_step(int k) {
	if (!k) {
		if (g_hand.many) for (int i = L + 1; i < L + 70; i++) layer_select_toggle(&S, i);
		if (!app_transform_start(&A, g_hand.mode)) { printf("FAIL: Free Transform does not start: %s\n", S.status); g_fail++; }
		A.ui.down = true;
		g_box_x = g_tf.rect[2]; g_box_y = g_tf.rect[3];
		app_transform_press(&A, at_x(0), at_y(0), 0, 0);
	}
	app_transform_motion(&A, at_x(k + 1), at_y(k + 1), 0);
}
static void drag_end(void) { A.ui.down = false; app_transform_release(&A, at_x(STEPS), at_y(STEPS), 0); }
static void drag_cancel(void) { A.ui.down = false; app_transform_cancel(&A); }
static void undo(void) { app_transform_wait(&A); history_undo(&S); layer_select(&S, L); }
static void nothing(void) { layer_select(&S, L); }

static void hand(TransformMode m, double x, double y, double dx, double dy, bool many) { g_hand.mode = m; g_hand.x = x; g_hand.y = y; g_hand.dx = dx; g_hand.dy = dy; g_hand.many = many; }
static void move_step(int k) { hand(TF_FREE, 330, 250, 23, 14, false); drag_step(k); }
static void scale_step(int k) { hand(TF_FREE, 650, 520, 26, 17, false); drag_step(k); }
static void rotate_step(int k) { hand(TF_FREE, 860, 340, -14, 45, false); drag_step(k); }
static void distort_step(int k) { hand(TF_DISTORT, 650, 160, 25, -9, false); drag_step(k); }
static void many_move_step(int k) { hand(TF_FREE, 330, 250, 23, 14, true); drag_step(k); }
static void many_scale_step(int k) { hand(TF_FREE, CORNER, CORNER, -60, -50, true); drag_step(k); }

int main(int argc, char **argv) {
	if (!frames_start()) return 0;
	g_tick = tick; g_sync = sync; g_refused = refused;
	session_set_tool(&S, TOOL_MOVE);
	static const Action actions[] = {
		{ "transform: move", move_step, drag_end, undo, .soft = true, .late = STEPS / 2 },
		{ "transform: scale", scale_step, drag_end, undo, .soft = true, .late = STEPS / 2 },
		{ "transform: rotate", rotate_step, drag_end, undo, .soft = true, .late = STEPS / 2 },
		{ "transform: distort", distort_step, drag_end, undo, .soft = true, .late = STEPS / 2, .seen = 2 },
		{ "transform: scale, cancel", scale_step, drag_cancel, nothing, .soft = true, .cancel = true, .late = STEPS / 2 },
		{ "transform: move 70 layers", many_move_step, drag_end, undo, .soft = true, .late = STEPS },
		{ "transform: scale 70 layers", many_scale_step, drag_end, undo, .soft = true, .late = STEPS },
	};
	static const double zooms[] = { 0.4, 1.0 };
	int only = argc > 1 ? atoi(argv[1]) : -1;
	for (int look = 1; look >= 0; look--) {
		document(look, 8);
		for (int z = 0; z < 2; z++) for (int i = 0; i < 7; i++) if (only < 0 || only == i) run(&actions[i], look ? "Photo Look" : "plain", zooms[z]);
	}
	self_check(&actions[0]);
	return frames_end();
}
