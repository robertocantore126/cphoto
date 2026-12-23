/* The options bar: shared field helpers, the Move / Eyedropper / Hand / Zoom bars, and the choice of
 * the bar that belongs to the current tool. Each family lives in gui_opts_*.c. */
#define PC_MEM_TAG MEM_UI
#include "app_paint_mode.h"
#include <stdio.h>
#include <string.h>

static const char *BLEND_ITEMS[BLEND_COUNT];
static bool BLEND_SEP[BLEND_COUNT];
static bool g_blend_ready;

void gui_opts_init(void) {
	for (int m = 0; m < BLEND_COUNT; m++) {
		BLEND_ITEMS[m] = blend_name((BlendMode)m);
		BLEND_SEP[m] = blend_group_start((BlendMode)m) || m == BLEND_DARKEN;
	}
	g_blend_ready = true;
}

void gui_opts_overlay(App *a) {
	gui_opts_paint_overlay(a);
	gui_opts_grad_overlay(a);
}

/* The options-bar popovers (brush presets, gradient picker) hang below the bar over the canvas
 * but are not ui popups: they are listed in app_state.c's overlay table. */
bool gui_opts_popover_open(App *a) { return gui_opts_paint_popover_open(a) || gui_opts_grad_popover_open(a); }

bool gui_opts_popover_at(App *a, int x, int y) {
	return gui_opts_paint_popover_at(a, x, y) || gui_opts_grad_popover_at(a, x, y);
}

bool gui_opts_takes_press(App *a) { return gui_opts_popover_at(a, a->ui.mx, a->ui.my); }

int gui_label_at(App *a, int x, Rect bar, const char *label) {
	Ui *u = &a->ui;
	int w = text_width(FONT_BODY, label);
	draw_text(&u->fb, rect_make(x, bar.y0, x + w + 2, bar.y1), label, FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	return x + w + S(u, 6);
}

/* Option-bar control sizes, measured on the reference at 100 % and a 13 px font
 * (obj/ux-audit/raw/pp_live_bar.png): its numeric boxes are 43 px wide whatever the value
 * (Opacity 350..392, Flow 456..498, Smooth 581..623) and its blend-mode dropdown 109 px
 * (174..282). Photopea measures its boxes from the rendered value, so do we: a numeric field is
 * exactly as wide as its widest sample plus draw_field's own paddings (6 px each side, 6 px
 * before the unit), never a hand-picked constant that clips "100 %" or leaves dead space. */
int gui_field_w(App *a, const char *sample, const char *unit) {
	Ui *u = &a->ui;
	int w = S(u, 6) + text_width(FONT_BODY, sample) + S(u, 6);
	if (unit) w += S(u, 6) + text_width(FONT_SMALL, unit);
	return w + S(u, 6);
}

Rect gui_field_at(App *a, int *x, Rect bar, int w) {
	Ui *u = &a->ui;
	/* the reference's option-bar controls are 26 px tall inside its 32 px bar (measured on
	 * pp_workspace_wide.png: the control box runs y 34..59); its neighbours sit tighter than
	 * our old 12 px, so the gap is 8 */
	int h = S(u, 26);
	Rect r = rect_xywh(*x, (bar.y0 + bar.y1 - h) / 2, w, h);
	*x += w + S(u, 8);
	return r;
}

int gui_bar_x(App *a, Rect bar) { return bar.x0 + S(&a->ui, 10); }

int gui_bar_icon(App *a, Rect bar, const char *icon) {
	Ui *u = &a->ui;
	int bh = S(u, 28), x = gui_bar_x(a, bar);
	Rect ir = rect_xywh(x, (bar.y0 + bar.y1 - bh) / 2, bh, bh);
	ui_icon(u, icon, (ir.x0 + ir.x1) / 2, (ir.y0 + ir.y1) / 2, S(u, 18), u->t.icon);
	x = ir.x1 + S(u, 6);
	ui_separator_v(u, x, bar.y0 + S(u, 8), bar.y1 - S(u, 8));
	return x + S(u, 12);
}

bool gui_blend_dropdown(App *a, uint32_t id, Rect r, BlendMode *mode) {
	if (!g_blend_ready) gui_opts_init();
	if (*mode == BLEND_PASS_THROUGH) return gui_blend_dropdown_group(a, id, r, mode);
	int sel = (int)*mode - BLEND_NORMAL;
	if (ui_dropdown(&a->ui, id, r, BLEND_ITEMS + BLEND_NORMAL, BLEND_COUNT - BLEND_NORMAL, &sel, BLEND_SEP + BLEND_NORMAL)) {
		*mode = (BlendMode)(sel + BLEND_NORMAL);
		return true;
	}
	return false;
}

bool gui_blend_dropdown_group(App *a, uint32_t id, Rect r, BlendMode *mode) {
	if (!g_blend_ready) gui_opts_init();
	int sel = iclamp((int)*mode, 0, BLEND_COUNT - 1);
	if (ui_dropdown(&a->ui, id, r, BLEND_ITEMS, BLEND_COUNT, &sel, BLEND_SEP)) {
		*mode = (BlendMode)sel;
		return true;
	}
	return false;
}

/* A tool cphoto has no engine for: its bar is drawn complete, grey, and touches nothing. */
static void dead_bar(App *a, Rect bar, const char *icon, const char *const *labels, const char *const *values, int n, bool checkbox_tail) {
	Ui *u = &a->ui;
	int x = gui_bar_icon(a, bar, icon);
	ui_disabled_push(u, true);
	for (int i = 0; i < n; i++) {
		x = gui_label_at(a, x, bar, labels[i]);
		Rect f = gui_field_at(a, &x, bar, S(u, 120));
		fill_rrect(&u->fb, f, u->t.radius_sm, u->t.field);
		stroke_rrect(&u->fb, f, u->t.radius_sm, 1, u->t.field_border);
		draw_text(&u->fb, rect_make(f.x0 + S(u, 6), f.y0, f.x1 - S(u, 6), f.y1), values[i], FONT_BODY, u->t.text_faint, ALIGN_LEFT);
	}
	if (checkbox_tail) {
		bool dummy = false;
		ui_checkbox(u, uid("opt.dead", n), rect_xywh(x, bar.y0, S(u, 150), rect_h(bar)), "Sample All Layers", &dummy);
	}
	ui_disabled_pop(u);
}

static const char *const CROP_LABELS[] = { "Ratio:", "Width:", "Height:", "Resolution:" };
static const char *const CROP_VALUES[] = { "Unconstrained", "--", "--", "300 px/in" };
static const char *const TYPE_LABELS[] = { "Font:", "Style:", "Size:" };
static const char *const TYPE_VALUES[] = { "Inter", "Regular", "24 pt" };
static const char *const SHAPE_LABELS[] = { "Fill:", "Stroke:" };
static const char *const SHAPE_VALUES[] = { "None", "1 px" };
static const char *const PEN_LABELS[] = { "Path:", "Width:" };
static const char *const PEN_VALUES[] = { "Shape", "1 px" };
static const char *const HEAL_LABELS[] = { "Size:", "Hardness:" };
static const char *const HEAL_VALUES[] = { "30 px", "50%" };
static const char *const STAMP_LABELS[] = { "Source:" };
static const char *const STAMP_VALUES[] = { "Aligned" };

/* The bar of the tool the toolbox is previewing: it belongs to no engine tool and does nothing. */
static void preview_bar(App *a, Rect bar, int idx) {
	const char *icon = "crop";
	const char *const *labels = CROP_LABELS, *const *values = CROP_VALUES;
	int n = 4;
	bool tail = false;
	if (idx >= 22 && idx <= 26) { icon = "bandage"; labels = HEAL_LABELS; values = HEAL_VALUES; n = 2; }
	else if (idx >= 28 && idx <= 31) { icon = "brush"; labels = HEAL_LABELS; values = HEAL_VALUES; n = 2; }
	else if (idx == 32 || idx == 33) { icon = "stamp"; labels = STAMP_LABELS; values = STAMP_VALUES; n = 1; }
	else if (idx == 47 || idx == 48 || idx == 49 || idx == 50 || idx == 51 || idx == 52) {
		icon = "pen-tool"; labels = PEN_LABELS; values = PEN_VALUES; n = 2;
	}
	else if (idx >= 53 && idx <= 56) { icon = "type"; labels = TYPE_LABELS; values = TYPE_VALUES; n = 3; }
	else if (idx >= 57 && idx <= 63) { icon = "rectangle-horizontal"; labels = SHAPE_LABELS; values = SHAPE_VALUES; n = 2; tail = true; }
	else if (idx == 68) { icon = "compass"; labels = HEAL_LABELS; values = HEAL_VALUES; n = 2; }
	dead_bar(a, bar, icon, labels, values, n, tail);
}

static void move_bar(App *a, Rect bar) {
	Ui *u = &a->ui;
	Session *s = &a->s;
	int x = gui_bar_icon(a, bar, "move");
	ui_checkbox(u, uid("opt.auto", 0), rect_xywh(x, bar.y0, S(u, 102), rect_h(bar)), "Auto-Select", &s->move_auto_select);
	x += S(u, 106);
	{
		static const char *as_modes[] = { "Layer", "Group" };
		int asm_idx = s->move_auto_select_group ? 1 : 0;
		if (ui_dropdown(u, uid("opt.automode", 0), gui_field_at(a, &x, bar, S(u, 76)), as_modes, 2, &asm_idx, NULL))
			s->move_auto_select_group = (asm_idx == 1);
	}
	ui_checkbox(u, uid("opt.transform", 0), rect_xywh(x, bar.y0, S(u, 156), rect_h(bar)), "Show Transform Controls", &a->move_show_transform);
	x += S(u, 162);
	ui_separator_v(u, x, bar.y0 + S(u, 8), bar.y1 - S(u, 8));
	x += S(u, 8);
	ui_disabled_push(u, true);
	for (int i = 0; i < 4; i++) {
		Rect r = rect_xywh(x, (bar.y0 + bar.y1 - S(u, 28)) / 2, S(u, 28), S(u, 28));
		ui_icon_button(u, uid("opt.align", i), r, i == 0 ? "align-left" : i == 1 ? "align-center" : i == 2 ? "align-right" : "align-justify", false, true);
		x += S(u, 30);
	}
	Rect d1 = rect_xywh(x, (bar.y0 + bar.y1 - S(u, 28)) / 2, S(u, 28), S(u, 28));
	ui_icon_button(u, uid("opt.dist", 0), d1, "align-edge-left", false, true);
	ui_disabled_pop(u);
	draw_text(&u->fb, rect_make(x + S(u, 44), bar.y0, bar.x1, bar.y1),
		"Ctrl-click picks the layer under the pointer; Shift constrains; Alt-drag selects the layers fully inside.", FONT_SMALL, u->t.text_faint, ALIGN_LEFT);
}

static void eyedropper_bar(App *a, Rect bar) {
	Ui *u = &a->ui;
	static const char *samples[] = { "Current Layer", "All Layers" };
	static const char *sizes[] = { "Point Sample", "3 by 3 Average", "5 by 5 Average", "11 by 11 Average", "51 by 51 Average", "101 by 101 Average" };
	int x = gui_bar_icon(a, bar, "pipette");
	int v = a->s.sample_all ? 1 : 0;
	ui_disabled_push(u, true);
	x = gui_label_at(a, x, bar, "Sample Size:");
	int sz = 0;
	ui_dropdown(u, uid("opt.sampsize", 0), gui_field_at(a, &x, bar, S(u, 150)), sizes, 6, &sz, NULL);
	ui_disabled_pop(u);
	x = gui_label_at(a, x, bar, "Sample:");
	if (ui_dropdown(u, uid("opt.sample", 0), gui_field_at(a, &x, bar, S(u, 130)), samples, 2, &v, NULL)) a->s.sample_all = v == 1;
	ui_disabled_push(u, true);
	bool dummy = false;
	ui_checkbox(u, uid("opt.showsam", 0), rect_xywh(x, bar.y0, S(u, 150), rect_h(bar)), "Show Sampling Ring", &dummy);
	ui_disabled_pop(u);
}

static void hand_zoom_bar(App *a, Rect bar, const char *icon) {
	Ui *u = &a->ui;
	int x = gui_bar_icon(a, bar, icon);
	int bw = S(u, 96), h = S(u, 26);
	if (ui_text_button(u, uid("opt.100", 0), rect_xywh(x, (bar.y0 + bar.y1 - h) / 2, bw, h), "100%", false, a->s.doc != NULL))
		app_command(a, "view.actual");
	x += bw + S(u, 8);
	if (ui_text_button(u, uid("opt.fit", 0), rect_xywh(x, (bar.y0 + bar.y1 - h) / 2, bw, h), "Fit Screen", false, a->s.doc != NULL))
		app_command(a, "view.fit");
	x += bw + S(u, 10);
	bool nav = true;
	bool dummy = false, fill = false;
	ui_disabled_push(u, !nav);
	ui_checkbox(u, uid("opt.scrubby", 0), rect_xywh(x, bar.y0, S(u, 120), rect_h(bar)), "Scrubby Zoom", nav ? &a->scrubby_zoom : &dummy);
	ui_disabled_pop(u);
	x += S(u, 130);
	ui_disabled_push(u, true);
	ui_checkbox(u, uid("opt.resize", 0), rect_xywh(x, bar.y0, S(u, 200), rect_h(bar)), "Resize Windows to Fit", &fill);
	ui_disabled_pop(u);
}

static void rotate_view_bar(App *a, Rect bar) {
	Ui *u = &a->ui;
	int x = gui_bar_icon(a, bar, "compass");
	int bw = S(u, 96), h = S(u, 26);
	float deg = (float)(a->view_angle * (180.0 / 3.14159265358979323846));
	x = gui_label_at(a, x, bar, "Angle:");
	if (ui_number(u, uid("opt.rotdeg", 0), gui_field_at(a, &x, bar, S(u, 64)), &deg, -180.0f, 180.0f, 1.0f, "%.1f", 0))
		a->view_angle = deg * (3.14159265358979323846 / 180.0);
	if (ui_text_button(u, uid("opt.rotreset", 0), rect_xywh(x, (bar.y0 + bar.y1 - h) / 2, bw, h), "Reset View", false, a->s.doc != NULL && a->view_angle != 0.0))
		a->view_angle = 0.0;
	x += bw + S(u, 8);
	if (ui_text_button(u, uid("opt.100", 0), rect_xywh(x, (bar.y0 + bar.y1 - h) / 2, bw, h), "100%", false, a->s.doc != NULL))
		app_command(a, "view.actual");
	x += bw + S(u, 8);
	if (ui_text_button(u, uid("opt.fit", 0), rect_xywh(x, (bar.y0 + bar.y1 - h) / 2, bw, h), "Fit Screen", false, a->s.doc != NULL))
		app_command(a, "view.fit");
}

static void wand_bar(App *a, Rect bar) {
	Ui *u = &a->ui;
	Session *s = &a->s;
	int x = gui_bar_icon(a, bar, tool_icon(TOOL_WAND));
	const char *ops[4] = { "square", "plus", "minus", "path-op-intersect" };
	int bh = S(u, 28);
	for (int i = 0; i < 4; i++) {
		Rect r = rect_xywh(x, (bar.y0 + bar.y1 - bh) / 2, bh, bh);
		if (ui_icon_button(u, uid("opt.wselop", i), r, ops[i], s->sel_op == (SelOp)i, true)) s->sel_op = (SelOp)i;
		x += bh + S(u, 2);
	}
	x += S(u, 10);
	x = gui_label_at(a, x, bar, "Tolerance:");
	ui_number(u, uid("opt.wtol", 0), gui_field_at(a, &x, bar, S(u, 52)), &s->wand.tolerance, 0, 255, 1.0f, NULL, 0);
	ui_checkbox(u, uid("opt.waa", 0), rect_xywh(x, bar.y0, S(u, 90), rect_h(bar)), "Anti-alias", &s->wand.anti_aliased);
	x += S(u, 96);
	ui_checkbox(u, uid("opt.wcont", 0), rect_xywh(x, bar.y0, S(u, 100), rect_h(bar)), "Contiguous", &s->wand.contiguous);
	x += S(u, 106);
	ui_checkbox(u, uid("opt.wall", 0), rect_xywh(x, bar.y0, S(u, 130), rect_h(bar)), "Sample All Layers", &s->wand.all_layers);
}

void gui_options_bar(App *a, Rect bar) {
	Ui *u = &a->ui;
	Session *s = &a->s;
	fill_rect(&u->fb, bar, u->t.chrome);
	fill_rect(&u->fb, rect_make(bar.x0, bar.y1 - imax(1, S(u, 1)), bar.x1, bar.y1), u->t.separator);
	if (a->preview_tool >= 0) { preview_bar(a, bar, a->preview_tool); return; }
	if (app_transform_active(a)) {
		int x = gui_bar_icon(a, bar, "move");
		if (app_extra_options_bar(a, bar, x)) return;
	}
	if (app_paint_mode_bar(a, bar)) return;
	switch (s->tool) {
	case TOOL_BRUSH: case TOOL_PENCIL: case TOOL_ERASER:
	case TOOL_FEATHER_ERASER: case TOOL_BLEND_ERASER:
		gui_opts_paint(a, bar);
		break;
	case TOOL_SPOT_HEALING: case TOOL_REMOVE: case TOOL_HEALING: case TOOL_CLONE_STAMP:
	case TOOL_BLUR: case TOOL_SHARPEN: case TOOL_SMUDGE:
	case TOOL_DODGE: case TOOL_BURN: case TOOL_SPONGE:
		gui_opts_retouch(a, bar);
		break;
	case TOOL_RECT_MARQUEE: case TOOL_ELLIPSE_MARQUEE: case TOOL_LASSO: case TOOL_POLY_LASSO: case TOOL_MAG_LASSO:
	case TOOL_OBJECT_SELECT: case TOOL_QUICK_SELECT:
		gui_opts_select(a, bar);
		break;
	case TOOL_WAND:
		wand_bar(a, bar);
		break;
	case TOOL_CROP: {
		int x = gui_bar_icon(a, bar, tool_icon(TOOL_CROP));
		if (!app_extra_options_bar(a, bar, x)) preview_bar(a, bar, 4);
		break;
	}
	case TOOL_PERSPECTIVE_CROP: {
		int x = gui_bar_icon(a, bar, tool_icon(TOOL_PERSPECTIVE_CROP));
		if (!app_extra_options_bar(a, bar, x)) preview_bar(a, bar, 4);
		break;
	}
	case TOOL_GRADIENT:
		gui_opts_gradient(a, bar);
		break;
	case TOOL_BUCKET:
		gui_opts_bucket(a, bar);
		break;
	case TOOL_MOVE:
		move_bar(a, bar);
		break;
	case TOOL_EYEDROPPER:
		eyedropper_bar(a, bar);
		break;
	case TOOL_HAND:
		hand_zoom_bar(a, bar, "hand");
		break;
	case TOOL_ROTATE_VIEW:
		rotate_view_bar(a, bar);
		break;
	case TOOL_ZOOM:
		hand_zoom_bar(a, bar, "zoom-in");
		break;
	default:
		if (s->tool >= TOOL_TYPE && s->tool <= TOOL_DIRECT_SEL) {
			int x = gui_bar_icon(a, bar, tool_icon(s->tool));
			if (app_extra_options_bar(a, bar, x)) break;
		}
		preview_bar(a, bar, 4);
		break;
	}
}
