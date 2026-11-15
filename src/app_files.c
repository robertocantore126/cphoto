/* Recent files list and start-screen integration (UX8, gated by CPHOTO_UX_FILES). */
#define PC_MEM_TAG MEM_UI
#include "app.h"
#include "plat.h"
#include <shlobj.h>
#include <stdio.h>
#include <string.h>

#define MAX_RECENT 8

static wchar_t g_rec[MAX_RECENT][520];
static int g_nrec;
static bool g_rec_loaded;

static void recent_path(wchar_t *out, size_t cap) {
	wchar_t dir[480];
	if (SUCCEEDED(SHGetFolderPathW(NULL, CSIDL_LOCAL_APPDATA, NULL, 0, dir))) {
		_snwprintf(out, cap, L"%s\\cphoto", dir);
		CreateDirectoryW(out, NULL);
		_snwprintf(out, cap, L"%s\\cphoto\\recent.txt", dir);
	} else {
		wcsncpy(out, L"cphoto_recent.txt", cap - 1);
		out[cap - 1] = 0;
	}
}

static void recent_load(void) {
	if (g_rec_loaded) return;
	g_rec_loaded = true;
	g_nrec = 0;
	wchar_t p[520];
	recent_path(p, 520);
	FILE *f = _wfopen(p, L"rb");
	if (!f) return;
	char line[1040];
	while (g_nrec < MAX_RECENT && fgets(line, sizeof line, f)) {
		size_t n = strlen(line);
		while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = 0;
		if (!n) continue;
		MultiByteToWideChar(CP_UTF8, 0, line, -1, g_rec[g_nrec], 520);
		if (GetFileAttributesW(g_rec[g_nrec]) != INVALID_FILE_ATTRIBUTES) g_nrec++;
	}
	fclose(f);
}

static void recent_save(void) {
	wchar_t p[520], tmp[600];
	recent_path(p, 520);
	if (!plat_atomic_temp_path(p, tmp, 600)) return;
	FILE *f = _wfopen(tmp, L"wb");
	if (!f) return;
	bool ok = true;
	for (int i = 0; ok && i < g_nrec; i++) {
		char u8[1040];
		plat_utf16_to_utf8(g_rec[i], u8, sizeof u8);
		if (fprintf(f, "%s\n", u8) < 0) ok = false;
	}
	if (ok) plat_atomic_commit_file(f, tmp, p);
	else plat_atomic_abort_file(f, tmp);
}

void app_files_add(const wchar_t *path) {
	if (!cphoto_env_on("CPHOTO_UX_FILES") || !path || !path[0]) return;
	recent_load();
	int found = -1;
	for (int i = 0; i < g_nrec; i++)
		if (_wcsicmp(g_rec[i], path) == 0) { found = i; break; }
	if (found == 0) return;
	if (found > 0) {
		for (int i = found; i > 0; i--) wcsncpy(g_rec[i], g_rec[i - 1], 519);
	} else {
		int move = g_nrec < MAX_RECENT ? g_nrec++ : MAX_RECENT - 1;
		for (int i = move; i > 0; i--) wcsncpy(g_rec[i], g_rec[i - 1], 519);
	}
	wcsncpy(g_rec[0], path, 519);
	g_rec[0][519] = 0;
	recent_save();
}

void app_files_clear(void) {
	g_nrec = 0;
	g_rec_loaded = true;
	recent_save();
}

void app_files_draw_recent(App *a, Rect r) {
	if (!cphoto_env_on("CPHOTO_UX_FILES")) return;
	recent_load();
	if (g_nrec <= 0) return;
	Ui *u = &a->ui;
	int cx = (r.x0 + r.x1) / 2, cy = (r.y0 + r.y1) / 2;
	int w = S(u, 320), x0 = cx - w / 2, y = cy + S(u, 72);
	draw_text(&u->fb, rect_make(x0, y, x0 + w, y + S(u, 20)), "Recent Files", FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
	y += S(u, 24);
	for (int i = 0; i < g_nrec && y + S(u, 26) < r.y1 - S(u, 16); i++) {
		Rect row = rect_xywh(x0, y, w, S(u, 24));
		bool hov = ui_hover(u, row);
		if (hov) fill_rect(&u->fb, row, u->t.hover);
		const wchar_t *slash = wcsrchr(g_rec[i], L'\\');
		const wchar_t *fslash = wcsrchr(g_rec[i], L'/');
		if (fslash > slash) slash = fslash;
		char name[260];
		plat_utf16_to_utf8(slash ? slash + 1 : g_rec[i], name, sizeof name);
		draw_text(&u->fb, rect_make(row.x0 + S(u, 8), row.y0, row.x1 - S(u, 8), row.y1), name, FONT_BODY, hov ? u->t.text : u->t.text_dim, ALIGN_LEFT);
		if (hov && u->pressed && !u->press_consumed) {
			u->press_consumed = true;
			if (session_open_path(&a->s, g_rec[i])) app_after_document(a);
			return;
		}
		y += S(u, 26);
	}
}
