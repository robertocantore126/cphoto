/* Gate: the pen, the points and the gradient line of a shape, driven by presses as the window sends them (app_vec.c,
 * app_pen.c, app_gradient.c). Pictures while dragging: test_canvas_frames_vector.c. */
#define PC_MEM_TAG MEM_MISC
#include "engine_vec.h"
#include "ops_vector.h"
#include "trace/trace.h"
#include "app_vec.c"
#define hold pen_hold
#include "app_pen.c"
#undef hold
#include "app_gradient.c"

void app_scr_to_doc(const App *a, double sx, double sy, double *dx, double *dy) { (void)a; *dx = sx - 0.5; *dy = sy - 0.5; } /* presses count from a pixel's middle */
void app_doc_to_scr(const App *a, double dx, double dy, double *sx, double *sy) { (void)a; *sx = dx; *sy = dy; }
bool app_vec_paint_bar(App *a, Rect bar, int *x) { (void)a; (void)bar; (void)x; return false; }
int gui_label_at(App *a, int x, Rect bar, const char *s) { (void)a; (void)bar; (void)s; return x; }
Rect gui_field_at(App *a, int *x, Rect bar, int w) { (void)a; (void)x; (void)w; return bar; }
void fill_rect(Fb *fb, Rect r, Color c) { (void)fb; (void)r; (void)c; }
void fill_circle(Fb *fb, float cx, float cy, float r, Color c) { (void)fb; (void)cx; (void)cy; (void)r; (void)c; }
void stroke_rrect(Fb *fb, Rect r, float radius, float width, Color c) { (void)fb; (void)r; (void)radius; (void)width; (void)c; }
void draw_line(Fb *fb, float x0, float y0, float x1, float y1, float width, Color c) { (void)fb; (void)x0; (void)y0; (void)x1; (void)y1; (void)width; (void)c; }
void draw_text(Fb *fb, Rect r, const char *utf8, FontId f, Color c, int align) { (void)fb; (void)r; (void)utf8; (void)f; (void)c; (void)align; }
uint32_t uid(const char *s, int i) { (void)s; return (uint32_t)i; }
bool ui_hover(Ui *u, Rect r) { (void)u; (void)r; return false; }
bool ui_clicked(Ui *u, uint32_t id, Rect r) { (void)u; (void)id; (void)r; return false; }
bool ui_text_button(Ui *u, uint32_t id, Rect r, const char *t, bool primary, bool enabled) { (void)u; (void)id; (void)r; (void)t; (void)primary; (void)enabled; return false; }
bool ui_icon_button(Ui *u, uint32_t id, Rect r, const char *icon, bool selected, bool enabled) { (void)u; (void)id; (void)r; (void)icon; (void)selected; (void)enabled; return false; }
int ui_number(Ui *u, uint32_t id, Rect r, float *v, float lo, float hi, float per_px, const char *suffix, int decimals) { (void)u; (void)id; (void)r; (void)v; (void)lo; (void)hi; (void)per_px; (void)suffix; (void)decimals; return 0; }
bool ui_dropdown(Ui *u, uint32_t id, Rect r, const char **items, int n, int *sel, const bool *sep_before) { (void)u; (void)id; (void)r; (void)items; (void)n; (void)sel; (void)sep_before; return false; }

static App A;
static int g_fail;
static bool check(bool ok, const char *what) { if (!ok) { printf("FAIL: %s\n", what); g_fail++; } return ok; }
static Layer *layer(void) { return doc_active_mut(A.s.doc); }
static int count(void) { return layer()->kind == LAYER_SHAPE ? shape_count(layer()->shape) : 0; }
static const ShapeData *item(int i) { return shape_item(layer()->shape, i); }

/* As app_image.c hands them out: shapes (which ask the gradient line first), then the pen. */
static void press(int x, int y, int mods) {
	bool shapes = vec_is_tool(A.s.tool) || vec_is_point_tool(A.s.tool) || A.s.tool == TOOL_GRADIENT;
	if (shapes && (app_gradient_press(&A, x, y, 0, mods) || app_vec_press(&A, x, y, x, y, mods))) return;
	app_pen_press(&A, x, y, 0, mods);
}
static void move(int x, int y, int mods) { if (!app_vec_motion(&A, x, y, mods) && !app_pen_motion(&A, x, y, mods)) app_gradient_motion(&A, x, y, mods); }
static void release(int x, int y) { if (!app_vec_release(&A) && !app_pen_release(&A, x, y, 0)) app_gradient_release(&A, x, y, 0); }
static void click(int x, int y, int mods) { press(x, y, mods); release(x, y); }
static void drag(int x0, int y0, int x1, int y1, int mods) {
	press(x0, y0, mods);
	for (int k = 1; k <= 8; k++) move(x0 + (x1 - x0) * k / 8, y0 + (y1 - y0) * k / 8, mods);
	release(x1, y1);
}
static float alpha(int x, int y) { float p[4]; surface_read_rgba_region(&layer()->pixels, rect_xywh(x, y, 1, 1), p); return p[3]; }

static void pen(void) {
	session_set_tool(&A.s, TOOL_PEN);
	int h0 = A.s.hist_pos;
	click(100, 100, 0); click(300, 100, 0); click(300, 300, 0);
	check(count() == 1 && item(0)->kind == SHAPE_CUSTOM && alpha(250, 150) > 0.9f, "three clicks of the pen: a shape is there already");
	drag(100, 300, 60, 250, 0);
	click(100, 100, 0);
	check(count() == 1 && item(0)->custom_path->subs[0].closed && item(0)->custom_path->subs[0].n == 4 && item(0)->custom_path->subs[0].pts[3].has_out, "closed: four points, the dragged one round");
	check(A.s.doc->npaths == 0, "the pen leaves no path behind");
	check(A.s.hist_pos == h0 + 5, "each point is one step in History");
	history_undo(&A.s);
	check(A.s.doc->npaths == 1 && count() == 1, "undone: the path is open again");
	click(150, 200, 0);
	check(count() == 1 && item(0)->custom_path->subs[0].n == 5, "and goes on in the same shape");
	click(100, 100, 0);
	click(400, 100, 0); click(500, 100, 0); click(450, 200, 0);
	check(count() == 2, "the next path is another shape of the layer");
	app_pen_key(&A, VK_RETURN, 0);
	check(A.s.doc->npaths == 0 && count() == 2, "Enter ends it as it is");
}

static void freehand(void) {
	session_set_tool(&A.s, TOOL_PEN_FREEFORM);
	int n = count(), h0 = A.s.hist_pos;
	press(560, 200, 0);
	for (int k = 1; k <= 90; k++) move((int)(500 + cos(k * 6.2831853 / 90) * 60), (int)(200 + sin(k * 6.2831853 / 90) * 60), 0);
	release(560, 200);
	check(count() == n + 1 && item(n)->custom_path->subs[0].closed && item(n)->custom_path->subs[0].n <= 12, "a circle by hand: closed, few points");
	drag(100, 400, 500, 440, 0);
	check(count() == n + 2 && !item(n + 1)->custom_path->subs[0].closed && !item(n + 1)->fill_kind && item(n + 1)->stroke_kind, "a line by hand is a line");
	check(A.s.hist_pos == h0 + 2, "one step each");
}

static void points(void) {
	ShapeData sd = *app_vec_style(&A);
	sd.kind = SHAPE_RECT; sd.x = 100; sd.y = 100; sd.w = 200; sd.h = 100;
	app_vec_pick(&A, vec_add(&A.s, &sd, true, "Rectangle"));
	session_set_tool(&A.s, TOOL_PEN_ADD);
	click(200, 100, 0);
	check(item(0)->kind == SHAPE_CUSTOM && item(0)->custom_path->subs[0].n == 5, "a point is added to the outline");
	session_set_tool(&A.s, TOOL_DIRECT_SEL);
	drag(200, 100, 200, 40, 0);
	check(alpha(200, 70) > 0.9f && fabsf(item(0)->y - 40) < 1, "and dragged: a roof");
	click(200, 40, KMOD_ALT);
	check(item(0)->custom_path->subs[0].pts[1].has_out, "Alt makes it round");
	app_vec_key(&A, VK_DELETE, 0);
	check(item(0)->custom_path->subs[0].n == 4 && alpha(200, 70) < 0.1f, "Delete takes the point away");
	session_set_tool(&A.s, TOOL_PATH_SEL);
	app_vec_key(&A, VK_RIGHT, KMOD_SHIFT);
	check(fabsf(item(0)->x - 110) < 0.1f, "Shift and an arrow: ten pixels");
	int nl = A.s.doc->nlayers;
	press(200, 150, 0); move(260, 190, 0);
	app_vec_key(&A, VK_ESCAPE, 0);
	check(fabsf(item(0)->x - 110) < 0.1f && g_vec.hold == VH_NONE, "Escape in a drag puts it back");
	app_vec_key(&A, VK_DELETE, 0);
	check(A.s.doc->nlayers == nl - 1, "Delete takes the last shape and its layer");
}

static void repeat(void) {
	ShapeData sd = *app_vec_style(&A);
	sd.kind = SHAPE_ELLIPSE; sd.x = 300; sd.y = 60; sd.w = 40; sd.h = 120;
	int below = A.s.doc->active, h0;
	app_vec_pick(&A, vec_add(&A.s, &sd, true, "Petal"));
	int petals = A.s.doc->active;
	h0 = A.s.hist_pos;
	session_set_tool(&A.s, TOOL_PATH_SEL);
	g_vec.rep.n = 6;
	app_vec_repeat(&A, 0);
	check(count() == 6 && A.s.hist_pos == h0, "repeat shows six, not in History yet");
	app_vec_repeat(&A, 3);
	check(count() == 1 && !g_vec.repeat, "Cancel: one again");
	app_vec_repeat(&A, 0);
	drag(320, 220, 330, 240, 0);
	check(g_vec.repeat && fabsf(g_vec.rep.y - 240) < 1, "a drag places the middle");
	layer_select(&A.s, below);
	app_vec_repeat_sync(&A);
	check(!g_vec.repeat && A.s.hist_pos == h0 + 1, "another layer ends it");
	layer_select(&A.s, petals);
	check(count() == 6, "and the six stay");
	history_undo(&A.s);
	check(count() == 1, "one undo takes them away");
}

static bool carried(void) { return fabsf(item(0)->fill_grad.x0 - 180) < 2 && fabsf(item(0)->x - 130) < 1; }

static void gradient(void) {
	ShapeData sd = *app_vec_style(&A);
	sd.kind = SHAPE_ELLIPSE; sd.x = 100; sd.y = 100; sd.w = 300; sd.h = 200; sd.fill_kind = 1;
	app_vec_pick(&A, vec_add(&A.s, &sd, true, "Ellipse"));
	session_set_tool(&A.s, TOOL_GRADIENT);
	int h0 = A.s.hist_pos;
	drag(150, 200, 350, 220, 0);
	const FxGradient *g = &item(0)->fill_grad;
	check(item(0)->fill_kind == 2 && g->has_vec && fabsf(g->x0 - 150) < 2 && fabsf(g->x1 - 350) < 2, "a drag over a shape gives it a gradient there");
	drag(350, 220, 380, 280, 0);
	g = &item(0)->fill_grad;
	check(fabsf(g->x0 - 150) < 2 && fabsf(g->x1 - 380) < 2 && fabsf(g->y1 - 280) < 2, "its end is a handle");
	check(A.s.hist_pos == h0 + 2, "one step each");
	session_set_tool(&A.s, TOOL_PATH_SEL);
	drag(250, 180, 280, 200, 0);
	check(carried(), "the gradient moves with the shape");
	layer_shape_mut(layer())->fill_grad.x0 -= 30; /* left where it was */
	check(!carried(), "self-check: a gradient left behind is not seen");
	session_set_document(&A.s, doc_new(200, 200, MODE_RGB, SAMPLE_U8, NULL, "b"), "b");
	app_vec_forget();
	check(app_vec_layer(&A) < 0 && !app_vec_shown(&A), "another document: nothing is selected");
}

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	trace_init();
	session_init(&A.s, (Services){ 0 });
	A.zoom = 1; A.ui.sc = 1;
	session_set_document(&A.s, doc_new(640, 480, MODE_RGB, SAMPLE_U8, (float[4]){ 1, 1, 1, 1 }, "tools"), "tools");
	pen();
	freehand();
	points();
	repeat();
	gradient();
	printf(g_fail ? "%d FAILED\n" : "all good\n", g_fail);
	return g_fail != 0;
}
