/* Editable Keyboard Shortcuts modal and runtime override dispatch (IN9, gated by CPHOTO_SHORTCUTS). */
#define PC_MEM_TAG MEM_UI
#include "gui_dialog.h"
#include <shlobj.h>
#include <stdio.h>
#include <string.h>

#define MAX_SC_BINDS 32

typedef struct {
	char id[48];
	char label[48];
	int vk, mods;
	int def_vk, def_mods;
} ScBind;

static ScBind g_sc[MAX_SC_BINDS] = {
	{ "file.new", "New Document", 'N', KMOD_CTRL, 'N', KMOD_CTRL },
	{ "file.open", "Open", 'O', KMOD_CTRL, 'O', KMOD_CTRL },
	{ "file.save", "Save", 'S', KMOD_CTRL, 'S', KMOD_CTRL },
	{ "file.saveAs", "Save As", 'S', KMOD_CTRL | KMOD_SHIFT, 'S', KMOD_CTRL | KMOD_SHIFT },
	{ "edit.undo", "Undo", 'Z', KMOD_CTRL, 'Z', KMOD_CTRL },
	{ "edit.redo", "Redo", 'Z', KMOD_CTRL | KMOD_SHIFT, 'Z', KMOD_CTRL | KMOD_SHIFT },
	{ "edit.freeTransform", "Free Transform", 'T', KMOD_CTRL, 'T', KMOD_CTRL },
	{ "select.all", "Select All", 'A', KMOD_CTRL, 'A', KMOD_CTRL },
	{ "select.deselect", "Deselect", 'D', KMOD_CTRL, 'D', KMOD_CTRL },
	{ "select.inverse", "Inverse Selection", 'I', KMOD_CTRL | KMOD_SHIFT, 'I', KMOD_CTRL | KMOD_SHIFT },
	{ "layer.new", "New Layer", 'N', KMOD_CTRL | KMOD_SHIFT, 'N', KMOD_CTRL | KMOD_SHIFT },
	{ "layer.duplicate", "Duplicate Layer", 'J', KMOD_CTRL, 'J', KMOD_CTRL },
	{ "layer.groupLayers", "Group Layers", 'G', KMOD_CTRL, 'G', KMOD_CTRL },
	{ "view.rulers", "Rulers", 'R', KMOD_CTRL, 'R', KMOD_CTRL },
	{ "edit.preferences.general", "Preferences", 'K', KMOD_CTRL, 'K', KMOD_CTRL },
};
static int g_nsc = 15;
static int g_sc_sel = 0;
static bool g_sc_rec = false;
static bool g_sc_loaded = false;

static void sc_path(wchar_t *out, size_t cap) {
	wchar_t dir[480];
	if (SUCCEEDED(SHGetFolderPathW(NULL, CSIDL_LOCAL_APPDATA, NULL, 0, dir))) {
		_snwprintf(out, cap, L"%s\\cphoto", dir);
		CreateDirectoryW(out, NULL);
		_snwprintf(out, cap, L"%s\\cphoto\\shortcuts.ini", dir);
	} else {
		wcsncpy(out, L"cphoto_shortcuts.ini", cap - 1);
		out[cap - 1] = 0;
	}
}

static void sc_load(void) {
	if (g_sc_loaded) return;
	g_sc_loaded = true;
	wchar_t p[520]; sc_path(p, 520);
	FILE *f = _wfopen(p, L"rb");
	if (!f) return;
	char line[128];
	while (fgets(line, sizeof line, f)) {
		char id[48]; int vk = 0, mods = 0;
		if (sscanf(line, "%47[^=]=%d,%d", id, &vk, &mods) == 3) {
			for (int i = 0; i < g_nsc; i++)
				if (!strcmp(g_sc[i].id, id)) { g_sc[i].vk = vk; g_sc[i].mods = mods; break; }
		}
	}
	fclose(f);
}

static void sc_save(void) {
	wchar_t p[520], tmp[600]; sc_path(p, 520);
	if (!plat_atomic_temp_path(p, tmp, 600)) return;
	FILE *f = _wfopen(tmp, L"wb");
	if (!f) return;
	bool ok = true;
	for (int i = 0; ok && i < g_nsc; i++)
		if (fprintf(f, "%s=%d,%d\n", g_sc[i].id, g_sc[i].vk, g_sc[i].mods) < 0) ok = false;
	if (ok) plat_atomic_commit_file(f, tmp, p);
	else plat_atomic_abort_file(f, tmp);
}

static void fmt_key(int vk, int mods, char *out, size_t cap) {
	out[0] = 0;
	if (vk <= 0) { snprintf(out, cap, "(none)"); return; }
	if (mods & KMOD_CTRL) strncat(out, "Ctrl+", cap - strlen(out) - 1);
	if (mods & KMOD_ALT) strncat(out, "Alt+", cap - strlen(out) - 1);
	if (mods & KMOD_SHIFT) strncat(out, "Shift+", cap - strlen(out) - 1);
	char k[16];
	if (vk >= 'A' && vk <= 'Z') snprintf(k, sizeof k, "%c", vk);
	else if (vk >= VK_F1 && vk <= VK_F12) snprintf(k, sizeof k, "F%d", vk - VK_F1 + 1);
	else snprintf(k, sizeof k, "#%d", vk);
	strncat(out, k, cap - strlen(out) - 1);
}

bool app_shortcuts_dispatch(App *a, int vk, int mods) {
	if (!cphoto_env_on("CPHOTO_SHORTCUTS")) return false;
	sc_load();
	if (g_sc_rec && a->dialog == 29) {
		if (vk != VK_CONTROL && vk != VK_SHIFT && vk != VK_MENU) {
			if (vk == VK_ESCAPE && mods == 0) { g_sc_rec = false; return true; }
			g_sc[g_sc_sel].vk = vk;
			g_sc[g_sc_sel].mods = mods & (KMOD_CTRL | KMOD_SHIFT | KMOD_ALT);
			g_sc_rec = false;
			return true;
		}
		return true;
	}
	int m = mods & (KMOD_CTRL | KMOD_SHIFT | KMOD_ALT);
	for (int i = 0; i < g_nsc; i++) {
		if (g_sc[i].vk == vk && g_sc[i].mods == m) {
			app_command(a, g_sc[i].id);
			return true;
		}
	}
	return false;
}

void app_shortcuts_open(App *a) {
	sc_load();
	g_sc_rec = false;
	a->dialog = 29;
	a->dlg_readonly = false;
	a->ui.focus = 0;
}

void gui_dlg_shortcuts(App *a) {
	sc_load();
	Ui *u = &a->ui;
	int w = S(u, 480), h = S(u, 420), y = 0;
	Rect c = gui_dialog_begin(a, "Keyboard Shortcuts", w, h, &y);
	int pad = S(u, 18), rh = S(u, 22);
	for (int i = 0; i < g_nsc && y + rh < c.y1 - S(u, 52); i++) {
		Rect row = rect_make(c.x0 + pad, y, c.x1 - pad, y + rh);
		bool hov = ui_hover(u, row);
		if (g_sc_sel == i) fill_rect(&u->fb, row, u->t.accent);
		else if (hov) fill_rect(&u->fb, row, u->t.hover);
		draw_text(&u->fb, rect_make(row.x0 + S(u, 8), row.y0, row.x1 - S(u, 150), row.y1), g_sc[i].label, FONT_BODY, u->t.text, ALIGN_LEFT);
		char ks[48];
		if (g_sc_rec && g_sc_sel == i) snprintf(ks, sizeof ks, "Press key...");
		else fmt_key(g_sc[i].vk, g_sc[i].mods, ks, sizeof ks);
		draw_text(&u->fb, rect_make(row.x1 - S(u, 145), row.y0, row.x1 - S(u, 8), row.y1), ks, FONT_SMALL, u->t.text_dim, ALIGN_RIGHT);
		if (hov && u->pressed && !u->press_consumed) {
			u->press_consumed = true;
			g_sc_sel = i;
			if (u->dbl) g_sc_rec = true;
		}
		y += rh;
	}
	int bh = S(u, 28), by = c.y1 - pad - bh;
	if (ui_text_button(u, uid("sc.rec", 0), rect_xywh(c.x0 + pad, by, S(u, 96), bh), g_sc_rec ? "Listening..." : "Set Shortcut", false, true))
		g_sc_rec = !g_sc_rec;
	if (ui_text_button(u, uid("sc.rst", 0), rect_xywh(c.x0 + pad + S(u, 104), by, S(u, 96), bh), "Reset All", false, true)) {
		for (int i = 0; i < g_nsc; i++) { g_sc[i].vk = g_sc[i].def_vk; g_sc[i].mods = g_sc[i].def_mods; }
		g_sc_rec = false;
	}
	Rect cancel = rect_xywh(c.x1 - pad - S(u, 84), by, S(u, 84), bh);
	Rect okb = rect_xywh(cancel.x0 - S(u, 8) - S(u, 84), by, S(u, 84), bh);
	if (ui_text_button(u, uid("sc.ok", 0), okb, "OK", true, true)) { sc_save(); a->dialog = DLG_NONE; g_sc_rec = false; }
	if (ui_text_button(u, uid("sc.can", 0), cancel, "Cancel", false, true)) { a->dialog = DLG_NONE; g_sc_rec = false; }
}
