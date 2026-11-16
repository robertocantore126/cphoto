/* The right dock: PhotoCraft's six rail buttons, seven groups and eighteen tabs (PANELS in
 * panel_docking.rs). The panels cphoto can fill are live; the others show their shell with every
 * control dead, never an empty panel. */
#define PC_MEM_TAG MEM_UI
#include "app.h"
#include <stdio.h>
#include <string.h>

enum { G_COLOR, G_PROPS, G_CHARACTER, G_NAVIGATOR, G_HISTORY, G_LAYERS, G_BRUSHES, G_COUNT };

typedef struct { const char *id, *label; } DockTab;
static const DockTab TABS[] = {
	{ "color", "Color" }, { "swatches", "Swatches" }, { "gradients", "Gradients" }, { "patterns", "Patterns" },
	{ "properties", "Properties" }, { "adjustments", "Adjustments" },
	{ "character", "Character" }, { "paragraph", "Paragraph" },
	{ "navigator", "Navigator" }, { "histogram", "Histogram" }, { "info", "Info" },
	{ "history", "History" }, { "actions", "Actions" }, { "layerComps", "Layer Comps" },
	{ "layers", "Layers" }, { "channels", "Channels" }, { "paths", "Paths" },
	{ "brushes", "Brushes" },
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
	Rect h = rect_make(r.x0, r.y0, r.x1, r.y0 + S(u, 28));
	fill_rect(&u->fb, h, u->t.tab_strip);
	int x = h.x0;
	int *sel = group_sel(a, g);
	for (int i = 0; i < GROUPS[g].count; i++) {
		int tab = GROUPS[g].first + i;
		int w = text_width(FONT_MEDIUM, TABS[tab].label) + S(u, 24);
		ui_tab(u, rect_make(x, h.y0, x + w, h.y1), TABS[tab].label, i == *sel);
		if (ui_clicked(u, uid("docktab", tab), rect_make(x, h.y0, x + w, h.y1))) *sel = i;
		x += w;
	}
	Rect menu = rect_xywh(h.x1 - S(u, 44), h.y0 + S(u, 7), S(u, 16), S(u, 14));
	Rect chev = rect_xywh(h.x1 - S(u, 24), h.y0 + S(u, 7), S(u, 14), S(u, 14));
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
	if (!*group_flag(a, g)) return S(u, 28);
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
		g_edge_id = id;
		u->press_consumed = true;
	}
	if (g_resize == g && u->down) g_h[g] = imax(S(u, 60), y + (u->my - u->press_y) + h - y);
	if (g_resize == g && u->released) g_resize = -1;
	if (ui_hover(u, edge)) u->cursor = IDC_SIZENS;
}

/* The rail: six buttons in dock.rs order, each toggling its group. */
static void draw_rail(App *a, Rect strip) {
	Ui *u = &a->ui;
	fill_rect(&u->fb, strip, u->t.chrome);
	fill_rect(&u->fb, rect_make(strip.x0, strip.y0, strip.x0 + imax(1, S(u, 1)), strip.y1), u->t.separator);
	int order[] = { G_PROPS, G_NAVIGATOR, G_COLOR, G_LAYERS, G_HISTORY, G_BRUSHES };
	int y = strip.y0 + S(u, 8);
	for (int i = 0; i < 6; i++) {
		int g = order[i];
		Rect r = rect_xywh(strip.x0 + (rect_w(strip) - S(u, 30)) / 2, y, S(u, 30), S(u, 30));
		/* a rail button's "on" is a quiet fill, as rail_button in icons.rs */
		bool on = *group_flag(a, g);
		if (on) { fill_rrect(&u->fb, r, u->t.radius_sm, u->t.card); stroke_rrect(&u->fb, r, u->t.radius_sm, 1, u->t.card_border); }
		if (ui_icon_button(u, uid("strip", g), r, GROUPS[g].rail, false, true)) *group_flag(a, g) = !*group_flag(a, g);
		if (ui_hover(u, r)) snprintf(a->s.status, sizeof a->s.status, "%s", GROUPS[g].tip);
		y += S(u, 36);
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
		int h = open ? group_height(a, g, y, dock.y1) : S(u, 28);
		if (open && g == G_LAYERS) { /* Layers takes what the groups under it leave, as Photoshop's does */
			int below = 0;
			for (int k = g + 1; k < G_COUNT; k++) below += (*group_flag(a, k) ? imax(S(u, 60), g_h[k]) : S(u, 28)) + gap;
			h = imax(h, dock.y1 - y - below);
		}
		if (y + h > dock.y1) h = dock.y1 - y;
		if (h <= 0) break;
		if (open) group_resize_edge(a, g, dock.x0, dock.x1, y, h);
		Rect r = rect_make(dock.x0, y, dock.x1, y + h);
		if (open) {
			fill_rect(&u->fb, r, u->t.card);
			Rect body = draw_header(a, r, g);
			draw_body(a, group_tab(a, g), body);
			stroke_rrect(&u->fb, r, 0, 1, u->t.card_border);
		} else {
			fill_rect(&u->fb, r, u->t.card);
			Rect h2 = rect_make(r.x0, r.y0, r.x1, r.y1);
			draw_text(&u->fb, rect_make(h2.x0 + S(u, 10), h2.y0, h2.x1 - S(u, 40), h2.y1), TABS[group_tab(a, g)].label,
				FONT_MEDIUM, u->t.text_dim, ALIGN_LEFT);
			if (ui_icon_button(u, uid("dockchev", g), rect_xywh(h2.x1 - S(u, 24), h2.y0 + S(u, 7), S(u, 14), S(u, 14)),
				"chevron-right", false, true)) *group_flag(a, g) = true;
		}
		y += h + gap;
	}
}

/* Window menu's panel entries: a group toggles, a tab opens its group on that tab. */
bool gui_dock_command(App *a, const char *id) {
	if (strncmp(id, "window.", 7) != 0) return false;
	const char *name = id + 7;
	if (!strcmp(name, "theme.pro") || !strcmp(name, "theme.proMedium")) return false;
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
