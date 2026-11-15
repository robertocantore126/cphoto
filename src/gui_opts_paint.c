/* Brush, Pencil, Eraser: the options PhotoCraft's tools/brushes bar shows, in its order. The ones
 * cphoto's engine has no setting for (smoothing, angle, the pressure toggles) are dead and grey. */
#define PC_MEM_TAG MEM_UI
#include "app.h"

void gui_opts_paint(App *a, Rect bar) {
	Ui *u = &a->ui;
	Session *s = &a->s;
	int x = gui_bar_icon(a, bar, tool_icon(s->tool));
	BrushSettings *b = session_brush(s);
	if (!b) return;
	x = gui_label_at(a, x, bar, "Size:");
	int res = ui_number(u, uid("opt.size", s->tool), gui_field_at(a, &x, bar, S(u, 64)), &b->size, 1, 5000, 0.5f, "px", 0);
	(void)res;
	if (s->tool != TOOL_PENCIL) {
		float h = b->hardness * 100;
		x = gui_label_at(a, x, bar, "Hardness:");
		if (ui_number(u, uid("opt.hard", s->tool), gui_field_at(a, &x, bar, S(u, 58)), &h, 0, 100, 0.5f, "%", 0)) b->hardness = h / 100;
	}
	ui_separator_v(u, x - S(u, 4), bar.y0 + S(u, 8), bar.y1 - S(u, 8));
	x += S(u, 8);
	if (s->tool != TOOL_ERASER) {
		x = gui_label_at(a, x, bar, "Mode:");
		Rect mr = gui_field_at(a, &x, bar, S(u, 130));
		gui_blend_dropdown(a, uid("opt.mode", s->tool), mr, &b->mode);
	}
	float op = b->opacity * 100;
	x = gui_label_at(a, x, bar, "Opacity:");
	if (ui_number(u, uid("opt.op", s->tool), gui_field_at(a, &x, bar, S(u, 58)), &op, 1, 100, 0.5f, "%", 0)) b->opacity = op / 100;
	Rect pr = rect_xywh(x - S(u, 8), (bar.y0 + bar.y1 - S(u, 28)) / 2, S(u, 28), S(u, 28));
	if (ui_icon_button(u, uid("opt.po", s->tool), pr, "gauge", b->pressure_opacity, true)) b->pressure_opacity = !b->pressure_opacity;
	x = pr.x1 + S(u, 10);
	if (s->tool != TOOL_PENCIL) {
		float fl = b->flow * 100;
		x = gui_label_at(a, x, bar, "Flow:");
		if (ui_number(u, uid("opt.flow", s->tool), gui_field_at(a, &x, bar, S(u, 58)), &fl, 1, 100, 0.5f, "%", 0)) b->flow = fl / 100;
	}
	Rect ps = rect_xywh(x - S(u, 8), (bar.y0 + bar.y1 - S(u, 28)) / 2, S(u, 28), S(u, 28));
	if (ui_icon_button(u, uid("opt.ps", s->tool), ps, "circle-dot", b->pressure_size, true)) b->pressure_size = !b->pressure_size;
	x = ps.x1 + S(u, 10);
	if (s->tool == TOOL_BRUSH || s->tool == TOOL_ERASER) {
		float sp = b->spacing * 100;
		x = gui_label_at(a, x, bar, "Spacing:");
		if (ui_number(u, uid("opt.sp", s->tool), gui_field_at(a, &x, bar, S(u, 58)), &sp, 1, 1000, 0.5f, "%", 0)) b->spacing = sp / 100;
	}
	float smooth = b->smoothing * 100.0f;
	x = gui_label_at(a, x, bar, "Smoothing:");
	if (ui_number(u, uid("opt.smooth", s->tool), gui_field_at(a, &x, bar, S(u, 58)), &smooth, 0, 100, 0.5f, "%", 0))
		b->smoothing = smooth / 100.0f;
	x = gui_label_at(a, x, bar, "Angle:");
	ui_number(u, uid("opt.angle", s->tool), gui_field_at(a, &x, bar, S(u, 58)), &b->angle, -180, 180, 0.5f, "\xC2\xB0", 0);
}
