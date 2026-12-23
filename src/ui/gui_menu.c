/* The menu bar and its popups: PhotoCraft's full tree (menu_catalog.c), nested to three levels,
 * with a submenu opening to the right on hover and keyboard navigation that skips dead items.
 * A dead item is drawn grey and does nothing; with CPHOTO_GUI_PREVIEW=1 it opens its shell. */
#define PC_MEM_TAG MEM_UI
#include "app_paint_mode.h"
#include "gui_dialog.h"
#include "menu_catalog.h"
#include <stdio.h>
#include <string.h>

#define MENU_MAX_ROWS 160
#define MENU_LEVELS 4
#define MENU_MAX_TITLES 12
#define MENU_ARENA 49152

typedef struct {
	const char *label, *shortcut, *id;  /* id NULL on a separator or a submenu row */
	const char *sub;                    /* submenu label, NULL on a leaf */
	bool sep;
} MenuRow;

static const char *const MENU_TITLES[] = { "File", "Edit", "Image", "Layer", "Type", "Select", "Filter", "View", "Window", "Help" };
#define NTITLES ((int)(sizeof MENU_TITLES / sizeof MENU_TITLES[0]))

/* Entries PhotoCraft adds outside its catalogue: cphoto's themes, the panels the dock gained, Help. */
typedef struct { const char *path, *label, *shortcut, *id; } MenuExtra;
static const MenuExtra MENU_EXTRA[] = {
	{ "Window", "Photo", "", "window.theme.photo" },
	{ "Window", "Pro (Dark)", "", "window.theme.pro" },
	{ "Window", "Pro (Medium Gray)", "", "window.theme.proMedium" },
	{ "Window", "Character", "", "window.character" },
	{ "Window", "Navigator", "", "window.navigator" },
	{ "Window", "Brushes", "", "window.brushes" },
	{ "Help/About cphoto", "About cphoto", "", "help.about" },
};

static int g_open = -1;
static int g_sel[MENU_LEVELS];
static int g_scroll[MENU_LEVELS];
static Rect g_rect[MENU_LEVELS];
static int g_aim_x[MENU_LEVELS];
static int g_aim_y[MENU_LEVELS];
static int g_aim_frames[MENU_LEVELS];
static bool g_sub_open[MENU_LEVELS];
static Rect g_titles[MENU_MAX_TITLES];
static int g_ntitles;
static MenuRow g_rows[MENU_LEVELS][MENU_MAX_ROWS];
static MenuRow g_scratch[MENU_MAX_ROWS];
static char g_key[MENU_LEVELS][192];
static char g_arena[MENU_ARENA];
static size_t g_arena_used;

static int row_sep_h(Ui *u) { return S(u, 7); }
static int row_h(Ui *u) { return S(u, 23); }

/* ---------------- rows ---------------- */

static const char *arena_dup(const char *s, size_t len) {
	if (g_arena_used + len + 1 > MENU_ARENA) len = MENU_ARENA > g_arena_used + 1 ? MENU_ARENA - g_arena_used - 1 : 0;
	char *out = g_arena + g_arena_used;
	memcpy(out, s, len);
	out[len] = 0;
	g_arena_used += len + 1;
	return out;
}

static void row_leaf(MenuRow *rows, int *n, const char *label, const char *sc, const char *id) {
	if (*n >= MENU_MAX_ROWS) return;
	MenuRow *r = &rows[(*n)++];
	bool sep = strcmp(id, "---") == 0;
	r->label = sep ? "" : label;
	r->id = id;
	r->shortcut = sc ? sc : "";
	r->sub = NULL;
	r->sep = sep;
}

static void row_sub(MenuRow *rows, int *n, const char *label, size_t len) {
	if (*n >= MENU_MAX_ROWS) return;
	for (int i = 0; i < *n; i++)
		if (rows[i].sub && strlen(rows[i].sub) == len && strncmp(rows[i].sub, label, len) == 0) return;
	MenuRow *r = &rows[(*n)++];
	r->label = arena_dup(label, len);
	r->id = NULL;
	r->shortcut = "";
	r->sub = r->label;
	r->sep = false;
}

/* One catalogue entry under `key`: a leaf when its path is the key itself, otherwise a submenu row
 * for the next path component, placed where its first child appears. */
static void row_entry(MenuRow *rows, int *n, const char *key, const char *path, const char *label,
                      const char *sc, const char *id) {
	size_t kl = strlen(key);
	if (strncmp(path, key, kl) != 0 || (path[kl] != 0 && path[kl] != '/')) return;
	if (path[kl] == 0) { row_leaf(rows, n, label, sc, id); return; }
	const char *rest = path + kl + 1, *slash = strchr(rest, '/');
	row_sub(rows, n, rest, slash ? (size_t)(slash - rest) : strlen(rest));
}

static int collect(const char *key, MenuRow *rows) {
	int n = 0, parts = menu_catalog_parts();
	for (int p = 0; p < parts; p++) {
		int cnt = 0;
		const MenuEntry *tab = menu_catalog_part(p, &cnt);
		for (int i = 0; i < cnt; i++)
			row_entry(rows, &n, key, tab[i].path, tab[i].label, tab[i].shortcut, tab[i].id);
	}
	for (size_t i = 0; i < sizeof MENU_EXTRA / sizeof MENU_EXTRA[0]; i++)
		row_entry(rows, &n, key, MENU_EXTRA[i].path, MENU_EXTRA[i].label, MENU_EXTRA[i].shortcut, MENU_EXTRA[i].id);
	return n;
}

static void sub_key(char *out, size_t cap, const char *parent, const char *label) {
	snprintf(out, cap, "%s/%s", parent, label);
}

/* ---------------- Help > Search (PhotoCraft menus/search.rs) ---------------- */

#define HELP_MENU 9
#define SEARCH_MAX 15
static char g_query[64];

static void lower(const char *s, char *out, size_t cap) {
	size_t i = 0;
	for (; s[i] && i + 1 < cap; i++) out[i] = (char)((s[i] >= 'A' && s[i] <= 'Z') ? s[i] + 32 : s[i]);
	out[i] = 0;
}

/* The label starting with the query, then a word of it, then anywhere in it, then its menu path. */
static int search_rank(const char *q, const char *label, const char *path) {
	char l[160], p[192];
	lower(label, l, sizeof l);
	lower(path, p, sizeof p);
	size_t n = strlen(q);
	if (!strncmp(l, q, n)) return 0;
	for (const char *w = l; *w; w++)
		if ((w == l || !((w[-1] >= 'a' && w[-1] <= 'z') || (w[-1] >= '0' && w[-1] <= '9'))) && !strncmp(w, q, n)) return 1;
	if (strstr(l, q)) return 2;
	if (strstr(p, q)) return 3;
	return -1;
}

static void search_consider(MenuRow *rows, int *n, int *ranks, const char *q, const char *path, const char *label, const char *sc, const char *id) {
	if (!strcmp(id, "---")) return;
	int r = search_rank(q, label, path);
	if (r < 0) return;
	for (int i = 0; i < *n; i++) if (!strcmp(rows[i].id, id)) return; /* one row per command */
	if (*n >= SEARCH_MAX && r >= ranks[*n - 1]) return;
	int at = *n < SEARCH_MAX ? (*n)++ : SEARCH_MAX - 1;
	while (at > 0 && ranks[at - 1] > r) { rows[at] = rows[at - 1]; ranks[at] = ranks[at - 1]; at--; }
	char shown[192];
	snprintf(shown, sizeof shown, "%s   (%s)", label, path);
	for (char *c = shown; *c; c++) if (*c == '/') *c = '>';
	rows[at] = (MenuRow){ arena_dup(shown, strlen(shown)), sc ? sc : "", id, NULL, false };
	ranks[at] = r;
}

static int search_rows(MenuRow *rows) {
	char q[64];
	lower(g_query, q, sizeof q);
	int n = 0, ranks[SEARCH_MAX];
	int parts = menu_catalog_parts();
	for (int p = 0; p < parts; p++) {
		int cnt = 0;
		const MenuEntry *tab = menu_catalog_part(p, &cnt);
		for (int i = 0; i < cnt; i++) search_consider(rows, &n, ranks, q, tab[i].path, tab[i].label, tab[i].shortcut, tab[i].id);
	}
	for (size_t i = 0; i < sizeof MENU_EXTRA / sizeof MENU_EXTRA[0]; i++)
		search_consider(rows, &n, ranks, q, MENU_EXTRA[i].path, MENU_EXTRA[i].label, MENU_EXTRA[i].shortcut, MENU_EXTRA[i].id);
	return n;
}

static bool searching(void) { return g_query[0] != 0; }

/* The rows of a level: the menu's own, or the search results under Help's field. */
static int level_rows(int level, MenuRow *rows) {
	if (level == 0 && searching()) return search_rows(rows);
	return collect(level == 0 ? MENU_TITLES[g_open] : g_key[level], rows);
}

/* ---------------- state of a row ---------------- */

static bool row_ok(App *a, const char *id) {
	if (!id || !cmd_live(id)) return false;
	const char *real = gui_alias(id);
	if (app_persp_crop_blocks_menu(a, real)) return false;
	if (!strcmp(real, "image.crop"))
		return app_crop_pending(a) || app_persp_crop_has_quad(a) || cmd_enabled(&a->s, real);
	const Command *c = cmd_find(real);
	if (c) return cmd_enabled(&a->s, real);
	if (!strcmp(real, "layer.style.blending")) return app_fx_can_style(&a->s);
	if (!strncmp(real, "layer.layerStyle.", 17)) {
		if (!strcmp(real, "layer.layerStyle.globalLight")) return a->s.doc != NULL;
		if (!strcmp(real, "layer.layerStyle.scaleEffects")) {
			const Layer *al = a->s.doc ? doc_active(a->s.doc) : NULL;
			return al && al->fx && al->fx->n > 0;
		}
		return app_fx_can_style(&a->s);
	}
	if (!strcmp(real, "layer.new.group")) return a->s.doc != NULL;
	if (!strncmp(real, "layer.newFillLayer.", 19)) return a->s.doc != NULL;
	if (!strcmp(real, "image.adjustments.shadowsHighlights") || !strcmp(real, "image.adjustments.hdrToning") ||
	    !strcmp(real, "image.adjustments.matchColor") || !strcmp(real, "image.adjustments.replaceColor")) {
		const Layer *l = a->s.doc ? doc_active(a->s.doc) : NULL;
		return l && doc_layer_can(a->s.doc, a->s.doc->active, LOCK_ACT_PAINT, false);
	}
	if (!strncmp(real, "view.", 5)) return a->s.doc != NULL;
	if (!strcmp(real, "image.imageSize") || !strcmp(real, "image.canvasSize")) return a->s.doc != NULL;
	if (!strcmp(real, "image.rotation.arbitrary") || !strcmp(real, "image.trim")) return a->s.doc != NULL;
	if (!strcmp(real, "edit.freeTransform") || !strncmp(real, "edit.transform.", 15))
		return engine_transform_can_start(&a->s, NULL, 0);
	if (!strcmp(real, "select.selectAndMask")) return a->s.doc && a->s.doc->has_selection;
	if (!strcmp(real, "layer.smartObjects.replaceContents") || !strcmp(real, "layer.smartObjects.exportContents")) {
		const Layer *l = a->s.doc ? doc_active(a->s.doc) : NULL;
		return l && l->kind == LAYER_SMART;
	}
	if (!strcmp(real, "layer.smartFilter.blendingOptions")) {
		const Layer *l = a->s.doc ? doc_active(a->s.doc) : NULL;
		return l && l->kind == LAYER_SMART && l->smart && l->smart->n_filters > 0;
	}
	if (!strncmp(real, "filter.", 7)) { /* a filter needs pixels: the layer, smart object, or targeted mask */
		if (!strcmp(real, "filter.lastFilter") && !a->has_last_filter) return false;
		const Layer *l = a->s.doc ? doc_active(a->s.doc) : NULL;
		if (!l) return false;
		if (!strcmp(real, "filter.liquify")) return l->kind == LAYER_RASTER || session_paints_mask(&a->s, l);
		return l->kind == LAYER_RASTER || l->kind == LAYER_SMART || session_paints_mask(&a->s, l);
	}
	return true;
}

static bool sub_ok(App *a, const char *parent, const char *label, int depth) {
	char key[192];
	size_t mark = g_arena_used;
	sub_key(key, sizeof key, parent, label);
	int n = collect(key, g_scratch);
	for (int i = 0; i < n; i++) {
		if (g_scratch[i].sub) {
			if (depth < 2 && sub_ok(a, key, g_scratch[i].sub, depth + 1)) { g_arena_used = mark; return true; }
		} else if (row_ok(a, g_scratch[i].id)) { g_arena_used = mark; return true; }
	}
	g_arena_used = mark;
	return false;
}

static bool row_enabled(App *a, const MenuRow *r, const char *parent) {
	if (r->sep) return false;
	if (r->sub) return gui_preview() || sub_ok(a, parent, r->sub, 1);
	return row_ok(a, r->id);
}

static bool menu_checked(App *a, const char *id) {
	const char *real = gui_alias(id ? id : "");
	if (!strcmp(real, "window.theme.photo")) return a->theme == THEME_PHOTOPEA;
	if (!strcmp(real, "window.theme.pro")) return a->theme == THEME_PRO_DARK;
	if (!strcmp(real, "window.theme.proMedium")) return a->theme == THEME_PRO_MEDIUM;
	if (!strcmp(real, "window.color")) return a->show_color;
	if (!strcmp(real, "window.history")) return a->show_history;
	if (!strcmp(real, "window.layers")) return a->show_layers;
	if (!strcmp(real, "window.properties")) return a->show_props && a->props_tab == 0;
	if (!strcmp(real, "window.adjustments")) return a->show_props && a->props_tab == 1;
	if (!strcmp(real, "window.character") || !strcmp(real, "window.navigator") || !strcmp(real, "window.brushes")) return true;
	if (!strcmp(real, "window.panel.options")) return a->show_options;
	if (!strcmp(real, "window.panel.tools")) return a->show_toolbox;
	return app_extra_menu_checked(a, real);
}

/* ---------------- geometry and drawing ---------------- */

static int popup_height(Ui *u, const MenuRow *rows, int n) {
	int h = S(u, 8);
	for (int i = 0; i < n; i++) h += rows[i].sep ? row_sep_h(u) : row_h(u);
	return h;
}

static int popup_width(Ui *u, const MenuRow *rows, int n) {
	int w = S(u, 220);
	for (int i = 0; i < n; i++) {
		if (rows[i].sep) continue;
		int tw = text_width(FONT_BODY, rows[i].label) + S(u, 46);
		if (rows[i].sub) tw += S(u, 18);
		if (rows[i].shortcut[0]) tw += text_width(FONT_BODY, rows[i].shortcut) + S(u, 34);
		if (tw > w) w = tw;
	}
	return w;
}

/* Top of row `idx` inside a popup of `n` rows, in popup coordinates (before the scroll). */
static int row_y(Ui *u, const MenuRow *rows, int idx) {
	int y = S(u, 4);
	for (int i = 0; i < idx && i < MENU_MAX_ROWS; i++) y += rows[i].sep ? row_sep_h(u) : row_h(u);
	return y;
}

static Rect row_rect(Ui *u, Rect r, const MenuRow *rows, int idx, int scroll) {
	int y = r.y0 + row_y(u, rows, idx) - scroll;
	return rect_make(r.x0 + S(u, 4), y, r.x1 - S(u, 4), y + row_h(u));
}

static int popup_hover(Ui *u, Rect r, const MenuRow *rows, int n, int scroll) {
	if (!rect_contains(r, u->mx, u->my)) return -1;
	int y = r.y0 + S(u, 4) - scroll, ih = row_h(u);
	for (int i = 0; i < n; i++) {
		if (rows[i].sep) { y += row_sep_h(u); continue; }
		if (u->my >= y && u->my < y + ih) return i;
		y += ih;
	}
	return -1;
}

static void draw_popup(App *a, Rect r, const MenuRow *rows, int n, int sel, int scroll, const char *parent) {
	Ui *u = &a->ui;
	fill_rrect(&u->fb, rect_make(r.x0 + S(u, 2), r.y0 + S(u, 3), r.x1 + S(u, 2), r.y1 + S(u, 4)), u->t.radius, rgba(0, 0, 0, 90));
	fill_rrect(&u->fb, r, u->t.radius, u->t.card);
	stroke_rrect(&u->fb, r, u->t.radius, fmax2(1.0f, u->sc), u->t.field_border);
	fb_set_clip(&u->fb, rect_make(r.x0 + 1, r.y0 + 2, r.x1 - 1, r.y1 - 2));
	int y = r.y0 + S(u, 4) - scroll, ih = row_h(u);
	for (int i = 0; i < n; i++) {
		if (rows[i].sep) {
			int sy = y + row_sep_h(u) / 2;
			fill_rect(&u->fb, rect_make(r.x0 + S(u, 8), sy, r.x1 - S(u, 8), sy + imax(1, S(u, 1))), u->t.field_border);
			y += row_sep_h(u);
			continue;
		}
		Rect ir = rect_make(r.x0 + S(u, 4), y, r.x1 - S(u, 4), y + ih);
		if (ir.y1 >= r.y0 && ir.y0 <= r.y1) {
			bool on = row_enabled(a, &rows[i], parent);
			bool hov = i == sel && on;
			if (hov) fill_rrect(&u->fb, ir, u->t.radius_sm, u->t.accent);
			Color tc = !on ? u->t.text_faint : (hov ? rgb(255, 255, 255) : u->t.text);
			if (rows[i].id && menu_checked(a, rows[i].id)) ui_icon(u, "check", ir.x0 + S(u, 12), (ir.y0 + ir.y1) / 2, S(u, 14), tc);
			draw_text(&u->fb, rect_make(ir.x0 + S(u, 26), ir.y0, ir.x1 - S(u, 8), ir.y1), rows[i].label, FONT_BODY, tc, ALIGN_LEFT);
			if (rows[i].shortcut[0])
				draw_text(&u->fb, rect_make(ir.x0, ir.y0, ir.x1 - S(u, 26), ir.y1), rows[i].shortcut, FONT_BODY,
					hov ? rgb(235, 235, 235) : u->t.text_faint, ALIGN_RIGHT);
			if (rows[i].sub) ui_icon(u, "chevron-right", ir.x1 - S(u, 12), (ir.y0 + ir.y1) / 2, S(u, 13), tc);
		}
		y += ih;
	}
	fb_reset_clip(&u->fb);
}

/* The popup of `level`, opened beside its parent row; it flips to the left when it would not fit. */
static Rect place_popup(App *a, int level, Rect parent, Rect parent_row, int w, int h) {
	Ui *u = &a->ui;
	Rect r;
	if (level == 0) {
		r = rect_xywh(parent.x0, a->menu_bar.y1, w, h);
	} else {
		int x = parent.x1 - S(u, 2);
		if (x + w > u->fb.w - S(u, 4)) x = parent.x0 - w + S(u, 2);
		r = rect_xywh(x, parent_row.y0 - S(u, 4), w, h);
	}
	if (r.x0 < S(u, 4)) r.x0 = S(u, 4);
	if (r.x0 + w > u->fb.w - S(u, 4)) r.x0 = u->fb.w - S(u, 4) - w;
	r.x1 = r.x0 + w;
	if (level > 0 && r.y0 + h > u->fb.h - S(u, 4))
		r.y0 = imax(S(u, 4), u->fb.h - h - S(u, 4));
	int vis = imin(h, u->fb.h - r.y0 - S(u, 4));
	if (level == 0 && vis < S(u, 80)) {
		r.y0 = imax(S(u, 4), u->fb.h - h - S(u, 4));
		vis = imin(h, u->fb.h - r.y0 - S(u, 4));
	}
	r.y1 = r.y0 + imax(S(u, 60), vis);
	return r;
}

static void popup_scroll(Ui *u, Rect r, int content, int *scroll) {
	int max_sc = imax(0, content - rect_h(r));
	if (rect_contains(r, u->mx, u->my) && u->wheel != 0) {
		*scroll = iclamp(*scroll - (int)lroundf(u->wheel * row_h(u) * 2.0f), 0, max_sc);
		u->wheel = 0;
	}
	*scroll = iclamp(*scroll, 0, max_sc);
}

/* ---------------- interaction ---------------- */

static void clear_from(int start) {
	for (int i = start; i < MENU_LEVELS; i++) {
		g_sel[i] = -1;
		g_scroll[i] = 0;
		g_rect[i] = rect_make(0, 0, 0, 0);
		g_aim_frames[i] = 0;
		g_sub_open[i] = false;
		g_key[i][0] = 0;
	}
}

static void close_all(void) {
	g_open = -1;
	g_query[0] = 0;
	clear_from(0);
}

static void run_row(App *a, const MenuRow *r) {
	if (!r->id || r->sep) return;
	if (row_ok(a, r->id)) app_command(a, r->id);
	else if (gui_preview()) gui_dlg_preview(a, r->id);
}

static bool point_aim_tri(Ui *u, int ax, int ay, Rect to, int mx, int my) {
	/* Triangle from last cursor position inside parent row to the open submenu's near edge. */
	if (rect_is_empty(to)) return false;
	int pad = S(u, 8);
	if (to.x0 >= ax) {
		if (mx <= ax || mx >= to.x0) return false;
		float f = (float)(mx - ax) / (float)imax(1, to.x0 - ax);
		float y0 = (float)ay + ((float)to.y0 - (float)ay) * f;
		float y1 = (float)ay + ((float)to.y1 - (float)ay) * f;
		return my >= (int)y0 - pad && my <= (int)y1 + pad;
	}
	if (to.x1 <= ax) {
		if (mx >= ax || mx <= to.x1) return false;
		float f = (float)(ax - mx) / (float)imax(1, ax - to.x1);
		float y0 = (float)ay + ((float)to.y0 - (float)ay) * f;
		float y1 = (float)ay + ((float)to.y1 - (float)ay) * f;
		return my >= (int)y0 - pad && my <= (int)y1 + pad;
	}
	return false;
}

static void menu_overlay(App *a) {
	Ui *u = &a->ui;
	if (g_open < 0) return;
	Rect parent = g_titles[g_open], parent_row = parent;
	bool help = g_open == HELP_MENU;
	if (!help) g_query[0] = 0;
	uint32_t fid = uid("menu.search", 0);
	if (help && u->focus == fid) snprintf(g_query, sizeof g_query, "%s", u->edit); /* live, as it is typed */
	for (int level = 0; level < MENU_LEVELS; level++) {
		const char *key = level == 0 ? MENU_TITLES[g_open] : g_key[level];
		int n = level_rows(level, g_rows[level]);
		int field_h = (help && level == 0) ? S(u, 34) : 0;
		if (!n && !field_h) { clear_from(level); return; }
		int w = imax(popup_width(u, g_rows[level], n), field_h ? S(u, 300) : 0);
		int h = popup_height(u, g_rows[level], n) + field_h;
		Rect full = place_popup(a, level, parent, parent_row, w, h);
		Rect r = full;
		if (field_h) { /* Help > Search: the field over the rows, focused as the menu opens */
			fill_rrect(&u->fb, full, u->t.radius, u->t.card);
			stroke_rrect(&u->fb, full, u->t.radius, fmax2(1.0f, u->sc), u->t.field_border);
			Rect fr = rect_make(full.x0 + S(u, 8), full.y0 + S(u, 6), full.x1 - S(u, 8), full.y0 + field_h - S(u, 4));
			if (u->focus != fid) { u->focus = fid; snprintf(u->edit, sizeof u->edit, "%s", g_query); u->edit_fresh = false; }
			bool committed = false;
			ui_text_field(u, fid, fr, g_query, (int)sizeof g_query, &committed);
			if (!g_query[0] && u->focus == fid && !u->edit[0])
				draw_text(&u->fb, rect_make(fr.x0 + S(u, 8), fr.y0, fr.x1, fr.y1), "Search menus", FONT_BODY, u->t.text_faint, ALIGN_LEFT);
			r.y0 += field_h;
			if (!n) { g_rect[level] = full; clear_from(level + 1); return; }
		}
		g_rect[level] = full;
		popup_scroll(u, r, h - field_h, &g_scroll[level]);
		bool blocked_by_child = false;
		for (int k = level + 1; k < MENU_LEVELS; k++) {
			if (!rect_is_empty(g_rect[k]) && rect_contains(g_rect[k], u->mx, u->my)) { blocked_by_child = true; break; }
		}
		int hov = blocked_by_child ? -1 : popup_hover(u, r, g_rows[level], n, g_scroll[level]);
		bool pressed_here = u->pressed && !u->press_consumed && rect_contains(r, u->mx, u->my) && hov >= 0;
		if (hov >= 0 && hov == g_sel[level]) {
			g_aim_x[level] = u->mx;
			g_aim_y[level] = u->my;
			g_aim_frames[level] = 0;
			if (g_rows[level][hov].sub) g_sub_open[level] = true;
		}
		bool aiming = (level + 1 < MENU_LEVELS && g_sel[level] >= 0 && g_rows[level][g_sel[level]].sub &&
			g_aim_frames[level] < 45 &&
			point_aim_tri(u, g_aim_x[level], g_aim_y[level], g_rect[level + 1], u->mx, u->my));
		if (aiming) g_aim_frames[level]++;
		if (hov >= 0 && hov != g_sel[level] && (!aiming || pressed_here)) {
			g_sel[level] = hov;
			g_aim_x[level] = u->mx;
			g_aim_y[level] = u->my;
			g_aim_frames[level] = 0;
			clear_from(level + 1);
			g_sub_open[level] = g_rows[level][hov].sub != NULL;
		}
		draw_popup(a, r, g_rows[level], n, g_sel[level], g_scroll[level], key);
		if (g_scroll[level] > 0)
			ui_icon(u, "chevron-up", (r.x0 + r.x1) / 2, r.y0 + S(u, 6), S(u, 11), u->t.text_dim);
		if (g_scroll[level] < imax(0, (h - field_h) - rect_h(r)))
			ui_icon(u, "chevron-down", (r.x0 + r.x1) / 2, r.y1 - S(u, 6), S(u, 11), u->t.text_dim);
		if (hov >= 0 && !g_rows[level][hov].sep && !row_enabled(a, &g_rows[level][hov], key)) /* a dead item still names itself */
			snprintf(a->s.status, sizeof a->s.status, "%s \xE2\x80\x94 %s", g_rows[level][hov].label,
				g_rows[level][hov].id && !cmd_live(g_rows[level][hov].id) ? "not available yet" : "not available now");
		MenuRow *row = g_sel[level] >= 0 ? &g_rows[level][g_sel[level]] : NULL;
		if (pressed_here) {
			u->press_consumed = true;
			if (row && row->sub) {
				g_sub_open[level] = true;
				if (level + 1 < MENU_LEVELS) g_sel[level + 1] = 0;
			} else {
				if (row) run_row(a, row);
				close_all();
				return;
			}
		}
		if (!row || !row->sub) {
			g_sub_open[level] = false;
			clear_from(level + 1);
			return;
		}
		if (level + 1 >= MENU_LEVELS) return;
		bool child_active = g_sub_open[level] || (g_sel[level + 1] >= 0) ||
			(!rect_is_empty(g_rect[level + 1]) && rect_contains(g_rect[level + 1], u->mx, u->my)) ||
			aiming || (hov == g_sel[level]);
		if (child_active) {
			parent = r;
			parent_row = row_rect(u, r, g_rows[level], g_sel[level], g_scroll[level]);
			sub_key(g_key[level + 1], sizeof g_key[level + 1], key, row->sub);
		} else {
			clear_from(level + 1);
			return;
		}
	}
}

void gui_menu_bar(App *a) {
	Ui *u = &a->ui;
	Rect bar = a->menu_bar;
	fill_rect(&u->fb, bar, u->t.chrome);
	g_arena_used = 0;
	/* the search field keeps the keyboard only while Help is open */
	if (g_open != HELP_MENU && u->focus == uid("menu.search", 0)) u->focus = 0;
	int x = bar.x0 + S(u, 8);
	g_ntitles = 0;
	for (int m = 0; m < NTITLES; m++) {
		int w = text_width(FONT_BODY, MENU_TITLES[m]) + S(u, 14);
		Rect r = rect_make(x, bar.y0 + S(u, 3), x + w, bar.y1 - S(u, 3));
		g_titles[g_ntitles++] = r;
		bool open = g_open == m;
		if (open || ui_hover(u, r)) fill_rrect(&u->fb, r, u->t.radius_sm, open ? u->t.accent_soft : u->t.hover);
		draw_text(&u->fb, r, MENU_TITLES[m], FONT_BODY, u->t.text, ALIGN_CENTER);
		if (u->pressed && !u->press_consumed && rect_contains(r, u->mx, u->my)) {
			u->press_consumed = true;
			int was = g_open;
			close_all();
			if (was != m) {
				g_open = m;
				g_sel[0] = -1;
			}
		} else if (g_open >= 0 && !open && ui_hover(u, r)) {
			g_open = m;
			clear_from(0);
		}
		x += w;
	}
	app_paint_mode_button(a, bar);
	if (a->s.doc) {
		char t[300];
		snprintf(t, sizeof t, "%s%s", a->s.doc->name, a->s.modified ? "  \xE2\x80\xA2" : "");
		draw_text(&u->fb, rect_make(bar.x0 + S(u, 420), bar.y0, bar.x1 - S(u, 420), bar.y1), t, FONT_MEDIUM,
			u->t.text_dim, ALIGN_CENTER);
	}
	fill_rect(&u->fb, rect_make(bar.x0, bar.y1 - imax(1, S(u, 1)), bar.x1, bar.y1), u->t.separator);
	if (g_open < 0) return;
	menu_overlay(a);
	if (u->pressed && !u->press_consumed) { /* a press anywhere else closes the menu */
		bool on_bar = u->my >= bar.y0 && u->my < bar.y1;
		if (!on_bar) { u->press_consumed = true; close_all(); }
	}
}

/* A press that would reach a widget under the open menus belongs to them. */
bool gui_menu_takes_press(App *a) {
	Ui *u = &a->ui;
	if (g_open < 0) return false;
	for (int i = 0; i < MENU_LEVELS; i++)
		if (g_rect[i].x1 > g_rect[i].x0 && rect_contains(g_rect[i], u->mx, u->my)) return true;
	return u->my >= a->menu_bar.y0 && u->my < a->menu_bar.y1;
}

bool gui_menu_open(void) { return g_open >= 0; }

/* Arrow keys move the deepest open level, Left/Right walk the bar, Enter runs, Esc closes a level. */
bool gui_menu_key(App *a, int vk, int mods) {
	(void)mods;
	if (g_open < 0) {
		/* F10 only: Alt is a modifier (eyedropper, duplicate-drag, option clicks), as in PhotoCraft */
		if (vk == VK_F10) { g_open = 0; clear_from(0); return true; }
		return false;
	}
	int deepest = 0;
	for (int i = 1; i < MENU_LEVELS; i++)
		if (g_key[i][0] && g_sel[i - 1] >= 0 && g_rows[i - 1][g_sel[i - 1]].sub &&
			strstr(g_key[i], g_rows[i - 1][g_sel[i - 1]].sub)) deepest = i;
	if (vk == VK_ESCAPE) {
		clear_from(deepest);
		if (deepest > 0) g_sub_open[deepest - 1] = false;
		else close_all();
		return true;
	}
	if (vk == VK_LEFT) {
		if (deepest > 0) { clear_from(deepest); g_sub_open[deepest - 1] = false; }
		else { g_open = (g_open + NTITLES - 1) % NTITLES; clear_from(0); }
		return true;
	}
	if (vk == VK_RIGHT) {
		MenuRow *row = g_sel[deepest] >= 0 ? &g_rows[deepest][g_sel[deepest]] : NULL;
		if (row && row->sub && deepest + 1 < MENU_LEVELS) {
			g_sub_open[deepest] = true;
			g_sel[deepest + 1] = 0;
		} else {
			g_open = (g_open + 1) % NTITLES;
			clear_from(0);
		}
		return true;
	}
	if (vk == VK_DOWN || vk == VK_UP) {
		int n = level_rows(deepest, g_rows[deepest]);
		int dir = vk == VK_DOWN ? 1 : -1, from = g_sel[deepest];
		for (int step = 0; step < n; step++) {
			from = (from + dir + n) % n;
			const char *key = deepest == 0 ? MENU_TITLES[g_open] : g_key[deepest];
			if (row_enabled(a, &g_rows[deepest][from], key)) {
				g_sel[deepest] = from;
				g_sub_open[deepest] = false;
				clear_from(deepest + 1);
				return true;
			}
		}
		return true;
	}
	if (vk == VK_RETURN) {
		int n = level_rows(deepest, g_rows[deepest]);
		if (g_sel[deepest] < 0 && deepest == 0 && searching()) /* Enter in the field runs the first result it can */
			for (int i = 0; i < n && g_sel[0] < 0; i++) if (row_ok(a, g_rows[0][i].id)) g_sel[0] = i;
		if (g_sel[deepest] < 0) return true;
		MenuRow *row = &g_rows[deepest][g_sel[deepest]];
		if (row->sub && deepest + 1 < MENU_LEVELS) {
			g_sub_open[deepest] = true;
			g_sel[deepest + 1] = 0;
		} else {
			run_row(a, row);
			close_all();
		}
		return true;
	}
	return false;
}
