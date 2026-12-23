/* Search all text layers (Ctrl+F) and jump view to matches (L6). */
#define PC_MEM_TAG MEM_UI
#include "app_type.h"
#include "plat_dwrite_win32.h"
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

typedef struct {
	uint64_t layer_id;
	size_t offset, len;
} TextMatch;

static struct {
	bool open;
	char query[128];
	TextMatch *matches;
	int nmatches, cap_matches;
	int current;
} g_search;

static void clear_matches(void) {
	g_search.nmatches = 0;
	g_search.current = -1;
}

/* UTF-8 -> lowercased UTF-16 plus, per UTF-16 unit, the byte offset it came from (map[n] = len).
 * CharLowerBuffW folds every script (È/è, Ä/ä), which tolower() on bytes cannot. */
static wchar_t *fold_utf16(const char *s, size_t len, int *out_n, size_t **out_map) {
	wchar_t *w = xmalloc((len + 1) * sizeof(wchar_t));
	size_t *map = out_map ? xmalloc((len + 1) * sizeof(size_t)) : NULL;
	int n = 0;
	size_t i = 0;
	while (i < len) {
		size_t nx = text_utf8_next(s, len, i);
		wchar_t tmp[2];
		int k = MultiByteToWideChar(CP_UTF8, 0, s + i, (int)(nx - i), tmp, 2);
		if (k <= 0) { tmp[0] = 0xFFFD; k = 1; }
		for (int j = 0; j < k; j++) { if (map) map[n] = i; w[n++] = tmp[j]; }
		i = nx;
	}
	if (map) map[n] = len;
	if (n > 0) CharLowerBuffW(w, (DWORD)n);
	w[n] = 0;
	*out_n = n;
	if (out_map) *out_map = map;
	return w;
}

static void rebuild_matches(const Document *d) {
	clear_matches();
	if (!d || !g_search.query[0]) return;
	int qn = 0;
	wchar_t *q = fold_utf16(g_search.query, strlen(g_search.query), &qn, NULL);
	for (int i = d->nlayers - 1; i >= 0 && qn > 0; i--) {
		const Layer *l = d->layers[i];
		if (l->kind != LAYER_TEXT || !l->text || !l->text->text) continue;
		int hn = 0;
		size_t *map = NULL;
		wchar_t *h = fold_utf16(l->text->text, l->text->text_len, &hn, &map);
		for (int pos = 0; pos + qn <= hn; pos++) {
			if (memcmp(h + pos, q, (size_t)qn * sizeof(wchar_t)) != 0) continue;
			if (g_search.nmatches == g_search.cap_matches) {
				g_search.cap_matches = g_search.cap_matches ? g_search.cap_matches * 2 : 32;
				g_search.matches = xrealloc(g_search.matches, (size_t)g_search.cap_matches * sizeof(TextMatch));
			}
			g_search.matches[g_search.nmatches++] = (TextMatch){ l->id, map[pos], map[pos + qn] - map[pos] };
			pos += qn - 1;
		}
		xfree(h);
		xfree(map);
	}
	xfree(q);
	if (g_search.nmatches > 0) g_search.current = 0;
}

static void jump_to_match(App *a) {
	if (!a->s.doc || g_search.current < 0 || g_search.current >= g_search.nmatches) return;
	TextMatch m = g_search.matches[g_search.current];
	int idx = doc_find_layer_by_id(a->s.doc, m.layer_id);
	if (idx < 0) return;
	a->s.doc->active = idx;
	const Layer *l = a->s.doc->layers[idx];
	if (!l->text) return;
	double dx = l->text->x, dy = l->text->y;
	float dpi = a->s.doc->dpi > 0.0f ? a->s.doc->dpi : 72.0f;
	PlatTextRect pr[4];
	int n = 0;
	if (plat_text_sel_rects(l->text, dpi, m.offset, m.offset + m.len, pr, 4, &n) && n > 0) {
		float lx = pr[0].x + pr[0].w * 0.5f, ly = pr[0].y + pr[0].h * 0.5f;
		dx = l->text->x + l->text->mat[0] * lx + l->text->mat[2] * ly;
		dy = l->text->y + l->text->mat[1] * lx + l->text->mat[3] * ly;
	}
	a->panx = dx - (rect_w(a->canvas_r) * 0.5) / a->zoom;
	a->pany = dy - (rect_h(a->canvas_r) * 0.5) / a->zoom;
}

void app_search_open(App *a) {
	g_search.open = true;
	if (a->s.doc) {
		rebuild_matches(a->s.doc);
		jump_to_match(a);
	}
}

bool app_search_key(App *a, int vk, int mods) {
	bool ctrl = (mods & KMOD_CTRL) != 0, shift = (mods & KMOD_SHIFT) != 0, alt = (mods & KMOD_ALT) != 0;
	if (ctrl && !shift && !alt && vk == 'F') {
		app_search_open(a);
		return true;
	}
	if (!g_search.open) return false;
	if (vk == VK_ESCAPE) { g_search.open = false; return true; }
	if (vk == VK_RETURN || vk == VK_F3) {
		if (g_search.nmatches > 0) {
			g_search.current = (g_search.current + (shift ? g_search.nmatches - 1 : 1)) % g_search.nmatches;
			jump_to_match(a);
		}
		return true;
	}
	if (vk == VK_BACK) {
		size_t n = strlen(g_search.query);
		if (n > 0) {
			size_t p = text_utf8_prev(g_search.query, n);
			g_search.query[p] = 0;
			rebuild_matches(a->s.doc);
			jump_to_match(a);
		}
		return true;
	}
	return !ctrl;
}

bool app_search_char(App *a, wchar_t c) {
	if (!g_search.open || c < 32) return false;
	static wchar_t pending_hi;
	char u8[8];
	int nb = type_wchar_to_utf8(&pending_hi, c, u8);
	size_t n = strlen(g_search.query);
	if (nb > 0 && n + (size_t)nb + 1 < sizeof g_search.query) {
		memcpy(g_search.query + n, u8, (size_t)nb);
		g_search.query[n + nb] = 0;
		rebuild_matches(a->s.doc);
		jump_to_match(a);
	}
	return true;
}

static Rect search_box_rect(const App *a) {
	int w = S(&a->ui, 320), h = S(&a->ui, 36);
	int x1 = a->canvas_r.x1 - S(&a->ui, 12);
	int y0 = a->canvas_r.y0 + S(&a->ui, 12);
	return rect_xywh(x1 - w, y0, w, h);
}

bool app_search_is_open(const App *a) { return g_search.open && a->s.doc; }

/* The box is an overlay (app_state.c): over it the canvas does not take the press, so its
 * < > x buttons get it. app_search_press stays as a backstop for any other route in. */
bool app_search_at(const App *a, int sx, int sy) {
	if (!app_search_is_open(a)) return false;
	Rect r = search_box_rect(a);
	return sx >= r.x0 && sx <= r.x1 && sy >= r.y0 && sy <= r.y1;
}

bool app_search_press(App *a, int sx, int sy, int button) {
	return button == 0 && app_search_at(a, sx, sy);
}

static void stroke_box(Fb *fb, Rect r, Color c) {
	draw_line(fb, (float)r.x0, (float)r.y0, (float)r.x1, (float)r.y0, 1.0f, c);
	draw_line(fb, (float)r.x1, (float)r.y0, (float)r.x1, (float)r.y1, 1.0f, c);
	draw_line(fb, (float)r.x1, (float)r.y1, (float)r.x0, (float)r.y1, 1.0f, c);
	draw_line(fb, (float)r.x0, (float)r.y1, (float)r.x0, (float)r.y0, 1.0f, c);
}

void app_search_draw_overlay(App *a) {
	if (!g_search.open || !a->s.doc) return;
	Ui *u = &a->ui;
	Rect r = search_box_rect(a);
	fill_rect(&u->fb, r, u->t.card);
	stroke_box(&u->fb, r, u->t.accent);

	/* Highlight active match on canvas */
	if (g_search.current >= 0 && g_search.current < g_search.nmatches) {
		TextMatch m = g_search.matches[g_search.current];
		int idx = doc_find_layer_by_id(a->s.doc, m.layer_id);
		if (idx >= 0 && a->s.doc->layers[idx]->text) {
			const TextData *td = a->s.doc->layers[idx]->text;
			float dpi = a->s.doc->dpi > 0.0f ? a->s.doc->dpi : 72.0f;
			PlatTextRect pr[16]; int n = 0;
			if (plat_text_sel_rects(td, dpi, m.offset, m.offset + m.len, pr, 16, &n)) {
				for (int i = 0; i < n; i++) {
					double x0, y0, x1, y1;
					app_doc_to_scr(a, td->x + td->mat[0] * pr[i].x + td->mat[2] * pr[i].y,
						td->y + td->mat[1] * pr[i].x + td->mat[3] * pr[i].y, &x0, &y0);
					app_doc_to_scr(a, td->x + td->mat[0] * (pr[i].x + pr[i].w) + td->mat[2] * (pr[i].y + pr[i].h),
						td->y + td->mat[1] * (pr[i].x + pr[i].w) + td->mat[3] * (pr[i].y + pr[i].h), &x1, &y1);
					fill_rect(&u->fb, rect_make((int)lround(fmin(x0, x1)), (int)lround(fmin(y0, y1)),
						(int)lround(fmax(x0, x1)), (int)lround(fmax(y0, y1))), 0x66FFD54Fu);
				}
			}
		}
	}

	int pad = S(u, 6), bw = S(u, 24);
	Rect qbox = rect_make(r.x0 + pad, r.y0 + pad, r.x1 - S(u, 128), r.y1 - pad);
	fill_rect(&u->fb, qbox, u->t.field);
	stroke_box(&u->fb, qbox, u->t.field_border);
	draw_text(&u->fb, rect_make(qbox.x0 + 4, qbox.y0, qbox.x1 - 4, qbox.y1),
		g_search.query[0] ? g_search.query : "Find in text...", FONT_BODY,
		g_search.query[0] ? u->t.text : u->t.text_dim, ALIGN_LEFT);

	char cnt[32];
	if (!g_search.query[0]) snprintf(cnt, sizeof cnt, "");
	else if (g_search.nmatches == 0) snprintf(cnt, sizeof cnt, "0/0");
	else snprintf(cnt, sizeof cnt, "%d/%d", g_search.current + 1, g_search.nmatches);
	draw_text(&u->fb, rect_make(qbox.x1 + 4, r.y0, r.x1 - bw * 3 - 10, r.y1), cnt, FONT_BODY, u->t.text_dim, ALIGN_CENTER);

	int bx = r.x1 - bw * 3 - S(u, 8);
	if (ui_text_button(u, uid("sr.p", 0), rect_xywh(bx, r.y0 + pad, bw, r.y1 - r.y0 - pad * 2), "<", false, true) && g_search.nmatches > 0) {
		g_search.current = (g_search.current + g_search.nmatches - 1) % g_search.nmatches; jump_to_match(a);
	}
	bx += bw + 2;
	if (ui_text_button(u, uid("sr.n", 0), rect_xywh(bx, r.y0 + pad, bw, r.y1 - r.y0 - pad * 2), ">", false, true) && g_search.nmatches > 0) {
		g_search.current = (g_search.current + 1) % g_search.nmatches; jump_to_match(a);
	}
	bx += bw + 2;
	if (ui_text_button(u, uid("sr.x", 0), rect_xywh(bx, r.y0 + pad, bw, r.y1 - r.y0 - pad * 2), "x", false, true))
		g_search.open = false;
}
