/* Marquee and Lasso options: the selection-operation buttons and Anti-alias are live; Feather,
 * Style, Refine Edge and Select and Mask are PhotoCraft's shell of options, dead for now. */
#define PC_MEM_TAG MEM_UI
#include "app_vec.h"

void gui_opts_select(App *a, Rect bar) {
	Ui *u = &a->ui;
	Session *s = &a->s;
	int x = gui_bar_icon(a, bar, tool_icon(s->tool));
	int bh = S(u, 28);
	const char *ops[4] = { "square", "plus", "minus", "path-op-intersect" };
	for (int i = 0; i < 4; i++) {
		Rect r = rect_xywh(x, (bar.y0 + bar.y1 - bh) / 2, bh, bh);
		if (ui_icon_button(u, uid("opt.selop", i), r, ops[i], s->sel_op == (SelOp)i, true)) s->sel_op = (SelOp)i;
		x += bh + S(u, 2);
	}
	x += S(u, 10);
	ui_separator_v(u, x - S(u, 6), bar.y0 + S(u, 8), bar.y1 - S(u, 8));
	x += S(u, 6);
	x = gui_label_at(a, x, bar, "Feather:");
	ui_disabled_push(u, true);
	float feather = 0;
	ui_number(u, uid("opt.feather", 0), gui_field_at(a, &x, bar, gui_field_w(a, "100", "px")), &feather, 0, 1000, 0.5f, "px", 0);
	ui_disabled_pop(u);
	ui_checkbox(u, uid("opt.aa", 0), rect_xywh(x, bar.y0, S(u, 90), rect_h(bar)), "Anti-alias", &s->sel_aa);
	x += S(u, 100);
	bool ellipse = s->tool == TOOL_ELLIPSE_MARQUEE || s->tool == TOOL_RECT_MARQUEE;
	if (ellipse) {
		ui_disabled_push(u, true);
		x = gui_label_at(a, x, bar, "Style:");
		static const char *styles[] = { "Normal", "Fixed Ratio", "Fixed Size" };
		int st = 0;
		ui_dropdown(u, uid("opt.style", 0), gui_field_at(a, &x, bar, S(u, 130)), styles, 3, &st, NULL);
		ui_disabled_pop(u);
	} else if (s->tool == TOOL_MAG_LASSO) {
		x = gui_label_at(a, x, bar, "Width:");
		ui_number(u, uid("opt.magw", 0), gui_field_at(a, &x, bar, gui_field_w(a, "60", "px")), &s->mag_width, 2, 48, 1.0f, "px", 0);
		x = gui_label_at(a, x, bar, "Contrast:");
		ui_number(u, uid("opt.magc", 0), gui_field_at(a, &x, bar, gui_field_w(a, "100", "%")), &s->mag_contrast, 1, 100, 1.0f, "%", 0);
		x = gui_label_at(a, x, bar, "Frequency:");
		ui_number(u, uid("opt.magf", 0), gui_field_at(a, &x, bar, gui_field_w(a, "100", "")), &s->mag_frequency, 1, 100, 2.0f, "", 0);
	} else {
		ui_disabled_push(u, true);
		static const char *modes[] = { "New", "Add", "Subtract", "Intersect" };
		x = gui_label_at(a, x, bar, "Mode:");
		int md = 0;
		ui_dropdown(u, uid("opt.lassomode", 0), gui_field_at(a, &x, bar, S(u, 110)), modes, 4, &md, NULL);
		ui_disabled_pop(u);
	}
	if (ui_text_button(u, uid("opt.mask", 0), rect_xywh(x, (bar.y0 + bar.y1 - S(u, 26)) / 2, S(u, 140), S(u, 26)), "Select and Mask...", false, s->doc && s->doc->has_selection))
		app_command(a, "select.selectAndMask");
	x += S(u, 152);
	if (s->tool == TOOL_QUICK_SELECT) {
		x = gui_label_at(a, x, bar, "Size:");
		ui_number(u, uid("opt.qsize", 0), gui_field_at(a, &x, bar, gui_field_w(a, "100", "px")), &s->quick_size, 1, 500, 1.0f, "px", 0);
		ui_checkbox(u, uid("opt.qall", 0), rect_xywh(x, bar.y0, S(u, 132), rect_h(bar)), "Sample All Layers", &s->quick_sample_all);
		x += S(u, 138);
	}
	if (s->tool == TOOL_OBJECT_SELECT) {
		ui_checkbox(u, uid("opt.aiall", 0), rect_xywh(x, bar.y0, S(u, 132), rect_h(bar)), "Sample All Layers", &s->ai_sample_all);
		x += S(u, 138);
	}
	if (ui_text_button(u, uid("opt.sub", 0), rect_xywh(x, (bar.y0 + bar.y1 - S(u, 26)) / 2, S(u, 114), S(u, 26)), "Select Subject", false, s->doc != NULL))
		app_command(a, "select.subject");
	x += S(u, 122);
	if (s->doc && s->doc->has_selection) {
		if (ui_text_button(u, uid("opt.vec", 0), rect_xywh(x, (bar.y0 + bar.y1 - S(u, 26)) / 2, S(u, 118), S(u, 26)), "To Vector Shape", false, true))
			app_shape_from_selection(a);
		x += S(u, 124);
		x = gui_label_at(a, x, bar, "Smooth:");
		ui_number(u, uid("opt.vsm", 0), gui_field_at(a, &x, bar, S(u, 52)), &g_vec.smooth, 0.4f, 30, 0.05f, "px", 1);
		if (ui_text_button(u, uid("opt.desel", 0), rect_xywh(x, (bar.y0 + bar.y1 - S(u, 26)) / 2, S(u, 84), S(u, 26)), "Deselect", false, true))
			app_command(a, "select.deselect");
	}
}
