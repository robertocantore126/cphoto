/* The toolbox: PhotoCraft's 20 groups (TOOL_SECTIONS in toolbar.rs) as flyout slots, all 69 tools
 * in the table below. A tool is live when the engine has it (a Tool other than -1); the others
 * are drawn grey in their flyout and cannot be chosen, and Shift+letter cycles past them. */
#define PC_MEM_TAG MEM_UI
#include "app.h"
#include "gui_dialog.h"
#include <stdio.h>
#include <string.h>

typedef struct {
	const char *name, *icon;
	char key;
	signed char slot;
	signed char section;
	signed char engine;  /* Tool, or -1 when cphoto has no such tool */
} GuiTool;

#define NOSLOT 0

static const GuiTool TOOLS[] = {
	{ "Move Tool", "move", 'V', 0, 0, TOOL_MOVE },
	{ "Artboard Tool", "artboard", 'V', 0, 0, -1 },
	{ "Rectangular Marquee Tool", "square-dashed", 'M', 1, 1, TOOL_RECT_MARQUEE },
	{ "Elliptical Marquee Tool", "ellipse-dashed", 'M', 1, 1, TOOL_ELLIPSE_MARQUEE },
	{ "Single Row Marquee Tool", "marquee-row", 0, 1, 1, -1 },
	{ "Single Column Marquee Tool", "marquee-column", 0, 1, 1, -1 },
	{ "Lasso Tool", "lasso", 'L', 2, 1, TOOL_LASSO },
	{ "Polygonal Lasso Tool", "pentagon", 'L', 2, 1, TOOL_POLY_LASSO },
	{ "Magnetic Lasso Tool", "lasso-magnetic", 'L', 2, 1, TOOL_MAG_LASSO },
	{ "Object Selection Tool", "square-dashed-mouse-pointer", 'W', 3, 1, TOOL_OBJECT_SELECT },
	{ "Quick Selection Tool", "quick-selection", 'W', 3, 1, TOOL_QUICK_SELECT },
	{ "Magic Wand Tool", "wand-sparkles", 'W', 3, 1, TOOL_WAND },
	{ "Crop Tool", "crop", 'C', 4, 1, TOOL_CROP },
	{ "Perspective Crop Tool", "perspective-crop", 'C', 4, 1, TOOL_PERSPECTIVE_CROP },
	{ "Slice Tool", "slice-knife", 'C', 4, 1, -1 },
	{ "Slice Select Tool", "slice-select", 'C', 4, 1, -1 },
	{ "Frame Tool", "frame-placeholder", 'K', 5, 1, -1 },
	{ "Eyedropper Tool", "pipette", 'I', 6, 1, TOOL_EYEDROPPER },
	{ "Color Sampler Tool", "sampler", 'I', 6, 1, -1 },
	{ "Ruler Tool", "ruler", 'I', 6, 1, -1 },
	{ "Note Tool", "message-square", 'I', 6, 1, -1 },
	{ "Count Tool", "circle-dot", 'I', 6, 1, -1 },
	{ "Spot Healing Brush Tool", "bandage", 'J', 7, 2, TOOL_SPOT_HEALING },
	{ "Remove Tool", "bandage-sparkle", 'J', 7, 2, TOOL_REMOVE },
	{ "Healing Brush Tool", "bandage", 'J', 7, 2, TOOL_HEALING },
	{ "Patch Tool", "lasso-select", 'J', 7, 2, -1 },
	{ "Content-Aware Move Tool", "arrow-left-right", 'J', 7, 2, -1 },
	{ "Red Eye Tool", "eye", 'J', 7, 2, -1 },
	{ "Brush Tool", "brush", 'B', 8, 2, TOOL_BRUSH },
	{ "Pencil Tool", "pencil", 'B', 8, 2, TOOL_PENCIL },
	{ "Color Replacement Tool", "brush-replace", 'B', 8, 2, -1 },
	{ "Mixer Brush Tool", "palette", 'B', 8, 2, -1 },
	{ "Clone Stamp Tool", "stamp", 'S', 9, 2, TOOL_CLONE_STAMP },
	{ "Pattern Stamp Tool", "grid-3x3", 'S', 9, 2, -1 },
	{ "History Brush Tool", "history-brush", 'Y', 10, 2, -1 },
	{ "Art History Brush Tool", "sparkles", 'Y', 10, 2, -1 },
	{ "Eraser Tool", "eraser", 'E', 11, 2, TOOL_ERASER },
	{ "Feather Eraser Tool", "eraser", 'E', 11, 2, TOOL_FEATHER_ERASER },
	{ "Blend Eraser Tool", "blend", 'E', 11, 2, TOOL_BLEND_ERASER },
	{ "Background Eraser Tool", "eraser-background", 'E', 11, 2, -1 },
	{ "Magic Eraser Tool", "eraser-magic", 'E', 11, 2, -1 },
	{ "Gradient Tool", "gradient", 'G', 12, 2, TOOL_GRADIENT },
	{ "Paint Bucket Tool", "paint-bucket", 'G', 12, 2, TOOL_BUCKET },
	{ "Blur Tool", "droplet", 0, 13, 2, TOOL_BLUR },
	{ "Sharpen Tool", "triangle", 0, 13, 2, TOOL_SHARPEN },
	{ "Smudge Tool", "pointer", 0, 13, 2, TOOL_SMUDGE },
	{ "Dodge Tool", "lollipop", 'O', 14, 2, TOOL_DODGE },
	{ "Burn Tool", "flame", 'O', 14, 2, TOOL_BURN },
	{ "Sponge Tool", "cloud", 'O', 14, 2, TOOL_SPONGE },
	{ "Pen Tool", "pen-tool", 'P', 15, 3, TOOL_PEN },
	{ "Freeform Pen Tool", "pen-freeform", 'P', 15, 3, TOOL_PEN_FREEFORM },
	{ "Curvature Pen Tool", "pen-curvature", 'P', 15, 3, -1 },
	{ "Add Anchor Point Tool", "pen-add-anchor", 0, 15, 3, TOOL_PEN_ADD },
	{ "Delete Anchor Point Tool", "pen-delete-anchor", 0, 15, 3, TOOL_PEN_DEL },
	{ "Convert Point Tool", "convert-point", 0, 15, 3, TOOL_PEN_CONVERT },
	{ "Type Tool", "type", 'T', 16, 3, TOOL_TYPE },
	{ "Vertical Type Tool", "type", 'T', 16, 3, TOOL_TYPE_VERT },
	{ "Vertical Type Mask Tool", "type-mask-vertical", 'T', 16, 3, -1 },
	{ "Horizontal Type Mask Tool", "type-mask", 'T', 16, 3, TOOL_TYPE_MASK },
	{ "Path Selection Tool", "mouse-pointer-2", 'A', 17, 3, TOOL_PATH_SEL },
	{ "Direct Selection Tool", "direct-select", 'A', 17, 3, TOOL_DIRECT_SEL },
	{ "Rectangle Tool", "rectangle-horizontal", 'U', 18, 3, TOOL_SHAPE_RECT },
	{ "Ellipse Tool", "circle", 'U', 18, 3, TOOL_SHAPE_ELLIPSE },
	{ "Triangle Tool", "triangle", 'U', 18, 3, TOOL_SHAPE_TRIANGLE },
	{ "Polygon Tool", "pentagon", 'U', 18, 3, TOOL_SHAPE_POLYGON },
	{ "Star Tool", "star", 'U', 18, 3, TOOL_SHAPE_STAR },
	{ "Line Tool", "line", 'U', 18, 3, TOOL_SHAPE_LINE },
	{ "Custom Shape Tool", "cloud", 'U', 18, 3, TOOL_SHAPE_CUSTOM },
	{ "Hand Tool", "hand", 'H', 19, 4, TOOL_HAND },
	{ "Rotate View Tool", "compass", 'R', 19, 4, TOOL_ROTATE_VIEW },
	{ "Zoom Tool", "zoom-in", 'Z', 20, 4, TOOL_ZOOM },
};

#define NTOOLS ((int)(sizeof TOOLS / sizeof TOOLS[0]))
#define NSLOTS 21

static int g_shown[NSLOTS];      /* the tool each slot shows: the last one used there */
static int g_flyout = -1;        /* slot whose flyout is open */
static int g_hold_slot = -1;     /* slot pressed and still held: a long press opens its flyout */
static bool g_hold_opened;       /* true if the current press already opened the flyout via hold */
static unsigned long long g_hold_t;
static Rect g_flyout_r;           /* where the open flyout was last drawn; empty until its first frame */
static bool g_double = false; /* the reference toolbox is one column of 26 px tiles, 33 px pitch */

/* The flyout hangs to the right of the toolbox, over the canvas: the canvas must not take the
 * pointer there (app_canvas_hover) and the chrome pass that draws it must run every frame. */
bool gui_tools_flyout_open(void) { return g_flyout >= 0; }
bool gui_tools_flyout_at(int x, int y) { return g_flyout >= 0 && rect_contains(g_flyout_r, x, y); }

static void open_flyout(int slot) {
	if (g_flyout != slot) g_flyout_r = rect_make(0, 0, 0, 0);
	g_flyout = slot;
}

bool gui_tool_live(int idx) {
	if (idx < 0 || idx >= NTOOLS || TOOLS[idx].engine < 0) return false;
	int e = TOOLS[idx].engine;
	if (e == TOOL_ROTATE_VIEW && false) return false;
	if (e >= TOOL_TYPE && e <= TOOL_TYPE_MASK && false) return false;
	if (e >= TOOL_SHAPE_RECT && e <= TOOL_SHAPE_CUSTOM && false) return false;
	if (e >= TOOL_PEN && e <= TOOL_DIRECT_SEL && false) return false;
	return true;
}

static int tools_in_slot(int slot, int *out, int max) {
	int n = 0;
	for (int i = 0; i < NTOOLS && n < max; i++)
		if (TOOLS[i].slot == slot) out[n++] = i;
	return n;
}

static int current_index(const App *a) {
	for (int i = 0; i < NTOOLS; i++)
		if (TOOLS[i].engine == (int)a->s.tool) return i;
	return -1;
}

/* The tool a slot shows: the current tool if it belongs to the slot, else the last one used
 * there (slot_tool in toolbar.rs), else the first live tool, else the first. */
static int slot_shown(const App *a, int slot) {
	int list[8], n = tools_in_slot(slot, list, 8);
	int cur = current_index(a);
	for (int i = 0; i < n; i++) if (list[i] == cur) return cur;
	int shown = g_shown[slot];
	for (int i = 0; i < n; i++) if (list[i] == shown) return shown;
	for (int i = 0; i < n; i++) if (gui_tool_live(list[i])) return list[i];
	return list[0];
}

static void remember(int idx) {
	if (idx >= 0 && idx < NTOOLS) g_shown[TOOLS[idx].slot] = idx;
}

void gui_tool_select(App *a, int idx) {
	if (!gui_tool_live(idx)) return;
	session_set_tool(&a->s, (Tool)TOOLS[idx].engine);
	remember(idx);
	g_flyout = -1;
}

static int next_live_in_slot(int slot, int from) {
	int list[8], n = tools_in_slot(slot, list, 8), start = 0;
	for (int i = 0; i < n; i++) if (list[i] == from) start = i;
	for (int step = 1; step <= n; step++) {
		int idx = list[(start + step) % n];
		if (gui_tool_live(idx)) return idx;
	}
	return from;
}

/* ---------------- flyout ---------------- */

static void draw_flyout(App *a, int slot, Rect beside) {
	Ui *u = &a->ui;
	int list[8], n = tools_in_slot(slot, list, 8);
	int rh = S(u, 26), w = S(u, 250), h = S(u, 8) + n * rh;
	int x = beside.x1 + S(u, 4);
	if (x + w > u->fb.w) x = beside.x0 - w - S(u, 4);
	int y = beside.y0;
	if (y + h > u->fb.h - S(u, 4)) y = u->fb.h - S(u, 4) - h;
	Rect r = rect_xywh(imax(S(u, 4), x), imax(S(u, 4), y), w, h);
	g_flyout_r = r;
	fill_rrect(&u->fb, rect_make(r.x0 + S(u, 2), r.y0 + S(u, 3), r.x1 + S(u, 2), r.y1 + S(u, 4)), u->t.radius, rgba(0, 0, 0, 90));
	fill_rrect(&u->fb, r, u->t.radius, u->t.card);
	stroke_rrect(&u->fb, r, u->t.radius, fmax2(1.0f, u->sc), u->t.field_border);
	int sel = -1;
	for (int i = 0; i < n; i++) {
		Rect ir = rect_make(r.x0 + S(u, 4), r.y0 + S(u, 4) + i * rh, r.x1 - S(u, 4), r.y0 + S(u, 4) + (i + 1) * rh);
		bool live = gui_tool_live(list[i]);
		bool hov = live && rect_contains(ir, u->mx, u->my);
		if (hov) { fill_rrect(&u->fb, ir, u->t.radius_sm, u->t.accent); sel = list[i]; }
		Color tc = live ? (hov ? rgb(255, 255, 255) : u->t.text) : u->t.text_faint;
		ui_icon(u, TOOLS[list[i]].icon, ir.x0 + S(u, 14), (ir.y0 + ir.y1) / 2, S(u, 16), tc);
		draw_text(&u->fb, rect_make(ir.x0 + S(u, 30), ir.y0, ir.x1 - S(u, 34), ir.y1), TOOLS[list[i]].name, FONT_BODY, tc, ALIGN_LEFT);
		if (TOOLS[list[i]].key)
			draw_text(&u->fb, rect_make(ir.x0, ir.y0, ir.x1 - S(u, 10), ir.y1), (char[]){ TOOLS[list[i]].key, 0 }, FONT_BODY,
				hov ? rgb(235, 235, 235) : u->t.text_faint, ALIGN_RIGHT);
	}
	if (ui_key(u, VK_ESCAPE)) { g_flyout = -1; return; }
	if (u->pressed && !u->press_consumed) {
		if (sel >= 0) { gui_tool_select(a, sel); u->press_consumed = true; }
		else if (!rect_contains(r, u->mx, u->my) && !rect_contains(beside, u->mx, u->my)) { g_flyout = -1; }
	}
	if (u->released && g_flyout >= 0 && sel >= 0) {
		gui_tool_select(a, sel);
	}
}

/* ---------------- toolbar ---------------- */

int gui_toolbox_width(const App *a) {
	return S((Ui *)&a->ui, g_double ? 66.0f : 34.0f);
}

static void draw_chips(App *a, Rect r, int y) {
	Ui *u = &a->ui;
	Session *s = &a->s;
	int rw = rect_w(r);
	int cs = S(u, g_double ? 24.0f : 17.0f);
	int ox = S(u, g_double ? 14.0f : 9.0f), oy = S(u, g_double ? 14.0f : 9.0f);
	int x0 = r.x0 + (rw - (cs + ox)) / 2;
	Rect fg = rect_xywh(x0, y, cs, cs);
	Rect bg = rect_xywh(x0 + ox, y + oy, cs, cs);
	fill_rect(&u->fb, bg, color_f(s->bg));
	stroke_rrect(&u->fb, bg, 0, 1, u->t.field_border);
	fill_rect(&u->fb, fg, color_f(s->fg));
	stroke_rrect(&u->fb, rect_make(fg.x0 - 1, fg.y0 - 1, fg.x1 + 1, fg.y1 + 1), 0, 1, a->color_target == 0 ? u->t.text : u->t.field_border);
	if (ui_hover(u, fg)) ui_tip(u, true, uid("chip.fg", 0), fg, "Foreground Color");
	else if (ui_hover(u, bg)) ui_tip(u, true, uid("chip.bg", 0), bg, "Background Color");
	if (ui_clicked(u, uid("chip.fg", 0), fg)) a->color_target = 0;
	else if (ui_clicked(u, uid("chip.bg", 0), bg)) a->color_target = 1;
	if (u->pressed && !u->press_consumed && ui_hover(u, fg)) app_open_color_dialog(a, 0);
	else if (u->pressed && !u->press_consumed && ui_hover(u, bg)) app_open_color_dialog(a, 1);
	int ys = bg.y1 + S(u, g_double ? 6.0f : 4.0f);
	int bw = g_double ? S(u, 24.0f) : (rw - S(u, 4.0f)) / 2;
	int bh = S(u, g_double ? 22.0f : 15.0f);
	int bx0 = r.x0 + (rw - bw * 2 - (g_double ? S(u, 2.0f) : 0)) / 2;
	Rect sw = rect_xywh(bx0, ys, bw, bh);
	Rect df = rect_xywh(sw.x1 + (g_double ? S(u, 2.0f) : 0), ys, bw, bh);
	if (ui_icon_button(u, uid("chip.swap", 0), sw, "arrow-left-right", false, true)) swap_colors(s);
	if (ui_icon_button(u, uid("chip.def", 0), df, "contrast", false, true)) default_colors(s);
	ui_tip(u, ui_hover(u, sw), uid("chip.swap", 0), sw, "Swap Colors (X)");
	ui_tip(u, ui_hover(u, df), uid("chip.def", 0), df, "Default Colors (D)");
}

void gui_toolbox(App *a, Rect r) {
	Ui *u = &a->ui;
	Session *s = &a->s;
	fill_rect(&u->fb, r, u->t.chrome);
	fill_rect(&u->fb, rect_make(r.x1 - imax(1, S(u, 1)), r.y0, r.x1, r.y1), u->t.separator);
	if (!u->down && !u->pressed) { g_hold_slot = -1; g_hold_opened = false; }
	a->ui_hold = g_hold_slot >= 0;
	int cols = g_double ? 2 : 1;
	int bs = S(u, cols == 2 ? 26.0f : 25.0f), gap = S(u, cols == 2 ? 4.0f : 2.0f);
	int grid_w = cols * bs + (cols - 1) * gap;
	int x0 = r.x0 + (rect_w(r) - grid_w) / 2, y = r.y0 + S(u, 4);
	Rect ch = rect_xywh(r.x0 + (rect_w(r) - S(u, 16)) / 2, y, S(u, 16), S(u, 14));
	if (ui_icon_button(u, uid("tb.cols", 0), ch, g_double ? "chevrons-left" : "chevrons-right", false, true))
		{ g_double = !g_double; a->dirty_chrome = true; }
	ui_tip(u, ui_hover(u, ch), uid("tb.cols", 0), ch, g_double ? "Single Column" : "Double Column");
	y += S(u, 18);
	int col = 0, last_section = 0;
	for (int slot = 0; slot < NSLOTS; slot++) {
		int idx = slot_shown(a, slot);
		if (TOOLS[idx].section != last_section) {
			if (col != 0) { y += bs + gap; col = 0; }
			if (!g_double) {
				fill_rect(&u->fb, rect_make(r.x0 + S(u, 5), y + S(u, 2), r.x1 - S(u, 5), y + S(u, 3)), u->t.separator);
				y += S(u, 6);
			}
		}
		last_section = TOOLS[idx].section;
		Rect br = rect_xywh(x0 + col * (bs + gap), y, bs, bs);
		bool live = gui_tool_live(idx);
		bool selected = TOOLS[idx].engine == (int)s->tool;
		int list[8], n = tools_in_slot(slot, list, 8);
		if (ui_icon_button(u, uid("tool", slot), br, TOOLS[idx].icon, selected, live || gui_preview())) {
			if (live) {
				session_set_tool(&a->s, (Tool)TOOLS[idx].engine);
				remember(idx);
				a->preview_tool = -1;
				if (n > 1) {
					if (!g_hold_opened) {
						if (g_flyout == slot) g_flyout = -1;
						else open_flyout(slot);
					}
				} else {
					g_flyout = -1;
				}
			} else {
				a->preview_tool = idx;
				if (n > 1 && !g_hold_opened) open_flyout(slot);
			}
		}
		if (selected) stroke_rrect(&u->fb, br, u->t.radius, 1.0f, u->t.separator);
		if (!live && ui_hover(u, br)) fill_rrect(&u->fb, br, u->t.radius, rgba(0, 0, 0, 60));
		if (ui_hover(u, br)) {
			char tip[80];
			if (TOOLS[idx].key) snprintf(tip, sizeof tip, "%s (%c)", TOOLS[idx].name, TOOLS[idx].key);
			else snprintf(tip, sizeof tip, "%s", TOOLS[idx].name);
			ui_tip(u, true, uid("tool", slot), br, tip);
			snprintf(s->status, sizeof s->status, "%s%s", tip, live ? "" : "  \xE2\x80\x94 not available yet");
		}
		if (TOOLS[idx].slot == slot && n > 1) {
			int cx = br.x1 - S(u, 3), cy = br.y1 - S(u, 3);
			draw_line(&u->fb, cx - S(u, 3), cy, cx, cy, fmax2(1.0f, u->sc), u->t.text_faint);
			draw_line(&u->fb, cx, cy, cx, cy - S(u, 3), fmax2(1.0f, u->sc), u->t.text_faint);
		}
		if (n > 1) {
			if (u->rpressed && rect_contains(br, u->mx, u->my)) open_flyout(slot);
			if (u->pressed && !(u->mods & KMOD_ALT) && rect_contains(br, u->mx, u->my)) { g_hold_slot = slot; g_hold_opened = false; g_hold_t = GetTickCount64(); }
			if (g_hold_slot == slot && u->down && (!rect_contains(br, u->mx, u->my) || GetTickCount64() - g_hold_t >= 400)) {
				open_flyout(slot); g_hold_slot = -1; g_hold_opened = true;
			}
			if (u->pressed && !u->press_consumed && (u->mods & KMOD_ALT) && rect_contains(br, u->mx, u->my)) {
				gui_tool_select(a, next_live_in_slot(slot, idx)); u->press_consumed = true;
			}
		}
		if (u->dbl && rect_contains(br, u->mx, u->my)) {
			if (TOOLS[idx].engine == TOOL_HAND) app_command(a, "view.fit");
			else if (TOOLS[idx].engine == TOOL_ZOOM) app_command(a, "view.actual");
			else if (TOOLS[idx].engine == TOOL_ROTATE_VIEW) a->view_angle = 0.0;
		}
		if (g_flyout == slot) draw_flyout(a, slot, br);
		col++;
		if (col >= cols) { col = 0; y += bs + gap; }
	}
	if (col) y += bs + gap;
	Rect more = rect_xywh(x0, y + S(u, 2), bs, bs);
	if (ui_icon_button(u, uid("tb.more", 0), more, "ellipsis", false, true)) app_command(a, "edit.toolbar");
	ui_tip(u, ui_hover(u, more), uid("tb.more", 0), more, "Edit Toolbar...");
	draw_chips(a, r, more.y1 + S(u, 8));
}

/* Shift+letter cycles the group in flyout order, skipping dead tools; a dead tool's letter does
 * nothing. Letters arrive as WM_CHAR-independent virtual keys, so an Italian keyboard works. */
bool gui_tool_key(App *a, int vk, int mods) {
	if (vk < 'A' || vk > 'Z') return false;
	bool shift = (mods & KMOD_SHIFT) != 0, found = false, live = false;
	int slot = -1;
	for (int i = 0; i < NTOOLS; i++) {
		if (TOOLS[i].key != (char)vk) continue;
		found = true;
		if (gui_tool_live(i)) { if (slot < 0) slot = TOOLS[i].slot; }
	}
	if (!found) return false;
	if (shift) {
		int cur = current_index(a);
		int base_slot = cur >= 0 && TOOLS[cur].key == (char)vk ? TOOLS[cur].slot : slot;
		if (base_slot < 0) return false;
		int next = next_live_in_slot(base_slot, cur >= 0 && TOOLS[cur].slot == base_slot ? cur : -1);
		if (next >= 0 && gui_tool_live(next)) { gui_tool_select(a, next); return true; }
		return false;
	}
	for (int i = 0; i < NTOOLS; i++)
		if (TOOLS[i].key == (char)vk && gui_tool_live(i)) {
			gui_tool_select(a, i);
			live = true;
			break;
		}
	return live; /* a dead tool's letter does nothing, and leaves the key to the rest of the app */
}
