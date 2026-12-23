/* GTA-style radial pie wheel right-click menu for canvas and layer actions. */
#define PC_MEM_TAG MEM_UI
#include "app.h"
#include "trace/trace.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define RW_SECTORS 8

typedef enum { RW_NONE = 0, RW_CANVAS, RW_LAYER, RW_LAYER_COLOR } RadialKind;

typedef struct {
	const char *label;
	const char *full;
	const char *icon;
	const char *cmd;
	int tool;        /* >= 0 switches tool */
	Color swatch;    /* != 0 draws a color dot instead of icon */
	bool sub_colors; /* opens RW_LAYER_COLOR sub-wheel */
	bool enabled;
} WheelSlot;

static struct {
	RadialKind kind;
	int cx, cy;
	int px, py;      /* where the button went down: near a window edge the wheel sits elsewhere */
	int layer_idx;
	int hovered;
	bool opened_with_rdown;
	WheelSlot slots[RW_SECTORS];
} g_rw;

bool gui_radial_is_open(const App *a) { (void)a; return g_rw.kind != RW_NONE; }
void gui_radial_close(App *a) { g_rw.kind = RW_NONE; g_rw.hovered = -1; if (a) a->dirty_chrome = true; }

static void set_slot(int i, const char *label, const char *full, const char *icon, const char *cmd, int tool, bool en) {
	g_rw.slots[i] = (WheelSlot){ label, full ? full : label, icon, cmd, tool, 0, false, en };
}

static void clamp_center(App *a, int sx, int sy) {
	Ui *u = &a->ui;
	g_rw.px = u->mx; g_rw.py = u->my;
	int pad = S(u, 134);
	int w = u->fb.w > 0 ? u->fb.w : 1280, h = u->fb.h > 0 ? u->fb.h : 720;
	g_rw.cx = iclamp(sx, pad, imax(pad, w - pad));
	g_rw.cy = iclamp(sy, pad, imax(pad, h - pad - S(u, 28)));
}

static void fill_layer_color_slots(App *a) {
	(void)a;
	static const struct { const char *lbl, *cmd; Color c; } C[8] = {
		{ "None",   "layer.color.none",   0xFF5A5E66u },
		{ "Red",    "layer.color.red",    0xFFE5484Du },
		{ "Orange", "layer.color.orange", 0xFFF76B15u },
		{ "Yellow", "layer.color.yellow", 0xFFE5C100u },
		{ "Green",  "layer.color.green",  0xFF30A46Cu },
		{ "Blue",   "layer.color.blue",   0xFF0090FFu },
		{ "Violet", "layer.color.violet", 0xFF8E4EC6u },
		{ "Gray",   "layer.color.gray",   0xFF8D929Bu },
	};
	for (int i = 0; i < 8; i++) {
		g_rw.slots[i] = (WheelSlot){ C[i].lbl, C[i].lbl, NULL, C[i].cmd, -1, C[i].c, false, true };
	}
}

void gui_radial_open_canvas(App *a, int sx, int sy) {
	if (!a || !a->s.doc) return;
	ui_close_popup(&a->ui);
	g_rw.kind = RW_CANVAS;
	g_rw.layer_idx = -1;
	g_rw.hovered = -1;
	g_rw.opened_with_rdown = a->ui.rdown;
	clamp_center(a, sx, sy);
	Tool t = a->s.tool;
	bool is_sel = (t == TOOL_RECT_MARQUEE || t == TOOL_ELLIPSE_MARQUEE || t == TOOL_LASSO ||
		t == TOOL_POLY_LASSO || t == TOOL_MAG_LASSO || t == TOOL_WAND || t == TOOL_OBJECT_SELECT || t == TOOL_QUICK_SELECT);
	bool can_tf = engine_transform_can_start(&a->s, NULL, 0);
	if (is_sel) {
		set_slot(0, "Deselect", "Deselect (Ctrl+D)", "x", "select.deselect", -1, cmd_enabled(&a->s, "select.deselect"));
		set_slot(1, "Inverse", "Select Inverse", "flip-horizontal", "select.inverse", -1, cmd_enabled(&a->s, "select.inverse"));
		set_slot(2, "Feather", "Feather Selection...", "sparkles", "select.modify.feather", -1, cmd_enabled(&a->s, "select.modify.feather"));
		set_slot(3, "Fill", "Fill Selection...", "paint-bucket", "edit.fill", -1, true);
		set_slot(4, "Transform", "Free Transform (Ctrl+T)", "maximize-2", "edit.freeTransform", -1, can_tf);
		set_slot(5, "Puppet", "Puppet Warp", "pin", "edit.puppetWarp", -1, can_tf);
		set_slot(6, "Copy Color", "Copy Color Grade / Palette", "pipette", "image.copyColorGrade", -1, true);
		set_slot(7, "Mag Lasso", "Magnetic Lasso (L)", "lasso-magnetic", NULL, TOOL_MAG_LASSO, true);
	} else {
		set_slot(0, "Brush", "Brush Tool (B)", "brush", NULL, TOOL_BRUSH, true);
		set_slot(1, "Eraser", "Eraser Tool (E)", "eraser", NULL, TOOL_ERASER, true);
		set_slot(2, "Eyedrop", "Eyedropper (I)", "pipette", NULL, TOOL_EYEDROPPER, true);
		set_slot(3, "Puppet", "Puppet Warp", "pin", "edit.puppetWarp", -1, can_tf);
		set_slot(4, "Transform", "Free Transform (Ctrl+T)", "maximize-2", "edit.freeTransform", -1, can_tf);
		set_slot(5, "Match Col", "Match Color / Palette", "palette", "image.adjustments.matchColor", -1, true);
		set_slot(6, "Mag Lasso", "Magnetic Lasso (L)", "lasso-magnetic", NULL, TOOL_MAG_LASSO, true);
		set_slot(7, "Move", "Move Tool (V)", "mouse-pointer-2", NULL, TOOL_MOVE, true);
	}
	a->dirty_chrome = true;
}

void gui_radial_open_layer(App *a, int sx, int sy, int layer_idx) {
	if (!a || !a->s.doc) return;
	Document *d = a->s.doc;
	if (layer_idx < 0 || layer_idx >= d->nlayers) return;
	ui_close_popup(&a->ui);
	g_rw.kind = RW_LAYER;
	g_rw.layer_idx = layer_idx;
	g_rw.hovered = -1;
	g_rw.opened_with_rdown = a->ui.rdown;
	clamp_center(a, sx, sy);
	const Layer *l = d->layers[layer_idx];
	set_slot(0, "Color", "Set Layer Color...", "palette", NULL, -1, true);
	g_rw.slots[0].sub_colors = true;
	set_slot(1, "Duplicate", "Duplicate Layer", "copy", "layer.duplicate", -1, cmd_enabled(&a->s, "layer.duplicate"));
	set_slot(2, l->has_mask ? "Del Mask" : "Add Mask", l->has_mask ? "Delete Layer Mask" : "Add Layer Mask",
		"circle-dot", l->has_mask ? "layer.mask.delete" : "layer.mask.revealAll", -1,
		cmd_enabled(&a->s, l->has_mask ? "layer.mask.delete" : "layer.mask.revealAll"));
	set_slot(3, "Clip", l->clipped ? "Release Clipping Mask" : "Create Clipping Mask",
		"clip-below", "layer.clippingMask", -1, cmd_enabled(&a->s, "layer.clippingMask"));
	set_slot(4, "Copy Col", "Copy Color Grade / Palette", "pipette", "image.copyColorGrade", -1, true);
	set_slot(5, "Match Col", "Match Color / Palette...", "sliders-horizontal", "image.adjustments.matchColor", -1, true);
	set_slot(6, "Blend FX", "Blending Options...", "sparkles", "layer.style.blending", -1, app_fx_can_style(&a->s));
	set_slot(7, "Delete", "Delete Layer", "trash-2", "layer.delete", -1, cmd_enabled(&a->s, "layer.delete"));
	a->dirty_chrome = true;
}

static int sector_at(int cx, int cy, int mx, int my, float r_in) {
	float dx = (float)(mx - cx), dy = (float)(my - cy);
	if (dx * dx + dy * dy < r_in * r_in * 0.68f) return -1;
	double ang = atan2(dy, dx) + M_PI * 0.5 + M_PI / 8.0;
	if (ang < 0.0) ang += 2.0 * M_PI;
	if (ang >= 2.0 * M_PI) ang -= 2.0 * M_PI;
	return iclamp((int)(ang / (2.0 * M_PI / RW_SECTORS)), 0, RW_SECTORS - 1);
}

static void draw_wheel_ring(Fb *fb, int cx, int cy, float r_in, float r_out, int hov, Color accent) {
	int pad = (int)ceilf(r_out) + 8;
	Rect b = rect_isect(rect_make(cx - pad, cy - pad, cx + pad, cy + pad), fb->clip);
	float r_out_sh = r_out + 6.0f;
	for (int y = b.y0; y < b.y1; y++) {
		float dy = (float)(y - cy) + 0.5f;
		for (int x = b.x0; x < b.x1; x++) {
			float dx = (float)(x - cx) + 0.5f;
			float dist = sqrtf(dx * dx + dy * dy);
			if (dist > r_out_sh) continue;
			if (dist > r_out) {
				float sh = fclamp(1.0f - (dist - r_out) / 6.0f, 0.0f, 1.0f);
				blend_px(fb, x, y, rgb(0, 0, 0), (int)(sh * sh * 95.0f));
				continue;
			}
			if (dist < r_in - 1.0f) continue;
			float cov_out = fclamp(r_out - dist, 0.0f, 1.0f);
			float cov_in = fclamp(dist - r_in, 0.0f, 1.0f);
			float cov = cov_out * cov_in;
			if (cov <= 0.0f) continue;
			double ang = atan2(dy, dx) + M_PI * 0.5 + M_PI / 8.0;
			if (ang < 0.0) ang += 2.0 * M_PI;
			if (ang >= 2.0 * M_PI) ang -= 2.0 * M_PI;
			double sf = ang / (2.0 * M_PI / RW_SECTORS);
			int sec = iclamp((int)sf, 0, RW_SECTORS - 1);
			double frac = sf - floor(sf);
			float edge_px = (float)(fmin(frac, 1.0 - frac) * (2.0 * M_PI / RW_SECTORS) * dist);
			bool is_hov = (sec == hov && g_rw.slots[sec].enabled);
			if (edge_px < 1.3f) {
				blend_px(fb, x, y, rgb(12, 14, 18), (int)(cov * 235.0f));
			} else if (is_hov && dist > r_out - 4.0f) {
				blend_px(fb, x, y, accent, (int)(cov * 255.0f));
			} else if (is_hov) {
				blend_px(fb, x, y, rgb(32, 38, 48), (int)(cov * 232.0f));
				blend_px(fb, x, y, accent, (int)(cov * 96.0f));
			} else {
				blend_px(fb, x, y, rgb(22, 24, 30), (int)(cov * 220.0f));
			}
		}
	}
}

static void execute_slot(App *a, int sec) {
	if (sec < 0 || sec >= RW_SECTORS || !g_rw.slots[sec].enabled) {
		gui_radial_close(a);
		return;
	}
	WheelSlot sl = g_rw.slots[sec];
	if (sl.sub_colors) {
		g_rw.kind = RW_LAYER_COLOR;
		g_rw.hovered = -1;
		g_rw.opened_with_rdown = false;
		fill_layer_color_slots(a);
		a->dirty_chrome = true;
		return;
	}
	RadialKind prev_kind = g_rw.kind;
	int target_layer = g_rw.layer_idx;
	gui_radial_close(a);
	if ((prev_kind == RW_LAYER || prev_kind == RW_LAYER_COLOR) && a->s.doc &&
		target_layer >= 0 && target_layer < a->s.doc->nlayers && a->s.doc->active != target_layer) {
		layer_select_keep(&a->s, target_layer);
	}
	if (sl.tool >= 0) {
		session_set_tool(&a->s, (Tool)sl.tool);
		a->dirty_chrome = true;
	} else if (sl.cmd) {
		app_command(a, sl.cmd);
	}
}

void gui_radial_draw_and_poll(App *a) {
	if (g_rw.kind == RW_NONE) return;
	PC_ZONE_BEGIN("ui.radial_wheel", CAT_UI);
	Ui *u = &a->ui;
	Fb *fb = &u->fb;
	float r_in = (float)S(u, 42), r_out = (float)S(u, 118);
	int cx = g_rw.cx, cy = g_rw.cy;
	g_rw.hovered = sector_at(cx, cy, u->mx, u->my, r_in);
	Rect more_r = rect_xywh(cx - S(u, 54), cy + (int)r_out + S(u, 8), S(u, 108), S(u, 22));
	bool over_more = rect_contains(more_r, u->mx, u->my);
	if (over_more) g_rw.hovered = -1;

	fb_reset_clip(fb);
	draw_wheel_ring(fb, cx, cy, r_in, r_out, g_rw.hovered, u->t.accent);
	stroke_circle(fb, (float)cx, (float)cy, r_out, 1.2f, rgba(255, 255, 255, 42));
	fill_circle(fb, (float)cx, (float)cy, r_in, rgba(16, 18, 24, 240));
	stroke_circle(fb, (float)cx, (float)cy, r_in, 1.2f, rgba(255, 255, 255, 46));

	float r_mid = (r_in + r_out) * 0.51f;
	for (int i = 0; i < RW_SECTORS; i++) {
		double ang = -M_PI * 0.5 + i * (2.0 * M_PI / RW_SECTORS);
		int ix = cx + (int)lround(cos(ang) * r_mid);
		int iy = cy + (int)lround(sin(ang) * r_mid);
		const WheelSlot *sl = &g_rw.slots[i];
		bool hov = (i == g_rw.hovered && sl->enabled);
		Color fg = !sl->enabled ? rgb(100, 104, 114) : (hov ? rgb(255, 255, 255) : rgb(218, 222, 230));
		if (sl->swatch) {
			fill_circle(fb, (float)ix, (float)(iy - S(u, 7)), (float)S(u, 8), sl->swatch);
			stroke_circle(fb, (float)ix, (float)(iy - S(u, 7)), (float)S(u, 8), 1.2f, hov ? rgb(255, 255, 255) : rgb(20, 20, 24));
		} else if (sl->icon) {
			ui_icon(u, sl->icon, ix, iy - S(u, 8), S(u, 16), fg);
		}
		Rect lr = rect_xywh(ix - S(u, 32), iy + S(u, 3), S(u, 64), S(u, 15));
		draw_text(fb, lr, sl->label, hov ? FONT_MEDIUM : FONT_SMALL, fg, ALIGN_CENTER);
	}

	/* Center hub label */
	const char *hub = g_rw.hovered >= 0 ? g_rw.slots[g_rw.hovered].label : (g_rw.kind == RW_LAYER_COLOR ? "Color" : "Cancel");
	const char *sub = g_rw.hovered >= 0 ? "Release / Click" : "Esc to close";
	draw_text(fb, rect_xywh(cx - S(u, 38), cy - S(u, 14), S(u, 76), S(u, 16)), hub, FONT_MEDIUM, rgb(245, 247, 252), ALIGN_CENTER);
	draw_text(fb, rect_xywh(cx - S(u, 38), cy + S(u, 2), S(u, 76), S(u, 13)), sub, FONT_SMALL, rgb(145, 150, 162), ALIGN_CENTER);

	/* Classic menu fallback pill below wheel */
	if (g_rw.kind == RW_CANVAS || g_rw.kind == RW_LAYER) {
		fill_rrect(fb, more_r, u->t.radius, over_more ? u->t.hover : rgba(24, 26, 32, 224));
		stroke_rrect(fb, more_r, u->t.radius, 1.0f, rgba(255, 255, 255, 42));
		draw_text(fb, more_r, "Classic Menu...", FONT_SMALL, rgb(210, 215, 224), ALIGN_CENTER);
	}

	/* Input handling: Esc closes, RMB-release flick picks if outside hub, LMB click picks or closes */
	if (ui_key(u, VK_ESCAPE)) { gui_radial_close(a); PC_ZONE_END(); return; }
	if (u->rreleased && g_rw.opened_with_rdown) {
		g_rw.opened_with_rdown = false;
		/* a flick picks; a plain click that never moved only leaves the wheel open, whatever slot is under it */
		bool flick = hypot(u->mx - g_rw.px, u->my - g_rw.py) >= S(u, 10);
		if (flick && g_rw.hovered >= 0) { execute_slot(a, g_rw.hovered); PC_ZONE_END(); return; }
	}
	if (u->pressed) {
		u->press_consumed = true;
		if (over_more) {
			RadialKind prev = g_rw.kind;
			int li = g_rw.layer_idx;
			gui_radial_close(a);
			if (prev == RW_LAYER) app_layer_context_menu_classic(a, li);
			else app_canvas_context_menu_classic(a, cx, cy);
		} else if (g_rw.hovered >= 0) {
			execute_slot(a, g_rw.hovered);
		} else {
			gui_radial_close(a);
		}
	}
	PC_ZONE_END();
}
