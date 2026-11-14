#define PC_MEM_TAG MEM_UI
#include "app.h"
#include "filters.h"
#include "io.h"
#include "trace/trace.h"
#include <stdio.h>
#include <commdlg.h>

/* Layout in logical pixels (scaled by DPI). */
#define MENU_H 30
#define OPT_H 40
#define STATUS_H 24
#define TOOLBAR_W 72
#define STRIP_W 40
#define DOCK_W 300
#define TAB_H 30

static const double ZOOM_STEPS[] = {
	0.01, 0.015, 0.02, 0.03, 0.04, 0.05, 0.0625, 0.0833, 0.125, 0.1667, 0.25, 0.3333, 0.5, 0.6667,
	1, 2, 3, 4, 5, 6, 7, 8, 12, 16, 20, 24, 32, 40, 48, 56, 64,
};
#define NZOOM (int)(sizeof ZOOM_STEPS / sizeof ZOOM_STEPS[0])

static bool g_show_color = true, g_show_history = true, g_show_layers = true;
static uint64_t g_last_doc_id;

/* ---------------- view ---------------- */

#define to_doc_x app_to_doc_x
#define to_doc_y app_to_doc_y

void app_fit(App *a) {
	Document *d = a->s.doc;
	if (!d || rect_is_empty(a->canvas_r)) return;
	double cw = rect_w(a->canvas_r) - S(&a->ui, 40), ch = rect_h(a->canvas_r) - S(&a->ui, 40);
	double z = fmin(cw / d->w, ch / d->h);
	if (z > 1) z = 1;
	if (z <= 0) z = 0.01;
	a->zoom = z;
	a->panx = d->w / 2.0 - rect_w(a->canvas_r) / 2.0 / z;
	a->pany = d->h / 2.0 - rect_h(a->canvas_r) / 2.0 / z;
	a->view_fitted = true;
}

void app_zoom_at(App *a, double v, int sx, int sy, bool absolute) {
	if (!a->s.doc) return;
	double z = absolute ? v : a->zoom * v;
	z = fmin(fmax(z, 0.01), 64.0);
	double dx = to_doc_x(a, sx), dy = to_doc_y(a, sy);
	a->zoom = z;
	a->panx = dx - (sx - a->canvas_r.x0) / z;
	a->pany = dy - (sy - a->canvas_r.y0) / z;
}

static void zoom_step(App *a, int dir, int sx, int sy) {
	double z = a->zoom;
	double next = z;
	if (dir > 0) { for (int i = 0; i < NZOOM; i++) if (ZOOM_STEPS[i] > z * 1.001) { next = ZOOM_STEPS[i]; break; } }
	else { for (int i = NZOOM - 1; i >= 0; i--) if (ZOOM_STEPS[i] < z * 0.999) { next = ZOOM_STEPS[i]; break; } }
	app_zoom_at(a, next, sx, sy, true);
}

static void zoom_center(App *a, int dir) {
	zoom_step(a, dir, (a->canvas_r.x0 + a->canvas_r.x1) / 2, (a->canvas_r.y0 + a->canvas_r.y1) / 2);
}

/* ---------------- menus ---------------- */

typedef struct { const char *label, *cmd; bool sep; } MenuItem;
#define MENU_ITEMS 32
typedef struct { const char *title; MenuItem items[MENU_ITEMS]; } Menu;

static const Menu MENUS[] = {
	{ "File", { { "New...", "file.new" }, { "Open...", "file.open" }, { "Close", "file.close", true },
		{ "Save", "file.save", true }, { "Save As...", "file.saveAs" }, { "Export As PNG/JPEG...", "file.export" }, { "Exit", "file.exit", true } } },
	{ "Edit", { { "Undo", "edit.undo" }, { "Redo", "edit.redo" }, { "Cut", "edit.cut", true }, { "Copy", "edit.copy" },
		{ "Copy Merged", "edit.copyMerged" }, { "Paste", "edit.paste" }, { "Paste in Place", "edit.pasteInPlace" },
		{ "Fill with Foreground", "edit.fillForeground", true },
		{ "Fill with Background", "edit.fillBackground" }, { "Clear", "edit.clear" } } },
	{ "Image", { { "Invert", "image.adjustments.invert" }, { "Desaturate", "image.adjustments.desaturate" },
		{ "Flip Canvas Horizontal", "image.flipCanvasHorizontal", true }, { "Flip Canvas Vertical", "image.flipCanvasVertical" } } },
	{ "Layer", { { "New Layer", "layer.new" }, { "Duplicate Layer", "layer.duplicate" }, { "Delete Layer", "layer.delete" },
		{ "Layer from Background", "layer.fromBackground", true }, { "Create/Release Clipping Mask", "layer.clippingMask" },
		{ "Bring Forward", "layer.bringForward", true }, { "Send Backward", "layer.sendBackward" },
		{ "Merge Down", "layer.mergeDown", true }, { "Flatten Image", "layer.flatten" },
		/* Photoshop's Layer > New Adjustment Layer order */
		{ "New Brightness/Contrast Adjustment Layer", "layer.adjustment.brightnessContrast", true },
		{ "New Levels Adjustment Layer", "layer.adjustment.levels" },
		{ "New Curves Adjustment Layer", "layer.adjustment.curves" },
		{ "New Exposure Adjustment Layer", "layer.adjustment.exposure" },
		{ "New Vibrance Adjustment Layer", "layer.adjustment.vibrance" },
		{ "New Hue/Saturation Adjustment Layer", "layer.adjustment.hueSaturation" },
		{ "New Color Balance Adjustment Layer", "layer.adjustment.colorBalance" },
		{ "New Black & White Adjustment Layer", "layer.adjustment.blackWhite" },
		{ "New Photo Filter Adjustment Layer", "layer.adjustment.photoFilter" },
		{ "New Channel Mixer Adjustment Layer", "layer.adjustment.channelMixer" },
		{ "New Selective Color Adjustment Layer", "layer.adjustment.selectiveColor" },
		{ "New Gradient Map Adjustment Layer", "layer.adjustment.gradientMap" },
		{ "New Invert Adjustment Layer", "layer.adjustment.invert" },
		{ "New Posterize Adjustment Layer", "layer.adjustment.posterize" },
		{ "New Threshold Adjustment Layer", "layer.adjustment.threshold" },
		{ "New Desaturate Adjustment Layer", "layer.adjustment.desaturate" },
		{ "Reveal All", "layer.mask.revealAll", true }, { "Hide All", "layer.mask.hideAll" },
		{ "Apply Layer Mask", "layer.mask.apply" }, { "Delete Layer Mask", "layer.mask.delete" },
		{ "Disable/Enable Layer Mask", "layer.mask.toggle" } } },
	{ "Select", { { "All", "select.all" }, { "Deselect", "select.deselect" }, { "Inverse", "select.inverse" } } },
	{ "Filter", { { "Gaussian Blur...", "filter.gaussianBlur" }, { "Box Blur...", "filter.boxBlur", true },
		{ "Unsharp Mask...", "filter.unsharpMask", true }, { "Add Noise...", "filter.addNoise", true } } },
	{ "View", { { "Zoom In", "view.zoomIn" }, { "Zoom Out", "view.zoomOut" }, { "Fit on Screen", "view.fit", true }, { "100%", "view.actual" } } },
	{ "Window", { { "Color", "window.color" }, { "History", "window.history" }, { "Layers", "window.layers" }, { "Properties", "window.properties" },
		{ "Pro (Dark)", "window.theme.pro", true }, { "Pro (Medium Gray)", "window.theme.proMedium" } } },
	{ "Help", { { "About cphoto", "help.about" } } },
};
#define NMENUS (int)(sizeof MENUS / sizeof MENUS[0])

static const char *shortcut_for(const char *id) {
	const Command *c = cmd_find(id);
	if (c) return c->shortcut;
	if (!strcmp(id, "view.zoomIn")) return "Ctrl++";
	if (!strcmp(id, "view.zoomOut")) return "Ctrl+-";
	if (!strcmp(id, "view.fit")) return "Ctrl+0";
	if (!strcmp(id, "view.actual")) return "Ctrl+1";
	if (!strcmp(id, "file.exit")) return "Ctrl+Q";
	return "";
}

static bool menu_enabled(App *a, const char *id) {
	if (cmd_find(id)) return cmd_enabled(&a->s, id);
	if (!strncmp(id, "view.", 5)) return a->s.doc != NULL;
	if (!strncmp(id, "filter.", 7)) { /* a filter needs pixels: the layer, or its targeted mask */
		const Layer *l = a->s.doc ? doc_active(a->s.doc) : NULL;
		return l && (l->kind == LAYER_RASTER || (a->s.mask_edit && l->has_mask));
	}
	return true;
}

static bool menu_checked(App *a, const char *id) {
	if (!strcmp(id, "window.theme.pro")) return a->theme == THEME_PRO_DARK;
	if (!strcmp(id, "window.theme.proMedium")) return a->theme == THEME_PRO_MEDIUM;
	if (!strcmp(id, "window.color")) return g_show_color;
	if (!strcmp(id, "window.history")) return g_show_history;
	if (!strcmp(id, "window.layers")) return g_show_layers;
	if (!strcmp(id, "window.properties")) return a->show_props;
	return false;
}

static void open_menu(App *a, int m, Rect title) {
	Ui *u = &a->ui;
	ui_open_popup(u, POPUP_MENU, uid("menu", m), title);
	u->popup.anchor = rect_make(title.x0, a->menu_bar.y0, title.x1, a->menu_bar.y1);
	for (int i = 0; i < MENU_ITEMS && MENUS[m].items[i].label; i++) {
		const MenuItem *it = &MENUS[m].items[i];
		ui_popup_item(u, it->label, shortcut_for(it->cmd), menu_enabled(a, it->cmd), it->sep, menu_checked(a, it->cmd));
	}
	/* anchor the popup under the title */
	u->popup.r = rect_xywh(title.x0, a->menu_bar.y1, rect_w(u->popup.r), rect_h(u->popup.r));
	a->menu_open = m;
}

static void draw_menu_bar(App *a) {
	Ui *u = &a->ui;
	Rect bar = a->menu_bar;
	fill_rect(&u->fb, bar, u->t.chrome);
	int x = bar.x0 + S(u, 8);
	for (int m = 0; m < NMENUS; m++) {
		int w = text_width(FONT_BODY, MENUS[m].title) + S(u, 14);
		Rect r = rect_make(x, bar.y0 + S(u, 3), x + w, bar.y1 - S(u, 3));
		uint32_t id = uid("menu", m);
		bool open = u->popup.kind == POPUP_MENU && u->popup.owner == id;
		if (open || ui_hover(u, r)) fill_rrect(&u->fb, r, u->t.radius_sm, open ? u->t.accent_soft : u->t.hover);
		draw_text(&u->fb, r, MENUS[m].title, FONT_BODY, u->t.text, ALIGN_CENTER);
		if (u->pressed && !u->press_consumed && ui_hover(u, r) && !open) open_menu(a, m, r);
		/* hovering another title while a menu is open switches to it */
		if (u->popup.kind == POPUP_MENU && !open && ui_hover(u, r)) open_menu(a, m, r);
		int pick;
		if (ui_popup_result(u, id, &pick)) {
			int k = 0;
			for (int i = 0; i < MENU_ITEMS && MENUS[m].items[i].label; i++, k++)
				if (k == pick) { app_command(a, MENUS[m].items[i].cmd); break; }
		}
		x += w;
	}
	/* document title in the middle, as in PhotoCraft's custom title bar */
	if (a->s.doc) {
		char t[300];
		snprintf(t, sizeof t, "%s%s", a->s.doc->name, a->s.modified ? "  \xE2\x80\xA2" : "");
		draw_text(&u->fb, rect_make(bar.x0 + S(u, 420), bar.y0, bar.x1 - S(u, 420), bar.y1), t, FONT_MEDIUM, u->t.text_dim, ALIGN_CENTER);
	}
	fill_rect(&u->fb, rect_make(bar.x0, bar.y1 - imax(1, S(u, 1)), bar.x1, bar.y1), u->t.separator);
}

/* ---------------- options bar ---------------- */

static int label_at(App *a, int x, Rect bar, const char *label) {
	Ui *u = &a->ui;
	int w = text_width(FONT_BODY, label);
	draw_text(&u->fb, rect_make(x, bar.y0, x + w + 2, bar.y1), label, FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	return x + w + S(u, 6);
}

static Rect field_at(App *a, int *x, Rect bar, int w) {
	Ui *u = &a->ui;
	int h = S(u, 24);
	Rect r = rect_xywh(*x, (bar.y0 + bar.y1 - h) / 2, w, h);
	*x += w + S(u, 12);
	return r;
}

static const char *BLEND_ITEMS[BLEND_COUNT];
static bool BLEND_SEP[BLEND_COUNT];

static int blend_dropdown(App *a, uint32_t id, Rect r, BlendMode *mode, bool layer_list) {
	/* layer list starts at Normal (Pass Through is for groups) */
	int first = BLEND_NORMAL;
	int sel = (int)*mode - first;
	bool changed = ui_dropdown(&a->ui, id, r, BLEND_ITEMS + first, BLEND_COUNT - first, &sel, BLEND_SEP + first);
	(void)layer_list;
	if (changed) *mode = (BlendMode)(sel + first);
	return changed;
}

static void draw_options_bar(App *a, Rect bar) {
	Ui *u = &a->ui;
	Session *s = &a->s;
	fill_rect(&u->fb, bar, u->t.chrome);
	fill_rect(&u->fb, rect_make(bar.x0, bar.y1 - imax(1, S(u, 1)), bar.x1, bar.y1), u->t.separator);
	int x = bar.x0 + S(u, 10);
	int bh = S(u, 28);
	Rect ir = rect_xywh(x, (bar.y0 + bar.y1 - bh) / 2, bh, bh);
	ui_icon(u, tool_icon(s->tool), (ir.x0 + ir.x1) / 2, (ir.y0 + ir.y1) / 2, S(u, 18), u->t.icon);
	x = ir.x1 + S(u, 6);
	ui_separator_v(u, x, bar.y0 + S(u, 8), bar.y1 - S(u, 8));
	x += S(u, 12);
	BrushSettings *b = session_brush(s);
	switch (s->tool) {
	case TOOL_BRUSH: case TOOL_PENCIL: case TOOL_ERASER: {
		x = label_at(a, x, bar, "Size:");
		ui_number(u, uid("opt.size", s->tool), field_at(a, &x, bar, S(u, 64)), &b->size, 1, 5000, 0.5f, "px", 0);
		if (s->tool != TOOL_PENCIL) {
			float h = b->hardness * 100;
			x = label_at(a, x, bar, "Hardness:");
			if (ui_number(u, uid("opt.hard", s->tool), field_at(a, &x, bar, S(u, 58)), &h, 0, 100, 0.5f, "%", 0)) b->hardness = h / 100;
		}
		ui_separator_v(u, x - S(u, 4), bar.y0 + S(u, 8), bar.y1 - S(u, 8));
		x += S(u, 8);
		if (s->tool != TOOL_ERASER) {
			x = label_at(a, x, bar, "Mode:");
			blend_dropdown(a, uid("opt.mode", s->tool), field_at(a, &x, bar, S(u, 130)), &b->mode, false);
		}
		float op = b->opacity * 100;
		x = label_at(a, x, bar, "Opacity:");
		if (ui_number(u, uid("opt.op", s->tool), field_at(a, &x, bar, S(u, 58)), &op, 1, 100, 0.5f, "%", 0)) b->opacity = op / 100;
		Rect pr = rect_xywh(x - S(u, 8), (bar.y0 + bar.y1 - bh) / 2, bh, bh);
		if (ui_icon_button(u, uid("opt.po", s->tool), pr, "gauge", b->pressure_opacity, true)) b->pressure_opacity = !b->pressure_opacity;
		x = pr.x1 + S(u, 10);
		if (s->tool != TOOL_PENCIL) {
			float fl = b->flow * 100;
			x = label_at(a, x, bar, "Flow:");
			if (ui_number(u, uid("opt.flow", s->tool), field_at(a, &x, bar, S(u, 58)), &fl, 1, 100, 0.5f, "%", 0)) b->flow = fl / 100;
		}
		Rect ps = rect_xywh(x - S(u, 8), (bar.y0 + bar.y1 - bh) / 2, bh, bh);
		if (ui_icon_button(u, uid("opt.ps", s->tool), ps, "circle-dot", b->pressure_size, true)) b->pressure_size = !b->pressure_size;
		x = ps.x1 + S(u, 10);
		if (s->tool == TOOL_BRUSH || s->tool == TOOL_ERASER) {
			float sp = b->spacing * 100;
			x = label_at(a, x, bar, "Spacing:");
			if (ui_number(u, uid("opt.sp", s->tool), field_at(a, &x, bar, S(u, 58)), &sp, 1, 1000, 0.5f, "%", 0)) b->spacing = sp / 100;
		}
		break;
	}
	case TOOL_RECT_MARQUEE: case TOOL_ELLIPSE_MARQUEE: case TOOL_LASSO: case TOOL_POLY_LASSO: {
		const char *ops[4] = { "square", "plus", "minus", "path-op-intersect" };
		for (int i = 0; i < 4; i++) {
			Rect r = rect_xywh(x, (bar.y0 + bar.y1 - bh) / 2, bh, bh);
			if (ui_icon_button(u, uid("opt.selop", i), r, ops[i], s->sel_op == (SelOp)i, true)) s->sel_op = (SelOp)i;
			x += bh + S(u, 2);
		}
		x += S(u, 10);
		ui_separator_v(u, x - S(u, 6), bar.y0 + S(u, 8), bar.y1 - S(u, 8));
		x += S(u, 6);
		ui_checkbox(u, uid("opt.aa", 0), rect_xywh(x, bar.y0, S(u, 90), rect_h(bar)), "Anti-alias", &s->sel_aa);
		x += S(u, 100);
		if (s->doc && s->doc->has_selection) {
			if (ui_text_button(u, uid("opt.desel", 0), rect_xywh(x, (bar.y0 + bar.y1 - S(u, 26)) / 2, S(u, 90), S(u, 26)), "Deselect", false, true))
				app_command(a, "select.deselect");
		}
		break;
	}
	case TOOL_MOVE:
		ui_checkbox(u, uid("opt.auto", 0), rect_xywh(x, bar.y0, S(u, 110), rect_h(bar)), "Auto-Select", &s->move_auto_select);
		x += S(u, 120);
		draw_text(&u->fb, rect_make(x, bar.y0, x + S(u, 400), bar.y1), "Ctrl-click picks the layer under the pointer; Shift constrains.", FONT_SMALL, u->t.text_faint, ALIGN_LEFT);
		break;
	case TOOL_GRADIENT: {
		static const char *types[] = { "Linear", "Radial", "Angle", "Reflected", "Diamond" };
		int t = (int)s->grad.type;
		x = label_at(a, x, bar, "Type:");
		if (ui_dropdown(u, uid("opt.gtype", 0), field_at(a, &x, bar, S(u, 100)), types, 5, &t, NULL)) s->grad.type = (GradientType)t;
		x = label_at(a, x, bar, "Mode:");
		blend_dropdown(a, uid("opt.gmode", 0), field_at(a, &x, bar, S(u, 130)), &s->grad.mode, false);
		float op = s->grad.opacity * 100;
		x = label_at(a, x, bar, "Opacity:");
		if (ui_number(u, uid("opt.gop", 0), field_at(a, &x, bar, S(u, 58)), &op, 1, 100, 0.5f, "%", 0)) s->grad.opacity = op / 100;
		ui_checkbox(u, uid("opt.grev", 0), rect_xywh(x, bar.y0, S(u, 80), rect_h(bar)), "Reverse", &s->grad.reverse);
		x += S(u, 86);
		ui_checkbox(u, uid("opt.gdith", 0), rect_xywh(x, bar.y0, S(u, 80), rect_h(bar)), "Dither", &s->grad.dither);
		break;
	}
	case TOOL_BUCKET: {
		x = label_at(a, x, bar, "Mode:");
		blend_dropdown(a, uid("opt.bmode", 0), field_at(a, &x, bar, S(u, 130)), &s->bucket.mode, false);
		float op = s->bucket.opacity * 100;
		x = label_at(a, x, bar, "Opacity:");
		if (ui_number(u, uid("opt.bop", 0), field_at(a, &x, bar, S(u, 58)), &op, 1, 100, 0.5f, "%", 0)) s->bucket.opacity = op / 100;
		x = label_at(a, x, bar, "Tolerance:");
		ui_number(u, uid("opt.btol", 0), field_at(a, &x, bar, S(u, 52)), &s->bucket.tolerance, 0, 255, 0.5f, NULL, 0);
		ui_checkbox(u, uid("opt.baa", 0), rect_xywh(x, bar.y0, S(u, 86), rect_h(bar)), "Anti-alias", &s->bucket.antialias);
		x += S(u, 94);
		ui_checkbox(u, uid("opt.bcont", 0), rect_xywh(x, bar.y0, S(u, 96), rect_h(bar)), "Contiguous", &s->bucket.contiguous);
		x += S(u, 104);
		ui_checkbox(u, uid("opt.ball", 0), rect_xywh(x, bar.y0, S(u, 90), rect_h(bar)), "All Layers", &s->bucket.all_layers);
		break;
	}
	case TOOL_EYEDROPPER: {
		static const char *samples[] = { "Current Layer", "All Layers" };
		int v = s->sample_all ? 1 : 0;
		x = label_at(a, x, bar, "Sample:");
		if (ui_dropdown(u, uid("opt.sample", 0), field_at(a, &x, bar, S(u, 130)), samples, 2, &v, NULL)) s->sample_all = v == 1;
		break;
	}
	case TOOL_HAND: case TOOL_ZOOM: {
		int bw = S(u, 96), h = S(u, 26);
		if (ui_text_button(u, uid("opt.100", 0), rect_xywh(x, (bar.y0 + bar.y1 - h) / 2, bw, h), "100%", false, s->doc != NULL)) app_command(a, "view.actual");
		x += bw + S(u, 8);
		if (ui_text_button(u, uid("opt.fit", 0), rect_xywh(x, (bar.y0 + bar.y1 - h) / 2, bw, h), "Fit Screen", false, s->doc != NULL)) app_command(a, "view.fit");
		break;
	}
	default:
		break;
	}
}

/* ---------------- toolbar ---------------- */

static void draw_toolbar(App *a, Rect r) {
	Ui *u = &a->ui;
	Session *s = &a->s;
	fill_rect(&u->fb, r, u->t.chrome);
	fill_rect(&u->fb, rect_make(r.x1 - imax(1, S(u, 1)), r.y0, r.x1, r.y1), u->t.separator);
	static const int rows[][2] = {
		{ TOOL_MOVE, -1 }, { -2, -2 },
		{ TOOL_RECT_MARQUEE, TOOL_LASSO }, { TOOL_ELLIPSE_MARQUEE, TOOL_POLY_LASSO }, { -2, -2 },
		{ TOOL_EYEDROPPER, -1 }, { -2, -2 },
		{ TOOL_BRUSH, TOOL_PENCIL }, { TOOL_ERASER, -1 }, { -2, -2 },
		{ TOOL_GRADIENT, TOOL_BUCKET }, { -2, -2 },
		{ TOOL_HAND, TOOL_ZOOM },
	};
	int bs = S(u, 30), gap = S(u, 3);
	int x0 = r.x0 + (rect_w(r) - 2 * bs - gap) / 2;
	int y = r.y0 + S(u, 10);
	for (size_t i = 0; i < sizeof rows / sizeof rows[0]; i++) {
		if (rows[i][0] == -2) {
			fill_rect(&u->fb, rect_make(r.x0 + S(u, 12), y + S(u, 4), r.x1 - S(u, 12), y + S(u, 4) + imax(1, S(u, 1))), u->t.field_border);
			y += S(u, 9);
			continue;
		}
		for (int c = 0; c < 2; c++) {
			int t = rows[i][c];
			if (t < 0) continue;
			Rect br = rect_xywh(x0 + c * (bs + gap), y, bs, bs);
			if (ui_icon_button(u, uid("tool", t), br, tool_icon((Tool)t), s->tool == (Tool)t, true)) session_set_tool(s, (Tool)t);
			if (ui_hover(u, br)) {
				char tip[96];
				snprintf(tip, sizeof tip, "%s (%s)", tool_name((Tool)t), tool_key((Tool)t));
				snprintf(s->status, sizeof s->status, "%s", tip);
			}
		}
		y += bs + gap;
	}
	/* foreground / background chips */
	y += S(u, 10);
	int cs = S(u, 26);
	Rect bg = rect_xywh(x0 + S(u, 18), y + S(u, 14), cs, cs);
	Rect fg = rect_xywh(x0 + S(u, 4), y, cs, cs);
	fill_rect(&u->fb, bg, color_f(s->bg));
	stroke_rrect(&u->fb, bg, 0, 1, u->t.field_border);
	fill_rect(&u->fb, fg, color_f(s->fg));
	stroke_rrect(&u->fb, rect_make(fg.x0 - 1, fg.y0 - 1, fg.x1 + 1, fg.y1 + 1), 0, 1, a->color_target == 0 ? u->t.text : u->t.field_border);
	if (ui_clicked(u, uid("chip.fg", 0), fg)) a->color_target = 0;
	else if (ui_clicked(u, uid("chip.bg", 0), bg)) a->color_target = 1;
	if (u->dbl && (ui_hover(u, fg) || ui_hover(u, bg))) {
		/* double-click: the system colour picker */
		float *c = ui_hover(u, fg) ? s->fg : s->bg;
		static COLORREF custom[16];
		CHOOSECOLORW cc = { sizeof cc };
		cc.hwndOwner = a->hwnd;
		cc.rgbResult = RGB((int)(c[0] * 255 + 0.5f), (int)(c[1] * 255 + 0.5f), (int)(c[2] * 255 + 0.5f));
		cc.lpCustColors = custom;
		cc.Flags = CC_FULLOPEN | CC_RGBINIT;
		if (ChooseColorW(&cc)) {
			c[0] = GetRValue(cc.rgbResult) / 255.0f;
			c[1] = GetGValue(cc.rgbResult) / 255.0f;
			c[2] = GetBValue(cc.rgbResult) / 255.0f;
		}
		u->down = false;
	}
	int ys = bg.y1 + S(u, 8);
	Rect sw = rect_xywh(x0, ys, S(u, 24), S(u, 22)), df = rect_xywh(x0 + S(u, 30), ys, S(u, 24), S(u, 22));
	if (ui_icon_button(u, uid("chip.swap", 0), sw, "arrow-left-right", false, true)) swap_colors(s);
	if (ui_icon_button(u, uid("chip.def", 0), df, "contrast", false, true)) default_colors(s);
}

/* ---------------- dock panels ---------------- */

static Rect panel_header(App *a, Rect r, const char **tabs, int ntabs, int sel) {
	Ui *u = &a->ui;
	Rect h = rect_make(r.x0, r.y0, r.x1, r.y0 + S(u, 28));
	fill_rect(&u->fb, h, u->t.tab_strip);
	int x = h.x0;
	for (int i = 0; i < ntabs; i++) {
		int w = text_width(FONT_MEDIUM, tabs[i]) + S(u, 24);
		ui_tab(u, rect_make(x, h.y0, x + w, h.y1), tabs[i], i == sel);
		x += w;
	}
	ui_icon(u, "ellipsis", h.x1 - S(u, 16), (h.y0 + h.y1) / 2, S(u, 14), u->t.text_faint);
	return rect_make(r.x0, h.y1, r.x1, r.y1);
}

static void sync_hsv(App *a) {
	float *c = a->color_target == 0 ? a->s.fg : a->s.bg;
	float rgbv[3];
	hsv_to_rgb(a->hsv, rgbv);
	if (fabsf(rgbv[0] - c[0]) > 1e-3f || fabsf(rgbv[1] - c[1]) > 1e-3f || fabsf(rgbv[2] - c[2]) > 1e-3f) {
		float h = a->hsv[0];
		rgb_to_hsv(c, a->hsv);
		if (a->hsv[1] <= 0 || a->hsv[2] <= 0) a->hsv[0] = h; /* keep the hue on greys */
	}
}

static const uint32_t SWATCHES[] = {
	0x000000, 0x404040, 0x808080, 0xC0C0C0, 0xFFFFFF, 0xED1C24, 0xF26522, 0xFFF200, 0x8DC63F, 0x00A651, 0x00A99D, 0x00AEEF,
	0x0072BC, 0x2E3192, 0x662D91, 0x92278F, 0xEC008C, 0xED145B, 0x8C6239, 0xC69C6D, 0xF5D0A9, 0x754C24, 0x3C2415, 0xFFE4C4,
};

static int g_color_tab;

static void draw_color_panel(App *a, Rect r) {
	Ui *u = &a->ui;
	const char *tabs[] = { "Color", "Swatches" };
	Rect hdr = rect_make(r.x0, r.y0, r.x1, r.y0 + S(u, 28));
	Rect body = panel_header(a, r, tabs, 2, g_color_tab);
	int tx = hdr.x0;
	for (int i = 0; i < 2; i++) {
		int w = text_width(FONT_MEDIUM, tabs[i]) + S(u, 24);
		if (ui_clicked(u, uid("ctab", i), rect_make(tx, hdr.y0, tx + w, hdr.y1))) g_color_tab = i;
		tx += w;
	}
	fill_rect(&u->fb, body, u->t.card);
	float *c = a->color_target == 0 ? a->s.fg : a->s.bg;
	if (g_color_tab == 1) {
		int cs = S(u, 22), gap = S(u, 4);
		int cols = imax(1, (rect_w(body) - S(u, 20)) / (cs + gap));
		for (int i = 0; i < (int)(sizeof SWATCHES / sizeof SWATCHES[0]); i++) {
			Rect sr = rect_xywh(body.x0 + S(u, 10) + (i % cols) * (cs + gap), body.y0 + S(u, 10) + (i / cols) * (cs + gap), cs, cs);
			uint32_t v = SWATCHES[i];
			fill_rect(&u->fb, sr, rgb((v >> 16) & 255, (v >> 8) & 255, v & 255));
			if (ui_hover(u, sr)) stroke_rrect(&u->fb, sr, 0, 1, u->t.text);
			if (ui_clicked(u, uid("swatch", i), sr)) {
				c[0] = ((v >> 16) & 255) / 255.0f; c[1] = ((v >> 8) & 255) / 255.0f; c[2] = (v & 255) / 255.0f; c[3] = 1;
			}
		}
		return;
	}
	if (!a->hsv_drag) sync_hsv(a);
	int pad = S(u, 10);
	/* fg/bg chips */
	int cs = S(u, 24);
	Rect bgc = rect_xywh(body.x0 + pad + S(u, 12), body.y0 + pad + S(u, 12), cs, cs);
	Rect fgc = rect_xywh(body.x0 + pad, body.y0 + pad, cs, cs);
	fill_rect(&u->fb, bgc, color_f(a->s.bg));
	stroke_rrect(&u->fb, bgc, 0, 1, a->color_target == 1 ? u->t.text : u->t.field_border);
	fill_rect(&u->fb, fgc, color_f(a->s.fg));
	stroke_rrect(&u->fb, fgc, 0, 1, a->color_target == 0 ? u->t.text : u->t.field_border);
	if (ui_clicked(u, uid("cp.fg", 0), fgc)) a->color_target = 0;
	else if (ui_clicked(u, uid("cp.bg", 0), bgc)) a->color_target = 1;
	/* saturation/value square + hue strip */
	int sx0 = bgc.x1 + S(u, 14);
	int hue_w = S(u, 14);
	Rect sq = rect_make(sx0, body.y0 + pad, body.x1 - pad - hue_w - S(u, 8), body.y1 - pad - S(u, 30));
	Rect hue = rect_make(sq.x1 + S(u, 8), sq.y0, sq.x1 + S(u, 8) + hue_w, sq.y1);
	if (rect_w(sq) < 10 || rect_h(sq) < 10) return;
	float base[3], hh[3] = { a->hsv[0], 1, 1 };
	hsv_to_rgb(hh, base);
	GdiFlush();
	for (int y = sq.y0; y < sq.y1; y++) {
		float v = 1.0f - (float)(y - sq.y0) / (rect_h(sq) - 1);
		uint32_t *row = u->fb.px + (size_t)y * u->fb.w;
		for (int x = sq.x0; x < sq.x1; x++) {
			float sat = (float)(x - sq.x0) / (rect_w(sq) - 1);
			float rr = v * (1 - sat + sat * base[0]), gg = v * (1 - sat + sat * base[1]), bb = v * (1 - sat + sat * base[2]);
			row[x] = rgb((int)(rr * 255 + 0.5f), (int)(gg * 255 + 0.5f), (int)(bb * 255 + 0.5f));
		}
	}
	for (int y = hue.y0; y < hue.y1; y++) {
		float hv[3] = { 1.0f - (float)(y - hue.y0) / rect_h(hue), 1, 1 }, cc[3];
		hsv_to_rgb(hv, cc);
		fill_rect(&u->fb, rect_make(hue.x0, y, hue.x1, y + 1), rgb((int)(cc[0] * 255), (int)(cc[1] * 255), (int)(cc[2] * 255)));
	}
	/* markers */
	float mx = sq.x0 + a->hsv[1] * (rect_w(sq) - 1), my = sq.y0 + (1 - a->hsv[2]) * (rect_h(sq) - 1);
	stroke_circle(&u->fb, mx, my, 5 * u->sc, 1.5f, rgb(0, 0, 0));
	stroke_circle(&u->fb, mx, my, 4 * u->sc, 1.2f, rgb(255, 255, 255));
	int hy = hue.y0 + (int)((1 - a->hsv[0]) * rect_h(hue));
	fill_rect(&u->fb, rect_make(hue.x0 - S(u, 2), hy - 1, hue.x1 + S(u, 2), hy + 1), rgb(255, 255, 255));
	uint32_t sq_id = uid("cp.sq", 0), hue_id = uid("cp.hue", 0);
	if (u->pressed && !u->press_consumed && ui_hover(u, sq)) u->active = sq_id;
	if (u->pressed && !u->press_consumed && ui_hover(u, hue)) u->active = hue_id;
	a->hsv_drag = false;
	if (u->down && (u->active == sq_id || u->active == hue_id)) {
		if (u->active == sq_id) {
			a->hsv[1] = fclamp((float)(u->mx - sq.x0) / (rect_w(sq) - 1), 0, 1);
			a->hsv[2] = 1 - fclamp((float)(u->my - sq.y0) / (rect_h(sq) - 1), 0, 1);
		} else {
			a->hsv[0] = fclamp(1 - (float)(u->my - hue.y0) / rect_h(hue), 0, 0.9999f);
		}
		hsv_to_rgb(a->hsv, c);
		c[3] = 1;
		a->hsv_drag = true;
	}
	/* hex readout */
	char hex[16];
	snprintf(hex, sizeof hex, "#%02X%02X%02X", (int)(c[0] * 255 + 0.5f), (int)(c[1] * 255 + 0.5f), (int)(c[2] * 255 + 0.5f));
	Rect hr = rect_make(sq.x0, sq.y1 + S(u, 6), sq.x0 + S(u, 90), sq.y1 + S(u, 28));
	fill_rrect(&u->fb, hr, u->t.radius_sm, u->t.field);
	draw_text(&u->fb, rect_make(hr.x0 + S(u, 8), hr.y0, hr.x1, hr.y1), hex, FONT_BODY, u->t.text, ALIGN_LEFT);
	char rgbtxt[48];
	snprintf(rgbtxt, sizeof rgbtxt, "R %d  G %d  B %d", (int)(c[0] * 255 + 0.5f), (int)(c[1] * 255 + 0.5f), (int)(c[2] * 255 + 0.5f));
	draw_text(&u->fb, rect_make(hr.x1 + S(u, 10), hr.y0, body.x1 - pad, hr.y1), rgbtxt, FONT_SMALL, u->t.text_faint, ALIGN_LEFT);
}

static int g_hist_scroll;

static void draw_history_panel(App *a, Rect r) {
	Ui *u = &a->ui;
	Session *s = &a->s;
	const char *tabs[] = { "History" };
	Rect body = panel_header(a, r, tabs, 1, 0);
	fill_rect(&u->fb, body, u->t.card);
	if (!s->doc) return;
	int rh = S(u, 24);
	int visible = imax(1, rect_h(body) / rh);
	/* keep the current state in view */
	if (s->hist_pos < g_hist_scroll) g_hist_scroll = s->hist_pos;
	if (s->hist_pos >= g_hist_scroll + visible) g_hist_scroll = s->hist_pos - visible + 1;
	if (ui_hover(u, body) && u->wheel != 0) {
		g_hist_scroll -= u->wheel > 0 ? 2 : -2;
		u->wheel = 0;
	}
	g_hist_scroll = iclamp(g_hist_scroll, 0, imax(0, s->nhist - visible));
	fb_set_clip(&u->fb, body);
	for (int i = g_hist_scroll; i < s->nhist && i < g_hist_scroll + visible + 1; i++) {
		Rect row = rect_xywh(body.x0, body.y0 + (i - g_hist_scroll) * rh, rect_w(body), rh);
		bool cur = i == s->hist_pos;
		if (cur) fill_rect(&u->fb, row, u->t.row_selected);
		else if (ui_hover(u, row)) fill_rect(&u->fb, row, u->t.hover);
		Color tc = i > s->hist_pos ? u->t.text_faint : u->t.text;
		if (i == 0) ui_icon(u, "image", row.x0 + S(u, 16), (row.y0 + row.y1) / 2, S(u, 14), tc);
		draw_text(&u->fb, rect_make(row.x0 + S(u, 32), row.y0, row.x1 - S(u, 8), row.y1), i == 0 ? (s->doc->name) : s->hist[i].label, FONT_BODY, tc, ALIGN_LEFT);
		if (ui_clicked(u, uid("hist", i), row)) history_jump(s, i);
	}
	fb_reset_clip(&u->fb);
}

static void draw_thumb(App *a, Rect r, const Layer *l) {
	PC_ZONE_BEGIN("ui.thumbnail", CAT_UI);
	Ui *u = &a->ui;
	Document *d = a->s.doc;
	if (l->kind != LAYER_RASTER) { /* an adjustment layer has no pixels to show, only its kind */
		fill_rect(&u->fb, r, u->t.field);
		stroke_rrect(&u->fb, rect_make(r.x0 - 1, r.y0 - 1, r.x1 + 1, r.y1 + 1), 0, 1, u->t.field_border);
		ui_icon(u, "adjustment-layer", (r.x0 + r.x1) / 2, (r.y0 + r.y1) / 2, imin(rect_w(r), rect_h(r)) * 2 / 3, u->t.text_dim);
		PC_ZONE_END();
		return;
	}
	double sc = fmin((double)rect_w(r) / d->w, (double)rect_h(r) / d->h);
	int tw = imax(1, (int)(d->w * sc)), th = imax(1, (int)(d->h * sc));
	Rect t = rect_xywh(r.x0 + (rect_w(r) - tw) / 2, r.y0 + (rect_h(r) - th) / 2, tw, th);
	GdiFlush();
	Rect c = rect_isect(t, u->fb.clip);
	for (int y = c.y0; y < c.y1; y++)
		for (int x = c.x0; x < c.x1; x++) {
			int dx = (int)((x - t.x0 + 0.5) / sc), dy = (int)((y - t.y0 + 0.5) / sc);
			float px[4];
			surface_read_rgba(&l->pixels, imin(dx, d->w - 1), imin(dy, d->h - 1), px);
			int chk = (((x - t.x0) / 4 + (y - t.y0) / 4) & 1) ? 204 : 255;
			int out[3];
			for (int k = 0; k < 3; k++) out[k] = (int)((fclamp(px[k], 0, 1) * px[3] + (1 - px[3]) * chk / 255.0f) * 255 + 0.5f);
			u->fb.px[(size_t)y * u->fb.w + x] = rgb(out[0], out[1], out[2]);
		}
	stroke_rrect(&u->fb, rect_make(t.x0 - 1, t.y0 - 1, t.x1 + 1, t.y1 + 1), 0, 1, u->t.field_border);
	PC_COUNT(C_THUMB_PIXELS, (int64_t)rect_w(c) * rect_h(c));
	PC_ZONE_END();
}

static void draw_mask_thumb(App *a, Rect r, const Layer *l);

/* One row of the layer list: visibility, thumbnail, mask thumbnail, name and locks. */
static void draw_layer_row(App *a, Rect list, Rect row, int i, int rh) {
	Ui *u = &a->ui;
	Session *s = &a->s;
	Document *d = s->doc;
	Layer *l = &d->layers[i];
	bool hov = ui_hover(u, row) && rect_contains(list, u->mx, u->my);
	if (i == d->active) fill_rect(&u->fb, row, u->t.row_selected);
	else if (hov) fill_rect(&u->fb, row, u->t.hover);
	Rect eye = rect_xywh(row.x0 + S(u, 6), row.y0 + (rh - S(u, 24)) / 2, S(u, 24), S(u, 24));
	if (ui_icon_button(u, uid("lp.eye", (int)l->id), eye, l->visible ? "eye" : "eye-off", false, true)) layer_set_visible(s, i, !l->visible);
	int indent = l->clipped ? S(u, 14) : 0;
	if (l->clipped) ui_icon(u, "clip-below", eye.x1 + S(u, 10), (row.y0 + row.y1) / 2, S(u, 12), u->t.text_dim);
	Rect th = rect_xywh(eye.x1 + S(u, 8) + indent, row.y0 + S(u, 4), rh - S(u, 8), rh - S(u, 8));
	draw_thumb(a, th, l);
	Rect mth = th;
	if (l->has_mask) { /* the mask sits next to the pixels; a click switches what the brush paints */
		mth = rect_xywh(th.x1 + S(u, 4), th.y0, rect_w(th), rect_h(th));
		draw_mask_thumb(a, mth, l);
		if (u->pressed && !u->press_consumed && ui_hover(u, mth)) {
			layer_select(s, i);
			if (u->mods & KMOD_SHIFT) layer_toggle_mask(s);
			else s->mask_edit = !s->mask_edit;
			u->press_consumed = true;
		} else if (u->pressed && !u->press_consumed && ui_hover(u, th)) { /* back to the pixels */
			layer_select(s, i);
			s->mask_edit = false;
			u->press_consumed = true;
		}
	} else if (u->pressed && !u->press_consumed && ui_hover(u, th)) {
		layer_select(s, i);
		s->mask_edit = false;
		u->press_consumed = true;
	}
	Rect nr = rect_make(mth.x1 + S(u, 10), row.y0, row.x1 - S(u, 30), row.y1);
	if (a->rename_index == i && u->focus == uid("lp.rename", 0)) {
		bool done;
		Rect er = rect_make(nr.x0, row.y0 + S(u, 8), nr.x1, row.y1 - S(u, 8));
		ui_text_field(u, uid("lp.rename", 0), er, a->rename_buf, sizeof a->rename_buf, &done);
		if (done) layer_rename(s, i, a->rename_buf);
	} else {
		draw_text(&u->fb, nr, l->name, FONT_BODY, u->t.text, ALIGN_LEFT);
		if (u->dbl && (ui_hover(u, nr) || ui_hover(u, th)) && !l->is_background) {
			if (l->kind == LAYER_ADJUSTMENT && ui_hover(u, th)) { /* the thumbnail shows its Properties */
				layer_select(s, i);
				a->show_props = true;
				a->props_tab = 0;
			} else {
				a->rename_index = i;
				snprintf(a->rename_buf, sizeof a->rename_buf, "%s", l->name);
				u->focus = uid("lp.rename", 0);
				snprintf(u->edit, sizeof u->edit, "%s", l->name);
				u->edit_fresh = true;
				u->edit_commit = u->edit_cancel = false;
			}
		}
	}
	if (l->locks.all || l->locks.pixels || l->locks.position || l->locks.transparent || l->is_background)
		ui_icon(u, "lock", row.x1 - S(u, 16), (row.y0 + row.y1) / 2, S(u, 13), u->t.text_dim);
	if (u->pressed && !u->press_consumed && hov && !ui_hover(u, eye)) {
		layer_select(s, i);
		a->drag_layer = i;
		a->layer_dragging = false;
		u->active = uid("lp.row", 0);
	}
}

/* Dragging a row reorders the layer: the insertion line follows the pointer. */
static void layers_drag(App *a, Rect list, int rh) {
	Ui *u = &a->ui;
	Session *s = &a->s;
	Document *d = s->doc;
	if (u->active == uid("lp.row", 0) && u->down) {
		if (abs(u->my - u->press_y) > S(u, 6)) a->layer_dragging = true;
		if (a->layer_dragging) {
			int k = iclamp((u->my - list.y0 + a->layer_scroll + rh / 2) / rh, 0, d->nlayers);
			int yline = list.y0 + k * rh - a->layer_scroll;
			fill_rect(&u->fb, rect_make(list.x0, yline - S(u, 1), list.x1, yline + S(u, 1)), u->t.accent);
			a->drag_target = d->nlayers - k; /* insertion index counted from the bottom */
		}
	}
	if (u->released && u->active == uid("lp.row", 0) && a->layer_dragging) {
		int from = a->drag_layer, to = a->drag_target;
		if (to > from) to--;
		layer_reorder(s, from, to);
		a->layer_dragging = false;
	}
}

/* The mask stacked next to its layer's thumbnail, as in Photoshop; a disabled mask is dimmed. */
static void draw_mask_thumb(App *a, Rect r, const Layer *l) {
	Ui *u = &a->ui;
	Document *d = a->s.doc;
	PC_ZONE_BEGIN("ui.mask_thumbnail", CAT_UI);
	fill_rect(&u->fb, r, u->t.field);
	Rect c = rect_isect(r, u->fb.clip);
	for (int y = c.y0; y < c.y1; y++) {
		int dy = (int)((y - r.y0) * (double)d->h / rect_h(r));
		for (int x = c.x0; x < c.x1; x++) {
			int dx = (int)((x - r.x0) * (double)d->w / rect_w(r));
			float v = surface_sample0(&l->mask, imin(dx, d->w - 1), imin(dy, d->h - 1));
			if (!l->mask_enabled) v = v * 0.45f + 0.3f;
			int g = (int)(fclamp(v, 0, 1) * 255 + 0.5f);
			u->fb.px[(size_t)y * u->fb.w + x] = rgb(g, g, g);
		}
	}
	bool editing = a->s.mask_edit && d->nlayers && &d->layers[d->active] == l;
	stroke_rrect(&u->fb, rect_make(r.x0 - 1, r.y0 - 1, r.x1 + 1, r.y1 + 1), 0, fmax2(1, u->sc),
		editing ? u->t.accent : u->t.field_border);
	if (!l->mask_enabled) ui_icon(u, "ban", (r.x0 + r.x1) / 2, (r.y0 + r.y1) / 2, imin(rect_w(r), rect_h(r)) * 2 / 3, u->t.text_dim);
	PC_COUNT(C_THUMB_PIXELS, (int64_t)rect_w(c) * rect_h(c));
	PC_ZONE_END();
}

static void draw_layers_panel(App *a, Rect r) {
	Ui *u = &a->ui;
	Session *s = &a->s;
	const char *tabs[] = { "Layers", "Channels", "Paths" };
	Rect body = panel_header(a, r, tabs, 3, 0);
	fill_rect(&u->fb, body, u->t.card);
	Document *d = s->doc;
	if (!d) return;
	Layer *al = doc_active(d);
	int pad = S(u, 8), fh = S(u, 24);
	int y = body.y0 + pad;
	/* blend mode + opacity */
	Rect bm = rect_xywh(body.x0 + pad, y, S(u, 140), fh);
	BlendMode mode = al->blend;
	if (blend_dropdown(a, uid("lp.blend", 0), bm, &mode, true)) layer_set_blend(s, d->active, mode);
	int ox = bm.x1 + S(u, 12);
	draw_text(&u->fb, rect_make(ox, y, ox + S(u, 60), y + fh), "Opacity:", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	Rect of = rect_make(body.x1 - pad - S(u, 64), y, body.x1 - pad, y + fh);
	float op = al->opacity * 100;
	int res = ui_number(u, uid("lp.op", 0), of, &op, 0, 100, 0.5f, "%", 0);
	if (res) layer_set_opacity(s, d->active, op / 100, res == 2 || !u->down);
	y += fh + S(u, 6);
	/* locks + fill */
	draw_text(&u->fb, rect_make(body.x0 + pad, y, body.x0 + pad + S(u, 40), y + fh), "Lock:", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	const char *lock_icons[4] = { "grid-2x2", "brush", "move", "lock" };
	bool lock_state[4] = { al->locks.transparent, al->locks.pixels, al->locks.position, al->locks.all };
	int lx = body.x0 + pad + S(u, 40);
	for (int i = 0; i < 4; i++) {
		Rect lr = rect_xywh(lx, y, fh, fh);
		if (ui_icon_button(u, uid("lp.lock", i), lr, lock_icons[i], lock_state[i], !al->is_background)) layer_toggle_lock(s, d->active, i);
		lx += fh + S(u, 2);
	}
	draw_text(&u->fb, rect_make(of.x0 - S(u, 40), y, of.x0 - S(u, 4), y + fh), "Fill:", FONT_BODY, u->t.text_dim, ALIGN_RIGHT);
	Rect ff = rect_make(of.x0, y, of.x1, y + fh);
	float fl = al->fill_opacity * 100;
	res = ui_number(u, uid("lp.fill", 0), ff, &fl, 0, 100, 0.5f, "%", 0);
	if (res) layer_set_fill(s, d->active, fl / 100, res == 2 || !u->down);
	y += fh + S(u, 8);
	fill_rect(&u->fb, rect_make(body.x0, y - 1, body.x1, y), u->t.separator);
	/* layer list (top layer first) */
	int footer_h = S(u, 32);
	Rect list = rect_make(body.x0, y, body.x1, body.y1 - footer_h);
	int rh = S(u, 40);
	int total = d->nlayers * rh;
	if (ui_hover(u, list) && u->wheel != 0) { a->layer_scroll -= (int)(u->wheel * rh); u->wheel = 0; }
	a->layer_scroll = iclamp(a->layer_scroll, 0, imax(0, total - rect_h(list)));
	fb_set_clip(&u->fb, list);
	for (int k = 0; k < d->nlayers; k++) {
		int i = d->nlayers - 1 - k;
		Rect row = rect_xywh(list.x0, list.y0 + k * rh - a->layer_scroll, rect_w(list), rh);
		if (row.y1 < list.y0 || row.y0 > list.y1) continue;
		draw_layer_row(a, list, row, i, rh);
	}
	layers_drag(a, list, rh);
	fb_reset_clip(&u->fb);
	/* footer */
	Rect ft = rect_make(body.x0, body.y1 - footer_h, body.x1, body.y1);
	fill_rect(&u->fb, rect_make(ft.x0, ft.y0, ft.x1, ft.y0 + 1), u->t.separator);
	struct { const char *icon, *cmd; } btns[] = {
		{ "clip-below", "layer.clippingMask" }, { "copy", "layer.duplicate" }, { "square-plus", "layer.new" }, { "trash", "layer.delete" },
	};
	int bx = ft.x1 - S(u, 8);
	for (int i = (int)(sizeof btns / sizeof btns[0]) - 1; i >= 0; i--) {
		Rect br = rect_xywh(bx - S(u, 26), ft.y0 + (footer_h - S(u, 26)) / 2, S(u, 26), S(u, 26));
		if (ui_icon_button(u, uid("lp.foot", i), br, btns[i].icon, false, cmd_enabled(s, btns[i].cmd))) app_command(a, btns[i].cmd);
		bx -= S(u, 30);
	}
	/* then, leftwards as in PhotoCraft's footer: the adjustment menu and Add a mask */
	int by = ft.y0 + (footer_h - S(u, 26)) / 2;
	app_adjustment_menu_button(a, rect_xywh(bx - S(u, 26), by, S(u, 26), S(u, 26)));
	bx -= S(u, 30);
	if (ui_icon_button(u, uid("lp.mask", 0), rect_xywh(bx - S(u, 26), by, S(u, 26), S(u, 26)), "layer-mask", false, cmd_enabled(s, "layer.mask.revealAll")))
		app_command(a, "layer.mask.revealAll");
}

/* Properties | Adjustments, between Color and History (PhotoCraft's Pro dock order). */
static void draw_props_group(App *a, Rect r) {
	Ui *u = &a->ui;
	const char *tabs[] = { "Properties", "Adjustments" };
	Rect hdr = rect_make(r.x0, r.y0, r.x1, r.y0 + S(u, 28));
	Rect body = panel_header(a, r, tabs, 2, a->props_tab);
	int tx = hdr.x0;
	for (int i = 0; i < 2; i++) {
		int w = text_width(FONT_MEDIUM, tabs[i]) + S(u, 24);
		if (ui_clicked(u, uid("ptab", i), rect_make(tx, hdr.y0, tx + w, hdr.y1))) a->props_tab = i;
		tx += w;
	}
	app_draw_properties_panel(a, body);
}

static void draw_dock(App *a, Rect strip, Rect dock) {
	Ui *u = &a->ui;
	fill_rect(&u->fb, strip, u->t.chrome);
	fill_rect(&u->fb, rect_make(strip.x0, strip.y0, strip.x0 + imax(1, S(u, 1)), strip.y1), u->t.separator);
	struct { const char *icon; bool *flag; } icons[] = {
		{ "palette", &g_show_color }, { "sliders-horizontal", &a->show_props }, { "clock", &g_show_history }, { "layers", &g_show_layers },
	};
	int y = strip.y0 + S(u, 8);
	for (int i = 0; i < 4; i++) {
		Rect r = rect_xywh(strip.x0 + (rect_w(strip) - S(u, 30)) / 2, y, S(u, 30), S(u, 30));
		if (ui_icon_button(u, uid("strip", i), r, icons[i].icon, *icons[i].flag, true)) *icons[i].flag = !*icons[i].flag;
		y += S(u, 36);
	}
	fill_rect(&u->fb, dock, u->t.dock);
	int gap = S(u, 2);
	int ch = g_show_color ? S(u, 200) : 0, hh = g_show_history ? S(u, 150) : 0;
	int y0 = dock.y0;
	if (g_show_color) { PC_ZONE_BEGIN("ui.color_panel", CAT_UI); draw_color_panel(a, rect_make(dock.x0, y0, dock.x1, y0 + ch)); PC_ZONE_END(); y0 += ch + gap; }
	if (a->show_props) {
		int ph = (g_show_history || g_show_layers) ? S(u, 250) : dock.y1 - y0; /* PhotoCraft's default height */
		draw_props_group(a, rect_make(dock.x0, y0, dock.x1, y0 + ph));
		y0 += ph + gap;
	}
	if (g_show_history) {
		int h = g_show_layers ? hh : dock.y1 - y0;
		PC_ZONE_BEGIN("ui.history_panel", CAT_UI);
		draw_history_panel(a, rect_make(dock.x0, y0, dock.x1, y0 + h));
		PC_ZONE_END();
		y0 += h + gap;
	}
	if (g_show_layers) { PC_ZONE_BEGIN("ui.layers_panel", CAT_UI); draw_layers_panel(a, rect_make(dock.x0, y0, dock.x1, dock.y1)); PC_ZONE_END(); }
}

/* ---------------- status bar, tab, start screen, dialog ---------------- */

static void draw_status(App *a, Rect r) {
	Ui *u = &a->ui;
	Session *s = &a->s;
	fill_rect(&u->fb, r, u->t.chrome);
	fill_rect(&u->fb, rect_make(r.x0, r.y0, r.x1, r.y0 + imax(1, S(u, 1))), u->t.separator);
	if (!s->doc) {
		draw_text(&u->fb, rect_make(r.x0 + S(u, 12), r.y0, r.x1, r.y1), s->status, FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
		return;
	}
	int x = r.x0 + S(u, 8);
	float zp = (float)(a->zoom * 100);
	Rect zf = rect_xywh(x, r.y0 + S(u, 2), S(u, 64), rect_h(r) - S(u, 4));
	if (ui_number(u, uid("st.zoom", 0), zf, &zp, 1, 6400, 0.5f, "%", 1) == 2)
		app_zoom_at(a, zp / 100.0, (a->canvas_r.x0 + a->canvas_r.x1) / 2, (a->canvas_r.y0 + a->canvas_r.y1) / 2, true);
	x = zf.x1 + S(u, 14);
	char buf[300];
	snprintf(buf, sizeof buf, "%s \xC2\xB7 %s", mode_name(s->doc->mode), sample_name(s->doc->depth));
	int w = text_width(FONT_SMALL, buf);
	draw_text(&u->fb, rect_make(x, r.y0, x + w + 4, r.y1), buf, FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
	x += w + S(u, 20);
	snprintf(buf, sizeof buf, "%d \xC3\x97 %d px", s->doc->w, s->doc->h);
	w = text_width(FONT_SMALL, buf);
	draw_text(&u->fb, rect_make(x, r.y0, x + w + 4, r.y1), buf, FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
	x += w + S(u, 20);
	snprintf(buf, sizeof buf, "%d layer%s", s->doc->nlayers, s->doc->nlayers == 1 ? "" : "s");
	w = text_width(FONT_SMALL, buf);
	draw_text(&u->fb, rect_make(x, r.y0, x + w + 4, r.y1), buf, FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
	x += w + S(u, 20);
	if (rect_contains(a->canvas_r, u->mx, u->my)) {
		snprintf(buf, sizeof buf, "X %d  Y %d", (int)floor(to_doc_x(a, u->mx + 0.5)), (int)floor(to_doc_y(a, u->my + 0.5)));
		w = text_width(FONT_SMALL, buf);
		draw_text(&u->fb, rect_make(x, r.y0, x + w + 4, r.y1), buf, FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
		x += w + S(u, 20);
	}
	draw_text(&u->fb, rect_make(x, r.y0, r.x1 - S(u, 110), r.y1), s->status, FONT_SMALL, u->t.text_faint, ALIGN_LEFT);
	snprintf(buf, sizeof buf, "frame %.1f ms", a->frame_ms);
	draw_text(&u->fb, rect_make(r.x1 - S(u, 110), r.y0, r.x1 - S(u, 10), r.y1), buf, FONT_SMALL, u->t.text_faint, ALIGN_RIGHT);
}

static void draw_doc_tab(App *a, Rect r) {
	Ui *u = &a->ui;
	Session *s = &a->s;
	fill_rect(&u->fb, r, u->t.chrome);
	if (!s->doc) return;
	Layer *l = doc_active(s->doc);
	char t[400];
	snprintf(t, sizeof t, "%s @ %.3g%% (%s, %s/%d)%s", s->doc->name, a->zoom * 100, l ? l->name : "",
		s->doc->mode == MODE_RGB ? "RGB" : mode_name(s->doc->mode), s->doc->depth == SAMPLE_U8 ? 8 : s->doc->depth == SAMPLE_U16 ? 16 : 32, s->modified ? "*" : "");
	int w = imin(text_width(FONT_BODY, t) + S(u, 46), rect_w(r));
	Rect tab = rect_make(r.x0, r.y0, r.x0 + w, r.y1);
	fill_rect(&u->fb, tab, u->t.canvas);
	Rect x = rect_xywh(tab.x0 + S(u, 6), tab.y0 + (rect_h(tab) - S(u, 20)) / 2, S(u, 20), S(u, 20));
	if (ui_icon_button(u, uid("tab.close", 0), x, "x", false, true)) app_command(a, "file.close");
	draw_text(&u->fb, rect_make(x.x1 + S(u, 6), tab.y0, tab.x1 - S(u, 8), tab.y1), t, FONT_BODY, u->t.text, ALIGN_LEFT);
}

static void draw_start(App *a, Rect r) {
	Ui *u = &a->ui;
	fill_rect(&u->fb, r, u->t.canvas);
	int cx = (r.x0 + r.x1) / 2, cy = (r.y0 + r.y1) / 2;
	draw_text(&u->fb, rect_make(r.x0, cy - S(u, 90), r.x1, cy - S(u, 56)), "cphoto", FONT_HEADING, u->t.text, ALIGN_CENTER);
	draw_text(&u->fb, rect_make(r.x0, cy - S(u, 58), r.x1, cy - S(u, 36)), "A port of PhotoCraft's engine and workspace to C", FONT_BODY, u->t.text_faint, ALIGN_CENTER);
	int bw = S(u, 140), bh = S(u, 32);
	if (ui_text_button(u, uid("start.new", 0), rect_xywh(cx - bw - S(u, 6), cy - S(u, 10), bw, bh), "New file", true, true)) app_command(a, "file.new");
	if (ui_text_button(u, uid("start.open", 0), rect_xywh(cx + S(u, 6), cy - S(u, 10), bw, bh), "Open", false, true)) app_command(a, "file.open");
	draw_text(&u->fb, rect_make(r.x0, cy + S(u, 34), r.x1, cy + S(u, 56)), "or drop an image here", FONT_SMALL, u->t.text_faint, ALIGN_CENTER);
}

/* What the filter dialog currently holds. */
static FilterParams filter_params(const App *a) {
	FilterParams p;
	p.kind = (FilterKind)a->filter;
	p.radius = a->f_radius;
	p.amount = a->f_amount;
	p.threshold = a->f_threshold;
	p.gaussian = a->f_gauss != 0;
	p.mono = a->f_mono != 0;
	p.seed = (unsigned)a->f_seed;
	return p;
}

/* Applies the dialog's filter to the active layer, or to its mask when the mask is targeted: read
 * the selection's bounds grown by the kernel, filter, mix by the selection's coverage as the pixel
 * adjustments do, write back (engine.c adjust_layer is the model). */
static void apply_filter(App *a) {
	Session *s = &a->s;
	Document *d = s->doc;
	Layer *l = d ? doc_active(d) : NULL;
	if (!l) return;
	bool masked = s->mask_edit && l->has_mask;
	if (!l->visible || (masked ? l->locks.all : layer_pixels_locked(l))) {
		if (s->sv.message) s->sv.message(s->sv.app, "cphoto", "Could not apply the filter because the target layer is hidden or locked.");
		return;
	}
	Surface *sf = masked ? &l->mask : &l->pixels;
	if (!masked && l->kind != LAYER_RASTER) return; /* an adjustment layer has no pixels to filter */
	Rect extent = masked ? doc_bounds(d) : surface_tile_bounds(sf);
	Rect r = d->has_selection ? sel_bounds(d) : extent;
	r = rect_isect(r, rect_isect(extent, doc_bounds(d)));
	if (rect_is_empty(r)) return;
	FilterParams p = filter_params(a);
	int grow = filter_halo(&p);
	Rect g = rect_isect(rect_make(r.x0 - grow, r.y0 - grow, r.x1 + grow, r.y1 + grow), rect_isect(extent, doc_bounds(d)));
	size_t n = (size_t)rect_w(g) * rect_h(g), m = (size_t)rect_w(r) * rect_h(r);
	float *in = xmalloc(n * 4 * sizeof(float)), *out = xmalloc(n * 4 * sizeof(float));
	float *sel = d->has_selection ? xmalloc(m * sizeof(float)) : NULL;
	surface_read_rgba_region(sf, g, in);
	if (sel) surface_read_mask_region(&d->selection, r, sel);
	FilterPass f = { in, out, rect_w(g), rect_h(g), g.x0, g.y0, r.x0 - g.x0, r.y0 - g.y0, rect_w(r), rect_h(r) };
	filter_apply(&p, &f);
	for (int y = 0; y < rect_h(r); y++) {
		for (int x = 0; x < rect_w(r); x++) {
			size_t i = ((size_t)(f.ry + y) * (size_t)f.w + (size_t)(f.rx + x)) * 4;
			float c = sel ? sel[(size_t)y * (size_t)rect_w(r) + (size_t)x] : 1.0f;
			for (int k = 0; k < 3; k++) out[i + k] = in[i + k] + (out[i + k] - in[i + k]) * c;
			out[i + 3] = in[i + 3];
		}
	}
	surface_write_rgba_region(sf, r, out + ((size_t)f.ry * (size_t)f.w + (size_t)f.rx) * 4);
	session_invalidate(s, r);
	history_push(s, filter_name(p.kind));
	xfree(in);
	xfree(out);
	xfree(sel);
}

/* The filter's dialog, in the style of draw_new_dialog: its rows, then OK and Cancel (Enter and
 * Escape too), and the filter is applied when OK ends it. */
static void draw_filter_dialog(App *a) {
	Ui *u = &a->ui;
	Rect all = rect_make(0, 0, u->fb.w, u->fb.h);
	fill_rect(&u->fb, all, rgba(0, 0, 0, 110));
	bool noise = a->filter == FILTER_ADD_NOISE;
	int fh = S(u, 26), rows = a->filter == FILTER_UNSHARP_MASK || noise ? 3 : 1;
	int w = S(u, 360), h = S(u, 114) + rows * (fh + S(u, 8)); /* title, rows, OK/Cancel */
	Rect c = rect_xywh((all.x1 - w) / 2, (all.y1 - h) / 2, w, h);
	fill_rrect(&u->fb, rect_make(c.x0 + S(u, 3), c.y0 + S(u, 4), c.x1 + S(u, 3), c.y1 + S(u, 4)), u->t.radius * 2, rgba(0, 0, 0, 100));
	fill_rrect(&u->fb, c, u->t.radius * 2, u->t.card);
	stroke_rrect(&u->fb, c, u->t.radius * 2, fmax2(1, u->sc), u->t.field_border);
	int pad = S(u, 18), lw = S(u, 90), y = c.y0 + pad;
	draw_text(&u->fb, rect_make(c.x0 + pad, y, c.x1, y + S(u, 24)), filter_name((FilterKind)a->filter), FONT_HEADING, u->t.text, ALIGN_LEFT);
	y += S(u, 36);
	Rect field = rect_xywh(c.x0 + pad + lw, y, S(u, 110), fh);
	if (a->filter == FILTER_GAUSSIAN_BLUR || a->filter == FILTER_BOX_BLUR) {
		draw_text(&u->fb, rect_make(c.x0 + pad, y, c.x0 + pad + lw, y + fh), "Radius", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
		ui_number(u, uid("fd.radius", 0), field, &a->f_radius, a->filter == FILTER_BOX_BLUR ? 1.0f : 0.1f,
			a->filter == FILTER_BOX_BLUR ? 2000.0f : 1000.0f, 0.1f, "px", 1);
		y += fh + S(u, 8);
	} else if (a->filter == FILTER_UNSHARP_MASK) {
		draw_text(&u->fb, rect_make(c.x0 + pad, y, c.x0 + pad + lw, y + fh), "Amount", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
		ui_number(u, uid("fd.amount", 0), field, &a->f_amount, 1.0f, 500.0f, 0.5f, "%", 0);
		y += fh + S(u, 8);
		draw_text(&u->fb, rect_make(c.x0 + pad, y, c.x0 + pad + lw, y + fh), "Radius", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
		ui_number(u, uid("fd.radius", 1), rect_xywh(c.x0 + pad + lw, y, S(u, 110), fh), &a->f_radius, 0.1f, 1000.0f, 0.1f, "px", 1);
		y += fh + S(u, 8);
		draw_text(&u->fb, rect_make(c.x0 + pad, y, c.x0 + pad + lw, y + fh), "Threshold", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
		ui_number(u, uid("fd.threshold", 0), rect_xywh(c.x0 + pad + lw, y, S(u, 110), fh), &a->f_threshold, 0.0f, 255.0f, 0.25f, "", 0);
		y += fh + S(u, 8);
	} else {
		draw_text(&u->fb, rect_make(c.x0 + pad, y, c.x0 + pad + lw, y + fh), "Amount", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
		ui_number(u, uid("fd.amount", 1), field, &a->f_amount, 0.1f, 400.0f, 0.25f, "%", 0);
		y += fh + S(u, 8);
		static const char *dists[] = { "Uniform", "Gaussian" };
		draw_text(&u->fb, rect_make(c.x0 + pad, y, c.x0 + pad + lw, y + fh), "Distribution", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
		ui_dropdown(u, uid("fd.dist", 0), rect_xywh(c.x0 + pad + lw, y, S(u, 130), fh), dists, 2, &a->f_gauss, NULL);
		y += fh + S(u, 8);
		bool mono = a->f_mono != 0;
		if (ui_checkbox(u, uid("fd.mono", 0), rect_make(c.x0 + pad, y, c.x1 - pad, y + fh), "Monochromatic", &mono)) a->f_mono = mono ? 1 : 0;
	}
	int bw = S(u, 96), bh = S(u, 30);
	Rect ok = rect_xywh(c.x1 - pad - bw, c.y1 - pad - bh, bw, bh);
	Rect cancel = rect_xywh(ok.x0 - S(u, 10) - bw, ok.y0, bw, bh);
	bool go = ui_text_button(u, uid("fd.ok", 0), ok, "OK", true, true) || (u->focus == 0 && ui_key(u, VK_RETURN));
	bool close = ui_text_button(u, uid("fd.cancel", 0), cancel, "Cancel", false, true) || (u->focus == 0 && ui_key(u, VK_ESCAPE));
	if (close) a->dialog = 0;
	else if (go) {
		a->dialog = 0;
		apply_filter(a);
	}
}

static void draw_new_dialog(App *a) {
	Ui *u = &a->ui;
	Rect all = rect_make(0, 0, u->fb.w, u->fb.h);
	fill_rect(&u->fb, all, rgba(0, 0, 0, 110));
	int w = S(u, 380), h = S(u, 236);
	Rect c = rect_xywh((all.x1 - w) / 2, (all.y1 - h) / 2, w, h);
	fill_rrect(&u->fb, rect_make(c.x0 + S(u, 3), c.y0 + S(u, 4), c.x1 + S(u, 3), c.y1 + S(u, 4)), u->t.radius * 2, rgba(0, 0, 0, 100));
	fill_rrect(&u->fb, c, u->t.radius * 2, u->t.card);
	stroke_rrect(&u->fb, c, u->t.radius * 2, fmax2(1, u->sc), u->t.field_border);
	int pad = S(u, 18), y = c.y0 + pad;
	draw_text(&u->fb, rect_make(c.x0 + pad, y, c.x1, y + S(u, 24)), "New Document", FONT_HEADING, u->t.text, ALIGN_LEFT);
	y += S(u, 38);
	int lw = S(u, 110), fh = S(u, 26);
	draw_text(&u->fb, rect_make(c.x0 + pad, y, c.x0 + pad + lw, y + fh), "Width", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	ui_number(u, uid("nd.w", 0), rect_xywh(c.x0 + pad + lw, y, S(u, 120), fh), &a->new_w, 1, 30000, 1, "px", 0);
	y += fh + S(u, 8);
	draw_text(&u->fb, rect_make(c.x0 + pad, y, c.x0 + pad + lw, y + fh), "Height", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	ui_number(u, uid("nd.h", 0), rect_xywh(c.x0 + pad + lw, y, S(u, 120), fh), &a->new_h, 1, 30000, 1, "px", 0);
	y += fh + S(u, 8);
	static const char *bgs[] = { "White", "Black", "Transparent", "Background Color" };
	draw_text(&u->fb, rect_make(c.x0 + pad, y, c.x0 + pad + lw, y + fh), "Background", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	ui_dropdown(u, uid("nd.bg", 0), rect_xywh(c.x0 + pad + lw, y, S(u, 170), fh), bgs, 4, &a->new_bg, NULL);
	int bw = S(u, 96), bh = S(u, 30);
	Rect ok = rect_xywh(c.x1 - pad - bw, c.y1 - pad - bh, bw, bh);
	Rect cancel = rect_xywh(ok.x0 - S(u, 10) - bw, ok.y0, bw, bh);
	bool create = ui_text_button(u, uid("nd.ok", 0), ok, "Create", true, true) || (u->focus == 0 && ui_key(u, VK_RETURN));
	bool close = ui_text_button(u, uid("nd.cancel", 0), cancel, "Cancel", false, true) || (u->focus == 0 && ui_key(u, VK_ESCAPE));
	if (create) {
		char name[64];
		static int counter = 1;
		snprintf(name, sizeof name, "Untitled-%d", counter++);
		session_new_document(&a->s, (int)a->new_w, (int)a->new_h, a->new_bg, name);
		a->dialog = 0;
		app_after_document(a);
	} else if (close) {
		a->dialog = 0;
	}
}

/* ---------------- frame ---------------- */

void app_set_scale(App *a, float scale) {
	a->ui.sc = scale;
	gfx_set_scale(scale);
}

void app_init(App *a, HWND hwnd, float scale) {
	a->hwnd = hwnd;
	a->theme = THEME_PRO_MEDIUM;
	a->ui.t = tokens_for(a->theme);
	a->zoom = 1;
	a->rename_index = -1;
	a->show_props = true; /* Photoshop's Essentials shows Properties */
	a->new_w = 1920;
	a->new_h = 1080;
	for (int m = 0; m < BLEND_COUNT; m++) {
		BLEND_ITEMS[m] = blend_name((BlendMode)m);
		BLEND_SEP[m] = blend_group_start((BlendMode)m) || m == BLEND_DARKEN;
	}
	app_set_scale(a, scale);
}

void app_after_document(App *a) {
	a->view_fitted = false;
	a->s.sel_changed = true;
	a->layer_scroll = 0;
	g_last_doc_id = a->s.doc ? a->s.doc->id : 0;
}

void app_frame(App *a) {
	PC_ZONE_BEGIN("ui.frame", CAT_UI);
	double t0 = now_ms();
	Ui *u = &a->ui;
	Fb *fb = &u->fb;
	RECT cr;
	GetClientRect(a->hwnd, &cr);
	fb_resize(fb, cr.right, cr.bottom);
	fb_reset_clip(fb);
	u->t = tokens_for(a->theme);
	if (a->s.doc && a->s.doc->id != g_last_doc_id) app_after_document(a);

	/* a modal dialog takes the input: hide it from the workspace widgets */
	bool modal = a->dialog != 0;
	bool sv_pressed = u->pressed, sv_released = u->released, sv_dbl = u->dbl;
	float sv_wheel = u->wheel;
	int sv_nkeys = u->nkeys, sv_nchars = u->nchars;
	int sv_mx = u->mx, sv_my = u->my;
	if (modal) {
		u->pressed = u->released = u->dbl = false;
		u->wheel = 0;
		u->nkeys = u->nchars = 0;
		u->mx = u->my = -10000;
	}
	ui_begin(u);

	int W = fb->w, H = fb->h;
	a->menu_bar = rect_make(0, 0, W, S(u, MENU_H));
	Rect opt = rect_make(0, a->menu_bar.y1, W, a->menu_bar.y1 + S(u, OPT_H));
	Rect status = rect_make(0, H - S(u, STATUS_H), W, H);
	Rect tools = rect_make(0, opt.y1, S(u, TOOLBAR_W), status.y0);
	Rect dock = rect_make(W - S(u, DOCK_W), opt.y1, W, status.y0);
	Rect strip = rect_make(dock.x0 - S(u, STRIP_W), opt.y1, dock.x0, status.y0);
	Rect tab = rect_make(tools.x1, opt.y1, strip.x0, opt.y1 + S(u, TAB_H));
	a->canvas_r = rect_make(tools.x1, tab.y1, strip.x0, status.y0);

	if (a->s.doc) {
		if (!a->view_fitted) app_fit(a);
		app_render_canvas(a);
		app_draw_overlays(a);
	} else {
		draw_start(a, a->canvas_r);
	}
	PC_ZONE_BEGIN_ID(panels, "ui.panels", CAT_UI);
	{ PC_ZONE_BEGIN("ui.tab", CAT_UI); draw_doc_tab(a, tab); PC_ZONE_END(); }
	{ PC_ZONE_BEGIN("ui.toolbar", CAT_UI); draw_toolbar(a, tools); PC_ZONE_END(); }
	{ PC_ZONE_BEGIN("ui.dock", CAT_UI); draw_dock(a, strip, dock); PC_ZONE_END(); }
	{ PC_ZONE_BEGIN("ui.options", CAT_UI); draw_options_bar(a, opt); PC_ZONE_END(); }
	{ PC_ZONE_BEGIN("ui.status", CAT_UI); draw_status(a, status); PC_ZONE_END(); }
	{ PC_ZONE_BEGIN("ui.menubar", CAT_UI); draw_menu_bar(a); PC_ZONE_END(); }
	PC_ZONE_END_ID(panels);
	if (a->hud) app_draw_hud(a);
	ui_draw_popup(u);
	if (modal) {
		u->pressed = sv_pressed; u->released = sv_released; u->dbl = sv_dbl;
		u->wheel = sv_wheel; u->nkeys = sv_nkeys; u->nchars = sv_nchars;
		u->mx = sv_mx; u->my = sv_my;
		u->press_consumed = false;
		if (a->dialog == 1) draw_new_dialog(a);
		else if (a->dialog == 2) draw_filter_dialog(a);
		ui_draw_popup(u);
	}
	/* cursor */
	if (!u->cursor) {
		if (rect_contains(a->canvas_r, u->mx, u->my) && a->s.doc && !modal && !ui_popup_open(u)) {
			Tool t = a->s.tool;
			if (a->space || a->hand_drag || t == TOOL_HAND) u->cursor = IDC_SIZEALL;
			else if (t == TOOL_MOVE) u->cursor = IDC_SIZEALL;
			else if (t == TOOL_EYEDROPPER || t == TOOL_BUCKET || t == TOOL_GRADIENT || t == TOOL_RECT_MARQUEE ||
				t == TOOL_ELLIPSE_MARQUEE || t == TOOL_LASSO || t == TOOL_POLY_LASSO || t == TOOL_ZOOM) u->cursor = IDC_CROSS;
			else u->cursor = IDC_ARROW;
		} else {
			u->cursor = IDC_ARROW;
		}
	}
	ui_end(u);
	a->frame_ms = now_ms() - t0;
	PC_ZONE_END();
}


/* ---------------- input ---------------- */

bool app_canvas_wants(App *a, int sx, int sy) {
	return a->s.doc && !a->dialog && !ui_popup_open(&a->ui) && rect_contains(a->canvas_r, sx, sy) && a->ui.focus == 0;
}

bool app_canvas_press(App *a, int sx, int sy, int button, float pressure, int mods, bool pen) {
	if (!app_canvas_wants(a, sx, sy)) return false;
	Session *s = &a->s;
	a->canvas_drag = true;
	a->pen_active = pen;
	if (button == 1 || a->space || s->tool == TOOL_HAND) { /* middle button, Space or Hand: pan */
		a->hand_drag = true;
		a->hand_sx = sx;
		a->hand_sy = sy;
		a->pan0x = a->panx;
		a->pan0y = a->pany;
		return true;
	}
	if (s->tool == TOOL_ZOOM) {
		if (mods & KMOD_ALT) zoom_step(a, -1, sx, sy);
		else zoom_step(a, 1, sx, sy);
		a->canvas_drag = false;
		return true;
	}
	if (button != 0) { a->canvas_drag = false; return true; }
	tool_down(s, to_doc_x(a, sx + 0.5), to_doc_y(a, sy + 0.5), pressure, mods);
	return true;
}

void app_canvas_motion(App *a, double sx, double sy, float pressure, int mods) {
	if (!a->s.doc) return;
	if (a->hand_drag) {
		a->panx = a->pan0x - (sx - a->hand_sx) / a->zoom;
		a->pany = a->pan0y - (sy - a->hand_sy) / a->zoom;
		return;
	}
	tool_move(&a->s, to_doc_x(a, sx + 0.5), to_doc_y(a, sy + 0.5), pressure, mods);
}

void app_canvas_release(App *a, int sx, int sy, int mods) {
	if (a->hand_drag) { a->hand_drag = false; a->canvas_drag = false; return; }
	if (!a->canvas_drag) return;
	a->canvas_drag = false;
	if (a->s.doc) tool_up(&a->s, to_doc_x(a, sx + 0.5), to_doc_y(a, sy + 0.5), mods);
}

void app_wheel(App *a, int sx, int sy, float delta, int mods, bool horizontal) {
	if (!a->s.doc || !rect_contains(a->canvas_r, sx, sy) || a->dialog || ui_popup_open(&a->ui)) {
		a->ui.wheel += delta;
		return;
	}
	if (mods & (KMOD_CTRL | KMOD_ALT)) {
		zoom_step(a, delta > 0 ? 1 : -1, sx, sy);
		return;
	}
	double step = 60.0 * a->ui.sc / a->zoom * (delta > 0 ? -1 : 1);
	if (horizontal || (mods & KMOD_SHIFT)) a->panx += horizontal ? -step : step;
	else a->pany += step;
}

static void cycle_tool(App *a, Tool first, Tool second, int mods) {
	Session *s = &a->s;
	if ((mods & KMOD_SHIFT) && (s->tool == first || s->tool == second)) session_set_tool(s, s->tool == first ? second : first);
	else if (s->tool != first && s->tool != second) session_set_tool(s, first);
}

static bool ask_save(App *a) {
	if (!a->s.doc || !a->s.modified) return true;
	wchar_t msg[400];
	swprintf(msg, 400, L"Save changes to the document \"%hs\" before closing?", a->s.doc->name);
	int r = MessageBoxW(a->hwnd, msg, L"cphoto", MB_YESNOCANCEL | MB_ICONWARNING);
	if (r == IDCANCEL) return false;
	if (r == IDYES) {
		cmd_run(&a->s, "file.save");
		return !a->s.modified;
	}
	return true;
}

bool app_wants_close(App *a) { return ask_save(a); }

void app_command(App *a, const char *id) {
	Session *s = &a->s;
	Rect c = a->canvas_r;
	if (!strcmp(id, "view.zoomIn")) zoom_center(a, 1);
	else if (!strcmp(id, "view.zoomOut")) zoom_center(a, -1);
	else if (!strcmp(id, "view.fit")) app_fit(a);
	else if (!strcmp(id, "view.actual")) app_zoom_at(a, 1.0, (c.x0 + c.x1) / 2, (c.y0 + c.y1) / 2, true);
	else if (!strcmp(id, "window.theme.pro")) a->theme = THEME_PRO_DARK;
	else if (!strcmp(id, "window.theme.proMedium")) a->theme = THEME_PRO_MEDIUM;
	else if (!strcmp(id, "window.color")) g_show_color = !g_show_color;
	else if (!strcmp(id, "window.history")) g_show_history = !g_show_history;
	else if (!strcmp(id, "window.layers")) g_show_layers = !g_show_layers;
	else if (!strcmp(id, "window.properties")) a->show_props = !a->show_props;
	else if (!strcmp(id, "help.about"))
		MessageBoxW(a->hwnd, L"cphoto\n\nA port of PhotoCraft's engine (tiled copy-on-write surfaces, W3C blend modes, "
			L"the round-tip brush engine) and its Pro workspace to C.\n\nPhotoCraft is MIT/Apache-2.0; icons from Lucide (ISC); Inter (OFL).",
			L"About cphoto", MB_OK | MB_ICONINFORMATION);
	else if (!strcmp(id, "file.exit")) PostMessageW(a->hwnd, WM_CLOSE, 0, 0);
	else if (!strncmp(id, "layer.adjustment.", 17)) {
		/* the new layer's settings open in Properties, as in Photoshop: no modal dialog */
		if (cmd_run(s, id)) {
			a->show_props = true;
			a->props_tab = 0;
			a->props_scroll = 0;
			/* Levels opens on RGB, Color Balance on Midtones (Photoshop) */
			a->adj_channel = !strcmp(id, "layer.adjustment.colorBalance") ? 1 : 0;
		}
	}
	else if (!strncmp(id, "filter.", 7)) {
		/* Photoshop's Filter menu opens a modal dialog and applies on OK */
		if (!s->doc) return;
		a->filter = !strcmp(id, "filter.boxBlur") ? FILTER_BOX_BLUR : !strcmp(id, "filter.unsharpMask") ? FILTER_UNSHARP_MASK :
			!strcmp(id, "filter.addNoise") ? FILTER_ADD_NOISE : FILTER_GAUSSIAN_BLUR;
		/* Photoshop's starting values, once per filter; after that the dialog remembers */
		if (!(a->f_seen & (1 << a->filter))) {
			a->f_seen |= 1 << a->filter;
			a->f_radius = 4.0f;
			switch (a->filter) {
			case FILTER_UNSHARP_MASK: a->f_amount = 100.0f; a->f_radius = 1.0f; a->f_threshold = 0.0f; break;
			case FILTER_ADD_NOISE: a->f_amount = 12.5f; a->f_gauss = 0; a->f_mono = 0; a->f_seed = 1; break;
			default: break;
			}
		}
		a->dialog = 2;
		a->ui.focus = 0;
	}
	else if (!strcmp(id, "file.new")) { if (ask_save(a)) { a->dialog = 1; a->ui.focus = 0; } }
	else if (!strcmp(id, "file.open") || !strcmp(id, "file.close")) {
		if (ask_save(a)) {
			uint64_t before = s->doc ? s->doc->id : 0;
			cmd_run(s, id);
			if ((s->doc ? s->doc->id : 0) != before) app_after_document(a);
		}
	} else {
		if (!strncmp(id, "edit.paste", 10) && s->doc) { /* paste lands in the middle of the view */
			s->paste_cx = to_doc_x(a, (c.x0 + c.x1) / 2.0);
			s->paste_cy = to_doc_y(a, (c.y0 + c.y1) / 2.0);
		}
		uint64_t before = s->doc ? s->doc->id : 0;
		cmd_run(s, id);
		if ((s->doc ? s->doc->id : 0) != before) app_after_document(a);
	}
}

bool app_key(App *a, int vk, int mods) {
	Session *s = &a->s;
	Ui *u = &a->ui;
	bool ctrl = mods & KMOD_CTRL, shift = mods & KMOD_SHIFT, alt = mods & KMOD_ALT;
	if (vk == VK_F12) { app_toggle_hud(a); return true; }
	if (ctrl && alt && vk == 'P') { app_toggle_capture(a); return true; }
	if (u->focus || a->dialog || ui_popup_open(u)) return false;
	if (ctrl) {
		switch (vk) {
		case 'N': app_command(a, shift ? "layer.new" : "file.new"); return true;
		case 'O': app_command(a, "file.open"); return true;
		case 'W': app_command(a, (shift && alt) ? "file.export" : "file.close"); return true;
		case 'S': app_command(a, shift ? "file.saveAs" : "file.save"); return true;
		case 'Q': app_command(a, "file.exit"); return true;
		case 'Z': app_command(a, shift ? "edit.redo" : "edit.undo"); return true;
		case 'Y': app_command(a, "edit.redo"); return true;
		case 'C': app_command(a, shift ? "edit.copyMerged" : "edit.copy"); return true;
		case 'X': app_command(a, "edit.cut"); return true;
		case 'V': app_command(a, shift ? "edit.pasteInPlace" : "edit.paste"); return true;
		case 'A': app_command(a, "select.all"); return true;
		case 'D': app_command(a, "select.deselect"); return true;
		case 'I': app_command(a, shift ? "select.inverse" : "image.adjustments.invert"); return true;
		case 'U': if (shift) { app_command(a, "image.adjustments.desaturate"); return true; } break;
		case 'J': app_command(a, "layer.duplicate"); return true;
		case 'E': app_command(a, "layer.mergeDown"); return true;
		case 'G': if (alt) { app_command(a, "layer.clippingMask"); return true; } break;
		case VK_OEM_6: app_command(a, "layer.bringForward"); return true;
		case VK_OEM_4: app_command(a, "layer.sendBackward"); return true;
		case '0': app_command(a, "view.fit"); return true;
		case '1': app_command(a, "view.actual"); return true;
		case VK_OEM_PLUS: case VK_ADD: app_command(a, "view.zoomIn"); return true;
		case VK_OEM_MINUS: case VK_SUBTRACT: app_command(a, "view.zoomOut"); return true;
		case VK_BACK: app_command(a, "edit.fillBackground"); return true;
		}
		return false;
	}
	if (alt && vk == VK_BACK) { app_command(a, "edit.fillForeground"); return true; }
	switch (vk) {
	case VK_SPACE: a->space = true; return true;
	case VK_ESCAPE: tool_cancel(s); return true;
	case VK_RETURN: if (s->poly_active) { tool_double_click(s, 0, 0); return true; } return false;
	case VK_DELETE: case VK_BACK: app_command(a, "edit.clear"); return true;
	case 'V': session_set_tool(s, TOOL_MOVE); return true;
	case 'M': cycle_tool(a, TOOL_RECT_MARQUEE, TOOL_ELLIPSE_MARQUEE, mods); return true;
	case 'L': cycle_tool(a, TOOL_LASSO, TOOL_POLY_LASSO, mods); return true;
	case 'B': cycle_tool(a, TOOL_BRUSH, TOOL_PENCIL, mods); return true;
	case 'E': session_set_tool(s, TOOL_ERASER); return true;
	case 'G': cycle_tool(a, TOOL_GRADIENT, TOOL_BUCKET, mods); return true;
	case 'I': session_set_tool(s, TOOL_EYEDROPPER); return true;
	case 'H': session_set_tool(s, TOOL_HAND); return true;
	case 'Z': session_set_tool(s, TOOL_ZOOM); return true;
	case 'X': swap_colors(s); return true;
	case 'D': default_colors(s); return true;
	}
	if (vk >= '0' && vk <= '9') { /* number keys: opacity of the painting tool */
		BrushSettings *b = session_brush(s);
		if (!b) return false;
		b->opacity = vk == '0' ? 1.0f : (vk - '0') / 10.0f;
		return true;
	}
	return false;
}

/* [ ] and { } come by character, so they work on every keyboard layout (on an Italian one they
 * are AltGr chords with no VK_OEM_4/6). */
bool app_char(App *a, wchar_t c) {
	if (a->ui.focus || a->dialog || ui_popup_open(&a->ui)) return false;
	BrushSettings *b = session_brush(&a->s);
	if (!b || (c != '[' && c != ']' && c != '{' && c != '}')) return false;
	if (c == '{' || c == '}') { /* Shift+[ ]: hardness */
		b->hardness = fclamp(b->hardness + (c == '}' ? 0.25f : -0.25f), 0, 1);
		return true;
	}
	float sz = b->size, step = sz < 10 ? 1 : sz < 50 ? 5 : sz < 100 ? 10 : sz < 300 ? 25 : 50;
	if (c == '[' && sz <= step) step = sz < 2 ? 0 : 1;
	b->size = fclamp(sz + (c == ']' ? step : -step), 1, 5000);
	return true;
}

void app_key_up(App *a, int vk) {
	if (vk == VK_SPACE) a->space = false;
}

void app_tick(App *a) {
	a->ants_phase = (a->ants_phase + 1) & 7;
}
