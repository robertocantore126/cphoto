/* The right dock: PhotoCraft's six rail buttons, seven groups and eighteen tabs (PANELS in
 * panel_docking.rs). The panels cphoto can fill are live; the others show their shell with every
 * control dead, never an empty panel. */
#define PC_MEM_TAG MEM_UI
#include "app.h"
#include <stdio.h>
#include <string.h>

enum { G_COLOR, G_PROPS, G_CHARACTER, G_NAVIGATOR, G_HISTORY, G_LAYERS, G_BRUSHES, G_COUNT };

typedef struct { const char *id, *label, *icon; } DockTab;
/* `icon` names a Lucide glyph: the collapsed panel header shows it before the label, as the
 * reference editor's do. */
static const DockTab TABS[] = {
	{ "color", "Color", "palette" }, { "swatches", "Swatches", "swatch-book" }, { "gradients", "Gradients", "gradient" }, { "patterns", "Patterns", "grid-3x3" },
	{ "properties", "Properties", "sliders-horizontal" }, { "adjustments", "Adjustments", "adjustment-layer" },
	{ "character", "Character", "type" }, { "paragraph", "Paragraph", "align-left" },
	{ "navigator", "Navigator", "compass" }, { "histogram", "Histogram", "gauge" }, { "info", "Info", "info" },
	{ "history", "History", "clock" }, { "actions", "Actions", "play" }, { "layerComps", "Layer Comps", "layers" },
	{ "layers", "Layers", "layers" }, { "channels", "Channels", "circle-dot" }, { "paths", "Paths", "pen-tool" },
	{ "brushes", "Brushes", "brush" },
};
#define NTABS ((int)(sizeof TABS / sizeof TABS[0]))

typedef struct { int first, count, def_h; const char *rail, *tip; } DockGroup;
static const DockGroup GROUPS[] = {
	{ 0, 4, 250, "palette", "Color & Swatches" },
	{ 4, 2, 250, "sliders-horizontal", "Properties" },
	{ 6, 2, 200, "type", "Character" },
	{ 8, 3, 200, "navigation", "Navigator" },
	{ 11, 3, 170, "clock", "History" },
	{ 14, 3, 330, "layers", "Layers" },
	{ 17, 1, 190, "brush", "Brushes" },
};

static int g_h[G_COUNT];
static int g_resize = -1;
static int g_resize_h0;
static uint32_t g_edge_id;

static bool *group_flag(App *a, int g) {
	switch (g) {
	case G_COLOR: return &a->show_color;
	case G_PROPS: return &a->show_props;
	case G_CHARACTER: return &a->show_character;
	case G_NAVIGATOR: return &a->show_navigator;
	case G_HISTORY: return &a->show_history;
	case G_LAYERS: return &a->show_layers;
	default: return &a->show_brushes;
	}
}

static int group_of(int tab) {
	for (int g = 0; g < G_COUNT; g++)
		if (tab >= GROUPS[g].first && tab < GROUPS[g].first + GROUPS[g].count) return g;
	return G_COLOR;
}

static void draw_body(App *a, int tab, Rect body) {
	switch (tab) {
	case 0: gui_panel_color(a, body); break;
	case 1: gui_panel_swatches(a, body); break;
	case 2: gui_panel_gradients(a, body); break;
	case 3: gui_panel_patterns(a, body); break;
	case 4: case 5: app_draw_properties_panel(a, body); break;
	case 6: gui_panel_character(a, body); break;
	case 7: gui_panel_paragraph(a, body); break;
	case 8: gui_panel_navigator(a, body); break;
	case 9: gui_panel_histogram(a, body); break;
	case 10: gui_panel_info(a, body); break;
	case 11: gui_panel_history(a, body); break;
	case 12: gui_panel_actions(a, body); break;
	case 13: gui_panel_comps(a, body); break;
	case 14: gui_panel_layers(a, body); break;
	case 15: gui_panel_channels(a, body); break;
	case 16: gui_panel_paths(a, body); break;
	default: gui_panel_brushes(a, body); break;
	}
}

/* The selected tab of a group, as a position inside it (0 = its first tab). Properties keeps its
 * own a->props_tab, which app_props.c reads, so the dock and that panel never disagree. */
static int *group_sel(App *a, int g) {
	return g == G_PROPS ? &a->props_tab : &a->dock_tab[g];
}

static int group_tab(App *a, int g) {
	int rel = *group_sel(a, g);
	if (rel < 0 || rel >= GROUPS[g].count) rel = *group_sel(a, g) = 0;
	return GROUPS[g].first + rel;
}

/* The group's header: its tabs, the panel menu, and the collapse chevron. */
static Rect draw_header(App *a, Rect r, int g) {
	Ui *u = &a->ui;
	Rect h = rect_make(r.x0, r.y0, r.x1, r.y0 + S(u, 26)); /* 26 px: the reference panel header */
	fill_rect(&u->fb, h, u->t.tab_strip);
	Rect menu = rect_xywh(h.x1 - S(u, 44), h.y0 + S(u, 6), S(u, 16), S(u, 14));
	Rect chev = rect_xywh(h.x1 - S(u, 24), h.y0 + S(u, 6), S(u, 14), S(u, 14));
	Rect tab_clip = rect_make(h.x0, h.y0, menu.x0 - S(u, 2), h.y1);
	fb_set_clip(&u->fb, tab_clip);
	int x = h.x0;
	int *sel = group_sel(a, g);
	for (int i = 0; i < GROUPS[g].count; i++) {
		int tab = GROUPS[g].first + i;
		int w = text_width(FONT_MEDIUM, TABS[tab].label) + S(u, 14);
		Rect tr = rect_make(x, h.y0, x + w, h.y1);
		ui_tab(u, tr, TABS[tab].label, i == *sel);
		if (rect_contains(tab_clip, u->mx, u->my)) {
			if (ui_clicked(u, uid("docktab", tab), tr)) *sel = i;
			if (ui_hover(u, tr)) ui_tip(u, true, uid("docktab", tab), tr, TABS[tab].label);
		}
		x += w;
	}
	fb_reset_clip(&u->fb);
	ui_icon(u, "ellipsis", (menu.x0 + menu.x1) / 2, (menu.y0 + menu.y1) / 2, S(u, 14), u->t.text_faint);
	if (u->pressed && !u->press_consumed && rect_contains(menu, u->mx, u->my)) {
		ui_open_popup(u, POPUP_DROPDOWN, uid("dockmenu", g), menu);
		static const char *items[] = { "Float Panel", "Group with", "Close Panel", "Close Tab Group" };
		for (int i = 0; i < 4; i++) ui_popup_item(u, items[i], NULL, false, false, false);
		u->popup.r = rect_xywh(menu.x0, menu.y1, S(u, 190), S(u, 8) + 4 * S(u, 24));
		u->press_consumed = true;
	}
	if (ui_icon_button(u, uid("dockchev", g), chev, *group_flag(a, g) ? "chevron-down" : "chevron-right", false, true))
		*group_flag(a, g) = !*group_flag(a, g);
	return rect_make(r.x0, h.y1, r.x1, r.y1);
}

/* The height of a group, and the border under it that resizes it. */
static int group_height(App *a, int g, int y, int bottom) {
	Ui *u = &a->ui;
	if (!*group_flag(a, g)) return S(u, 26);
	int h = imax(S(u, 60), g_h[g]);
	if (y + h > bottom) h = imax(S(u, 60), bottom - y);
	return h;
}

static void group_resize_edge(App *a, int g, int x0, int x1, int y, int h) {
	Ui *u = &a->ui;
	uint32_t id = uid("dock.edge", g);
	Rect edge = rect_make(x0, y + h - S(u, 2), x1, y + h + S(u, 3));
	if (u->pressed && !u->press_consumed && rect_contains(edge, u->mx, u->my)) {
		g_resize = g;
		g_resize_h0 = h;
		g_edge_id = id;
		u->press_consumed = true;
	}
	if (g_resize == g && u->down) g_h[g] = imax(S(u, 60), g_resize_h0 + (u->my - u->press_y));
	if (g_resize == g && u->released) g_resize = -1;
	if (ui_hover(u, edge)) u->cursor = IDC_SIZENS;
}

/* The rail: six buttons in dock.rs order, each toggling its group. */
static void draw_rail(App *a, Rect strip) {
	Ui *u = &a->ui;
	fill_rect(&u->fb, strip, u->t.dock);
	fill_rect(&u->fb, rect_make(strip.x0, strip.y0, strip.x0 + imax(1, S(u, 1)), strip.y1), u->t.separator);
	int order[] = { G_PROPS, G_NAVIGATOR, G_COLOR, G_LAYERS, G_HISTORY, G_BRUSHES };
	int bw = S(u, 22);
	int y = strip.y0 + S(u, 6);
	for (int i = 0; i < 6; i++) {
		int g = order[i];
		Rect r = rect_xywh(strip.x0 + (rect_w(strip) - bw) / 2, y, bw, bw);
		bool on = *group_flag(a, g);
		if (on) fill_rrect(&u->fb, r, u->t.radius_sm, u->t.card);
		if (ui_icon_button(u, uid("strip", g), r, GROUPS[g].rail, false, true)) *group_flag(a, g) = !*group_flag(a, g);
		if (ui_hover(u, r)) {
			snprintf(a->s.status, sizeof a->s.status, "%s", GROUPS[g].tip);
			ui_tip(u, true, uid("strip", g), r, GROUPS[g].tip);
		}
		y += S(u, 34);
	}
}

void gui_dock(App *a, Rect strip, Rect dock) {
	Ui *u = &a->ui;
	static bool inited;
	if (!inited) {
		for (int g = 0; g < G_COUNT; g++) g_h[g] = GROUPS[g].def_h;
		inited = true;
	}
	draw_rail(a, strip);
	fill_rect(&u->fb, dock, u->t.dock);
	int y = dock.y0, gap = S(u, 2);
	for (int g = 0; g < G_COUNT; g++) {
		bool open = *group_flag(a, g);
		int h = open ? group_height(a, g, y, dock.y1) : S(u, 26);
		if (open && g == G_LAYERS) { /* Layers takes what the groups under it leave, as Photoshop's does */
			int below = 0;
			for (int k = g + 1; k < G_COUNT; k++) below += (*group_flag(a, k) ? imax(S(u, 60), g_h[k]) : S(u, 26)) + gap;
			h = imax(h, dock.y1 - y - below);
		}
		if (y + h > dock.y1) h = dock.y1 - y;
		if (h <= 0) break;
		if (open) group_resize_edge(a, g, dock.x0, dock.x1, y, h);
		Rect r = rect_make(dock.x0, y, dock.x1, y + h);
		if (open) {
			fill_rect(&u->fb, r, u->t.card);
			Rect body = draw_header(a, r, g);
			if (rect_h(body) > S(u, 4)) {
				fb_set_clip(&u->fb, body);
				draw_body(a, group_tab(a, g), body);
				fb_reset_clip(&u->fb);
			}
			stroke_rrect(&u->fb, r, 0, 1, u->t.card_border);
		} else {
			bool hov = ui_hover(u, r);
			fill_rect(&u->fb, r, hov ? u->t.hover : u->t.tab_strip);
			const char *ic = TABS[group_tab(a, g)].icon;
			if (ic) ui_icon(u, ic, r.x0 + S(u, 15), (r.y0 + r.y1) / 2, S(u, 13), u->t.icon);
			draw_text(&u->fb, rect_make(r.x0 + S(u, 28), r.y0, r.x1 - S(u, 36), r.y1), TABS[group_tab(a, g)].label,
				FONT_MEDIUM, hov ? u->t.text : u->t.text_dim, ALIGN_LEFT);
			ui_icon(u, "chevron-right", r.x1 - S(u, 17), (r.y0 + r.y1) / 2, S(u, 13), u->t.text_dim);
			if (hov) ui_tip(u, true, uid("dockgroup", g), r, TABS[group_tab(a, g)].label);
			if (ui_clicked(u, uid("dockhdr", g), r)) *group_flag(a, g) = true;
			stroke_rrect(&u->fb, r, 0, 1, u->t.card_border);
		}
		y += h + gap;
	}
}

/* Window menu's panel entries: a group toggles, a tab opens its group on that tab. */
bool gui_dock_command(App *a, const char *id) {
	if (strncmp(id, "window.", 7) != 0) return false;
	const char *name = id + 7;
	if (!strcmp(name, "theme.photo") || !strcmp(name, "theme.pro") || !strcmp(name, "theme.proMedium")) return false;
	/* the two bars are not dock groups: they hide on their own */
	if (!strcmp(name, "panel.options")) { a->show_options = !a->show_options; a->dirty_chrome = true; return true; }
	if (!strcmp(name, "panel.tools")) { a->show_toolbox = !a->show_toolbox; a->dirty_chrome = true; return true; }
	const char *gname[] = { "color", "properties", "character", "navigator", "history", "layers", "brushes" };
	for (int g = 0; g < G_COUNT; g++)
		if (!strcmp(name, gname[g])) {
			bool *f = group_flag(a, g);
			if (ui_popup_open(&a->ui)) ui_close_popup(&a->ui);
			*f = !*f;
			return true;
		}
	for (int t = 0; t < NTABS; t++)
		if (!strcmp(name, TABS[t].id)) {
			int g = group_of(t);
			*group_flag(a, g) = true;
			*group_sel(a, g) = t - GROUPS[g].first;
			return true;
		}
	return false;
}
