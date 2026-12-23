/* Context menus (IN8): right-click menus for canvas tools and Layers panel rows. */
#define PC_MEM_TAG MEM_UI
#include "app.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

#define CTX_MAX 48 /* menu rows, well under POPUP_MAX */
enum { CTX_NONE, CTX_CMD_LIST, CTX_MOVE_HIT, CTX_PAINT_PRESETS, CTX_PREVIEWS };

static int g_ctx_mode;
static int g_ctx_n;
static const char *g_ctx_cmds[CTX_MAX];
static int g_ctx_hits[CTX_MAX];
static int g_ctx_tools[CTX_MAX]; /* >= 0: Tool to switch to on pick, -1: not a tool row */
static char g_ctx_names[CTX_MAX][96];

static BrushSettings *active_paint_brush(Session *s) {
	BrushSettings *b = session_brush(s);
	return b ? b : &s->brush;
}

static void add_cmd_item(App *a, const char *label, const char *cmd, bool enabled, bool sep, bool checked) {
	if (g_ctx_n >= CTX_MAX) return;
	g_ctx_tools[g_ctx_n] = -1;
	g_ctx_cmds[g_ctx_n++] = cmd;
	ui_popup_item(&a->ui, label, NULL, enabled, sep, checked);
}

static void add_canvas_tools(App *a) {
	static const struct { Tool t; const char *label; const char *key; } QT[] = {
		{ TOOL_MOVE, "Move Tool", "V" },
		{ TOOL_BRUSH, "Brush Tool", "B" },
		{ TOOL_ERASER, "Eraser Tool", "E" },
		{ TOOL_FEATHER_ERASER, "Feather Eraser", NULL },
		{ TOOL_RECT_MARQUEE, "Rectangular Marquee", "M" },
		{ TOOL_LASSO, "Lasso Tool", "L" },
		{ TOOL_QUICK_SELECT, "Quick Selection", "W" },
		{ TOOL_EYEDROPPER, "Eyedropper", "I" },
		{ TOOL_CROP, "Crop Tool", "C" },
		{ TOOL_TYPE, "Type Tool", "T" },
	};
	for (size_t i = 0; i < sizeof QT / sizeof QT[0] && g_ctx_n < CTX_MAX; i++) {
		g_ctx_cmds[g_ctx_n] = NULL;
		g_ctx_hits[g_ctx_n] = -99;
		g_ctx_tools[g_ctx_n] = (int)QT[i].t;
		ui_popup_item(&a->ui, QT[i].label, QT[i].key, true, i == 0, a->s.tool == QT[i].t);
		g_ctx_n++;
	}
}

void app_layer_context_menu(App *a, int layer_idx) {
	if (!a) return;
	gui_radial_open_layer(a, a->ui.mx, a->ui.my, layer_idx);
}

void app_layers_panel_menu(App *a, Rect under) {
	static const char *SIZES[PREVIEW_COUNT] = { "Small Previews", "Medium Previews", "Large Previews" };
	g_ctx_mode = CTX_PREVIEWS;
	g_ctx_n = 0;
	ui_open_popup(&a->ui, POPUP_MENU, uid("ctx.menu", 0), under);
	for (int i = 0; i < PREVIEW_COUNT; i++) {
		g_ctx_tools[g_ctx_n++] = -1;
		ui_popup_item(&a->ui, SIZES[i], NULL, true, false, a->layer_previews == (PreviewSize)i);
	}
}

void app_layer_context_menu_classic(App *a, int layer_idx) {
	if (!a || !a->s.doc) return;
	Document *d = a->s.doc;
	if (layer_idx < 0 || layer_idx >= d->nlayers) return;
	Ui *u = &a->ui;
	const Layer *l = d->layers[layer_idx];
	g_ctx_mode = CTX_CMD_LIST;
	g_ctx_n = 0;
	ui_open_popup(u, POPUP_MENU, uid("ctx.menu", 0), rect_xywh(u->mx, u->my, 1, 1));
	add_cmd_item(a, "Blending Options...", "layer.style.blending", app_fx_can_style(&a->s), false, false);
	add_cmd_item(a, "Color: None", "layer.color.none", true, true, l->color_tag == LCOLOR_NONE);
	add_cmd_item(a, "Color: Red", "layer.color.red", true, false, l->color_tag == LCOLOR_RED);
	add_cmd_item(a, "Color: Orange", "layer.color.orange", true, false, l->color_tag == LCOLOR_ORANGE);
	add_cmd_item(a, "Color: Yellow", "layer.color.yellow", true, false, l->color_tag == LCOLOR_YELLOW);
	add_cmd_item(a, "Color: Green", "layer.color.green", true, false, l->color_tag == LCOLOR_GREEN);
	add_cmd_item(a, "Color: Blue", "layer.color.blue", true, false, l->color_tag == LCOLOR_BLUE);
	add_cmd_item(a, "Color: Violet", "layer.color.violet", true, false, l->color_tag == LCOLOR_VIOLET);
	add_cmd_item(a, "Color: Gray", "layer.color.gray", true, false, l->color_tag == LCOLOR_GRAY);
	add_cmd_item(a, "Duplicate Layer", "layer.duplicate", cmd_enabled(&a->s, "layer.duplicate"), true, false);
	add_cmd_item(a, "Delete Layer", "layer.delete", cmd_enabled(&a->s, "layer.delete"), false, false);
	add_cmd_item(a, "Group Layers", "layer.groupLayers", cmd_enabled(&a->s, "layer.groupLayers"), true, false);
	add_cmd_item(a, "Ungroup Layers", "layer.ungroupLayers", cmd_enabled(&a->s, "layer.ungroupLayers"), false, false);
	add_cmd_item(a, l->clipped ? "Release Clipping Mask" : "Create Clipping Mask", "layer.clippingMask",
		cmd_enabled(&a->s, "layer.clippingMask"), true, false);
	add_cmd_item(a, l->has_mask ? "Delete Layer Mask" : "Add Layer Mask",
		l->has_mask ? "layer.mask.delete" : "layer.mask.revealAll",
		cmd_enabled(&a->s, l->has_mask ? "layer.mask.delete" : "layer.mask.revealAll"), false, false);
	add_cmd_item(a, l->kind == LAYER_GROUP ? "Merge Group" : "Merge Down", "layer.mergeDown",
		cmd_enabled(&a->s, "layer.mergeDown"), true, false);
	add_cmd_item(a, "Copy Layer Style", "layer.layerStyle.copyLayerStyle",
		cmd_enabled(&a->s, "layer.layerStyle.copyLayerStyle"), true, false);
	add_cmd_item(a, "Paste Layer Style", "layer.layerStyle.pasteLayerStyle",
		cmd_enabled(&a->s, "layer.layerStyle.pasteLayerStyle"), false, false);
	add_cmd_item(a, "Clear Layer Style", "layer.layerStyle.clear", cmd_enabled(&a->s, "layer.style.clear"), false, false);
	add_cmd_item(a, "Rasterize Layer Style", "layer.rasterize.layerStyle",
		cmd_enabled(&a->s, "layer.rasterize.layerStyle"), false, false);
	{
		if (l->kind == LAYER_SMART) {
			add_cmd_item(a, "New Smart Object via Copy", "layer.smartObjects.newSmartObjectViaCopy", true, true, false);
			add_cmd_item(a, "Replace Contents...", "layer.smartObjects.replaceContents", true, false, false);
			add_cmd_item(a, "Export Contents...", "layer.smartObjects.exportContents", true, false, false);
			add_cmd_item(a, "Rasterize Layer", "layer.smartObjects.rasterize", true, false, false);
		} else if (cmd_enabled(&a->s, "layer.smartObjects.convertToSmartObject")) {
			add_cmd_item(a, "Convert to Smart Object", "layer.smartObjects.convertToSmartObject", true, true, false);
		}
	}
}

static void open_move_menu(App *a, int sx, int sy) {
	Ui *u = &a->ui;
	Document *d = a->s.doc;
	double fpx, fpy;
	app_scr_to_doc(a, sx + 0.5, sy + 0.5, &fpx, &fpy);
	int px = (int)floor(fpx), py = (int)floor(fpy);
	g_ctx_mode = CTX_MOVE_HIT;
	g_ctx_n = 0;
	ui_open_popup(u, POPUP_MENU, uid("ctx.menu", 0), rect_xywh(sx, sy, 1, 1));
	if (px >= 0 && py >= 0 && px < d->w && py < d->h) {
		for (int i = d->nlayers - 1; i >= 0 && g_ctx_n < CTX_MAX - 14; i--) {
			const Layer *l = d->layers[i];
			if (!l->visible || !doc_layer_ancestors_visible(d, i) || l->kind != LAYER_RASTER ||
				l->is_background || l->locks.all || l->locks.position || l->locks.pixels || l->locks.transparent ||
				!doc_layer_can(d, i, LOCK_ACT_MOVE, false) || !doc_layer_can(d, i, LOCK_ACT_STYLE, false)) continue;
			float c[4];
			surface_read_rgba(&l->pixels, px, py, c);
			if (c[3] <= 0.0f) continue;
			snprintf(g_ctx_names[g_ctx_n], sizeof g_ctx_names[g_ctx_n], "%s", l->name);
			g_ctx_tools[g_ctx_n] = -1;
			g_ctx_hits[g_ctx_n] = i;
			ui_popup_item(u, g_ctx_names[g_ctx_n], NULL, true, false, i == d->active);
			g_ctx_n++;
		}
	}
	if (g_ctx_n == 0) {
		g_ctx_tools[g_ctx_n] = -1;
		g_ctx_hits[g_ctx_n] = -1;
		ui_popup_item(u, "(No pixel layers here)", NULL, false, false, false);
		g_ctx_n++;
	}
	g_ctx_tools[g_ctx_n] = -1;
	g_ctx_hits[g_ctx_n] = -2;
	ui_popup_item(u, "Auto-Select Layer", NULL, true, true, a->s.move_auto_select);
	g_ctx_n++;
	add_canvas_tools(a);
}

void app_canvas_context_menu(App *a, int sx, int sy) {
	gui_radial_open_canvas(a, sx, sy);
}

void app_canvas_context_menu_classic(App *a, int sx, int sy) {
	if (!a || !a->s.doc) return;
	Ui *u = &a->ui;
	Tool t = a->s.tool;
	if (t == TOOL_MOVE) { open_move_menu(a, sx, sy); return; }
	if (t == TOOL_BRUSH || t == TOOL_PENCIL || tool_is_eraser(t)) {
		const BrushSettings *b = active_paint_brush(&a->s);
		bool has_hard = t != TOOL_PENCIL && t != TOOL_FEATHER_ERASER;
		g_ctx_mode = CTX_PAINT_PRESETS;
		g_ctx_n = 0;
		ui_open_popup(u, POPUP_MENU, uid("ctx.menu", 0), rect_xywh(sx, sy, 1, 1));
		static const char *lbls[] = {
			"Size: 5 px", "Size: 15 px", "Size: 30 px", "Size: 60 px", "Size: 120 px",
			"Hardness: 0% (Soft)", "Hardness: 50%", "Hardness: 100% (Hard)",
			"Opacity: 25%", "Opacity: 50%", "Opacity: 100%",
		};
		static const float sz[] = { 5, 15, 30, 60, 120 };
		for (int i = 0; i < 5; i++) {
			g_ctx_tools[g_ctx_n++] = -1;
			ui_popup_item(u, lbls[i], NULL, true, false, fabsf(b->size - sz[i]) < 0.5f);
		}
		g_ctx_tools[g_ctx_n++] = -1; ui_popup_item(u, lbls[5], NULL, has_hard, true, fabsf(b->hardness - 0.0f) < 0.05f);
		g_ctx_tools[g_ctx_n++] = -1; ui_popup_item(u, lbls[6], NULL, has_hard, false, fabsf(b->hardness - 0.5f) < 0.05f);
		g_ctx_tools[g_ctx_n++] = -1; ui_popup_item(u, lbls[7], NULL, has_hard, false, fabsf(b->hardness - 1.0f) < 0.05f);
		g_ctx_tools[g_ctx_n++] = -1; ui_popup_item(u, lbls[8], NULL, true, true, fabsf(b->opacity - 0.25f) < 0.05f);
		g_ctx_tools[g_ctx_n++] = -1; ui_popup_item(u, lbls[9], NULL, true, false, fabsf(b->opacity - 0.50f) < 0.05f);
		g_ctx_tools[g_ctx_n++] = -1; ui_popup_item(u, lbls[10], NULL, true, false, fabsf(b->opacity - 1.00f) < 0.05f);
		add_canvas_tools(a);
		return;
	}
	g_ctx_mode = CTX_CMD_LIST;
	g_ctx_n = 0;
	ui_open_popup(u, POPUP_MENU, uid("ctx.menu", 0), rect_xywh(sx, sy, 1, 1));
	if (t == TOOL_RECT_MARQUEE || t == TOOL_ELLIPSE_MARQUEE || t == TOOL_LASSO ||
		t == TOOL_POLY_LASSO || t == TOOL_MAG_LASSO || t == TOOL_WAND || t == TOOL_OBJECT_SELECT || t == TOOL_QUICK_SELECT) {
		add_cmd_item(a, "Deselect", "select.deselect", cmd_enabled(&a->s, "select.deselect"), false, false);
		add_cmd_item(a, "Select Inverse", "select.inverse", cmd_enabled(&a->s, "select.inverse"), false, false);
		add_cmd_item(a, "Feather...", "select.modify.feather", cmd_enabled(&a->s, "select.modify.feather"), true, false);
		add_cmd_item(a, "Make Work Path", "select.makeWorkPath", cmd_enabled(&a->s, "select.makeWorkPath"), true, false);
		add_cmd_item(a, "Convert to Vector Shape", "select.convertToShape", cmd_enabled(&a->s, "select.convertToShape"), false, false);
		add_cmd_item(a, "Fill...", "edit.fill", true, true, false);
		add_cmd_item(a, "Stroke...", "edit.stroke", a->s.doc->has_selection, false, false);
		add_cmd_item(a, "Free Transform", "edit.freeTransform", engine_transform_can_start(&a->s, NULL, 0), true, false);
		add_canvas_tools(a);
		return;
	}
	add_cmd_item(a, "Zoom In", "view.zoomIn", true, false, false);
	add_cmd_item(a, "Zoom Out", "view.zoomOut", true, false, false);
	add_cmd_item(a, "Fit on Screen", "view.fit", true, true, false);
	add_cmd_item(a, "100%", "view.actual", true, false, false);
	add_canvas_tools(a);
}

void app_context_menu_poll(App *a) {
	if (!a) return;
	int pick = -1;
	if (!ui_popup_result(&a->ui, uid("ctx.menu", 0), &pick) || pick < 0) return;
	if (pick < g_ctx_n && g_ctx_tools[pick] >= 0) {
		session_set_tool(&a->s, (Tool)g_ctx_tools[pick]);
		a->dirty_chrome = true;
	} else if (g_ctx_mode == CTX_CMD_LIST && pick < g_ctx_n && g_ctx_cmds[pick]) {
		app_command(a, g_ctx_cmds[pick]);
	} else if (g_ctx_mode == CTX_MOVE_HIT && pick < g_ctx_n) {
		int h = g_ctx_hits[pick];
		if (h >= 0) layer_select(&a->s, h);
		else if (h == -2) a->s.move_auto_select = !a->s.move_auto_select;
	} else if (g_ctx_mode == CTX_PREVIEWS && pick < PREVIEW_COUNT) {
		app_set_layer_previews(a, (PreviewSize)pick);
	} else if (g_ctx_mode == CTX_PAINT_PRESETS) {
		BrushSettings *b = active_paint_brush(&a->s);
		static const float sz[] = { 5, 15, 30, 60, 120 };
		if (pick < 5) b->size = sz[pick];
		else if (pick < 8) b->hardness = (pick - 5) * 0.5f;
		else if (pick < 11) b->opacity = pick == 8 ? 0.25f : (pick == 9 ? 0.5f : 1.0f);
	}
	g_ctx_mode = CTX_NONE;
}
