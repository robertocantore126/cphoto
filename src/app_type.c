/* Type tool lifecycle, mouse hit-testing/drag-select, and cursor/selection overlay (L6). */
#define PC_MEM_TAG MEM_UI
#include "app_type.h"
#include "trace/trace.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

TypeEditorState g_type;

double type_now(void) { return (double)plat_ticks() / (double)plat_tick_freq(); }

bool app_type_editing(void) { return g_type.editing; }

void type_init_defaults(const App *a) {
	if (g_type.cur.font_size > 0.0f) return;
	text_data_init(&g_type.cur);
	memcpy(g_type.cur.color, a->s.fg, 16);
	text_run_from_defaults(&g_type.cur, &g_type.typing_style);
}

bool app_type_rasterize(void *app, const TextData *td, float doc_dpi, uint8_t **out_rgba, int *out_w, int *out_h, int *out_x, int *out_y) {
	(void)app;
	return plat_text_rasterize(td, doc_dpi, out_rgba, out_w, out_h, out_x, out_y);
}

bool app_type_glyph_path(void *app, const TextData *td, float doc_dpi, PathData *out) {
	(void)app;
	return plat_text_glyph_path(td, doc_dpi, out);
}

void type_sync_active(App *a, bool commit) {
	Document *d = a->s.doc;
	if (!d || !g_type.layer_id) return;
	int idx = doc_find_layer_by_id(d, g_type.layer_id);
	if (idx >= 0 && d->layers[idx]->kind == LAYER_TEXT)
		layer_text_set(&a->s, idx, &g_type.cur, commit);
}

static void finish_edit_state(void) {
	g_type.editing = false;
	g_type.dragging_sel = false;
	g_type.pending_hi = 0;
	type_undo_clear();
	text_data_free(&g_type.orig);
}

/* One UTF-16 unit from WM_CHAR to UTF-8. Characters outside the BMP (emoji) arrive as a high
 * surrogate then a low one: hold the first, convert the pair. Returns 0 while waiting. */
int type_wchar_to_utf8(wchar_t *pending_hi, wchar_t c, char out[8]) {
	if (c >= 0xD800 && c <= 0xDBFF) { *pending_hi = c; return 0; }
	wchar_t w[2] = { c, 0 };
	int nw = 1;
	if (c >= 0xDC00 && c <= 0xDFFF) {
		if (!*pending_hi) return 0; /* a lone low surrogate: drop it */
		w[0] = *pending_hi; w[1] = c; nw = 2;
	}
	*pending_hi = 0;
	int nb = WideCharToMultiByte(CP_UTF8, 0, w, nw, out, 8, NULL, NULL);
	return nb > 0 ? nb : 0;
}

/* The edit belongs to one layer of one document under a Type tool. Choosing another tool commits
 * it (Photoshop does the same); a closed/switched document or a layer removed by undo/delete
 * ends it without touching anything, so keys stop going to a text nobody sees. */
bool type_check_alive(App *a) {
	if (!g_type.editing) return false;
	Tool t = a->s.tool;
	Document *d = a->s.doc;
	if (!d || d->id != g_type.doc_id) { finish_edit_state(); return false; }
	if (!g_type.mask_mode && doc_find_layer_by_id(d, g_type.layer_id) < 0) { finish_edit_state(); return false; }
	if (t != TOOL_TYPE && t != TOOL_TYPE_VERT && t != TOOL_TYPE_MASK) { type_commit(a); return false; }
	return true;
}

void type_commit(App *a) {
	if (!g_type.editing) return;
	bool was_new = g_type.created_new;
	bool mask = g_type.mask_mode;
	uint64_t lid = g_type.layer_id;
	finish_edit_state();
	if (mask && a->s.doc) {
		uint8_t *rgba = NULL; int w = 0, h = 0, x = 0, y = 0;
		float dpi = a->s.doc->dpi > 0.0f ? a->s.doc->dpi : 72.0f;
		if (g_type.cur.text_len > 0) {
			TraceCaller tc = trace_caller_push("type.mask", (int64_t)lid);
			bool ok = app_type_rasterize(a, &g_type.cur, dpi, &rgba, &w, &h, &x, &y) && rgba;
			trace_caller_pop(tc);
			if (ok) {
				sel_none(a->s.doc);
				float *m = xmalloc((size_t)w * h * sizeof(float));
				for (int i = 0; i < w * h; i++) m[i] = rgba[i * 4 + 3] / 255.0f;
				surface_write_mask_region(&a->s.doc->selection, rect_xywh(x, y, w, h), m);
				a->s.doc->has_selection = true;
				a->s.sel_changed = true;
				xfree(m); xfree(rgba);
				history_push(&a->s, "Type Mask");
			}
		}
		return;
	}
	if (g_type.cur.text_len == 0) {
		layer_text_discard(&a->s, lid);
		return;
	}
	if (a->s.doc && lid) {
		int idx = doc_find_layer_by_id(a->s.doc, lid);
		if (idx >= 0) {
			layer_text_set(&a->s, idx, &g_type.cur, !was_new);
			if (was_new) layer_text_commit(&a->s, lid, "Type Layer");
		}
	}
}

void type_cancel(App *a) {
	if (!g_type.editing) return;
	bool was_new = g_type.created_new;
	bool mask = g_type.mask_mode;
	uint64_t lid = g_type.layer_id;
	TextData orig_copy = { 0 };
	text_data_copy(&orig_copy, &g_type.orig);
	finish_edit_state();
	if (mask) { text_data_free(&orig_copy); return; }
	if (was_new) {
		layer_text_discard(&a->s, lid);
	} else if (a->s.doc && lid) {
		int idx = doc_find_layer_by_id(a->s.doc, lid);
		if (idx >= 0) layer_text_set(&a->s, idx, &orig_copy, false);
	}
	text_data_free(&orig_copy);
}

static bool doc_to_local_text(const TextData *td, double dx, double dy, float *lx, float *ly) {
	double a = td->mat[0], b = td->mat[1], c = td->mat[2], d = td->mat[3];
	double det = a * d - b * c;
	if (fabs(det) < 1e-9) return false;
	double vx = dx - td->x, vy = dy - td->y;
	*lx = (float)((d * vx - c * vy) / det);
	*ly = (float)((-b * vx + a * vy) / det);
	return true;
}

static void local_to_scr(const App *a, const TextData *td, float lx, float ly, double *sx, double *sy) {
	double dx = td->x + td->mat[0] * lx + td->mat[2] * ly;
	double dy = td->y + td->mat[1] * lx + td->mat[3] * ly;
	app_doc_to_scr(a, dx, dy, sx, sy);
}

bool app_type_press(App *a, int sx, int sy, int button, int mods) {
	if (button != 0 || !a->s.doc) return false;
	Tool t = a->s.tool;
	if (t != TOOL_TYPE && t != TOOL_TYPE_VERT && t != TOOL_TYPE_MASK) {
		if (g_type.editing) type_commit(a);
		return false;
	}
	type_init_defaults(a);
	double dx, dy;
	app_scr_to_doc(a, sx + 0.5, sy + 0.5, &dx, &dy);
	float dpi = a->s.doc->dpi > 0.0f ? a->s.doc->dpi : 72.0f;

	/* Click inside currently edited text: place cursor or drag-select */
	type_check_alive(a);
	if (g_type.editing && !g_type.mask_mode) {
		int idx = doc_find_layer_by_id(a->s.doc, g_type.layer_id);
		const Layer *al = idx >= 0 ? a->s.doc->layers[idx] : NULL;
		Rect b = al ? surface_content_bounds(&al->pixels) : rect_make(0, 0, 0, 0);
		float lx = 0, ly = 0;
		if (!rect_is_empty(b) && dx >= b.x0 - 12 && dx <= b.x1 + 12 && dy >= b.y0 - 12 && dy <= b.y1 + 12 &&
			doc_to_local_text(&g_type.cur, dx, dy, &lx, &ly)) {
			size_t pos = g_type.cursor;
			plat_text_hit_test(&g_type.cur, dpi, lx, ly, &pos);
			double now = type_now();
			g_type.click_count = (now - g_type.last_click_t < 0.4) ? g_type.click_count + 1 : 1;
			g_type.last_click_t = now;
			const char *txt = g_type.cur.text ? g_type.cur.text : "";
			if (g_type.click_count >= 3) {
				g_type.anchor = text_utf8_line_start(txt, pos);
				g_type.cursor = text_utf8_line_end(txt, g_type.cur.text_len, pos);
			} else if (g_type.click_count == 2) {
				g_type.anchor = text_utf8_word_prev(txt, pos);
				g_type.cursor = text_utf8_word_next(txt, g_type.cur.text_len, pos);
			} else {
				g_type.cursor = pos;
				if (!(mods & KMOD_SHIFT)) g_type.anchor = pos;
				g_type.dragging_sel = true;
			}
			g_type.preferred_x = -1.0f;
			g_type.typing_run = false;
			g_type.blink_t0 = now;
			text_style_at(&g_type.cur, g_type.cursor, &g_type.typing_style);
			return true;
		}
		type_commit(a);
	}

	Document *d = a->s.doc;
	Layer *al = doc_active_mut(d);
	if (al && al->kind == LAYER_TEXT && al->text) {
		Rect b = surface_content_bounds(&al->pixels);
		if (!rect_is_empty(b) && dx >= b.x0 && dx <= b.x1 && dy >= b.y0 && dy <= b.y1) {
			text_data_copy(&g_type.cur, al->text);
			text_data_copy(&g_type.orig, al->text);
			g_type.layer_id = al->id;
			g_type.created_new = false;
			g_type.mask_mode = false;
			g_type.editing = true;
			g_type.doc_id = d->id;
			float lx = 0, ly = 0;
			g_type.cursor = g_type.cur.text_len;
			if (doc_to_local_text(&g_type.cur, dx, dy, &lx, &ly))
				plat_text_hit_test(&g_type.cur, dpi, lx, ly, &g_type.cursor);
			g_type.anchor = g_type.cursor;
			g_type.dragging_sel = true;
			g_type.preferred_x = -1.0f;
			g_type.typing_run = false;
			g_type.blink_t0 = type_now();
			text_style_at(&g_type.cur, g_type.cursor, &g_type.typing_style);
			type_undo_clear();
			type_undo_push();
			return true;
		}
	}

	text_set_plain(&g_type.cur, "");
	g_type.cur.x = dx; g_type.cur.y = dy;
	g_type.cur.mat[0] = 1.0; g_type.cur.mat[1] = 0.0;
	g_type.cur.mat[2] = 0.0; g_type.cur.mat[3] = 1.0;
	g_type.cur.vertical = (t == TOOL_TYPE_VERT);
	memcpy(g_type.cur.color, a->s.fg, 16);
	text_run_from_defaults(&g_type.cur, &g_type.typing_style);
	text_data_copy(&g_type.orig, &g_type.cur);
	g_type.mask_mode = (t == TOOL_TYPE_MASK);
	g_type.created_new = !g_type.mask_mode;
	g_type.layer_id = g_type.mask_mode ? 0 : layer_text_begin(&a->s, &g_type.cur);
	g_type.cursor = g_type.anchor = 0;
	g_type.preferred_x = -1.0f;
	g_type.typing_run = false;
	g_type.blink_t0 = type_now();
	g_type.editing = true;
	g_type.doc_id = d->id;
	type_undo_clear();
	type_undo_push();
	return true;
}

bool app_type_motion(App *a, double sx, double sy, int mods) {
	(void)mods;
	if (!g_type.editing || !g_type.dragging_sel || !a->s.doc) return false;
	double dx, dy;
	app_scr_to_doc(a, sx, sy, &dx, &dy);
	float lx = 0, ly = 0;
	float dpi = a->s.doc->dpi > 0.0f ? a->s.doc->dpi : 72.0f;
	if (doc_to_local_text(&g_type.cur, dx, dy, &lx, &ly)) {
		plat_text_hit_test(&g_type.cur, dpi, lx, ly, &g_type.cursor);
		g_type.blink_t0 = type_now();
	}
	return true;
}

bool app_type_release(App *a, int sx, int sy, int mods) {
	(void)a; (void)sx; (void)sy; (void)mods;
	if (!g_type.editing || !g_type.dragging_sel) return false;
	g_type.dragging_sel = false;
	return true;
}

void app_type_draw_overlay(App *a) {
	if (!type_check_alive(a)) return;
	float dpi = a->s.doc->dpi > 0.0f ? a->s.doc->dpi : 72.0f;
	size_t s = g_type.cursor < g_type.anchor ? g_type.cursor : g_type.anchor;
	size_t e = g_type.cursor > g_type.anchor ? g_type.cursor : g_type.anchor;
	if (s < e) {
		PlatTextRect rects[64];
		int n = 0;
		if (plat_text_sel_rects(&g_type.cur, dpi, s, e, rects, 64, &n)) {
			uint32_t hi = (a->ui.t.accent & 0x00FFFFFFu) | 0x55000000u;
			for (int i = 0; i < n; i++) {
				double x0, y0, x1, y1;
				local_to_scr(a, &g_type.cur, rects[i].x, rects[i].y, &x0, &y0);
				local_to_scr(a, &g_type.cur, rects[i].x + rects[i].w, rects[i].y + rects[i].h, &x1, &y1);
				fill_rect(&a->ui.fb, rect_make((int)lround(fmin(x0, x1)), (int)lround(fmin(y0, y1)),
					(int)lround(fmax(x0, x1)), (int)lround(fmax(y0, y1))), hi);
			}
		}
	}
	double elapsed = type_now() - g_type.blink_t0;
	if (((int)(elapsed * 2.0) & 1) == 0) {
		float cx = 0, cy = 0, ch = 20.0f;
		plat_text_cursor_rect(&g_type.cur, dpi, g_type.cursor, &cx, &cy, &ch);
		double x0, y0, x1, y1;
		local_to_scr(a, &g_type.cur, cx, cy, &x0, &y0);
		local_to_scr(a, &g_type.cur, cx, cy + ch, &x1, &y1);
		draw_line(&a->ui.fb, (float)x0, (float)y0, (float)x1, (float)y1, 1.5f, a->ui.t.accent);
	}
}
