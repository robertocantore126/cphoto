#define PC_MEM_TAG MEM_CACHE
#include "ui.h"
#include "engine.h"
#include "trace/trace.h"
#include <stdio.h>

/* ---- theme (ui-egui theme.rs: Pro is Photoshop's darkest brightness, ProMedium the default) ---- */

Tokens tokens_for(int theme) {
	Tokens t;
	/* Pro (Dark) */
	t.chrome = rgb(50, 50, 50);
	t.canvas = rgb(40, 40, 40);
	t.dock = rgb(30, 30, 30);
	t.card = rgb(50, 50, 50);
	t.card_border = rgb(30, 30, 30);
	t.field = rgb(36, 36, 36);
	t.field_border = rgb(74, 74, 74);
	t.hover = rgb(66, 66, 66);
	t.pressed = rgb(78, 78, 78);
	t.text = rgb(222, 222, 222);
	t.text_dim = rgb(178, 178, 178);
	t.text_faint = rgb(128, 128, 128);
	t.icon = rgb(200, 200, 200);
	t.accent = rgb(55, 142, 240);
	t.accent_soft = rgb(78, 78, 78);
	t.separator = rgb(30, 30, 30);
	t.tab_strip = rgb(38, 38, 38);
	t.row_selected = rgb(82, 82, 82);
	t.radius_sm = 3;
	t.radius = 4;
	if (theme == THEME_PRO_MEDIUM) {
		t.chrome = rgb(83, 83, 83);
		t.dock = rgb(66, 66, 66);
		t.card = rgb(83, 83, 83);
		t.card_border = rgb(66, 66, 66);
		t.field = rgb(69, 69, 69);
		t.field_border = rgb(104, 104, 104);
		t.hover = rgb(98, 98, 98);
		t.pressed = rgb(112, 112, 112);
		t.text = rgb(238, 238, 238);
		t.text_dim = rgb(212, 212, 212);
		t.text_faint = rgb(160, 160, 160);
		t.icon = rgb(226, 226, 226);
		t.accent_soft = rgb(110, 110, 110);
		t.separator = rgb(62, 62, 62);
		t.tab_strip = rgb(74, 74, 74);
		t.row_selected = rgb(107, 107, 107);
	}
	if (theme == THEME_PHOTOPEA) {
		/* Sampled from Photopea: bars and toolbar strip are #474747, canvas surround and dock
		 * background #252525, panel bodies and dialogs #444444, inset input wells #252525,
		 * active tool tile pressed dark #2C2C2C, active panel tab connected to #444444 body. */
		t.chrome = rgb(71, 71, 71);
		t.canvas = rgb(37, 37, 37);
		t.dock = rgb(37, 37, 37);
		t.card = rgb(68, 68, 68);
		t.card_border = rgb(32, 32, 32);
		t.field = rgb(37, 37, 37);
		t.field_border = rgb(88, 88, 88);
		t.hover = rgb(88, 88, 88);
		t.pressed = rgb(51, 51, 51);
		t.text = rgb(232, 232, 232);
		t.text_dim = rgb(190, 190, 190);
		t.text_faint = rgb(146, 146, 146);
		t.icon = rgb(208, 208, 208);
		t.accent = rgb(115, 92, 255);
		t.accent_soft = rgb(44, 44, 44);
		t.separator = rgb(28, 28, 28);
		t.tab_strip = rgb(37, 37, 37);
		t.row_selected = rgb(94, 94, 94);
	}
	return t;
}

const char *theme_label(int theme) {
	if (theme == THEME_PRO_DARK) return "Pro (Dark)";
	if (theme == THEME_PHOTOPEA) return "Photo";
	return "Pro (Medium Gray)";
}

uint32_t uid(const char *s, int i) {
	uint32_t h = 2166136261u;
	for (; *s; s++) h = (h ^ (uint8_t)*s) * 16777619u;
	h = (h ^ (uint32_t)i) * 16777619u;
	return h ? h : 1;
}

/* ---- frame ---- */

bool ui_popup_open(Ui *u) { return u->popup.kind != POPUP_NONE; }
void ui_close_popup(Ui *u) { u->popup.kind = POPUP_NONE; }

static int popup_sep_h(Ui *u, const Popup *p) { return S(u, p->n > 15 ? 6 : 9); }

static int popup_item_y(Ui *u, const Popup *p, int idx) {
	int y = S(u, 4), sh = popup_sep_h(u, p);
	for (int k = 0; k < idx && k < p->n; k++) {
		if (p->sep_before[k]) y += sh;
		y += p->item_h;
	}
	if (idx >= 0 && idx < p->n && p->sep_before[idx]) y += sh;
	return y;
}

static void popup_ensure_visible(Ui *u, Popup *p, int idx) {
	int vis = rect_h(p->r);
	if (idx < 0 || idx >= p->n || p->content_h <= vis) return;
	int iy = popup_item_y(u, p, idx);
	if (iy < p->scroll + S(u, 4)) p->scroll = imax(0, iy - S(u, 4));
	else if (iy + p->item_h > p->scroll + vis - S(u, 4)) p->scroll = imin(p->content_h - vis, iy + p->item_h - vis + S(u, 4));
}

static void popup_handle_input(Ui *u, Popup *p) {
	int vis = rect_h(p->r), max_sc = imax(0, p->content_h - vis), sb_w = max_sc > 0 ? S(u, 10) : 0;
	if (!u->down) p->scroll_drag = false;
	if (max_sc > 0 && u->wheel != 0) {
		p->scroll = iclamp(p->scroll - (int)lroundf(u->wheel * p->item_h * 2.5f), 0, max_sc);
		u->wheel = 0;
	}
	Rect sb = rect_make(p->r.x1 - sb_w, p->r.y0 + S(u, 4), p->r.x1, p->r.y1 - S(u, 4));
	if (max_sc > 0 && u->pressed && rect_contains(sb, u->mx, u->my)) {
		p->scroll_drag = true;
		u->press_consumed = true;
	}
	if (p->scroll_drag && u->down) {
		int th = imax(S(u, 20), vis * vis / imax(1, p->content_h));
		float f = (float)(u->my - sb.y0 - th / 2) / (float)imax(1, rect_h(sb) - th);
		p->scroll = iclamp((int)lroundf(f * max_sc), 0, max_sc);
		u->press_consumed = true;
	}
	p->hovered = -1;
	if (rect_contains(p->r, u->mx, u->my) && !p->scroll_drag && u->mx < p->r.x1 - sb_w) {
		int y = p->r.y0 + S(u, 4) - p->scroll, sh = popup_sep_h(u, p);
		for (int k = 0; k < p->n; k++) {
			if (p->sep_before[k]) y += sh;
			if (u->my >= y && u->my < y + p->item_h) { p->hovered = k; break; }
			y += p->item_h;
		}
	}
	if (u->pressed && !u->press_consumed) {
		if (rect_contains(p->r, u->mx, u->my)) {
			if (p->hovered >= 0 && p->enabled[p->hovered]) {
				u->popup_done = true;
				u->popup_done_owner = p->owner;
				u->popup_result = p->hovered;
				p->kind = POPUP_NONE;
			}
			u->press_consumed = true;
		} else if (!(p->kind == POPUP_MENU && rect_contains(p->anchor, u->mx, u->my))) {
			bool on_bar = p->kind == POPUP_MENU && u->my >= p->anchor.y0 && u->my < p->anchor.y1;
			p->kind = POPUP_NONE;
			if (!on_bar) u->press_consumed = true;
		} else {
			p->kind = POPUP_NONE;
			u->press_consumed = true;
		}
	}
	if (p->kind != POPUP_NONE) {
		for (int k = 0; k < u->nkeys; k++) {
			if (u->keys[k] == VK_ESCAPE) { p->kind = POPUP_NONE; u->keys[k] = 0; }
			else if (u->keys[k] == VK_RETURN && p->hovered >= 0 && p->enabled[p->hovered]) {
				u->popup_done = true;
				u->popup_done_owner = p->owner;
				u->popup_result = p->hovered;
				p->kind = POPUP_NONE;
				u->keys[k] = 0;
			} else if (u->keys[k] == VK_DOWN || u->keys[k] == VK_UP) {
				int dir = u->keys[k] == VK_DOWN ? 1 : -1, h = p->hovered;
				for (int step = 0; step < p->n; step++) {
					h = (h + dir + p->n) % p->n;
					if (p->enabled[h]) break;
				}
				p->hovered = h;
				popup_ensure_visible(u, p, h);
				u->keys[k] = 0;
			}
		}
	}
}

void ui_begin(Ui *u) {
	u->hot = 0;
	u->cursor = NULL;
	u->press_consumed = false;
	u->tip_live = 0;
	if (u->popup.kind != POPUP_NONE) popup_handle_input(u, &u->popup);
}

void ui_end(Ui *u) {
	u->pressed = u->released = u->rpressed = u->rreleased = u->dbl = false;
	u->wheel = 0;
	u->nkeys = 0;
	u->nchars = 0;
	if (!u->down) u->active = 0;
	u->popup_done = false;
}

void ui_disabled_push(Ui *u, bool off) {
	if (u->off_depth >= 8) return;
	u->off_stack[u->off_depth++] = off;
	u->disabled = 0;
	for (int i = 0; i < u->off_depth; i++) if (u->off_stack[i]) u->disabled++;
}

void ui_disabled_pop(Ui *u) {
	if (u->off_depth <= 0) return;
	u->off_depth--;
	u->disabled = 0;
	for (int i = 0; i < u->off_depth; i++) if (u->off_stack[i]) u->disabled++;
}

bool ui_hover(Ui *u, Rect r) {
	if (u->disabled) return false;
	if (!rect_contains(r, u->mx, u->my)) return false;
	if (u->popup.kind != POPUP_NONE && rect_contains(u->popup.r, u->mx, u->my)) return false;
	return true;
}

static bool press_in(Ui *u, Rect r) { return u->pressed && !u->press_consumed && ui_hover(u, r); }

bool ui_clicked(Ui *u, uint32_t id, Rect r) {
	if (press_in(u, r)) u->active = id;
	return u->released && u->active == id && ui_hover(u, r);
}

bool ui_key(Ui *u, int vk) {
	for (int i = 0; i < u->nkeys; i++)
		if (u->keys[i] == vk) { u->keys[i] = 0; return true; }
	return false;
}

/* ---- icons: rasterised once per (name, size), cached ---- */

typedef struct { char name[48]; int size; uint8_t *mask; } IconEntry;
static IconEntry *g_icons;
static int g_nicons, g_capicons;

static const uint8_t *icon_mask(Ui *u, const char *name, int size) {
	for (int i = 0; i < g_nicons; i++)
		if (g_icons[i].size == size && strcmp(g_icons[i].name, name) == 0) {
			PC_COUNT(C_ICON_HIT, 1);
			return g_icons[i].mask;
		}
	PC_COUNT(C_ICON_MISS, 1);
	PC_ZONE_BEGIN("ui.icon_raster", CAT_UI);
	if (g_nicons == g_capicons) {
		g_capicons = g_capicons ? g_capicons * 2 : 64;
		g_icons = xrealloc(g_icons, sizeof(IconEntry) * g_capicons);
	}
	IconEntry *e = &g_icons[g_nicons++];
	snprintf(e->name, sizeof e->name, "%s", name);
	e->size = size;
	e->mask = xcalloc((size_t)size * size, 1);
	wchar_t path[MAX_PATH];
	swprintf(path, MAX_PATH, L"%s\\icons\\%hs.svg", u->asset_dir, name);
	FILE *f = _wfopen(path, L"rb");
	if (f) {
		fseek(f, 0, SEEK_END);
		long n = ftell(f);
		fseek(f, 0, SEEK_SET);
		char *txt = xmalloc((size_t)n + 1);
		size_t got = fread(txt, 1, (size_t)n, f);
		txt[got] = 0;
		fclose(f);
		svg_render(txt, size, 1.75f, e->mask);
		xfree(txt);
	}
	PC_ZONE_END();
	return e->mask;
}

void ui_icon(Ui *u, const char *name, int cx, int cy, int size, Color c) {
	const uint8_t *m = icon_mask(u, name, size);
	draw_mask(&u->fb, cx - size / 2, cy - size / 2, m, size, size, c);
}

bool ui_icon_button(Ui *u, uint32_t id, Rect r, const char *icon, bool selected, bool enabled) {
	enabled = enabled && !u->disabled;
	bool hov = enabled && ui_hover(u, r);
	bool click = enabled && ui_clicked(u, id, r);
	Tokens *t = &u->t;
	if (selected) fill_rrect(&u->fb, r, t->radius, t->accent_soft);
	else if (hov) fill_rrect(&u->fb, r, t->radius, u->active == id ? t->pressed : t->hover);
	int size = S(u, 18);
	if (rect_h(r) < S(u, 24)) size = S(u, 14);
	ui_icon(u, icon, (r.x0 + r.x1) / 2, (r.y0 + r.y1) / 2, size, enabled ? t->icon : t->text_faint);
	return click;
}

bool ui_text_button(Ui *u, uint32_t id, Rect r, const char *label, bool primary, bool enabled) {
	enabled = enabled && !u->disabled;
	bool hov = enabled && ui_hover(u, r);
	bool click = enabled && ui_clicked(u, id, r);
	Tokens *t = &u->t;
	float rad = t->radius_sm;
	if (primary) {
		fill_rrect(&u->fb, r, rad, t->accent);
		if (hov) fill_rrect(&u->fb, r, rad, rgba(255, 255, 255, 28));
		draw_text(&u->fb, r, label, FONT_MEDIUM, rgb(255, 255, 255), ALIGN_CENTER);
	} else {
		fill_rrect(&u->fb, r, rad, hov ? t->hover : t->field);
		stroke_rrect(&u->fb, r, rad, 1.0f, enabled ? t->field_border : t->card_border);
		draw_text(&u->fb, r, label, FONT_MEDIUM, enabled ? t->text : t->text_faint, ALIGN_CENTER);
	}
	return click;
}

bool ui_checkbox(Ui *u, uint32_t id, Rect r, const char *label, bool *v) {
	Tokens *t = &u->t;
	bool off = u->disabled != 0;
	int box = S(u, 14);
	Rect b = rect_xywh(r.x0, (r.y0 + r.y1 - box) / 2, box, box);
	bool click = ui_clicked(u, id, r);
	if (click) *v = !*v;
	if (*v) {
		fill_rrect(&u->fb, b, t->radius_sm, t->accent);
		float s = (float)box;
		draw_line(&u->fb, b.x0 + s * 0.22f, b.y0 + s * 0.52f, b.x0 + s * 0.42f, b.y0 + s * 0.72f, fmax2(1.5f, u->sc * 1.6f), rgb(255, 255, 255));
		draw_line(&u->fb, b.x0 + s * 0.42f, b.y0 + s * 0.72f, b.x0 + s * 0.78f, b.y0 + s * 0.3f, fmax2(1.5f, u->sc * 1.6f), rgb(255, 255, 255));
	} else {
		fill_rrect(&u->fb, b, t->radius_sm, t->field);
		stroke_rrect(&u->fb, b, t->radius_sm, fmax2(1.0f, u->sc), !off && ui_hover(u, r) ? t->text_dim : t->field_border);
	}
	if (label) draw_text(&u->fb, rect_make(b.x1 + S(u, 6), r.y0, r.x1, r.y1), label, FONT_BODY, off ? t->text_faint : t->text, ALIGN_LEFT);
	return click;
}

static void format_num(char *out, size_t cap, float v, int decimals) {
	if (decimals <= 0) snprintf(out, cap, "%d", (int)lroundf(v));
	else snprintf(out, cap, "%.*f", decimals, v);
}

/* Shared text editing for the focused field: returns true on commit. */
static void edit_keys(Ui *u, bool numeric) {
	size_t len = strlen(u->edit);
	for (int i = 0; i < u->nchars; i++) {
		wchar_t c = u->chars[i];
		if (c == 8) { /* backspace */
			if (u->edit_fresh) { u->edit[0] = 0; len = 0; u->edit_fresh = false; }
			else if (len) {
				while (len > 0 && ((unsigned char)u->edit[len - 1] & 0xC0) == 0x80) len--;
				if (len > 0) len--;
				u->edit[len] = 0;
			}
			continue;
		}
		if (c < 32) continue;
		if (numeric && !((c >= '0' && c <= '9') || c == '.' || c == '-' || c == ',' ||
			((c == '+' || c == '*' || c == '/' || c == '(' || c == ')' || c == ' ')))) continue;
		if (u->edit_fresh) { u->edit[0] = 0; len = 0; u->edit_fresh = false; }
		if (c == ',') c = '.';
		if (c < 128 && len + 1 < sizeof u->edit) { u->edit[len++] = (char)c; u->edit[len] = 0; }
		else if (c >= 128 && len + 4 < sizeof u->edit) {
			char mb[8];
			int n = WideCharToMultiByte(CP_UTF8, 0, &c, 1, mb, 8, NULL, NULL);
			memcpy(u->edit + len, mb, n);
			len += n;
			u->edit[len] = 0;
		}
	}
	u->nchars = 0;
	if (ui_key(u, VK_RETURN) || ui_key(u, VK_TAB)) u->edit_commit = true;
	if (ui_key(u, VK_ESCAPE)) u->edit_cancel = true;
}

static void draw_field_ex(Ui *u, Rect r, const char *text, bool focused, bool fresh, const char *suffix, bool off, float fill_frac) {
	Tokens *t = &u->t;
	fill_rrect(&u->fb, r, t->radius_sm, t->field);
	if (!focused && fill_frac >= 0.0f) {
		int fw = (int)lroundf(fclamp(fill_frac, 0.0f, 1.0f) * (float)imax(0, rect_w(r) - 2));
		if (fw > 0) {
			Rect fr = rect_make(r.x0 + 1, r.y0 + 1, r.x0 + 1 + fw, r.y1 - 1);
			fill_rrect(&u->fb, fr, t->radius_sm, with_alpha(t->accent, off ? 40 : 80));
			int bh = imax(2, S(u, 2));
			fill_rect(&u->fb, rect_make(fr.x0, fr.y1 - bh, fr.x1, fr.y1), with_alpha(t->accent, off ? 90 : 210));
		}
	}
	stroke_rrect(&u->fb, r, t->radius_sm, fmax2(1.0f, u->sc), focused ? t->accent : t->field_border);
	int sw = suffix ? text_width(FONT_SMALL, suffix) + S(u, 6) : 0;
	Rect tr = rect_make(r.x0 + S(u, 6), r.y0, r.x1 - S(u, 6) - sw, r.y1);
	if (focused && fresh) {
		int w = text_width(FONT_BODY, text);
		fill_rect(&u->fb, rect_make(tr.x1 - w - 1, r.y0 + S(u, 4), tr.x1 + 1, r.y1 - S(u, 4)), with_alpha(t->accent, 140));
	}
	draw_text(&u->fb, tr, text, FONT_BODY, off ? t->text_faint : t->text, suffix ? ALIGN_RIGHT : ALIGN_LEFT);
	if (focused && !fresh) {
		int w = text_width(FONT_BODY, text);
		int cx = suffix ? tr.x1 : tr.x0 + w;
		fill_rect(&u->fb, rect_make(cx, r.y0 + S(u, 5), cx + imax(1, S(u, 1)), r.y1 - S(u, 5)), t->text);
	}
	if (suffix) draw_text(&u->fb, rect_make(r.x1 - S(u, 6) - sw, r.y0, r.x1 - S(u, 4), r.y1), suffix, FONT_SMALL, t->text_faint, ALIGN_CENTER);
}

static void draw_field(Ui *u, Rect r, const char *text, bool focused, bool fresh, const char *suffix, bool off) {
	draw_field_ex(u, r, text, focused, fresh, suffix, off, -1.0f);
}

static double eval_expr_add(const char **p);
static double eval_expr_atom(const char **p) {
	while (**p == ' ') (*p)++;
	if (**p == '(') {
		(*p)++;
		double v = eval_expr_add(p);
		if (**p == ')') (*p)++;
		return v;
	}
	char *end = NULL;
	double v = strtod(*p, &end);
	if (end && end != *p) *p = end;
	return v;
}
static double eval_expr_mul(const char **p) {
	double v = eval_expr_atom(p);
	for (;;) {
		while (**p == ' ') (*p)++;
		char op = **p;
		if (op != '*' && op != '/') break;
		(*p)++;
		double r = eval_expr_atom(p);
		v = op == '*' ? v * r : (fabs(r) > 1e-9 ? v / r : v);
	}
	return v;
}
static double eval_expr_add(const char **p) {
	double v = eval_expr_mul(p);
	for (;;) {
		while (**p == ' ') (*p)++;
		char op = **p;
		if (op != '+' && op != '-') break;
		(*p)++;
		double r = eval_expr_mul(p);
		v = op == '+' ? v + r : v - r;
	}
	return v;
}

int ui_number(Ui *u, uint32_t id, Rect r, float *v, float lo, float hi, float per_px, const char *suffix, int decimals) {
	int result = 0;
	bool hov = ui_hover(u, r);
	if (hov) u->cursor = IDC_SIZEWE;
	if (press_in(u, r)) {
		if (u->focus && u->focus != id) u->edit_commit = true; /* another field loses focus */
		u->active = id;
		u->drag_v0 = *v;
		u->dragged = false;
		u->press_x = u->mx;
	}
	/* a bar only where the range is a share of a whole: over zoom (1..6400) or a transform's W/H
	 * (-10000..10000) one pixel of drag would jump by hundreds */
	bool is_pct = suffix && strcmp(suffix, "%") == 0 && lo >= 0.0f && hi <= 100.0f && hi > lo;
	if (u->active == id && u->down) {
		int dx = u->mx - u->press_x;
		if (abs(dx) > S(u, 3)) u->dragged = true;
		if (u->dragged) {
			float nv;
			if (is_pct && !(u->mods & KMOD_ALT)) {
				float f = fclamp((float)(u->mx - r.x0) / (float)imax(1, rect_w(r)), 0.0f, 1.0f);
				nv = lo + f * (hi - lo);
				if (decimals <= 0) nv = roundf(nv);
			} else {
				float mul = (u->mods & KMOD_SHIFT) ? 10.0f : (((u->mods & KMOD_ALT)) ? 0.1f : 1.0f);
				float step = per_px * mul;
				nv = fclamp(u->drag_v0 + dx * step, lo, hi);
				if (decimals <= 0 && mul >= 1.0f) nv = roundf(nv);
			}
			if (nv != *v) { *v = nv; result = 1; }
		}
	}
	if (u->active == id && u->released) {
		if (u->dragged) result = 2;
		else if (hov) { /* a click focuses the field for typing */
			u->focus = id;
			format_num(u->edit, sizeof u->edit, *v, decimals);
			u->edit_fresh = true;
			u->edit_commit = u->edit_cancel = false;
		}
	}
	if (hov && u->wheel != 0 && u->focus != id) {
		float step = decimals > 0 ? powf(10.0f, (float)-decimals) : 1.0f;
		if (u->mods & KMOD_SHIFT) step *= 10;
		*v = fclamp(*v + (u->wheel > 0 ? step : -step), lo, hi);
		u->wheel = 0;
		result = 2;
	}
	bool focused = u->focus == id;
	if (focused) {
		edit_keys(u, true);
		if (u->pressed && !hov && !u->press_consumed) u->edit_commit = true;
		if (u->edit_cancel) { u->focus = 0; u->edit_cancel = false; }
		else if (u->edit_commit) {
			if (u->edit[0]) {
				const char *ep = u->edit;
				double val = true ? eval_expr_add(&ep) : atof(u->edit);
				float nv = fclamp((float)val, lo, hi);
				if (decimals <= 0) nv = roundf(nv);
				*v = nv;
				result = 2;
			}
			u->focus = 0;
			u->edit_commit = false;
		}
	}
	char txt[64];
	if (u->focus == id) snprintf(txt, sizeof txt, "%s", u->edit);
	else format_num(txt, sizeof txt, *v, decimals);
	float frac = is_pct ? fclamp((*v - lo) / (hi - lo), 0.0f, 1.0f) : -1.0f;
	draw_field_ex(u, r, txt, u->focus == id, u->edit_fresh, suffix, u->disabled != 0, frac);
	return result;
}

/* PhotoCraft's Pro slider (widgets::slider_with): a 3 px track, filled up to a round knob of
 * radius 6. A press jumps the knob to the pointer and drags it; a double click puts `reset` back
 * (Photoshop). Returns 1 while a drag changes the value, 2 when an edit ends. */
int ui_slider(Ui *u, uint32_t id, Rect r, float *v, float lo, float hi, float reset, int decimals) {
	int result = 0;
	bool hov = ui_hover(u, r);
	float tx0 = (float)r.x0 + S(u, 7), tx1 = (float)r.x1 - S(u, 7);
	if (hov && u->dbl && !u->press_consumed) {
		if (*v != reset) { *v = reset; result = 2; }
		u->press_consumed = true;
		u->active = 0;
	} else if (press_in(u, r)) {
		u->active = id;
		u->press_consumed = true;
	}
	if (u->active == id && u->down) {
		float f = fclamp(((float)u->mx - tx0) / fmax2(1.0f, tx1 - tx0), 0, 1);
		float nv = lo + f * (hi - lo);
		float q = powf(10.0f, (float)(decimals > 0 ? decimals : 0));
		nv = fclamp(roundf(nv * q) / q, lo, hi);
		if (nv != *v) { *v = nv; result = 1; }
	}
	if (u->active == id && u->released) result = 2;
	float cy = (r.y0 + r.y1) * 0.5f;
	float kx = tx0 + fclamp((*v - lo) / (hi - lo), 0, 1) * (tx1 - tx0);
	int th = imax(3, S(u, 4));
	Rect track = rect_make((int)tx0, (int)(cy - th * 0.5f), (int)tx1, (int)(cy - th * 0.5f) + th);
	bool off = u->disabled != 0;
	fill_rrect(&u->fb, track, 2.0f * u->sc, u->t.field);
	stroke_rrect(&u->fb, track, 2.0f * u->sc, 1.0f, u->t.separator);
	if ((int)kx > track.x0 + 1)
		fill_rrect(&u->fb, rect_make(track.x0, track.y0, (int)kx, track.y1), 2.0f * u->sc, off ? u->t.field_border : u->t.accent);
	float kr = 6.0f * u->sc;
	fill_circle(&u->fb, kx, cy + u->sc, kr + 0.5f * u->sc, rgba(0, 0, 0, 90));
	fill_circle(&u->fb, kx, cy, kr, off ? u->t.text_faint : rgb(236, 236, 236));
	return result;
}

bool ui_text_field(Ui *u, uint32_t id, Rect r, char *buf, int cap, bool *committed) {
	if (committed) *committed = false;
	bool done = false;
	bool hov = ui_hover(u, r);
	if (hov) u->cursor = IDC_IBEAM;
	if (u->focus != id) {
		/* callers focus a text field by setting u->focus and u->edit themselves */
		draw_field(u, r, buf, false, false, NULL, u->disabled != 0);
		return false;
	}
	edit_keys(u, false);
	if (u->pressed && !hov && !u->press_consumed) u->edit_commit = true;
	if (u->edit_cancel) { u->focus = 0; u->edit_cancel = false; }
	else if (u->edit_commit) {
		snprintf(buf, cap, "%s", u->edit);
		u->focus = 0;
		u->edit_commit = false;
		done = true;
	}
	draw_field(u, r, u->focus == id ? u->edit : buf, u->focus == id, u->edit_fresh, NULL, u->disabled != 0);
	if (committed) *committed = done;
	return done;
}

bool ui_dropdown(Ui *u, uint32_t id, Rect r, const char **items, int n, int *sel, const bool *sep) {
	Tokens *t = &u->t;
	bool hov = ui_hover(u, r);
	if (ui_clicked(u, id, r)) {
		ui_open_popup(u, POPUP_DROPDOWN, id, r);
		for (int i = 0; i < n; i++) ui_popup_item(u, items[i], NULL, true, sep ? sep[i] : false, i == *sel);
		u->popup.hovered = *sel;
		popup_ensure_visible(u, &u->popup, *sel);
	}
	fill_rrect(&u->fb, r, t->radius_sm, hov ? t->hover : t->field);
	stroke_rrect(&u->fb, r, t->radius_sm, fmax2(1.0f, u->sc), t->field_border);
	draw_text(&u->fb, rect_make(r.x0 + S(u, 8), r.y0, r.x1 - S(u, 22), r.y1), (*sel >= 0 && *sel < n) ? items[*sel] : "", FONT_BODY,
		u->disabled ? t->text_faint : t->text, ALIGN_LEFT);
	ui_icon(u, "chevron-down", r.x1 - S(u, 12), (r.y0 + r.y1) / 2, S(u, 14), t->text_dim);
	int pick;
	if (ui_popup_result(u, id, &pick) && pick != *sel) { *sel = pick; return true; }
	return false;
}

void ui_tab(Ui *u, Rect r, const char *label, bool selected) {
	Tokens *t = &u->t;
	/* Selected tab matches the panel card fill so it connects seamlessly into the body below. */
	if (selected) fill_rect(&u->fb, r, t->card);
	if (u->disabled) { draw_text(&u->fb, r, label, FONT_BODY, t->text_faint, ALIGN_CENTER); return; }
	draw_text(&u->fb, r, label, selected ? FONT_MEDIUM : FONT_BODY, selected ? t->text : t->text_faint, ALIGN_CENTER);
}

/* ---- tooltips: the delayed label the reference editor shows on hover ---- */

void ui_tip(Ui *u, bool hovered, uint32_t id, Rect anchor, const char *text) {
	if (!hovered || !id || !text || !text[0]) return;
	u->tip_live = 1;
	if (u->tip_cand != id) {
		u->tip_cand = id;
		u->tip_since = now_ms();
		snprintf(u->tip_text, sizeof u->tip_text, "%s", text);
	}
	u->tip_anchor = anchor;
}

bool ui_draw_tip(Ui *u) {
	uint32_t was = u->tip_shown;
	if (!u->tip_live) { u->tip_cand = 0; u->tip_shown = 0; return was != 0; }
	if (!u->tip_shown && u->tip_cand && now_ms() - u->tip_since >= UI_TIP_DELAY_MS) u->tip_shown = u->tip_cand;
	if (!u->tip_shown) return false;
	int tw = text_width(FONT_BODY, u->tip_text) + S(u, 16), th = S(u, 22);
	int x = u->tip_anchor.x0, y = u->tip_anchor.y1 + S(u, 6);
	if (x + tw > u->fb.w - S(u, 4)) x = u->fb.w - S(u, 4) - tw;
	if (x < S(u, 4)) x = S(u, 4);
	if (y + th > u->fb.h - S(u, 4)) y = u->tip_anchor.y0 - S(u, 6) - th;
	if (y < S(u, 4)) y = S(u, 4);
	Rect r = rect_xywh(x, y, tw, th);
	fill_rrect(&u->fb, rect_make(r.x0 + 1, r.y0 + 2, r.x1 + 2, r.y1 + 3), u->t.radius_sm, rgba(0, 0, 0, 90));
	fill_rrect(&u->fb, r, u->t.radius_sm, u->t.tab_strip);
	stroke_rrect(&u->fb, r, u->t.radius_sm, fmax2(1.0f, u->sc), u->t.field_border);
	draw_text(&u->fb, r, u->tip_text, FONT_BODY, u->t.text, ALIGN_CENTER);
	return was != u->tip_shown;
}

void ui_separator_v(Ui *u, int x, int y0, int y1) {
	fill_rect(&u->fb, rect_make(x, y0, x + imax(1, S(u, 1)), y1), u->t.separator);
}

/* ---- popups ---- */

void ui_open_popup(Ui *u, int kind, uint32_t owner, Rect anchor) {
	Popup *p = &u->popup;
	memset(p, 0, sizeof *p);
	p->kind = kind;
	p->owner = owner;
	p->anchor = anchor;
	p->hovered = -1;
	p->item_h = S(u, kind == POPUP_MENU ? 26 : 24);
}

void ui_popup_item(Ui *u, const char *label, const char *shortcut, bool enabled, bool sep_before, bool checked) {
	Popup *p = &u->popup;
	if (p->n >= POPUP_MAX) return;
	p->label[p->n] = label;
	p->shortcut[p->n] = shortcut;
	p->enabled[p->n] = enabled;
	p->sep_before[p->n] = sep_before;
	p->checked[p->n] = checked;
	p->n++;
	p->item_h = S(u, p->kind == POPUP_MENU ? 26 : (p->n > 15 ? 21 : 24));
	int tw = text_width(FONT_BODY, label) + S(u, 44);
	if (shortcut && shortcut[0]) tw += text_width(FONT_BODY, shortcut) + S(u, 36);
	if (tw > p->max_tw) p->max_tw = tw;
	if (sep_before) p->nsep++;
	int sh = popup_sep_h(u, p);
	int w = imax(rect_w(p->anchor), p->max_tw), h = S(u, 8) + p->n * p->item_h + p->nsep * sh;
	if (p->kind == POPUP_MENU) w = imax(w, S(u, 220));
	p->content_h = h;
	int gap = p->kind == POPUP_DROPDOWN ? S(u, 2) : 0;
	int below = u->fb.h - (p->anchor.y1 + gap) - S(u, 6);
	int above = (p->anchor.y0 - gap) - S(u, 6);
	int vis_h = h, y = p->anchor.y1 + gap;
	if (h <= below) {
		y = p->anchor.y1 + gap;
	} else if (h <= above) {
		y = p->anchor.y0 - gap - h;
	} else if (below >= above || below >= S(u, 180)) {
		vis_h = imin(h, imax(S(u, 120), below));
		y = p->anchor.y1 + gap;
	} else {
		vis_h = imin(h, imax(S(u, 120), above));
		y = imax(S(u, 4), p->anchor.y0 - gap - vis_h);
	}
	if (p->content_h > vis_h) w += S(u, 10);
	int x = p->anchor.x0;
	if (x + w > u->fb.w - S(u, 4)) x = imax(S(u, 4), u->fb.w - S(u, 4) - w);
	p->r = rect_xywh(x, y, w, vis_h);
}

bool ui_popup_result(Ui *u, uint32_t owner, int *index) {
	if (u->popup_done && u->popup_done_owner == owner) {
		*index = u->popup_result;
		u->popup_done = false;
		return true;
	}
	return false;
}

void ui_draw_popup(Ui *u) {
	Popup *p = &u->popup;
	if (p->kind == POPUP_NONE) return;
	Tokens *t = &u->t;
	fb_reset_clip(&u->fb);
	Rect sh_r = rect_make(p->r.x0 + S(u, 2), p->r.y0 + S(u, 3), p->r.x1 + S(u, 2), p->r.y1 + S(u, 4));
	fill_rrect(&u->fb, sh_r, t->radius, rgba(0, 0, 0, 90));
	fill_rrect(&u->fb, p->r, t->radius, t->card);
	stroke_rrect(&u->fb, p->r, t->radius, fmax2(1.0f, u->sc), t->field_border);
	int vis = rect_h(p->r), max_sc = imax(0, p->content_h - vis), sb_w = max_sc > 0 ? S(u, 10) : 0;
	int sh = popup_sep_h(u, p), y = p->r.y0 + S(u, 4) - p->scroll;
	fb_set_clip(&u->fb, rect_make(p->r.x0 + 1, p->r.y0 + S(u, 2), p->r.x1 - 1, p->r.y1 - S(u, 2)));
	for (int i = 0; i < p->n; i++) {
		if (p->sep_before[i]) {
			int sy = y + sh / 2;
			fill_rect(&u->fb, rect_make(p->r.x0 + S(u, 8), sy, p->r.x1 - S(u, 8) - sb_w, sy + imax(1, S(u, 1))), t->field_border);
			y += sh;
		}
		Rect ir = rect_make(p->r.x0 + S(u, 4), y, p->r.x1 - S(u, 4) - sb_w, y + p->item_h);
		if (ir.y1 >= p->r.y0 && ir.y0 <= p->r.y1) {
			if (i == p->hovered && p->enabled[i]) fill_rrect(&u->fb, ir, t->radius_sm, t->accent);
			Color tc = !p->enabled[i] ? t->text_faint : (i == p->hovered ? rgb(255, 255, 255) : t->text);
			if (p->checked[i]) ui_icon(u, "check", ir.x0 + S(u, 12), (ir.y0 + ir.y1) / 2, S(u, 14), tc);
			draw_text(&u->fb, rect_make(ir.x0 + S(u, 26), ir.y0, ir.x1 - S(u, 8), ir.y1), p->label[i], FONT_BODY, tc, ALIGN_LEFT);
			if (p->shortcut[i] && p->shortcut[i][0])
				draw_text(&u->fb, rect_make(ir.x0, ir.y0, ir.x1 - S(u, 10), ir.y1), p->shortcut[i], FONT_BODY,
					i == p->hovered && p->enabled[i] ? rgb(235, 235, 235) : t->text_faint, ALIGN_RIGHT);
		}
		y += p->item_h;
	}
	if (max_sc > 0) {
		int tr_y0 = p->r.y0 + S(u, 4), tr_h = vis - S(u, 8);
		int th = imax(S(u, 20), vis * tr_h / imax(1, p->content_h));
		int ty = tr_y0 + (tr_h - th) * p->scroll / max_sc;
		fill_rrect(&u->fb, rect_make(p->r.x1 - S(u, 7), ty, p->r.x1 - S(u, 3), ty + th), S(u, 2), t->text_faint);
	}
	fb_reset_clip(&u->fb);
}
