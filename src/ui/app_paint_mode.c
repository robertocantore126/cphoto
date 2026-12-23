/* The Paint mode (app_paint_mode.h). It only chooses among tools the engine has: the pixel pen is the Pencil Tool, the
 * others are TOOL_MEDIA, and the eraser is the Eraser. */
#define PC_MEM_TAG MEM_UI
#include "app_paint_mode.h"
#include "engine_media.h"
#include "gui_dialog.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

enum { PM_PIXEL, PM_PENCIL, PM_SHADE, PM_WATER, PM_WASH, PM_SUGI_LINE, PM_SUGI_COLOR, PM_ERASER, PM_COUNT, RECENT = 8 };
static const int MEDIA_OF[PM_COUNT] = { -1, MEDIA_PENCIL, MEDIA_SHADE, MEDIA_WATER, MEDIA_WASH, MEDIA_SUGI_LINE, MEDIA_SUGI_COLOR, -1 };

static struct {
	bool on, met;          /* met: it was on before, so the brushes keep what was set */
	int brush, line;       /* line: the brush before the eraser */
	Tool before;           /* the tool to go back to */
	bool eraser_was_hard;
	float recent[RECENT][3];
	int nrecent;
} g_pm;

bool app_paint_mode_on(void) { return g_pm.on; }

static bool is_brush(Tool t) { return t == TOOL_PENCIL || t == TOOL_MEDIA || t == TOOL_ERASER; }
static const char *label_of(int i) { return i == PM_PIXEL ? "Pixel" : i == PM_ERASER ? "Eraser" : media_brush(MEDIA_OF[i])->name; }
static bool here(int i) { return MEDIA_OF[i] < 0 || media_ready(MEDIA_OF[i]); }

void app_paint_mode_pick(App *a, int i) {
	Session *s = &a->s;
	if (i < 0 || i >= PM_COUNT || !here(i)) return;
	if (i != PM_ERASER) g_pm.line = i;
	g_pm.brush = i;
	s->eraser.aliased = i == PM_ERASER && g_pm.line == PM_PIXEL ? true : g_pm.eraser_was_hard; /* half-erased pixels would open its shapes */
	if (MEDIA_OF[i] >= 0) s->media = MEDIA_OF[i];
	session_set_tool(s, i == PM_PIXEL ? TOOL_PENCIL : i == PM_ERASER ? TOOL_ERASER : TOOL_MEDIA);
	a->dirty_chrome = true;
}

void app_paint_mode_toggle(App *a) {
	Session *s = &a->s;
	if (g_pm.on && is_brush(s->tool)) {
		g_pm.on = false;
		s->eraser.aliased = g_pm.eraser_was_hard;
		session_set_tool(s, g_pm.before);
		a->dirty_chrome = true;
		return;
	}
	if (!g_pm.on) {
		g_pm.before = s->tool == TOOL_MEDIA ? TOOL_BRUSH : s->tool;
		g_pm.eraser_was_hard = s->eraser.aliased;
		if (!g_pm.met) s->pencil.size = 1;
		g_pm.on = g_pm.met = true;
	}
	app_paint_mode_pick(a, g_pm.brush);
}

void app_paint_mode_button(App *a, Rect bar) {
	Ui *u = &a->ui;
	int w = text_width(FONT_BODY, "Paint Mode") + S(u, 38), h = S(u, 22);
	Rect r = rect_xywh(bar.x1 - w - S(u, 8), (bar.y0 + bar.y1 - h) / 2, w, h);
	bool hov = ui_hover(u, r);
	fill_rrect(&u->fb, r, u->t.radius_sm, g_pm.on ? u->t.accent : hov ? u->t.hover : u->t.field);
	stroke_rrect(&u->fb, r, u->t.radius_sm, 1.0f, g_pm.on ? u->t.accent : u->t.field_border);
	Color c = g_pm.on ? rgb(255, 255, 255) : u->t.text;
	ui_icon(u, "brush", r.x0 + S(u, 14), (r.y0 + r.y1) / 2, S(u, 14), c);
	draw_text(&u->fb, rect_make(r.x0 + S(u, 26), r.y0, r.x1 - S(u, 6), r.y1), "Paint Mode", FONT_BODY, c, ALIGN_CENTER);
	ui_tip(u, hov, uid("pm.btn", 0), r, g_pm.on && !is_brush(a->s.tool) ? "Back to the brush" : g_pm.on ? "Leave the Paint mode" : "Pencils and watercolors, right-click to color shapes");
	if (ui_clicked(u, uid("pm.btn", 0), r)) app_paint_mode_toggle(a);
}

/* ---- colors ---- */

static void note_color(const float *c) {
	int i = 0;
	while (i < g_pm.nrecent && memcmp(g_pm.recent[i], c, sizeof g_pm.recent[0])) i++;
	if (i == g_pm.nrecent) { if (g_pm.nrecent < RECENT) g_pm.nrecent++; else i--; }
	memmove(g_pm.recent + 1, g_pm.recent, (size_t)i * sizeof g_pm.recent[0]);
	memcpy(g_pm.recent[0], c, sizeof g_pm.recent[0]);
}

static int colors(App *a, Rect bar, int x) {
	Ui *u = &a->ui;
	Session *s = &a->s;
	int h = S(u, 22), q = S(u, 18);
	Rect now = rect_xywh(x, (bar.y0 + bar.y1 - h) / 2, S(u, 34), h);
	fill_rrect(&u->fb, now, u->t.radius_sm, color_f(s->fg));
	stroke_rrect(&u->fb, now, u->t.radius_sm, 1.0f, u->t.field_border);
	ui_tip(u, ui_hover(u, now), uid("pm.fg", 0), now, "Color");
	if (ui_clicked(u, uid("pm.fg", 0), now)) app_open_color_dialog(a, 0);
	x = now.x1 + S(u, 6);
	for (int i = 0; i < g_pm.nrecent; i++) {
		Rect r = rect_xywh(x, (bar.y0 + bar.y1 - q) / 2, q, q);
		fill_rrect(&u->fb, r, u->t.radius_sm, color_f(g_pm.recent[i]));
		stroke_rrect(&u->fb, r, u->t.radius_sm, 1.0f, ui_hover(u, r) ? u->t.accent : u->t.field_border);
		if (ui_clicked(u, uid("pm.recent", i), r)) memcpy(s->fg, g_pm.recent[i], sizeof g_pm.recent[0]);
		x += q + S(u, 3);
	}
	return x + S(u, 6);
}

/* ---- the bar ---- */

static int split(Ui *u, Rect bar, int x) { ui_separator_v(u, x, bar.y0 + S(u, 8), bar.y1 - S(u, 8)); return x + S(u, 9); }

bool app_paint_mode_bar(App *a, Rect bar) {
	Ui *u = &a->ui;
	Session *s = &a->s;
	if (!g_pm.on || !is_brush(s->tool)) return false;
	int x = bar.x0 + S(u, 8), h = S(u, 24);
	for (int i = 0; i < PM_COUNT; i++) {
		if (!here(i)) continue;
		Rect r = rect_xywh(x, (bar.y0 + bar.y1 - h) / 2, text_width(FONT_BODY, label_of(i)) + S(u, 16), h);
		if (ui_text_button(u, uid("pm.brush", i), r, label_of(i), g_pm.brush == i, true)) app_paint_mode_pick(a, i);
		ui_tip(u, ui_hover(u, r), uid("pm.brush", i), r,
			i == PM_PIXEL ? "Pixel pen: right-click a closed shape to fill it" : i == PM_ERASER ? "Eraser" : media_brush(MEDIA_OF[i])->tip);
		x = r.x1 + S(u, 4);
	}
	x = split(u, bar, x + S(u, 4));
	BrushSettings *b = session_brush(s);
	x = gui_label_at(a, x, bar, "Size:");
	ui_number(u, uid("pm.size", g_pm.brush), gui_field_at(a, &x, bar, S(u, 62)), &b->size, 1, 500, 0.5f, "px", b->size < 10 && !b->aliased ? 1 : 0);
	if (g_pm.brush != PM_PIXEL) {
		float v = b->opacity * 100;
		x = gui_label_at(a, x, bar, "Strength:");
		if (ui_number(u, uid("pm.str", g_pm.brush), gui_field_at(a, &x, bar, S(u, 54)), &v, 1, 100, 0.5f, "%", 0)) b->opacity = v / 100;
		ui_checkbox(u, uid("pm.prs", g_pm.brush), rect_xywh(x, bar.y0, S(u, 78), rect_h(bar)), "Pressure", &b->pressure_size);
		x += S(u, 84);
	}
	x = colors(a, bar, split(u, bar, x));
	if (s->doc && s->doc->has_selection) {
		x = split(u, bar, x);
		if (ui_text_button(u, uid("pm.fill", 0), gui_field_at(a, &x, bar, S(u, 74)), "Fill Shape", false, true)) { note_color(s->fg); app_command(a, "edit.fillForeground"); }
		if (ui_text_button(u, uid("pm.desel", 0), gui_field_at(a, &x, bar, S(u, 70)), "Deselect", false, true)) app_command(a, "select.deselect");
	} else {
		draw_text(&u->fb, rect_make(x, bar.y0, bar.x1 - S(u, 8), bar.y1),
			g_pm.line == PM_PIXEL ? "Right-click a closed shape to fill it" : "Right-click a closed shape to select it", FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
	}
	return true;
}

/* ---- the canvas ---- */

static bool selected_at(const Session *s, int x, int y) {
	float v = 0;
	if (s->doc->has_selection) surface_read_mask_region(&s->doc->selection, rect_xywh(x, y, 1, 1), &v);
	return v > 0.5f;
}

bool app_paint_mode_press(App *a, int sx, int sy, int button, int mods) {
	Session *s = &a->s;
	if (!g_pm.on || !s->doc || !is_brush(s->tool) || (mods & (KMOD_CTRL | KMOD_ALT))) return false;
	if (button == 0 && s->tool != TOOL_ERASER) note_color(s->fg);
	if (button != 2) return false;
	a->gesture = GESTURE_NONE;
	double x, y;
	app_scr_to_doc(a, sx + 0.5, sy + 0.5, &x, &y);
	a->dirty_chrome = true;
	if (g_pm.line == PM_PIXEL) {
		if (session_area_fill(s, x, y, false)) note_color(s->fg);
	} else if (!(mods & KMOD_SHIFT) && selected_at(s, (int)floor(x), (int)floor(y))) app_command(a, "select.deselect");
	else session_area_select(s, x, y, mods & KMOD_SHIFT ? SEL_ADD : SEL_NEW);
	return true;
}

bool app_paint_mode_key(App *a, int vk, int mods) {
	if (!g_pm.on || (mods & (KMOD_CTRL | KMOD_ALT | KMOD_SHIFT))) return false;
	if (vk == 'B') app_paint_mode_pick(a, g_pm.line);
	else if (vk == 'E') app_paint_mode_pick(a, PM_ERASER);
	else return false;
	return true;
}
