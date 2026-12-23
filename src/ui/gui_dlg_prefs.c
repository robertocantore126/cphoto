/* Live Preferences modal and persistence (UX9, gated by CPHOTO_PREFS). */
#define PC_MEM_TAG MEM_UI
#include "gui_dialog.h"
#include <shlobj.h>
#include <stdio.h>
#include <string.h>

typedef struct {
	int tab;            /* 0=General, 1=Interface, 2=Performance */
	int theme_idx;      /* 0=Pro Dark, 1=Pro Medium, 2=Photo */
	float ui_scale;     /* 75..200 (%) */
	float history_states;
	float cache_mb;
	float mem_gb;       /* M1: unified Memory for documents (GB) */
	bool mem_gb_custom;
	float grid_spacing;
	bool auto_update;
	int autosave_min;   /* 0: off */
	int previews;       /* PreviewSize */
} LivePrefs;

static LivePrefs g_pr = { 0, 2, 100.0f, 50.0f, 512.0f, 0.0f, false, 32.0f, false, 10, PREVIEW_MEDIUM };
static const int k_autosave_min[] = { 0, 5, 10, 30 };
static int g_autosave_sel; /* the dropdown's choice, taken on OK */
static bool g_pr_loaded;

static float prefs_max_mem_gb(void) {
	uint64_t phys = plat_physical_memory();
	float g = phys ? (float)((double)phys / (1024.0 * 1024.0 * 1024.0) * 0.85) : 16.0f;
	return g < 2.0f ? 2.0f : g;
}

static float prefs_default_mem_gb(void) {
	int64_t def = spill_default_budget();
	float g = (float)((double)def / (1024.0 * 1024.0 * 1024.0));
	return fclamp(g, 0.5f, prefs_max_mem_gb());
}

static void prefs_path(wchar_t *out, size_t cap) {
	wchar_t dir[480];
	if (SUCCEEDED(SHGetFolderPathW(NULL, CSIDL_LOCAL_APPDATA, NULL, 0, dir))) {
		if (plat_wfmt(out, cap, L"%s\\cphoto", dir)) CreateDirectoryW(out, NULL);
		if (plat_wfmt(out, cap, L"%s\\cphoto\\prefs.ini", dir)) return;
	}
	wcsncpy(out, L"cphoto_prefs.ini", cap - 1);
	out[cap - 1] = 0;
}

void app_prefs_load(App *a) {
	if (g_pr_loaded) return;
	g_pr_loaded = true;
	g_pr.mem_gb = prefs_default_mem_gb();
	if (a) a->layer_previews = (PreviewSize)g_pr.previews;
	wchar_t p[520];
	prefs_path(p, 520);
	FILE *f = _wfopen(p, L"rb");
	if (!f) return;
	char line[128];
	while (fgets(line, sizeof line, f)) {
		int iv = 0;
		float fv = 0.0f;
		if (sscanf(line, "theme=%d", &iv) == 1) g_pr.theme_idx = iclamp(iv, 0, 2);
		else if (sscanf(line, "ui_scale=%f", &fv) == 1) g_pr.ui_scale = fclamp(fv, 75.0f, 200.0f);
		else if (sscanf(line, "history_states=%f", &fv) == 1) g_pr.history_states = fclamp(fv, 10.0f, 200.0f);
		else if (sscanf(line, "cache_mb=%f", &fv) == 1) g_pr.cache_mb = fclamp(fv, 64.0f, 4096.0f);
		else if (sscanf(line, "mem_gb=%f", &fv) == 1) { g_pr.mem_gb = fclamp(fv, 0.5f, prefs_max_mem_gb()); g_pr.mem_gb_custom = true; }
		else if (sscanf(line, "grid_spacing=%f", &fv) == 1) g_pr.grid_spacing = fclamp(fv, 8.0f, 256.0f);
		else if (sscanf(line, "auto_update=%d", &iv) == 1) g_pr.auto_update = iv != 0;
		else if (sscanf(line, "layer_previews=%d", &iv) == 1) g_pr.previews = iclamp(iv, 0, PREVIEW_COUNT - 1);
		else if (sscanf(line, "autosave_min=%d", &iv) == 1) g_pr.autosave_min = iclamp(iv, 0, 120);
	}
	fclose(f);
	if (g_pr.mem_gb_custom)
		spill_set_budget((int64_t)((double)g_pr.mem_gb * 1024.0 * 1024.0 * 1024.0));
	if (a) {
		a->layer_previews = (PreviewSize)g_pr.previews;
		a->theme = g_pr.theme_idx == 2 ? THEME_PHOTOPEA : g_pr.theme_idx == 1 ? THEME_PRO_MEDIUM : THEME_PRO_DARK;
		a->ui.t = tokens_for(a->theme);
	}
}

static void prefs_save(void) {
	wchar_t p[520], tmp[600];
	prefs_path(p, 520);
	if (!plat_atomic_temp_path(p, tmp, 600)) return;
	FILE *f = _wfopen(tmp, L"wb");
	if (!f) return;
	bool ok = fprintf(f, "theme=%d\nui_scale=%.0f\nhistory_states=%.0f\ncache_mb=%.0f\nmem_gb=%.1f\ngrid_spacing=%.0f\nauto_update=%d\nautosave_min=%d\nlayer_previews=%d\n",
		g_pr.theme_idx, g_pr.ui_scale, g_pr.history_states, g_pr.cache_mb, g_pr.mem_gb, g_pr.grid_spacing, g_pr.auto_update ? 1 : 0, g_pr.autosave_min, g_pr.previews) >= 0;
	if (ok) plat_atomic_commit_file(f, tmp, p);
	else plat_atomic_abort_file(f, tmp);
}

void app_set_layer_previews(App *a, PreviewSize s) {
	app_prefs_load(a);
	g_pr.previews = s;
	a->layer_previews = s;
	a->last_reveal_doc_id = 0; /* the rows moved: bring the active one back into view */
	a->dirty_chrome = true;
	prefs_save();
}

int app_prefs_autosave_minutes(void) { return g_pr.autosave_min; }

void app_prefs_open(App *a, int tab) {
	app_prefs_load(a);
	g_autosave_sel = 0;
	for (int i = 1; i < 4; i++) if (g_pr.autosave_min >= k_autosave_min[i]) g_autosave_sel = i;
	if (a) g_pr.theme_idx = a->theme == THEME_PHOTOPEA ? 2 : (a->theme == THEME_PRO_MEDIUM ? 1 : 0);
	g_pr.tab = iclamp(tab, 0, 2);
	a->dialog = DLG_PREFS;
	a->dlg_readonly = false;
	a->ui.focus = 0;
}

bool gui_dlg_prefs_live(App *a) {
	app_prefs_load(a);
	Ui *u = &a->ui;
	int w = S(u, 480), h = S(u, 280), y = 0;
	Rect c = gui_dialog_begin(a, "Preferences", w, h, &y);
	int pad = S(u, 18);
	Rect col = rect_xywh(c.x0 + pad, y, S(u, 126), S(u, 150));
	fill_rect(&u->fb, col, u->t.field);
	stroke_rrect(&u->fb, col, u->t.radius_sm, 1, u->t.field_border);
	const char *tabs[] = { "General", "Interface", "Performance" };
	for (int i = 0; i < 3; i++) {
		Rect row = rect_xywh(col.x0, col.y0 + i * S(u, 26), rect_w(col), S(u, 26));
		bool hov = ui_hover(u, row);
		if (g_pr.tab == i) fill_rect(&u->fb, row, u->t.accent);
		else if (hov) fill_rect(&u->fb, row, u->t.hover);
		draw_text(&u->fb, rect_make(row.x0 + S(u, 10), row.y0, row.x1, row.y1), tabs[i], FONT_BODY, u->t.text, ALIGN_LEFT);
		if (hov && u->pressed && !u->press_consumed) { u->press_consumed = true; g_pr.tab = i; }
	}
	int px0 = col.x1 + S(u, 18), pw = c.x1 - pad - px0, py = y;
	if (g_pr.tab == 0) {
		ui_checkbox(u, uid("pr.upd", 0), rect_xywh(px0, py, pw, S(u, 26)), "Automatically check for updates", &g_pr.auto_update);
		py += S(u, 36);
		draw_text(&u->fb, rect_xywh(px0, py, S(u, 110), S(u, 24)), "Grid Spacing:", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
		ui_number(u, uid("pr.grid", 0), rect_xywh(px0 + S(u, 120), py, S(u, 90), S(u, 24)), &g_pr.grid_spacing, 8, 256, 1, "px", 0);
		static const char *autosave[] = { "Off", "Every 5 minutes", "Every 10 minutes", "Every 30 minutes" };
		py += S(u, 34);
		draw_text(&u->fb, rect_xywh(px0, py, S(u, 110), S(u, 24)), "Autosave:", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
		ui_dropdown(u, uid("pr.asv", 0), rect_xywh(px0 + S(u, 120), py, S(u, 150), S(u, 24)), autosave, 4, &g_autosave_sel, NULL);
	} else if (g_pr.tab == 1) {
		static const char *themes[] = { "Pro Dark", "Pro Medium", "Photo" };
		draw_text(&u->fb, rect_xywh(px0, py, S(u, 110), S(u, 24)), "Color Theme:", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
		if (ui_dropdown(u, uid("pr.thm", 0), rect_xywh(px0 + S(u, 120), py, S(u, 150), S(u, 24)), themes, 3, &g_pr.theme_idx, NULL)) {
			a->theme = g_pr.theme_idx == 2 ? THEME_PHOTOPEA : g_pr.theme_idx == 1 ? THEME_PRO_MEDIUM : THEME_PRO_DARK;
			u->t = tokens_for(a->theme);
		}
		py += S(u, 34);
		draw_text(&u->fb, rect_xywh(px0, py, S(u, 110), S(u, 24)), "UI Scale:", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
		ui_number(u, uid("pr.usc", 0), rect_xywh(px0 + S(u, 120), py, S(u, 90), S(u, 24)), &g_pr.ui_scale, 75, 200, 1, "%", 0);
		static const char *previews[PREVIEW_COUNT] = { "Small", "Medium", "Large" };
		py += S(u, 34);
		draw_text(&u->fb, rect_xywh(px0, py, S(u, 110), S(u, 24)), "Layer Previews:", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
		ui_dropdown(u, uid("pr.prv", 0), rect_xywh(px0 + S(u, 120), py, S(u, 150), S(u, 24)), previews, PREVIEW_COUNT, &g_pr.previews, NULL);
	} else {
		draw_text(&u->fb, rect_xywh(px0, py, S(u, 110), S(u, 24)), "History States:", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
		ui_number(u, uid("pr.hst", 0), rect_xywh(px0 + S(u, 120), py, S(u, 90), S(u, 24)), &g_pr.history_states, 10, 200, 1, "", 0);
		py += S(u, 34);
		draw_text(&u->fb, rect_xywh(px0, py, S(u, 145), S(u, 24)), "Memory for documents:", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
		ui_number(u, uid("pr.mem", 0), rect_xywh(px0 + S(u, 150), py, S(u, 90), S(u, 24)), &g_pr.mem_gb, 0.5f, prefs_max_mem_gb(), 0.5f, "GB", 1);
	}
	int bh = S(u, 30), bw = S(u, 88);
	Rect cancel = rect_xywh(c.x1 - pad - bw, c.y1 - pad - bh, bw, bh);
	Rect okb = rect_xywh(cancel.x0 - S(u, 8) - bw, cancel.y0, bw, bh);
	bool go_ok = ui_text_button(u, uid("pr.ok", 0), okb, "OK", true, true) || (u->focus == 0 && ui_key(u, VK_RETURN));
	bool go_can = ui_text_button(u, uid("pr.can", 0), cancel, "Cancel", false, true) || (u->focus == 0 && ui_key(u, VK_ESCAPE));
	if (go_ok) {
		a->theme = g_pr.theme_idx == 2 ? THEME_PHOTOPEA : g_pr.theme_idx == 1 ? THEME_PRO_MEDIUM : THEME_PRO_DARK;
		u->t = tokens_for(a->theme);
		g_pr.autosave_min = k_autosave_min[g_autosave_sel];
		g_pr.mem_gb_custom = true;
		spill_set_budget((int64_t)((double)g_pr.mem_gb * 1024.0 * 1024.0 * 1024.0));
		app_set_layer_previews(a, (PreviewSize)g_pr.previews); /* saves them all */
		a->dialog = DLG_NONE;
	} else if (go_can) {
		g_pr.previews = a->layer_previews;
		a->dialog = DLG_NONE;
	}
	return true;
}
