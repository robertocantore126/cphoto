/* Smart Object UI: Layers panel Smart Filter rows, Blending Options dialog & file pickers (EN4). */
#define PC_MEM_TAG MEM_UI
#include "app.h"
#include "gui_dialog.h"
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
	ofn.lpstrFilter = L"Images & PSD (*.png;*.jpg;*.bmp;*.psd;*.psb)\0*.png;*.jpg;*.jpeg;*.bmp;*.psd;*.psb\0All Files\0*.*\0";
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
	if (!cphoto_env_on("CPHOTO_SMART_OBJECTS")) return 0;
	return 1 + (l->smart->filters_expanded ? l->smart->n_filters : 0);
}

void app_smart_open_filter_edit(App *a, int layer_idx, int f_idx) {
	Document *d = a ? a->s.doc : NULL;
	if (!d || layer_idx < 0 || layer_idx >= d->nlayers) return;
	Layer *l = doc_layer_mut(d, layer_idx);
	if (l->kind != LAYER_SMART || !l->smart || f_idx < 0 || f_idx >= l->smart->n_filters) return;
	const SmartFilterEntry *fe = &l->smart->filters[f_idx];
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
	a->dialog = 28;
	a->dlg_readonly = false;
	a->ui.focus = 0;
}

void app_draw_smart_dialog(App *a) {
	if (a->dialog != 28) return;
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
	if (!cphoto_env_on("CPHOTO_SMART_OBJECTS")) return 0;
	Ui *u = &a->ui;
	Session *s = &a->s;
	int sh = S(u, LAYER_SUBROW_H), total_h = 0;
	const SmartData *sd = l->smart;
	int max_r = sd->filters_expanded ? sd->n_filters : 0;
	for (int r = -1; r < max_r; r++) {
		Rect sr = rect_xywh(x0, y + total_h, w, sh);
		total_h += sh;
		if (sr.y1 < list.y0 || sr.y0 > list.y1) continue;
		bool hov = ui_hover(u, sr) && rect_contains(list, u->mx, u->my);
		fill_rect(&u->fb, sr, hov ? u->t.hover : u->t.tab_strip);
		Rect eye = rect_xywh(sr.x0 + S(u, 6), sr.y0 + (sh - S(u, 20)) / 2, S(u, 20), S(u, 20));
		bool on = r < 0 ? sd->filters_enabled : (sd->filters_enabled && sd->filters[r].enabled);
		uint32_t eid = uid(r < 0 ? "lp.sfe.all" : "lp.sfe.one", (int)l->id * 32 + (r + 1));
		if (ui_icon_button(u, eid, eye, on ? "eye" : "eye-off", false, true)) {
			if (r < 0) layer_smart_toggle_all_filters(s, layer_index);
			else layer_smart_toggle_filter(s, layer_index, r);
			continue;
		}
		if (r < 0) {
			Rect chev = rect_xywh(sr.x0 + S(u, 28), sr.y0 + (sh - S(u, 18)) / 2, S(u, 18), S(u, 18));
			if (ui_icon_button(u, uid("lp.sfexp", (int)l->id), chev, sd->filters_expanded ? "chevron-down" : "chevron-right", false, true))
				layer_smart_mut(doc_layer_mut(s->doc, layer_index))->filters_expanded = !sd->filters_expanded;
			Rect tr = rect_make(sr.x0 + S(u, 48), sr.y0, sr.x1 - S(u, 8), sr.y1);
			draw_text(&u->fb, tr, "Smart Filters", FONT_MEDIUM, on ? u->t.text_dim : u->t.text_faint, ALIGN_LEFT);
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
			Rect tr = rect_make(sr.x0 + S(u, 52), sr.y0, bld.x0 - S(u, 4), sr.y1);
			draw_text(&u->fb, tr, sd->filters[r].name, FONT_SMALL, on ? u->t.text : u->t.text_faint, ALIGN_LEFT);
			if (u->dbl && hov && !ui_hover(u, eye) && !ui_hover(u, del) && !ui_hover(u, bld)) {
				u->press_consumed = true;
				app_smart_open_filter_edit(a, layer_index, r);
			}
		}
	}
	return total_h;
}

bool app_smart_command(App *a, const char *id) {
	if (!a || !id || !cphoto_env_on("CPHOTO_SMART_OBJECTS")) return false;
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
