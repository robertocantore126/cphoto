/* Extended Filter dialogs, live canvas preview, and Last Filter replay (FX8, CPHOTO_FILTERS_EX). */
#define PC_MEM_TAG MEM_UI
#include "gui_dialog.h"
#include "gui_live.h"
#include "gui_blur_pins.h"
#include "plat.h"
#include "filters_params.h"
#include <windows.h>
#include <commdlg.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static int filter_kind_from_id(const char *id) {
	const FilterSpec *sp = filter_spec_by_id(gui_alias(id));
	if (!sp) sp = filter_spec_by_id(id);
	return sp ? (int)sp->kind : -1;
}

static bool filter_target_rect(const App *a, FilterKind k, Rect *out_r, bool *out_masked) {
	return engine_filter_target_rect(&a->s, k, out_r, out_masked);
}

static void snap_free(App *a) {
	xfree(a->f_snap_buf);
	a->f_snap_buf = NULL;
	a->f_snap_active = false;
}

static void snap_capture(App *a, Rect r, bool masked) {
	snap_free(a);
	const Layer *l = doc_active(a->s.doc);
	if (!masked && l && l->kind == LAYER_SMART) return;
	const Surface *sf = masked ? &l->mask : &l->pixels;
	size_t m = (size_t)rect_w(r) * (size_t)rect_h(r);
	a->f_snap_buf = xmalloc(m * 4 * sizeof(float));
	surface_read_rgba_region(sf, r, a->f_snap_buf);
	a->f_snap_x = r.x0; a->f_snap_y = r.y0; a->f_snap_w = rect_w(r); a->f_snap_h = rect_h(r);
	a->f_snap_mask = masked; a->f_snap_active = true;
}

static void snap_restore(App *a) {
	if (a->f_smart_prev_active && a->s.doc) {
		layer_smart_preview_cancel(&a->s, a->s.doc->active, a->f_smart_prev_idx, !a->f_smart_editing,
			&a->f_smart_saved, sizeof a->f_smart_saved);
		a->f_smart_prev_active = false;
		if (!a->f_smart_editing) a->f_smart_prev_idx = -1;
		return;
	}
	if (!a->f_snap_active || !a->f_snap_buf || !a->s.doc) return;
	Layer *l = doc_active_mut(a->s.doc);
	if (!l) return;
	Surface *sf = a->f_snap_mask ? &l->mask : &l->pixels;
	Rect r = rect_xywh(a->f_snap_x, a->f_snap_y, a->f_snap_w, a->f_snap_h);
	surface_write_rgba_region(sf, r, a->f_snap_buf);
	session_invalidate(&a->s, r);
	session_refresh_layer_fx(&a->s, l);
}

static const char NO_TARGET[] = "Could not apply the filter because the target is hidden, locked or empty.";

typedef struct { App *a; const char *name; bool show_prog; } FilterIntCtx;

static bool filter_ui_cancel(void *ctx) {
	FilterIntCtx *c = (FilterIntCtx *)ctx;
	MSG m;
	PeekMessageW(&m, NULL, 0, 0, PM_NOREMOVE);
	if (c->show_prog && (GetAsyncKeyState(VK_ESCAPE) & 0x8000)) return true;
	return false;
}

static void filter_ui_progress(void *ctx, float frac) {
	FilterIntCtx *c = (FilterIntCtx *)ctx;
	if (!c->show_prog || !c->a) return;
	snprintf(c->a->s.status, sizeof c->a->s.status, "%s... %d%% (Esc to cancel)", c->name, (int)(frac * 100.0f + 0.5f));
}

static bool s_split_preview = false;
static float s_split_pos = 50.0f;

static int split_doc_x(const App *a) {
	Rect vr = !rect_is_empty(a->s.cache.view_rect) ? a->s.cache.view_rect : doc_bounds(a->s.doc);
	return vr.x0 + (int)((double)rect_w(vr) * (double)fclamp(s_split_pos, 0.0f, 100.0f) * 0.01);
}

static void apply_split_left_restore(App *a) {
	if (!s_split_preview || !a->f_snap_active || !a->f_snap_buf || !a->s.doc) return;
	Layer *l = doc_active_mut(a->s.doc);
	if (!l || (!a->f_snap_mask && l->kind != LAYER_RASTER)) return;
	int mid_x = split_doc_x(a);
	Rect snap_r = rect_xywh(a->f_snap_x, a->f_snap_y, a->f_snap_w, a->f_snap_h);
	Rect left = rect_isect(snap_r, rect_make(snap_r.x0, snap_r.y0, mid_x, snap_r.y1));
	if (rect_is_empty(left)) return;
	int lw = rect_w(left), lh = rect_h(left);
	float *tmp = xmalloc((size_t)lw * (size_t)lh * 4 * sizeof(float));
	for (int y = 0; y < lh; y++) {
		size_t si = ((size_t)(left.y0 - snap_r.y0 + y) * (size_t)a->f_snap_w + (size_t)(left.x0 - snap_r.x0)) * 4;
		memcpy(tmp + (size_t)y * (size_t)lw * 4, a->f_snap_buf + si, (size_t)lw * 4 * sizeof(float));
	}
	Surface *sf = a->f_snap_mask ? &l->mask : &l->pixels;
	surface_write_rgba_region(sf, left, tmp);
	xfree(tmp);
	session_invalidate(&a->s, left);
}

/* false when nothing was applied (no document, or no target: then it says why) */
static bool apply_ex_on_target(App *a, const FilterExParams *pin, bool push_hist, bool restore_snap) {
	if (!a->s.doc) return false;
	if (restore_snap) snap_restore(a);
	Rect r; bool masked;
	FilterKind k = pin->base.kind;
	if (!filter_target_rect(a, k, &r, &masked)) {
		if (a->s.sv.message) a->s.sv.message(a->s.sv.app, "cphoto", NO_TARGET);
		return false;
	}
	Document *d = a->s.doc;
	const Layer *l = doc_active(d);
	if (!masked && l->kind == LAYER_SMART) {
		FilterExParams sp = *pin;
		memcpy(sp.fg, a->s.fg, 16); memcpy(sp.bg, a->s.bg, 16);
		if (push_hist) {
			if (a->f_smart_editing)
				layer_smart_set_filter(&a->s, d->active, a->f_smart_edit_idx, &sp, sizeof sp);
			else
				layer_smart_add_filter(&a->s, d->active, (int)k, filter_ex_name(k), &sp, sizeof sp);
			a->f_smart_prev_active = false;
		} else {
			int fi = a->f_smart_editing ? a->f_smart_edit_idx : a->f_smart_prev_idx;
			if (layer_smart_preview_filter(&a->s, d->active, &fi, (int)k, filter_ex_name(k), &sp, sizeof sp)) {
				a->f_smart_prev_idx = fi;
				a->f_smart_prev_active = true;
			}
		}
		return true;
	}
	FilterExParams p = *pin;
	p.map_rgba = a->f_displace_map; p.map_w = a->f_displace_w; p.map_h = a->f_displace_h;
	FilterIntCtx ic = { a, filter_ex_name(k), push_hist };
	Interrupt it = { filter_ui_cancel, filter_ui_progress, &ic };
	char err[256] = { 0 };
	bool ok = engine_filter_apply_ex(&a->s, &p, push_hist, it, err, sizeof err);
	if (ok && !push_hist && s_split_preview) apply_split_left_restore(a);
	if (push_hist) snprintf(a->s.status, sizeof a->s.status, ok ? "%s applied" : "Cancelled %s", filter_ex_name(k));
	if (!ok && err[0] && a->s.sv.message) a->s.sv.message(a->s.sv.app, "cphoto", err);
	return ok;
}

static bool pick_displace_map(App *a) {
	wchar_t path[MAX_PATH] = { 0 };
	OPENFILENAMEW ofn = { sizeof ofn };
	ofn.hwndOwner = a->hwnd;
	ofn.lpstrFilter = L"Images (*.png;*.jpg;*.bmp)\0*.png;*.jpg;*.jpeg;*.bmp\0All Files\0*.*\0";
	ofn.lpstrFile = path; ofn.nMaxFile = MAX_PATH;
	ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
	if (!GetOpenFileNameW(&ofn)) return false;
	int w = 0, h = 0; uint8_t *raw = NULL;
	if (!plat_image_decode(path, &w, &h, &raw) || !raw) return false;
	xfree(a->f_displace_map);
	size_t n = (size_t)w * (size_t)h * 4;
	a->f_displace_map = xmalloc(n * sizeof(float));
	for (size_t i = 0; i < n; i++) a->f_displace_map[i] = (float)raw[i] / 255.0f;
	a->f_displace_w = w; a->f_displace_h = h;
	xfree(raw);
	return true;
}

/* the Blur Gallery pin the canvas has selected, clamped to the pins there are */
static int pin_selected(const FilterExParams *p, int max) {
	int n = p->i45[0] < 1 ? 1 : p->i45[0] > max ? max : p->i45[0];
	int i = gui_blur_pin_selected();
	return i < 0 ? 0 : i >= n ? n - 1 : i;
}

static bool draw_kernel(App *a, Rect c, int *y, FilterExParams *p, const FilterParamDesc *d) {
	Ui *u = &a->ui;
	bool ch = false;
	float *kern = (float *)((char *)p + d->off);
	for (int kr = 0; kr < 5; kr++) {
		Rect row = gui_dialog_row(a, c, y, S(u, 24));
		int cw = (rect_w(row) - S(u, 12)) / 5;
		for (int kc = 0; kc < 5; kc++) {
			Rect cell = rect_xywh(row.x0 + kc * (cw + S(u, 3)), row.y0, cw, S(u, 22));
			if (ui_number(u, uid(d->uid, kr * 5 + kc), cell, &kern[kr * 5 + kc], d->lo, d->hi, d->step, "", 0)) ch = true;
		}
	}
	return ch;
}

/* One dialog row from the filter's spec (filters_params.c): the same table the LLM interface
 * validates against, so a control exists in one place only. */
static bool draw_param_row(App *a, Rect c, int *y, FilterExParams *p, const FilterParamDesc *d, int pin) {
	Ui *u = &a->ui;
	float v = filter_param_get(p, d, pin);
	switch (d->widget) {
	case FPW_NUMBER: {
		Rect f = gui_dialog_field(a, c, y, d->label, S(u, 110));
		if (!ui_number(u, uid(d->uid, 0), f, &v, d->lo, d->hi, d->step, d->suffix ? d->suffix : "", d->dec)) return false;
		break;
	}
	case FPW_ENUM: {
		int i = (int)lroundf(v);
		Rect f = gui_dialog_field(a, c, y, d->label, S(u, 180));
		if (!ui_dropdown(u, uid(d->uid, 0), f, (const char **)d->names, d->nnames, &i, NULL)) return false;
		v = (float)i;
		break;
	}
	case FPW_CHECK: {
		bool b = v != 0.0f;
		if (!ui_checkbox(u, uid(d->uid, 0), gui_dialog_row(a, c, y, S(u, 26)), d->label, &b)) return false;
		v = b ? 1.0f : 0.0f;
		break;
	}
	case FPW_SEED:
		if (!ui_text_button(u, uid(d->uid, 0), gui_dialog_row(a, c, y, S(u, 28)), d->label, false, true)) return false;
		p->base.seed += 137u;
		return true;
	case FPW_KERNEL:
		return draw_kernel(a, c, y, p, d);
	case FPW_MAP:
		if (!ui_text_button(u, uid(d->uid, 0), gui_dialog_row(a, c, y, S(u, 28)), d->label, false, true)) return false;
		return pick_displace_map(a);
	default:
		return false;
	}
	filter_param_set(p, d, pin, v);
	return true;
}

static bool draw_filter_controls(App *a, Rect c, int *y, FilterExParams *p) {
	const FilterSpec *sp = filter_spec(p->base.kind);
	if (!sp) return false;
	int pin = sp->pin_max ? pin_selected(p, sp->pin_max) : 0;
	bool ch = false;
	for (int i = 0; i < sp->nrows; i++) {
		const FilterParamDesc *d = &sp->rows[i];
		if (d->llm_only || !filter_param_active(p, d)) continue;
		if (draw_param_row(a, c, y, p, d, pin)) ch = true;
	}
	return ch;
}

/* dialog height in rows: the spec's visible rows (the kernel grid is five) plus Preview */
static int dialog_rows(const FilterExParams *p) {
	const FilterSpec *sp = filter_spec(p->base.kind);
	int n = 0;
	for (int i = 0; sp && i < sp->nrows; i++) {
		const FilterParamDesc *d = &sp->rows[i];
		if (d->llm_only || !filter_param_active(p, d)) continue;
		n += d->widget == FPW_KERNEL ? 5 : 1;
	}
	return n + 1 < 4 ? 4 : n + 1;
}

bool gui_filter_handle_command(App *a, const char *id) {
	const char *real = gui_alias(id);
	if (!strcmp(real, "filter.lastFilter")) {
		if (!a->has_last_filter || !a->s.doc) return true;
		if (a->last_filter_is_gallery) {
			gui_gallery_replay_last(a);
			return true;
		}
		FilterExParams p = a->last_filter_params;
		if (p.base.kind == FILTER_CLOUDS || p.base.kind == FILTER_DIFF_CLOUDS || p.base.kind == FILTER_FIBERS) p.base.seed += 17u;
		apply_ex_on_target(a, &p, true, false);
		return true;
	}
	if (!strcmp(real, "filter.filterGallery")) {
		gui_open_filter_gallery(a);
		return true;
	}
	if (!strcmp(real, "filter.liquify")) {
		gui_open_liquify_dialog(a);
		return true;
	}
	int ki = filter_kind_from_id(real);
	if (ki < 0) return false;
	FilterKind k = (FilterKind)ki;
	if (!filter_ex_has_dialog(k)) {
		FilterExParams p;
		filter_ex_defaults(k, &p);
		if (k == FILTER_CLOUDS || k == FILTER_DIFF_CLOUDS) p.base.seed = a->f_mem[k].base.seed + 1u;
		a->f_mem[k] = p;
		a->last_filter_kind = (int)k; a->last_filter_params = p; a->has_last_filter = true; a->last_filter_is_gallery = false;
		apply_ex_on_target(a, &p, true, false);
		return true;
	}
	if (k >= 0 && k < FILTER_KIND_COUNT && !a->f_seen_ex[k]) {
		a->f_seen_ex[k] = true;
		filter_ex_defaults(k, &a->f_mem[k]);
	}
	a->filter = (int)k;
	a->f_cur = a->f_mem[k];
	a->f_smart_editing = false;
	a->f_smart_prev_active = false;
	a->f_smart_prev_idx = -1;
	a->f_preview = true;
	Rect r; bool masked;
	if (!filter_target_rect(a, k, &r, &masked)) {
		/* say so now, not after the user set the dialog up for nothing */
		if (a->s.sv.message) a->s.sv.message(a->s.sv.app, "cphoto", NO_TARGET);
		return true;
	}
	snap_capture(a, r, masked);
	apply_ex_on_target(a, &a->f_cur, false, false);
	a->dialog = DLG_FILTER; a->dlg_readonly = false; a->ui.focus = 0;
	gui_blur_pins_reset();
	return true;
}

void gui_dlg_filter_ex(App *a) {
	Ui *u = &a->ui;
	FilterKind k = (FilterKind)a->filter;
	int rows = dialog_rows(&a->f_cur);
	const char *note = gui_m45_note(k);
	if (note) rows += 2;
	char title[96];
	snprintf(title, sizeof title, "%s%s", filter_ex_name(k), note ? " (approximation)" : "");
	int w = S(u, k == FILTER_CUSTOM ? 460.0f : 420.0f), h = S(u, 118) + rows * S(u, 32), y = 0;
	/* Blur Gallery: the pins are edited on the image, so it stays undimmed under them */
	bool pins = gui_blur_pins_kind(k);
	Rect target = rect_make(0, 0, 0, 0);
	bool masked = false;
	if (pins && filter_target_rect(a, k, &target, &masked)) gui_blur_pins_draw(a, k, &a->f_cur, target);
	if (a->f_preview && s_split_preview && a->s.doc && !rect_is_empty(a->canvas_r)) {
		double sx = 0, sy = 0;
		app_doc_to_scr(a, (double)split_doc_x(a), 0.0, &sx, &sy);
		int ix = iclamp((int)(sx + 0.5), a->canvas_r.x0, a->canvas_r.x1 - 1);
		fb_set_clip(&u->fb, a->canvas_r);
		fill_rect(&u->fb, rect_make(ix - 1, a->canvas_r.y0, ix + 2, a->canvas_r.y1), rgba(0, 0, 0, 140));
		fill_rect(&u->fb, rect_make(ix, a->canvas_r.y0, ix + 1, a->canvas_r.y1), rgb(255, 255, 255));
		fb_reset_clip(&u->fb);
	}
	Rect c = pins ? gui_dialog_begin_nodim(a, title, w, h, &y) : gui_dialog_begin(a, title, w, h, &y);
	ui_disabled_push(u, a->dlg_readonly);
	bool ch = draw_filter_controls(a, c, &y, &a->f_cur);
	if (pins && !rect_is_empty(target) && gui_blur_pins_input(a, k, &a->f_cur, target, c) == BLUR_PINS_DONE) ch = true;
	if (note) {
		Rect nr = gui_dialog_row(a, c, &y, S(u, 20));
		draw_text(&u->fb, nr, note, FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
	}
	Rect prow = gui_dialog_row(a, c, &y, S(u, 26));
	int w1 = S(u, 86), w2 = S(u, 92);
	bool prev_ch = ui_checkbox(u, uid("fe.prev", 0), rect_make(prow.x0, prow.y0, prow.x0 + w1, prow.y1), "Preview", &a->f_preview);
	bool split_ch = ui_checkbox(u, uid("fe.split", 0), rect_make(prow.x0 + w1, prow.y0, prow.x0 + w1 + w2, prow.y1), "Split (L/R)", &s_split_preview);
	if (s_split_preview && prow.x1 > prow.x0 + w1 + w2 + S(u, 40)) {
		Rect sr = rect_make(prow.x0 + w1 + w2 + S(u, 4), prow.y0 + S(u, 2), prow.x1, prow.y1 - S(u, 2));
		if (ui_slider(u, uid("fe.splitpos", 0), sr, &s_split_pos, 5.0f, 95.0f, 50.0f, 0)) split_ch = true;
	}
	if (split_ch && a->f_preview) ch = true;
	ui_disabled_pop(u);
	static bool s_fe_pending = false;
	static double s_fe_ms = 0.0;
	if (prev_ch) {
		s_fe_pending = false;
		if (a->f_preview) { apply_ex_on_target(a, &a->f_cur, false, true); s_fe_ms = now_ms(); }
		else snap_restore(a);
	} else if (ch && a->f_preview) {
		double now = now_ms();
		if (!u->down || now - s_fe_ms >= 50.0) {
			apply_ex_on_target(a, &a->f_cur, false, true);
			s_fe_ms = now;
			s_fe_pending = false;
		} else {
			s_fe_pending = true;
		}
	} else if (s_fe_pending && !u->down && a->f_preview) {
		apply_ex_on_target(a, &a->f_cur, false, true);
		s_fe_ms = now_ms();
		s_fe_pending = false;
	}
	int res = gui_dialog_buttons(a, c, uid("fe.btn", 0));
	if (res == 2) {
		filter_ex_defaults(k, &a->f_cur);
		s_fe_pending = false;
		if (a->f_preview) { apply_ex_on_target(a, &a->f_cur, false, true); s_fe_ms = now_ms(); }
	} else if (res > 0) {
		s_fe_pending = false;
		const Layer *al = a->s.doc ? doc_active(a->s.doc) : NULL;
		if (al && al->kind == LAYER_SMART && !a->s.mask_edit) {
			if (a->f_smart_prev_active) {
				if (a->f_smart_editing)
					layer_smart_set_filter(&a->s, a->s.doc->active, a->f_smart_edit_idx, &a->f_cur, sizeof a->f_cur);
				else
					history_push(&a->s, filter_ex_name(k));
			} else {
				apply_ex_on_target(a, &a->f_cur, true, false);
			}
			a->f_smart_editing = false;
			a->f_smart_prev_active = false;
			a->f_smart_prev_idx = -1;
		} else {
			/* Live preview is cropped to the viewport; restore snapshot and commit full layer cleanly. */
			apply_ex_on_target(a, &a->f_cur, true, a->f_snap_active);
		}
		if (note) snprintf(a->s.status, sizeof a->s.status, "%s applied (approximation)", filter_ex_name(k));
		a->f_mem[k] = a->f_cur;
		a->last_filter_kind = (int)k; a->last_filter_params = a->f_cur; a->has_last_filter = true; a->last_filter_is_gallery = false;
		snap_free(a);
		a->dialog = DLG_NONE;
	} else if (res < 0) {
		s_fe_pending = false;
		snap_restore(a);
		a->f_smart_editing = false;
		a->f_smart_prev_active = false;
		a->f_smart_prev_idx = -1;
		snap_free(a);
		a->dialog = DLG_NONE;
	}
}
