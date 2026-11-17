/* Type tool options bar, Character panel, and Paragraph panel (L6). */
#define PC_MEM_TAG MEM_UI
#include "app_type.h"
#include <stdio.h>
#include <string.h>

static int find_font_index(const char *name, const char **fonts, int nfonts) {
	for (int i = 0; i < nfonts; i++) if (_stricmp(name, fonts[i]) == 0) return i;
	for (int i = 0; i < nfonts; i++) if (_stricmp("Segoe UI", fonts[i]) == 0) return i;
	return 0;
}

static void active_style_copy(App *a, TextRun *out_st, TextPara *out_pa, TextData *out_td) {
	Document *d = a->s.doc;
	Layer *al = d ? doc_active_mut(d) : NULL;
	if (g_type.editing) {
		*out_st = g_type.typing_style;
		int pi = text_para_index(&g_type.cur, g_type.cursor);
		if (g_type.cur.nparas > 0 && pi >= 0 && pi < g_type.cur.nparas) *out_pa = g_type.cur.paras[pi];
		else { memset(out_pa, 0, sizeof *out_pa); out_pa->align = g_type.cur.align; out_pa->leading = g_type.cur.leading; }
		*out_td = g_type.cur;
	} else if (al && al->kind == LAYER_TEXT && al->text) {
		text_style_at(al->text, 0, out_st);
		if (al->text->nparas > 0) *out_pa = al->text->paras[0];
		else { memset(out_pa, 0, sizeof *out_pa); out_pa->align = al->text->align; out_pa->leading = al->text->leading; }
		*out_td = *al->text;
	} else {
		*out_st = g_type.typing_style;
		memset(out_pa, 0, sizeof *out_pa);
		out_pa->align = g_type.cur.align;
		out_pa->leading = g_type.cur.leading > 0.0f ? g_type.cur.leading : 1.2f;
		*out_td = g_type.cur;
	}
}

static void commit_style_edit(App *a, const TextRun *st, uint32_t mask, bool commit) {
	if (g_type.editing) {
		type_apply_run_edit(a, st, mask, commit);
		return;
	}
	Document *d = a->s.doc;
	Layer *al = d ? doc_active_mut(d) : NULL;
	if (al && al->kind == LAYER_TEXT && al->text) {
		TextData copy = { 0 };
		text_data_copy(&copy, al->text);
		text_apply_style(&copy, 0, copy.text_len, st, mask);
		if (mask & TEXT_STYLE_FONT) snprintf(copy.font_family, 64, "%s", st->font_family);
		if (mask & TEXT_STYLE_SIZE) copy.font_size = st->font_size;
		if (mask & TEXT_STYLE_BOLD) copy.bold = st->bold;
		if (mask & TEXT_STYLE_ITALIC) copy.italic = st->italic;
		if (mask & TEXT_STYLE_UNDERLINE) copy.underline = st->underline;
		if (mask & TEXT_STYLE_STRIKE) copy.strikethrough = st->strikethrough;
		if (mask & TEXT_STYLE_TRACKING) copy.tracking = st->tracking;
		if (mask & TEXT_STYLE_COLOR) memcpy(copy.color, st->color, 16);
		layer_text_set(&a->s, d->active, &copy, commit);
		text_data_free(&copy);
	} else {
		g_type.typing_style = *st;
	}
}

static void commit_para_edit(App *a, const TextPara *pa, uint32_t mask, bool vertical, float wrap_w, bool geom_ch, bool commit) {
	if (g_type.editing) {
		if (geom_ch) {
			if (commit) type_undo_push();
			g_type.cur.vertical = vertical;
			g_type.cur.wrap_width = wrap_w;
		}
		type_apply_para_edit(a, pa, mask, commit && !geom_ch);
		return;
	}
	Document *d = a->s.doc;
	Layer *al = d ? doc_active_mut(d) : NULL;
	if (al && al->kind == LAYER_TEXT && al->text) {
		TextData copy = { 0 };
		text_data_copy(&copy, al->text);
		if (mask) text_apply_para(&copy, 0, copy.text_len, pa, mask);
		if (mask & TEXT_PARA_ALIGN) copy.align = pa->align;
		if (mask & TEXT_PARA_LEADING) copy.leading = pa->leading;
		if (geom_ch) { copy.vertical = vertical; copy.wrap_width = wrap_w; }
		layer_text_set(&a->s, d->active, &copy, commit);
		text_data_free(&copy);
	} else {
		g_type.cur.align = pa->align;
		g_type.cur.leading = pa->leading;
		g_type.cur.vertical = vertical;
		g_type.cur.wrap_width = wrap_w;
	}
}

bool app_type_options_bar(App *a, Rect bar, int x) {
	Tool t = a->s.tool;
	if (!cphoto_env_on("CPHOTO_TYPE_TOOL") || (t != TOOL_TYPE && t != TOOL_TYPE_VERT && t != TOOL_TYPE_MASK)) return false;
	type_init_defaults(a);
	Ui *u = &a->ui;
	TextRun st; TextPara pa; TextData td;
	active_style_copy(a, &st, &pa, &td);

	const char **fonts = NULL; int nfonts = 0;
	static const char *FALLBACK[3] = { "Segoe UI", "Arial", "Consolas" };
	if (!plat_text_fonts(&fonts, &nfonts) || nfonts <= 0) { fonts = FALLBACK; nfonts = 3; }
	int fi = find_font_index(st.font_family, fonts, nfonts);

	uint32_t mask = 0; bool commit = false;
	x = gui_label_at(a, x, bar, "Font:");
	if (ui_dropdown(u, uid("ty.font", 0), gui_field_at(a, &x, bar, S(u, 130)), fonts, nfonts, &fi, NULL)) {
		snprintf(st.font_family, sizeof st.font_family, "%s", fonts[fi]);
		mask |= TEXT_STYLE_FONT; commit = true;
	}
	x = gui_label_at(a, x, bar, "Size:");
	int rn = ui_number(u, uid("ty.sz", 0), gui_field_at(a, &x, bar, S(u, 72)), &st.font_size, 6.0f, 500.0f, 1.0f, "pt", 0);
	if (rn) { mask |= TEXT_STYLE_SIZE; if (rn == 2) commit = true; }
	if (ui_text_button(u, uid("ty.b", 0), gui_field_at(a, &x, bar, S(u, 26)), "B", st.bold, true)) { st.bold = !st.bold; mask |= TEXT_STYLE_BOLD; commit = true; }
	if (ui_text_button(u, uid("ty.i", 0), gui_field_at(a, &x, bar, S(u, 26)), "I", st.italic, true)) { st.italic = !st.italic; mask |= TEXT_STYLE_ITALIC; commit = true; }
	if (ui_text_button(u, uid("ty.u", 0), gui_field_at(a, &x, bar, S(u, 26)), "U", st.underline, true)) { st.underline = !st.underline; mask |= TEXT_STYLE_UNDERLINE; commit = true; }
	if (mask) commit_style_edit(a, &st, mask, commit);

	if (g_type.editing) {
		if (ui_text_button(u, uid("ty.ok", 0), gui_field_at(a, &x, bar, S(u, 58)), "Commit", false, true)) type_commit(a);
		if (ui_text_button(u, uid("ty.ca", 0), gui_field_at(a, &x, bar, S(u, 58)), "Cancel", false, true)) type_cancel(a);
	}
	return true;
}

void app_type_panel_character(App *a, Rect body) {
	Ui *u = &a->ui;
	type_init_defaults(a);
	TextRun st; TextPara pa; TextData td;
	active_style_copy(a, &st, &pa, &td);

	const char **fonts = NULL; int nfonts = 0;
	static const char *FALLBACK[3] = { "Segoe UI", "Arial", "Consolas" };
	if (!plat_text_fonts(&fonts, &nfonts) || nfonts <= 0) { fonts = FALLBACK; nfonts = 3; }
	int fi = find_font_index(st.font_family, fonts, nfonts);

	int pad = S(u, 10), fh = S(u, 24), y = body.y0 + pad, lw = S(u, 64);
	uint32_t mask = 0; bool commit = false;
	draw_text(&u->fb, rect_make(body.x0 + pad, y, body.x0 + pad + lw, y + fh), "Font:", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	if (ui_dropdown(u, uid("ch.f", 0), rect_make(body.x0 + pad + lw, y, body.x1 - pad, y + fh), fonts, nfonts, &fi, NULL)) {
		snprintf(st.font_family, sizeof st.font_family, "%s", fonts[fi]);
		mask |= TEXT_STYLE_FONT; commit = true;
	}
	y += fh + S(u, 6);
	draw_text(&u->fb, rect_make(body.x0 + pad, y, body.x0 + pad + lw, y + fh), "Size:", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	int rn = ui_number(u, uid("ch.s", 0), rect_make(body.x0 + pad + lw, y, body.x1 - pad, y + fh), &st.font_size, 6, 500, 1, "pt", 0);
	if (rn) { mask |= TEXT_STYLE_SIZE; if (rn == 2) commit = true; }
	y += fh + S(u, 6);
	draw_text(&u->fb, rect_make(body.x0 + pad, y, body.x0 + pad + lw, y + fh), "Tracking:", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	int rt = ui_number(u, uid("ch.tr", 0), rect_make(body.x0 + pad + lw, y, body.x1 - pad, y + fh), &st.tracking, -200, 1000, 10, "", 0);
	if (rt) { mask |= TEXT_STYLE_TRACKING; if (rt == 2) commit = true; }
	y += fh + S(u, 6);
	int bw = S(u, 32), bx = body.x0 + pad;
	if (ui_text_button(u, uid("ch.b", 0), rect_xywh(bx, y, bw, fh), "B", st.bold, true)) { st.bold = !st.bold; mask |= TEXT_STYLE_BOLD; commit = true; }
	bx += bw + S(u, 4);
	if (ui_text_button(u, uid("ch.i", 0), rect_xywh(bx, y, bw, fh), "I", st.italic, true)) { st.italic = !st.italic; mask |= TEXT_STYLE_ITALIC; commit = true; }
	bx += bw + S(u, 4);
	if (ui_text_button(u, uid("ch.u", 0), rect_xywh(bx, y, bw, fh), "U", st.underline, true)) { st.underline = !st.underline; mask |= TEXT_STYLE_UNDERLINE; commit = true; }
	bx += bw + S(u, 4);
	if (ui_text_button(u, uid("ch.k", 0), rect_xywh(bx, y, bw, fh), "S", st.strikethrough, true)) { st.strikethrough = !st.strikethrough; mask |= TEXT_STYLE_STRIKE; commit = true; }
	if (mask) commit_style_edit(a, &st, mask, commit);
}

void app_type_panel_paragraph(App *a, Rect body) {
	Ui *u = &a->ui;
	type_init_defaults(a);
	TextRun st; TextPara pa; TextData td;
	active_style_copy(a, &st, &pa, &td);
	int pad = S(u, 8), fh = S(u, 24), bx = body.x0 + pad, y = body.y0 + pad, lw = S(u, 76);
	const char *icons[3] = { "align-left", "align-center", "align-right" };
	uint32_t pmask = 0; bool geom_ch = false, commit = false;
	for (int i = 0; i < 3; i++) {
		if (ui_icon_button(u, uid("pa.al", i), rect_xywh(bx, y, S(u, 26), S(u, 26)), icons[i], pa.align == i, true)) {
			pa.align = i; pmask |= TEXT_PARA_ALIGN; commit = true;
		}
		bx += S(u, 30);
	}
	if (ui_text_button(u, uid("pa.bul", 0), rect_xywh(bx + S(u, 8), y, S(u, 52), S(u, 26)), "Bullet", pa.bullet_level > 0, true)) {
		pa.bullet_level = pa.bullet_level > 0 ? 0 : 1; pmask |= TEXT_PARA_BULLET; commit = true;
	}
	y += S(u, 32);
	draw_text(&u->fb, rect_make(body.x0 + pad, y, body.x0 + pad + lw, y + fh), "Leading:", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	int rl = ui_number(u, uid("pa.ld", 0), rect_make(body.x0 + pad + lw, y, body.x1 - pad, y + fh), &pa.leading, 0.5f, 4.0f, 0.05f, "x", 2);
	if (rl) { pmask |= TEXT_PARA_LEADING; if (rl == 2) commit = true; }
	y += fh + S(u, 6);
	draw_text(&u->fb, rect_make(body.x0 + pad, y, body.x0 + pad + lw, y + fh), "Gap After:", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	int rg = ui_number(u, uid("pa.ga", 0), rect_make(body.x0 + pad + lw, y, body.x1 - pad, y + fh), &pa.space_after, 0.0f, 200.0f, 2.0f, "pt", 0);
	if (rg) { pmask |= TEXT_PARA_SPACE_AFTER; if (rg == 2) commit = true; }
	y += fh + S(u, 6);
	draw_text(&u->fb, rect_make(body.x0 + pad, y, body.x0 + pad + lw, y + fh), "Wrap W:", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	int rw = ui_number(u, uid("pa.ww", 0), rect_make(body.x0 + pad + lw, y, body.x1 - pad, y + fh), &td.wrap_width, 0.0f, 8000.0f, 10.0f, "px", 0);
	if (rw) { geom_ch = true; if (rw == 2) commit = true; }
	if (pmask || geom_ch) commit_para_edit(a, &pa, pmask, td.vertical, td.wrap_width, geom_ch, commit);
}
