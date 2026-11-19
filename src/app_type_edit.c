/* Type tool editor: cursor navigation, selection, local undo, HTML rich paste, and shortcuts (L6). */
#define PC_MEM_TAG MEM_UI
#include "app_type.h"
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void type_undo_clear(void) {
	for (int i = 0; i < g_type.undo_n; i++) text_data_free(&g_type.undo[i].td);
	g_type.undo_n = 0;
	g_type.undo_pos = 0;
}

void type_undo_push(void) {
	for (int i = g_type.undo_pos; i < g_type.undo_n; i++) text_data_free(&g_type.undo[i].td);
	g_type.undo_n = g_type.undo_pos;
	if (g_type.undo_n >= TYPE_UNDO_MAX) {
		text_data_free(&g_type.undo[0].td);
		memmove(&g_type.undo[0], &g_type.undo[1], (TYPE_UNDO_MAX - 1) * sizeof(TypeUndoEntry));
		g_type.undo_n = TYPE_UNDO_MAX - 1;
	}
	TypeUndoEntry *e = &g_type.undo[g_type.undo_n++];
	memset(e, 0, sizeof *e);
	text_data_copy(&e->td, &g_type.cur);
	e->cursor = g_type.cursor;
	e->anchor = g_type.anchor;
	g_type.undo_pos = g_type.undo_n;
}

bool type_undo_step(App *a, int dir) {
	int np = g_type.undo_pos + dir;
	if (dir < 0) {
		if (g_type.undo_pos == g_type.undo_n) {
			type_undo_push();
			np = g_type.undo_n - 2;
		} else {
			np = g_type.undo_pos - 1;
		}
	} else {
		np = g_type.undo_pos + 1;
	}
	if (np < 0 || np >= g_type.undo_n) return true;
	g_type.undo_pos = np;
	text_data_copy(&g_type.cur, &g_type.undo[np].td);
	g_type.cursor = g_type.undo[np].cursor;
	g_type.anchor = g_type.undo[np].anchor;
	if (g_type.cursor > g_type.cur.text_len) g_type.cursor = g_type.cur.text_len;
	if (g_type.anchor > g_type.cur.text_len) g_type.anchor = g_type.cur.text_len;
	text_style_at(&g_type.cur, g_type.cursor, &g_type.typing_style);
	if (!g_type.mask_mode) type_sync_active(a, false);
	return true;
}

static void sel_range(size_t *s, size_t *e) {
	*s = g_type.cursor < g_type.anchor ? g_type.cursor : g_type.anchor;
	*e = g_type.cursor > g_type.anchor ? g_type.cursor : g_type.anchor;
}

static void delete_selection_if_any(void) {
	size_t s, e;
	sel_range(&s, &e);
	if (s < e) {
		text_delete(&g_type.cur, s, e);
		g_type.cursor = g_type.anchor = s;
	}
}

void type_copy_sel(bool cut, App *a) {
	size_t s, e;
	sel_range(&s, &e);
	if (s >= e || !g_type.cur.text) return;
	size_t len = e - s;
	char *plain = xmalloc(len + 1);
	memcpy(plain, g_type.cur.text + s, len);
	plain[len] = 0;

	/* Build minimal HTML fragment for rich copy/paste */
	size_t hcap = len * 2 + 512, hlen = 0;
	char *html = xmalloc(hcap);
	html[0] = 0;
	for (int i = 0; i < g_type.cur.nruns; i++) {
		const TextRun *r = &g_type.cur.runs[i];
		if (r->end <= s || r->start >= e) continue;
		size_t rs = r->start > s ? r->start : s;
		size_t re = r->end < e ? r->end : e;
		int cr = (int)lroundf(r->color[0] * 255.0f), cg = (int)lroundf(r->color[1] * 255.0f), cb = (int)lroundf(r->color[2] * 255.0f);
		char pre[256];
		int pn = snprintf(pre, sizeof pre, "<span style=\"font-family:%s;font-size:%.1fpt;color:#%02x%02x%02x;%s%s%s\">",
			r->font_family, r->font_size, cr, cg, cb,
			r->bold ? "font-weight:bold;" : "", r->italic ? "font-style:italic;" : "",
			r->underline ? "text-decoration:underline;" : "");
		if (pn < 0) pn = 0;
		if (pn >= (int)sizeof pre) pn = (int)sizeof pre - 1;
		if (hlen + (size_t)pn + (re - rs) * 6 + 16 >= hcap) {
			hcap = (hlen + (size_t)pn + (re - rs) * 6 + 64) * 2;
			html = xrealloc(html, hcap);
		}
		memcpy(html + hlen, pre, (size_t)pn); hlen += (size_t)pn;
		for (size_t k = rs; k < re; k++) {
			char ch = g_type.cur.text[k];
			if (ch == '\n') { memcpy(html + hlen, "<br>", 4); hlen += 4; }
			else if (ch == '<') { memcpy(html + hlen, "&lt;", 4); hlen += 4; }
			else if (ch == '>') { memcpy(html + hlen, "&gt;", 4); hlen += 4; }
			else if (ch == '&') { memcpy(html + hlen, "&amp;", 5); hlen += 5; }
			else html[hlen++] = ch;
		}
		memcpy(html + hlen, "</span>", 7); hlen += 7;
	}
	html[hlen] = 0;
	plat_clipboard_set_text(plain, html);
	xfree(plain);
	xfree(html);
	if (cut) {
		type_undo_push();
		delete_selection_if_any();
		text_style_at(&g_type.cur, g_type.cursor, &g_type.typing_style);
		if (!g_type.mask_mode) type_sync_active(a, false);
	}
}

static int hex_val(char c) {
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	return -1;
}

static void parse_css_color(const char *v, float out[4]) {
	while (*v == ' ') v++;
	if (v[0] == '#' && strlen(v) >= 7) {
		int h0 = hex_val(v[1]), h1 = hex_val(v[2]), h2 = hex_val(v[3]), h3 = hex_val(v[4]), h4 = hex_val(v[5]), h5 = hex_val(v[6]);
		if (h0 >= 0 && h1 >= 0 && h2 >= 0 && h3 >= 0 && h4 >= 0 && h5 >= 0) {
			out[0] = (h0 * 16 + h1) / 255.0f; out[1] = (h2 * 16 + h3) / 255.0f; out[2] = (h4 * 16 + h5) / 255.0f; out[3] = 1.0f;
		}
	} else if (_strnicmp(v, "rgb(", 4) == 0) {
		int r = 0, g = 0, b = 0;
		if (sscanf(v + 4, "%d,%d,%d", &r, &g, &b) == 3) {
			out[0] = iclamp(r, 0, 255) / 255.0f;
			out[1] = iclamp(g, 0, 255) / 255.0f;
			out[2] = iclamp(b, 0, 255) / 255.0f;
			out[3] = 1.0f;
		}
	}
}

static void apply_inline_style(const char *attr, TextRun *st) {
	const char *p = attr;
	while (*p) {
		while (*p == ' ' || *p == ';') p++;
		if (!_strnicmp(p, "font-weight:", 12)) {
			p += 12; while (*p == ' ') p++;
			if (!_strnicmp(p, "bold", 4) || atoi(p) >= 600) st->bold = true;
			else if (!_strnicmp(p, "normal", 6)) st->bold = false;
		} else if (!_strnicmp(p, "font-style:", 11)) {
			p += 11; while (*p == ' ') p++;
			if (!_strnicmp(p, "italic", 6) || !_strnicmp(p, "oblique", 7)) st->italic = true;
		} else if (!_strnicmp(p, "text-decoration:", 16)) {
			p += 16; while (*p == ' ') p++;
			if (!_strnicmp(p, "underline", 9)) st->underline = true;
			if (!_strnicmp(p, "line-through", 12)) st->strikethrough = true;
		} else if (!_strnicmp(p, "color:", 6)) {
			parse_css_color(p + 6, st->color);
		} else if (!_strnicmp(p, "font-size:", 10)) {
			float sz = (float)atof(p + 10);
			if (sz >= 6.0f && sz <= 500.0f) st->font_size = sz;
		} else if (!_strnicmp(p, "font-family:", 12)) {
			p += 12; while (*p == ' ' || *p == '\'' || *p == '"') p++;
			int k = 0;
			while (p[k] && p[k] != ',' && p[k] != ';' && p[k] != '\'' && p[k] != '"' && k < 63) k++;
			if (k > 0) { memcpy(st->font_family, p, (size_t)k); st->font_family[k] = 0; }
		}
		while (*p && *p != ';') p++;
	}
}

static bool paste_html_rich(const char *html) {
	const char *sf = strstr(html, "<!--StartFragment-->");
	const char *ef = strstr(html, "<!--EndFragment-->");
	const char *p = sf ? sf + 20 : strstr(html, "<body");
	if (!p) p = html;
	if (!sf && _strnicmp(p, "<body", 5) == 0) { const char *gt = strchr(p, '>'); if (gt) p = gt + 1; }
	const char *end = ef ? ef : html + strlen(html);

	TextRun stk[16];
	int sp = 0;
	stk[0] = g_type.typing_style;
	bool inserted_any = false;
	while (p < end) {
		if (*p == '<') {
			const char *gt = memchr(p, '>', (size_t)(end - p));
			if (!gt) break;
			size_t tlen = (size_t)(gt - p - 1);
			char tag[512];
			size_t cp = tlen < sizeof tag - 1 ? tlen : sizeof tag - 1;
			memcpy(tag, p + 1, cp); tag[cp] = 0;
			if (tag[0] == '/') {
				if (sp > 0) sp--;
				if ((_stricmp(tag + 1, "p") == 0 || _stricmp(tag + 1, "div") == 0 || _stricmp(tag + 1, "li") == 0) &&
					g_type.cursor > 0 && g_type.cur.text[g_type.cursor - 1] != '\n') {
					text_insert(&g_type.cur, g_type.cursor, "\n", 1, &stk[sp]);
					g_type.cursor++; g_type.anchor = g_type.cursor;
				}
			} else if (_strnicmp(tag, "br", 2) == 0) {
				text_insert(&g_type.cur, g_type.cursor, "\n", 1, &stk[sp]);
				g_type.cursor++; g_type.anchor = g_type.cursor;
				inserted_any = true;
			} else {
				TextRun nxt = stk[sp];
				if (_stricmp(tag, "b") == 0 || _stricmp(tag, "strong") == 0) nxt.bold = true;
				else if (_stricmp(tag, "i") == 0 || _stricmp(tag, "em") == 0) nxt.italic = true;
				else if (_stricmp(tag, "u") == 0) nxt.underline = true;
				else if (_stricmp(tag, "s") == 0 || _stricmp(tag, "del") == 0) nxt.strikethrough = true;
				const char *st_attr = strstr(tag, "style=");
				if (st_attr) {
					char q = st_attr[6];
					const char *vs = st_attr + ((q == '"' || q == '\'') ? 7 : 6);
					char sbuf[256];
					size_t k = 0;
					while (vs[k] && vs[k] != q && k < sizeof sbuf - 1) k++;
					memcpy(sbuf, vs, k); sbuf[k] = 0;
					apply_inline_style(sbuf, &nxt);
				}
				if (cp > 0 && tag[cp - 1] != '/' && sp < 15) stk[++sp] = nxt;
			}
			p = gt + 1;
		} else {
			char out[1024];
			size_t ol = 0;
			while (p < end && *p != '<' && ol < sizeof out - 4) {
				if (*p == '\r' || *p == '\n') { p++; continue; }
				if (*p == '&') {
					if (!strncmp(p, "&lt;", 4)) { out[ol++] = '<'; p += 4; continue; }
					if (!strncmp(p, "&gt;", 4)) { out[ol++] = '>'; p += 4; continue; }
					if (!strncmp(p, "&amp;", 5)) { out[ol++] = '&'; p += 5; continue; }
					if (!strncmp(p, "&nbsp;", 6)) { out[ol++] = ' '; p += 6; continue; }
					if (!strncmp(p, "&quot;", 6)) { out[ol++] = '"'; p += 6; continue; }
				}
				out[ol++] = *p++;
			}
			if (ol > 0) {
				text_insert(&g_type.cur, g_type.cursor, out, ol, &stk[sp]);
				g_type.cursor += ol; g_type.anchor = g_type.cursor;
				inserted_any = true;
			}
		}
	}
	return inserted_any;
}

void type_paste_clip(App *a) {
	char *u8 = NULL, *html = NULL;
	if (!plat_clipboard_get_text(&u8, &html)) return;
	type_undo_push();
	delete_selection_if_any();
	bool ok = false;
	if (html && html[0]) ok = paste_html_rich(html);
	if (!ok && u8 && u8[0]) {
		/* Normalize \r\n to \n */
		size_t n = strlen(u8), j = 0;
		char *clean = xmalloc(n + 1);
		for (size_t i = 0; i < n; i++) if (u8[i] != '\r') clean[j++] = u8[i];
		clean[j] = 0;
		text_insert(&g_type.cur, g_type.cursor, clean, j, &g_type.typing_style);
		g_type.cursor += j; g_type.anchor = g_type.cursor;
		xfree(clean);
	}
	xfree(u8); xfree(html);
	g_type.blink_t0 = type_now();
	if (!g_type.mask_mode) type_sync_active(a, false);
}

void type_toggle_style_bit(App *a, uint32_t mask) {
	size_t s, e;
	sel_range(&s, &e);
	TextRun st = g_type.typing_style;
	if (s < e) text_style_at(&g_type.cur, s, &st);
	if (mask & TEXT_STYLE_BOLD) st.bold = !st.bold;
	if (mask & TEXT_STYLE_ITALIC) st.italic = !st.italic;
	if (mask & TEXT_STYLE_UNDERLINE) st.underline = !st.underline;
	if (mask & TEXT_STYLE_STRIKE) st.strikethrough = !st.strikethrough;
	g_type.typing_style = st;
	if (s < e) {
		type_undo_push();
		text_apply_style(&g_type.cur, s, e, &st, mask);
		if (!g_type.mask_mode) type_sync_active(a, false);
	}
}

void type_apply_run_edit(App *a, const TextRun *st, uint32_t mask, bool commit) {
	size_t s, e;
	sel_range(&s, &e);
	if (mask & TEXT_STYLE_FONT) snprintf(g_type.typing_style.font_family, 64, "%s", st->font_family);
	if (mask & TEXT_STYLE_SIZE) g_type.typing_style.font_size = st->font_size;
	if (mask & TEXT_STYLE_BOLD) g_type.typing_style.bold = st->bold;
	if (mask & TEXT_STYLE_ITALIC) g_type.typing_style.italic = st->italic;
	if (mask & TEXT_STYLE_UNDERLINE) g_type.typing_style.underline = st->underline;
	if (mask & TEXT_STYLE_STRIKE) g_type.typing_style.strikethrough = st->strikethrough;
	if (mask & TEXT_STYLE_TRACKING) g_type.typing_style.tracking = st->tracking;
	if (mask & TEXT_STYLE_COLOR) memcpy(g_type.typing_style.color, st->color, 16);
	/* With only a caret the change is for what is typed next (Photoshop, Word); restyling the
	 * whole layer needs a selection (Ctrl+A) or the panel outside text editing. */
	if (s >= e) return;
	if (commit) type_undo_push();
	text_apply_style(&g_type.cur, s, e, st, mask);
	if (!g_type.mask_mode) type_sync_active(a, false);
}

void type_apply_para_edit(App *a, const TextPara *p, uint32_t mask, bool commit) {
	size_t s, e;
	sel_range(&s, &e);
	if (commit) type_undo_push();
	text_apply_para(&g_type.cur, s, e, p, mask);
	if (!g_type.mask_mode) type_sync_active(a, false);
}

static bool handle_nav_key(App *a, int vk, bool ctrl, bool shift) {
	const char *txt = g_type.cur.text ? g_type.cur.text : "";
	size_t len = g_type.cur.text_len;
	size_t nc = g_type.cursor;
	if (vk == VK_LEFT) { nc = ctrl ? text_utf8_word_prev(txt, nc) : text_utf8_prev(txt, nc); g_type.preferred_x = -1.0f; }
	else if (vk == VK_RIGHT) { nc = ctrl ? text_utf8_word_next(txt, len, nc) : text_utf8_next(txt, len, nc); g_type.preferred_x = -1.0f; }
	else if (vk == VK_HOME) { nc = ctrl ? 0 : text_utf8_line_start(txt, nc); g_type.preferred_x = -1.0f; }
	else if (vk == VK_END) { nc = ctrl ? len : text_utf8_line_end(txt, len, nc); g_type.preferred_x = -1.0f; }
	else if (vk == VK_UP || vk == VK_DOWN) {
		float dpi = a->s.doc && a->s.doc->dpi > 0.0f ? a->s.doc->dpi : 72.0f;
		plat_text_move_line(&g_type.cur, dpi, nc, vk == VK_UP ? -1 : 1, &g_type.preferred_x, &nc);
	} else return false;
	g_type.cursor = nc;
	if (!shift) g_type.anchor = nc;
	text_style_at(&g_type.cur, g_type.cursor, &g_type.typing_style);
	g_type.blink_t0 = type_now();
	return true;
}

bool app_type_key(App *a, int vk, int mods) {
	if (!type_check_alive(a)) return false;
	bool ctrl = (mods & KMOD_CTRL) != 0, shift = (mods & KMOD_SHIFT) != 0;
	/* a letter's WM_KEYDOWN comes before its WM_CHAR: only keys that are not typing end the run */
	if (ctrl || vk == VK_RETURN || vk == VK_BACK || vk == VK_DELETE || vk == VK_ESCAPE || (vk >= VK_PRIOR && vk <= VK_DOWN))
		g_type.typing_run = false;
	if (vk == VK_ESCAPE) { type_cancel(a); return true; }
	if (vk == VK_RETURN && ctrl) { type_commit(a); return true; }
	if (ctrl) {
		if (vk == 'Z') return type_undo_step(a, shift ? 1 : -1);
		if (vk == 'Y') return type_undo_step(a, 1);
		if (vk == 'A') { g_type.anchor = 0; g_type.cursor = g_type.cur.text_len; return true; }
		if (vk == 'C') { type_copy_sel(false, a); return true; }
		if (vk == 'X') { type_copy_sel(true, a); return true; }
		if (vk == 'V') { type_paste_clip(a); return true; }
		if (vk == 'B') { type_toggle_style_bit(a, TEXT_STYLE_BOLD); return true; }
		if (vk == 'I') { type_toggle_style_bit(a, TEXT_STYLE_ITALIC); return true; }
		if (vk == 'U') { type_toggle_style_bit(a, TEXT_STYLE_UNDERLINE); return true; }
	}
	if (handle_nav_key(a, vk, ctrl, shift)) return true;
	if (vk == VK_RETURN) {
		type_undo_push();
		delete_selection_if_any();
		text_insert(&g_type.cur, g_type.cursor, "\n", 1, &g_type.typing_style);
		g_type.cursor++; g_type.anchor = g_type.cursor;
		g_type.preferred_x = -1.0f;
		if (!g_type.mask_mode) type_sync_active(a, false);
		return true;
	}
	if (vk == VK_BACK || vk == VK_DELETE) {
		size_t s, e;
		sel_range(&s, &e);
		type_undo_push();
		if (s < e) {
			text_delete(&g_type.cur, s, e);
			g_type.cursor = g_type.anchor = s;
		} else if (vk == VK_BACK && g_type.cursor > 0) {
			const char *txt = g_type.cur.text ? g_type.cur.text : "";
			size_t prev = ctrl ? text_utf8_word_prev(txt, g_type.cursor) : text_utf8_prev(txt, g_type.cursor);
			text_delete(&g_type.cur, prev, g_type.cursor);
			g_type.cursor = g_type.anchor = prev;
		} else if (vk == VK_DELETE && g_type.cursor < g_type.cur.text_len) {
			const char *txt = g_type.cur.text ? g_type.cur.text : "";
			size_t nxt = ctrl ? text_utf8_word_next(txt, g_type.cur.text_len, g_type.cursor)
				: text_utf8_next(txt, g_type.cur.text_len, g_type.cursor);
			text_delete(&g_type.cur, g_type.cursor, nxt);
		}
		g_type.preferred_x = -1.0f;
		g_type.blink_t0 = type_now();
		if (!g_type.mask_mode) type_sync_active(a, false);
		return true;
	}
	/* Block all other keys (tool shortcuts B/X/D/Space, etc.) while typing! */
	return !ctrl;
}

bool app_type_char(App *a, wchar_t c) {
	if (!type_check_alive(a)) return false;
	if (c < 32 && c != '\t') return true;
	char utf8[8];
	int nb = type_wchar_to_utf8(&g_type.pending_hi, c, utf8);
	if (nb > 0) {
		if (!g_type.typing_run || c == ' ' || g_type.cursor != g_type.anchor) type_undo_push();
		g_type.typing_run = true;
		delete_selection_if_any();
		text_insert(&g_type.cur, g_type.cursor, utf8, (size_t)nb, &g_type.typing_style);
		g_type.cursor += (size_t)nb;
		g_type.anchor = g_type.cursor;
		g_type.preferred_x = -1.0f;
		g_type.blink_t0 = type_now();
		if (!g_type.mask_mode) type_sync_active(a, false);
	}
	return true;
}
