/* Smart Object UI: Layers panel Smart Filter rows, Blending Options dialog & file pickers (EN4). */
#define PC_MEM_TAG MEM_UI
#include "app.h"
#include "gui_dialog.h"
#include "gui_blur_pins.h"
#include <commdlg.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static struct {
	int layer_idx, filter_idx;
	int blend;
	float opacity_pct;
} g_sf = { -1, -1, BLEND_NORMAL, 100.0f };

static bool pick_open_smart_path(App *a, wchar_t *out, size_t cap) {
	out[0] = 0;
	OPENFILENAMEW ofn = { sizeof ofn };
	ofn.hwndOwner = a->hwnd;
	ofn.lpstrFilter = L"Images, PSD & cphoto (*.png;*.jpg;*.bmp;*.psd;*.psb;*.pcc)\0*.png;*.jpg;*.jpeg;*.bmp;*.psd;*.psb;*.pcc\0All Files\0*.*\0";
	ofn.lpstrFile = out;
	ofn.nMaxFile = (DWORD)cap;
	ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
	return GetOpenFileNameW(&ofn) != 0;
}

static bool pick_export_smart_path(App *a, wchar_t *out, size_t cap) {
	wcscpy_s(out, cap, L"smart-object.png");
	OPENFILENAMEW ofn = { sizeof ofn };
	ofn.hwndOwner = a->hwnd;
	ofn.lpstrFilter = L"PNG Image (*.png)\0*.png\0JPEG Image (*.jpg)\0*.jpg;*.jpeg\0";
	ofn.lpstrDefExt = L"png";
	ofn.lpstrFile = out;
	ofn.nMaxFile = (DWORD)cap;
	ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
	return GetSaveFileNameW(&ofn) != 0;
}

int app_smart_filter_subrows(const Layer *l) {
	if (!l || l->kind != LAYER_SMART || !l->smart || l->smart->n_filters <= 0) return 0;
	return 1 + (l->smart->filters_expanded ? l->smart->n_filters : 0);
}

void app_smart_open_filter_edit(App *a, int layer_idx, int f_idx) {
	Document *d = a ? a->s.doc : NULL;
	if (!d || layer_idx < 0 || layer_idx >= d->nlayers) return;
	Layer *l = doc_layer_mut(d, layer_idx);
	if (l->kind != LAYER_SMART || !l->smart || f_idx < 0 || f_idx >= l->smart->n_filters) return;
	const SmartFilterEntry *fe = &l->smart->filters[f_idx];
	if (fe->kind == FILTER_GALLERY) {
		gui_open_filter_gallery_smart(a, layer_idx, f_idx);
		return;
	}
	layer_select(&a->s, layer_idx);
	a->filter = fe->kind;
	memcpy(&a->f_cur, fe->params, sizeof a->f_cur);
	a->f_smart_saved = a->f_cur;
	a->f_smart_editing = true;
	a->f_smart_edit_idx = f_idx;
	a->f_smart_prev_active = false;
	a->f_smart_prev_idx = -1;
	a->f_preview = true;
	a->dialog = DLG_FILTER;
	gui_blur_pins_reset();
	a->dlg_readonly = false;
	a->ui.focus = 0;
}

void app_open_smart_filter_blend(App *a, int layer_idx, int f_idx) {
	Document *d = a ? a->s.doc : NULL;
	if (!d || layer_idx < 0 || layer_idx >= d->nlayers) return;
	const Layer *l = d->layers[layer_idx];
	if (l->kind != LAYER_SMART || !l->smart || f_idx < 0 || f_idx >= l->smart->n_filters) return;
	g_sf.layer_idx = layer_idx;
	g_sf.filter_idx = f_idx;
	g_sf.blend = (int)l->smart->filters[f_idx].blend;
	g_sf.opacity_pct = fclamp(l->smart->filters[f_idx].opacity * 100.0f, 0.0f, 100.0f);
	a->dialog = DLG_SMART_BLEND;
	a->dlg_readonly = false;
	a->ui.focus = 0;
}

void app_draw_smart_dialog(App *a) {
	if (a->dialog != DLG_SMART_BLEND) return;
	Ui *u = &a->ui;
	int w = S(u, 340), h = S(u, 175), y = 0;
	Rect c = gui_dialog_begin(a, "Smart Filter Blending Options", w, h, &y);
	static const char *BMODES[16];
	for (int i = 0; i < 16; i++) BMODES[i] = blend_name((BlendMode)i);
	Rect bf = gui_dialog_field(a, c, &y, "Mode:", S(u, 150));
	int gm = iclamp(g_sf.blend, 0, 15);
	if (ui_dropdown(u, uid("sf.bm", 0), bf, BMODES, 16, &gm, NULL)) g_sf.blend = gm;
	Rect of = gui_dialog_field(a, c, &y, "Opacity:", S(u, 100));
	ui_number(u, uid("sf.op", 0), of, &g_sf.opacity_pct, 0.0f, 100.0f, 1.0f, "%", 0);
	int res = gui_dialog_buttons(a, c, uid("sf.btn", 0));
	if (res > 0) {
		layer_smart_set_filter_blend(&a->s, g_sf.layer_idx, g_sf.filter_idx, (BlendMode)g_sf.blend, g_sf.opacity_pct * 0.01f);
		a->dialog = DLG_NONE;
	} else if (res < 0) {
		a->dialog = DLG_NONE;
	}
}

int app_draw_smart_filter_rows(App *a, Rect list, int x0, int y, int w, int layer_index, const Layer *l) {
	if (!l || l->kind != LAYER_SMART || !l->smart || l->smart->n_filters <= 0) return 0;
	Ui *u = &a->ui;
	Session *s = &a->s;
	int sh = S(u, LAYER_SUBROW_H), total_h = 0;
	const SmartData *sd = l->smart;
	int max_r = sd->filters_expanded ? sd->n_filters : 0;
	int tx = gui_layer_thumb_x(a, x0, layer_index);
	for (int r = -1; r < max_r; r++) {
		Rect sr = rect_xywh(x0, y + total_h, w, sh);
		total_h += sh;
		if (sr.y1 < list.y0 || sr.y0 > list.y1) continue;
		bool hov = ui_hover(u, sr) && rect_contains(list, u->mx, u->my);
		fill_rect(&u->fb, sr, hov ? u->t.hover : u->t.tab_strip); /* the darker band, as the effects (app_fx.c) */
		Rect eye = rect_xywh(sr.x0 + S(u, 8), sr.y0 + (sh - S(u, 20)) / 2, S(u, 20), S(u, 20));
		bool on = r < 0 ? sd->filters_enabled : (sd->filters_enabled && sd->filters[r].enabled);
		uint32_t eid = uid(r < 0 ? "lp.sfe.all" : "lp.sfe.one", (int)l->id * 32 + (r + 1));
		if (ui_icon_button(u, eid, eye, on ? "eye" : "eye-off", false, true)) {
			if (r < 0) layer_smart_toggle_all_filters(s, layer_index);
			else layer_smart_toggle_filter(s, layer_index, r);
			continue;
		}
		if (r < 0) {
			Rect chev = rect_xywh(tx - S(u, 2), sr.y0 + (sh - S(u, 18)) / 2, S(u, 18), S(u, 18));
			if (ui_icon_button(u, uid("lp.sfexp", (int)l->id), chev, sd->filters_expanded ? "chevron-down" : "chevron-right", false, true))
				layer_smart_mut(doc_layer_mut(s->doc, layer_index))->filters_expanded = !sd->filters_expanded;
			Rect tr = rect_make(chev.x1 + S(u, 2), sr.y0, sr.x1 - S(u, 8), sr.y1);
			draw_text(&u->fb, tr, "Smart Filters", FONT_SMALL, on ? u->t.text_dim : u->t.text_faint, ALIGN_LEFT);
		} else {
			Rect del = rect_xywh(sr.x1 - S(u, 24), sr.y0 + (sh - S(u, 18)) / 2, S(u, 18), S(u, 18));
			Rect bld = rect_xywh(del.x0 - S(u, 20), sr.y0 + (sh - S(u, 18)) / 2, S(u, 18), S(u, 18));
			if (ui_icon_button(u, uid("lp.sfdel", (int)l->id * 32 + r), del, "x", false, true)) {
				layer_smart_delete_filter(s, layer_index, r);
				break;
			}
			if (ui_icon_button(u, uid("lp.sfbld", (int)l->id * 32 + r), bld, "sliders", false, true)) {
				app_open_smart_filter_blend(a, layer_index, r);
				continue;
			}
			Rect tr = rect_make(tx + S(u, 18), sr.y0, bld.x0 - S(u, 4), sr.y1);
			draw_text(&u->fb, tr, sd->filters[r].name, FONT_SMALL, on ? u->t.text : u->t.text_faint, ALIGN_LEFT);
			if (u->dbl && hov && !ui_hover(u, eye) && !ui_hover(u, del) && !ui_hover(u, bld)) {
				u->press_consumed = true;
				app_smart_open_filter_edit(a, layer_index, r);
			}
		}
	}
	return total_h;
}

/* ---------------- Edit Contents ----------------
 * The contents go to a layered .pcc in the temp folder, opened in another cphoto window; each save
 * there updates the Smart Object here, as Photoshop does with its temporary file. A watch lasts
 * while this document is open and the layer exists. */
#define SMART_WATCH_MAX 16
static struct {
	uint64_t doc_id, layer_id;
	wchar_t path[MAX_PATH + 64];
	FILETIME t, fail_t;
	ULONGLONG next_try_ms;
	int fails;
	bool gave_up;
} g_watch[SMART_WATCH_MAX];
static int g_nwatch;
static ULONGLONG g_watch_last;

static bool file_time(const wchar_t *p, FILETIME *t) {
	WIN32_FILE_ATTRIBUTE_DATA fa;
	if (!GetFileAttributesExW(p, GetFileExInfoStandard, &fa)) return false;
	*t = fa.ftLastWriteTime;
	return true;
}

static void watch_drop(int i) {
	if (g_watch[i].path[0]) plat_file_delete(g_watch[i].path);
	g_watch[i] = g_watch[--g_nwatch];
}

void app_smart_edit_contents(App *a, int idx) {
	Session *s = &a->s;
	if (!s->doc || idx < 0 || idx >= s->doc->nlayers || s->doc->layers[idx]->kind != LAYER_SMART) return;
	wchar_t path[MAX_PATH + 64];
	if (!layer_smart_write_edit_file(s, idx, path, sizeof path / sizeof *path)) {
		snprintf(s->status, sizeof s->status, "Could not write the Smart Object's contents to edit them");
		return;
	}
	wchar_t exe[MAX_PATH], cmd[2 * MAX_PATH + 160];
	GetModuleFileNameW(NULL, exe, MAX_PATH);
	if (!plat_wfmt(cmd, sizeof cmd / sizeof *cmd, L"\"%s\" \"%s\"", exe, path)) {
		plat_file_delete(path);
		snprintf(s->status, sizeof s->status, "Could not open a window: path is too long");
		return;
	}
	STARTUPINFOW si = { sizeof si };
	PROCESS_INFORMATION pi;
	if (!CreateProcessW(exe, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
		plat_file_delete(path);
		snprintf(s->status, sizeof s->status, "Could not open a window for the Smart Object's contents");
		return;
	}
	CloseHandle(pi.hThread);
	CloseHandle(pi.hProcess);
	uint64_t lid = s->doc->layers[idx]->id;
	int w = 0;
	while (w < g_nwatch && g_watch[w].layer_id != lid) w++;
	if (w == g_nwatch) {
		if (g_nwatch == SMART_WATCH_MAX) watch_drop(0);
		w = g_nwatch++;
	}
	memset(&g_watch[w], 0, sizeof g_watch[w]);
	g_watch[w].doc_id = s->doc->id;
	g_watch[w].layer_id = lid;
	wcscpy_s(g_watch[w].path, sizeof g_watch[w].path / sizeof *g_watch[w].path, path);
	file_time(path, &g_watch[w].t);
	snprintf(s->status, sizeof s->status, "Editing the contents in a new window: save there (Ctrl+S) to update this Smart Object");
}

static bool any_linked(const Document *d) {
	for (int i = 0; d && i < d->nlayers; i++) if (m3_is_linked(d->layers[i])) return true;
	return false;
}

bool app_smart_watching(const App *a) {
	if (any_linked(a->s.doc)) return true; /* Place Linked: app_tick polls the linked files */
	for (int i = 0; i < g_nwatch; i++)
		if (a->s.doc && g_watch[i].doc_id == a->s.doc->id) return true;
	return false;
}

/* A saved contents file updates its Smart Object (one history step). Returns true when one did. */
bool app_smart_poll(App *a, bool now) {
	if (g_nwatch == 0 && !any_linked(a->s.doc)) return false;
	/* an open or committing transform has the layers swapped: wait until the document is itself
	 * again. The explicit Update Modified Content (now = true) is a command, and commands wait. */
	if (!now && (app_transform_busy(a) || app_transform_active(a) || app_puppet_active(a))) return false;
	ULONGLONG t = GetTickCount64();
	if (!now && t - g_watch_last < 400) return false;
	g_watch_last = t;
	Session *s = &a->s;
	bool updated = false;
	if (s->doc && !s->dragging && m3_refresh_linked(s) > 0) {
		snprintf(s->status, sizeof s->status, "Linked Smart Object updated from its file");
		updated = true;
	}
	static const ULONGLONG backoff_ms[4] = { 1000, 2000, 4000, 8000 };
	for (int i = g_nwatch - 1; i >= 0; i--) {
		if (!s->doc || g_watch[i].doc_id != s->doc->id || doc_find_layer_by_id(s->doc, g_watch[i].layer_id) < 0) {
			watch_drop(i);
			continue;
		}
		if (s->dragging) continue;
		FILETIME ft;
		if (!file_time(g_watch[i].path, &ft) || CompareFileTime(&ft, &g_watch[i].t) == 0) continue;
		if (CompareFileTime(&ft, &g_watch[i].fail_t) != 0) {
			g_watch[i].fail_t = (FILETIME){ 0, 0 };
			g_watch[i].next_try_ms = 0;
			g_watch[i].fails = 0;
			g_watch[i].gave_up = false;
		} else if (!now && (g_watch[i].gave_up || t < g_watch[i].next_try_ms)) {
			continue;
		}
		if (layer_smart_update_from_file(s, g_watch[i].layer_id, g_watch[i].path)) {
			g_watch[i].t = ft;
			g_watch[i].fail_t = (FILETIME){ 0, 0 };
			g_watch[i].next_try_ms = 0;
			g_watch[i].fails = 0;
			g_watch[i].gave_up = false;
			snprintf(s->status, sizeof s->status, "Smart Object updated from its edited contents");
			updated = true;
		} else {
			g_watch[i].fail_t = ft;
			if (g_watch[i].fails < 4) g_watch[i].next_try_ms = t + backoff_ms[g_watch[i].fails++];
			else if (!g_watch[i].gave_up) {
				g_watch[i].gave_up = true;
				snprintf(s->status, sizeof s->status, "Could not update edited Smart Object contents; waiting for file changes");
				updated = true;
			}
		}
	}
	return updated;
}

bool app_smart_command(App *a, const char *id) {
	if (!a || !id) return false;
	if (!strcmp(id, "layer.smartObjects.editContents")) {
		if (a->s.doc) app_smart_edit_contents(a, a->s.doc->active);
		return true;
	}
	if (!strcmp(id, "layer.smartObjects.updateModifiedContent") || !strcmp(id, "layer.smartObjects.updateAllModifiedContent")) {
		if (!app_smart_poll(a, true)) snprintf(a->s.status, sizeof a->s.status, "No edited contents to update");
		return true;
	}
	if (!strcmp(id, "file.openAsSmartObject")) {
		wchar_t path[MAX_PATH];
		if (pick_open_smart_path(a, path, MAX_PATH) && session_open_as_smart_object(&a->s, path))
			app_after_document(a);
		return true;
	}
	if (!strcmp(id, "layer.smartObjects.replaceContents")) {
		Document *d = a->s.doc;
		if (d && d->active >= 0) {
			wchar_t path[MAX_PATH];
			if (pick_open_smart_path(a, path, MAX_PATH))
				layer_smart_replace_contents(&a->s, d->active, path);
		}
		return true;
	}
	if (!strcmp(id, "layer.smartObjects.relinkToFile")) {
		wchar_t path[MAX_PATH];
		if (a->s.doc && pick_open_smart_path(a, path, MAX_PATH) && !m3_relink(&a->s, path))
			snprintf(a->s.status, sizeof a->s.status, "Relink needs a Smart Object and a readable file");
		return true;
	}
	if (!strcmp(id, "layer.smartObjects.convertToEmbedded") || !strcmp(id, "layer.smartObjects.embedAllLinked")) {
		bool all = !strcmp(id, "layer.smartObjects.embedAllLinked");
		if (m3_embed_linked(&a->s, all) == 0) snprintf(a->s.status, sizeof a->s.status, "No linked Smart Object");
		return true;
	}
	if (!strcmp(id, "layer.smartObjects.convertToLinked")) {
		const Layer *l = a->s.doc ? doc_active(a->s.doc) : NULL;
		if (!l || l->kind != LAYER_SMART || !l->smart || !l->smart->raw || !l->smart->ext[0]) {
			snprintf(a->s.status, sizeof a->s.status, "Convert to Linked needs a Smart Object with stored contents");
			return true;
		}
		wchar_t path[MAX_PATH], ext[16];
		plat_utf8_to_utf16(l->smart->ext, ext, 16);
		if (!plat_wfmt(path, MAX_PATH, L"smart-object.%s", ext)) wcscpy_s(path, MAX_PATH, L"smart-object");
		OPENFILENAMEW ofn = { sizeof ofn };
		ofn.hwndOwner = a->hwnd;
		ofn.lpstrFile = path;
		ofn.nMaxFile = MAX_PATH;
		ofn.lpstrDefExt = ext;
		ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
		if (GetSaveFileNameW(&ofn)) m3_convert_to_linked(&a->s, path);
		return true;
	}
	if (!strcmp(id, "layer.smartObjects.exportContents")) {
		Document *d = a->s.doc;
		if (d && d->active >= 0) {
			wchar_t path[MAX_PATH];
			if (pick_export_smart_path(a, path, MAX_PATH))
				layer_smart_export_contents(&a->s, d->active, path);
		}
		return true;
	}
	if (!strcmp(id, "layer.smartFilter.blendingOptions")) {
		Document *d = a->s.doc;
		if (d && d->active >= 0 && d->active < d->nlayers) {
			const Layer *l = d->layers[d->active];
			if (l->kind == LAYER_SMART && l->smart && l->smart->n_filters > 0)
				app_open_smart_filter_blend(a, d->active, l->smart->n_filters - 1);
		}
		return true;
	}
	return false;
}
