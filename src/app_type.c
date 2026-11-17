/* Type tool & Character/Paragraph panels (TO7, CPHOTO_TYPE_TOOL). */
#define PC_MEM_TAG MEM_UI
#include "app.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static struct {
	bool editing;
	int layer_idx;
	TextData cur;
	bool mask_mode;
} g_type;

static void init_type_defaults(const App *a) {
	if (g_type.cur.font_size > 0.0f) return;
	memset(&g_type.cur, 0, sizeof g_type.cur);
	g_type.cur.refs = 1;
	snprintf(g_type.cur.font_family, sizeof g_type.cur.font_family, "Inter");
	g_type.cur.font_size = 48.0f;
	g_type.cur.leading = 1.2f;
	memcpy(g_type.cur.color, a->s.fg, 16);
}

bool app_type_rasterize(void *app, const TextData *td, int doc_w, int doc_h, uint8_t **out_rgba, int *out_w, int *out_h, int *out_x, int *out_y) {
	(void)app;
	if (!td || !td->content[0] || doc_w <= 0 || doc_h <= 0) return false;
	wchar_t wfont[64] = L"Segoe UI";
	MultiByteToWideChar(CP_UTF8, 0, td->font_family[0] ? td->font_family : "Segoe UI", -1, wfont, 64);
	int px_sz = imax(6, (int)lroundf(td->font_size));
	HFONT hf = CreateFontW(-px_sz, 0, 0, 0, td->bold ? FW_BOLD : FW_NORMAL, td->italic ? TRUE : FALSE,
		td->underline ? TRUE : FALSE, td->strikethrough ? TRUE : FALSE, DEFAULT_CHARSET,
		OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, wfont);
	if (!hf) return false;
	HDC dc = CreateCompatibleDC(NULL);
	HGDIOBJ oldf = SelectObject(dc, hf);
	wchar_t wtxt[1024];
	int wlen = MultiByteToWideChar(CP_UTF8, 0, td->content, -1, wtxt, 1024);
	if (wlen <= 1) { SelectObject(dc, oldf); DeleteObject(hf); DeleteDC(dc); return false; }
	RECT mr = { 0, 0, imax(doc_w, 2048), imax(doc_h, 2048) };
	UINT dt_fmt = DT_NOPREFIX | (td->align == 1 ? DT_CENTER : td->align == 2 ? DT_RIGHT : DT_LEFT);
	DrawTextW(dc, wtxt, wlen - 1, &mr, dt_fmt | DT_CALCRECT);
	int rw = imax(1, mr.right - mr.left + 8), rh = imax(1, mr.bottom - mr.top + 8);
	int ax = (int)llround(td->x), ay = (int)llround(td->y);
	if (td->align == 1) ax -= rw / 2;
	else if (td->align == 2) ax -= rw;
	BITMAPINFO bi = { 0 };
	bi.bmiHeader.biSize = sizeof bi.bmiHeader;
	bi.bmiHeader.biWidth = rw;
	bi.bmiHeader.biHeight = -rh;
	bi.bmiHeader.biPlanes = 1;
	bi.bmiHeader.biBitCount = 32;
	uint8_t *bits = NULL;
	HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, (void **)&bits, NULL, 0);
	if (!bmp || !bits) { SelectObject(dc, oldf); DeleteObject(hf); DeleteDC(dc); return false; }
	HGDIOBJ oldb = SelectObject(dc, bmp);
	memset(bits, 0, (size_t)rw * rh * 4);
	SetBkMode(dc, TRANSPARENT);
	SetTextColor(dc, RGB(255, 255, 255));
	RECT dr = { 2, 2, rw - 2, rh - 2 };
	DrawTextW(dc, wtxt, wlen - 1, &dr, dt_fmt);
	GdiFlush();
	uint8_t *rgba = xmalloc((size_t)rw * rh * 4);
	uint8_t cr = (uint8_t)iclamp((int)lroundf(td->color[0] * 255.0f), 0, 255);
	uint8_t cg = (uint8_t)iclamp((int)lroundf(td->color[1] * 255.0f), 0, 255);
	uint8_t cb = (uint8_t)iclamp((int)lroundf(td->color[2] * 255.0f), 0, 255);
	float ca = fclamp(td->color[3], 0.0f, 1.0f);
	for (int i = 0; i < rw * rh; i++) {
		uint8_t cov = bits[i * 4 + 1];
		rgba[i * 4 + 0] = cr; rgba[i * 4 + 1] = cg; rgba[i * 4 + 2] = cb;
		rgba[i * 4 + 3] = (uint8_t)iclamp((int)lroundf(cov * ca), 0, 255);
	}
	SelectObject(dc, oldb); DeleteObject(bmp);
	SelectObject(dc, oldf); DeleteObject(hf); DeleteDC(dc);
	*out_rgba = rgba; *out_w = rw; *out_h = rh; *out_x = ax; *out_y = ay;
	return true;
}

static void sync_active_text(App *a, bool commit) {
	Document *d = a->s.doc;
	if (!d || g_type.layer_idx < 0 || g_type.layer_idx >= d->nlayers) return;
	if (d->layers[g_type.layer_idx]->kind == LAYER_TEXT)
		layer_text_set(&a->s, g_type.layer_idx, &g_type.cur, commit);
}

static void commit_type(App *a) {
	if (!g_type.editing) return;
	g_type.editing = false;
	if (g_type.mask_mode && a->s.doc) {
		uint8_t *rgba = NULL; int w = 0, h = 0, x = 0, y = 0;
		if (app_type_rasterize(a, &g_type.cur, a->s.doc->w, a->s.doc->h, &rgba, &w, &h, &x, &y) && rgba) {
			sel_none(a->s.doc);
			float *m = xmalloc((size_t)w * h * sizeof(float));
			for (int i = 0; i < w * h; i++) m[i] = rgba[i * 4 + 3] / 255.0f;
			surface_write_mask_region(&a->s.doc->selection, rect_xywh(x, y, w, h), m);
			a->s.doc->has_selection = true;
			a->s.sel_changed = true;
			xfree(m); xfree(rgba);
			history_push(&a->s, "Type Mask");
		}
	} else {
		sync_active_text(a, true);
	}
}

bool app_type_press(App *a, int sx, int sy, int button, int mods) {
	(void)mods;
	if (!cphoto_env_on("CPHOTO_TYPE_TOOL") || button != 0 || !a->s.doc) return false;
	Tool t = a->s.tool;
	if (t != TOOL_TYPE && t != TOOL_TYPE_VERT && t != TOOL_TYPE_MASK) return false;
	init_type_defaults(a);
	double dx, dy;
	app_scr_to_doc(a, sx + 0.5, sy + 0.5, &dx, &dy);
	if (g_type.editing) commit_type(a);
	Document *d = a->s.doc;
	Layer *al = doc_active_mut(d);
	if (al && al->kind == LAYER_TEXT && al->text) {
		Rect b = surface_content_bounds(&al->pixels);
		if (!rect_is_empty(b) && dx >= b.x0 && dx <= b.x1 && dy >= b.y0 && dy <= b.y1) {
			g_type.cur = *al->text;
			g_type.layer_idx = d->active;
			g_type.mask_mode = false;
			g_type.editing = true;
			return true;
		}
	}
	g_type.cur.content[0] = 0;
	g_type.cur.x = dx; g_type.cur.y = dy;
	g_type.cur.vertical = (t == TOOL_TYPE_VERT);
	memcpy(g_type.cur.color, a->s.fg, 16);
	g_type.mask_mode = (t == TOOL_TYPE_MASK);
	if (!g_type.mask_mode) {
		layer_new_text(&a->s, &g_type.cur);
		g_type.layer_idx = d->active;
	}
	g_type.editing = true;
	return true;
}

bool app_type_key(App *a, int vk, int mods) {
	if (!g_type.editing) return false;
	bool ctrl = (mods & KMOD_CTRL) != 0;
	if (vk == VK_ESCAPE || (vk == VK_RETURN && ctrl)) {
		commit_type(a);
		return true;
	}
	if (vk == VK_RETURN) {
		size_t n = strlen(g_type.cur.content);
		if (n + 2 < sizeof g_type.cur.content) { g_type.cur.content[n] = '\n'; g_type.cur.content[n + 1] = 0; }
		if (!g_type.mask_mode) sync_active_text(a, false);
		return true;
	}
	if (vk == VK_BACK) {
		size_t n = strlen(g_type.cur.content);
		while (n > 0 && (g_type.cur.content[n - 1] & 0xC0) == 0x80) n--;
		if (n > 0) n--;
		g_type.cur.content[n] = 0;
		if (!g_type.mask_mode) sync_active_text(a, false);
		return true;
	}
	return false;
}

bool app_type_char(App *a, wchar_t c) {
	if (!g_type.editing || c < 32) return false;
	char utf8[8];
	int nb = WideCharToMultiByte(CP_UTF8, 0, &c, 1, utf8, sizeof utf8, NULL, NULL);
	size_t cur = strlen(g_type.cur.content);
	if (nb > 0 && cur + (size_t)nb + 1 < sizeof g_type.cur.content) {
		memcpy(g_type.cur.content + cur, utf8, (size_t)nb);
		g_type.cur.content[cur + nb] = 0;
		if (!g_type.mask_mode) sync_active_text(a, false);
	}
	return true;
}

void app_type_draw_overlay(App *a) {
	if (!g_type.editing || !a->s.doc) return;
	double sx, sy;
	app_doc_to_scr(a, g_type.cur.x, g_type.cur.y, &sx, &sy);
	int h = imax(14, (int)lround(g_type.cur.font_size * a->zoom));
	fill_rect(&a->ui.fb, rect_xywh((int)sx, (int)sy, 2, h), a->ui.t.accent);
}

static bool draw_type_controls(App *a, Rect bar, int *x, TextData *td, bool *commit_out) {
	Ui *u = &a->ui;
	static const char *FONTS[5] = { "Inter", "Segoe UI", "Arial", "Consolas", "Georgia" };
	int fi = 0;
	for (int i = 0; i < 5; i++) if (!strcmp(td->font_family, FONTS[i])) fi = i;
	bool ch = false;
	*x = gui_label_at(a, *x, bar, "Font:");
	if (ui_dropdown(u, uid("ty.font", 0), gui_field_at(a, x, bar, S(u, 110)), FONTS, 5, &fi, NULL)) {
		snprintf(td->font_family, sizeof td->font_family, "%s", FONTS[fi]);
		ch = *commit_out = true;
	}
	*x = gui_label_at(a, *x, bar, "Size:");
	int rn = ui_number(u, uid("ty.sz", 0), gui_field_at(a, x, bar, S(u, 72)), &td->font_size, 6.0f, 500.0f, 1.0f, "pt", 0);
	if (rn) { ch = true; if (rn == 2) *commit_out = true; }
	if (ui_text_button(u, uid("ty.b", 0), gui_field_at(a, x, bar, S(u, 28)), "B", td->bold, true)) { td->bold = !td->bold; ch = *commit_out = true; }
	if (ui_text_button(u, uid("ty.i", 0), gui_field_at(a, x, bar, S(u, 28)), "I", td->italic, true)) { td->italic = !td->italic; ch = *commit_out = true; }
	return ch;
}

bool app_type_options_bar(App *a, Rect bar, int x) {
	Tool t = a->s.tool;
	if (!cphoto_env_on("CPHOTO_TYPE_TOOL") || (t != TOOL_TYPE && t != TOOL_TYPE_VERT && t != TOOL_TYPE_MASK)) return false;
	init_type_defaults(a);
	Document *d = a->s.doc;
	Layer *al = d ? doc_active_mut(d) : NULL;
	TextData *td = g_type.editing ? &g_type.cur : (al && al->kind == LAYER_TEXT && al->text ? al->text : &g_type.cur);
	TextData copy = *td;
	bool commit = false;
	if (draw_type_controls(a, bar, &x, &copy, &commit)) {
		if (g_type.editing) { g_type.cur = copy; sync_active_text(a, commit); }
		else if (al && al->kind == LAYER_TEXT) layer_text_set(&a->s, d->active, &copy, commit);
		else g_type.cur = copy;
	}
	if (g_type.editing && ui_text_button(&a->ui, uid("ty.ok", 0), gui_field_at(a, &x, bar, S(&a->ui, 60)), "Commit", false, true))
		commit_type(a);
	return true;
}

void app_type_panel_character(App *a, Rect body) {
	Ui *u = &a->ui;
	init_type_defaults(a);
	Document *d = a->s.doc;
	Layer *al = d ? doc_active_mut(d) : NULL;
	TextData copy = g_type.editing ? g_type.cur : (al && al->kind == LAYER_TEXT && al->text ? *al->text : g_type.cur);
	int pad = S(u, 10), fh = S(u, 24), y = body.y0 + pad, lw = S(u, 70);
	bool ch = false, commit = false;
	static const char *FONTS[5] = { "Inter", "Segoe UI", "Arial", "Consolas", "Georgia" };
	int fi = 0; for (int i = 0; i < 5; i++) if (!strcmp(copy.font_family, FONTS[i])) fi = i;
	draw_text(&u->fb, rect_make(body.x0 + pad, y, body.x0 + pad + lw, y + fh), "Font:", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	if (ui_dropdown(u, uid("ch.f", 0), rect_make(body.x0 + pad + lw, y, body.x1 - pad, y + fh), FONTS, 5, &fi, NULL)) {
		snprintf(copy.font_family, sizeof copy.font_family, "%s", FONTS[fi]); ch = commit = true;
	}
	y += fh + S(u, 6);
	draw_text(&u->fb, rect_make(body.x0 + pad, y, body.x0 + pad + lw, y + fh), "Size:", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	int rn = ui_number(u, uid("ch.s", 0), rect_make(body.x0 + pad + lw, y, body.x1 - pad, y + fh), &copy.font_size, 6, 500, 1, "pt", 0);
	if (rn) { ch = true; if (rn == 2) commit = true; }
	y += fh + S(u, 6);
	if (ui_checkbox(u, uid("ch.b", 0), rect_xywh(body.x0 + pad, y, S(u, 80), fh), "Bold", &copy.bold)) ch = commit = true;
	if (ui_checkbox(u, uid("ch.i", 0), rect_xywh(body.x0 + pad + S(u, 85), y, S(u, 80), fh), "Italic", &copy.italic)) ch = commit = true;
	if (ch) {
		if (g_type.editing) { g_type.cur = copy; sync_active_text(a, commit); }
		else if (al && al->kind == LAYER_TEXT) layer_text_set(&a->s, d->active, &copy, commit);
		else g_type.cur = copy;
	}
}

void app_type_panel_paragraph(App *a, Rect body) {
	Ui *u = &a->ui;
	init_type_defaults(a);
	Document *d = a->s.doc;
	Layer *al = d ? doc_active_mut(d) : NULL;
	TextData copy = g_type.editing ? g_type.cur : (al && al->kind == LAYER_TEXT && al->text ? *al->text : g_type.cur);
	int bx = body.x0 + S(u, 8), by = body.y0 + S(u, 8);
	const char *icons[3] = { "align-left", "align-center", "align-right" };
	for (int i = 0; i < 3; i++) {
		if (ui_icon_button(u, uid("pa.al", i), rect_xywh(bx, by, S(u, 26), S(u, 26)), icons[i], copy.align == i, true)) {
			copy.align = i;
			if (g_type.editing) { g_type.cur = copy; sync_active_text(a, true); }
			else if (al && al->kind == LAYER_TEXT) layer_text_set(&a->s, d->active, &copy, true);
			else g_type.cur = copy;
		}
		bx += S(u, 30);
	}
}
