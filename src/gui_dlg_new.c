/* New Project dialog modelled on Photopea: category tabs + visual aspect-ratio preset tiles on
 * the left, dimension/DPI/background form + Create/Cancel buttons on the right. */
#include "gui_dialog.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

typedef struct { const char *name; int w, h, dpi; } Preset;

enum {
	CAT_SOCIAL = 0, CAT_PRINT, CAT_PHOTO, CAT_SCREEN, CAT_MOBILE, CAT_RECENT,
	CAT_COUNT, TILES_PER_CAT = 6,
};

static const char *const CAT_NAMES[CAT_COUNT] = {
	"Social", "Print", "Photo", "Screen", "Mobile", "Recent"
};

static const Preset GALLERY[CAT_RECENT][TILES_PER_CAT] = {
	[CAT_SOCIAL] = {
		{ "FB Page Cover",   1640,  624,  72 },
		{ "FB Event Image",  1920, 1080,  72 },
		{ "Instagram",       1080, 1080,  72 },
		{ "Insta Story",     1080, 1920,  72 },
		{ "YouTube Thumb",   1280,  720,  72 },
		{ "Twitter Header",  1500,  500,  72 },
	},
	[CAT_PRINT] = {
		{ "A4",              2480, 3508, 300 },
		{ "A5",              1748, 2480, 300 },
		{ "A3",              3508, 4961, 300 },
		{ "Letter",          2550, 3300, 300 },
		{ "Business Card",   1050,  600, 300 },
		{ "Poster 18x24",    5400, 7200, 300 },
	},
	[CAT_PHOTO] = {
		{ "Wallet 2x3",       600,  900, 300 },
		{ "Portrait 4x5",    1200, 1500, 300 },
		{ "Photo 4x6",       1200, 1800, 300 },
		{ "Photo 5x7",       1500, 2100, 300 },
		{ "Photo 8x10",      2400, 3000, 300 },
		{ "Square 1:1",      2000, 2000, 300 },
	},
	[CAT_SCREEN] = {
		{ "Full HD",         1920, 1080,  72 },
		{ "4K UHD",          3840, 2160,  72 },
		{ "HD 720p",         1280,  720,  72 },
		{ "MacBook 14",      3024, 1964, 144 },
		{ "Web Large",       1440,  900,  72 },
		{ "Web 1024",        1024,  768,  72 },
	},
	[CAT_MOBILE] = {
		{ "iPhone 15 Pro",   1179, 2556, 326 },
		{ "iPhone SE",        750, 1334, 326 },
		{ "iPad Pro 12.9",   2048, 2732, 264 },
		{ "Android",         1080, 2400, 300 },
		{ "Tablet Wide",     2560, 1600, 264 },
		{ "Watch 45mm",       396,  484, 326 },
	},
};

typedef struct { int w, h, dpi; } RecentEntry;
static RecentEntry g_recent[TILES_PER_CAT];
static int g_nrecent;
static int g_cat = CAT_SOCIAL;
static char g_name[64] = "New Project";
static int g_last_tile = -1;
static double g_last_tile_ms = -1000.0;

static void remember_recent(int w, int h, int dpi) {
	int at = g_nrecent < TILES_PER_CAT ? g_nrecent : TILES_PER_CAT - 1;
	for (int i = 0; i < g_nrecent; i++)
		if (g_recent[i].w == w && g_recent[i].h == h) { at = i; break; }
	if (at == g_nrecent && g_nrecent < TILES_PER_CAT) g_nrecent++;
	for (int i = at; i > 0; i--) g_recent[i] = g_recent[i - 1];
	g_recent[0] = (RecentEntry){ w, h, dpi };
}

static void create_doc_now(App *a) {
	int w = (int)fmaxf(1.0f, fminf(30000.0f, a->new_w));
	int h = (int)fmaxf(1.0f, fminf(30000.0f, a->new_h));
	int dpi = (int)(a->new_dpi > 0.0f ? a->new_dpi : 72.0f);
	remember_recent(w, h, dpi);
	const char *doc_name = g_name[0] ? g_name : "New Project";
	session_new_document(&a->s, w, h, a->new_bg, doc_name);
	if (a->s.doc) a->s.doc->dpi = (float)dpi;
	app_after_document(a);
	a->discard_action = 0;
	a->dialog = DLG_NONE;
}

static Rect fit_aspect_box(Rect area, int pw, int ph) {
	int aw = rect_w(area), ah = rect_h(area);
	float sx = (float)aw / (float)(pw > 0 ? pw : 1);
	float sy = (float)ah / (float)(ph > 0 ? ph : 1);
	float scale = sx < sy ? sx : sy;
	int bw = imax(6, (int)lroundf((float)pw * scale));
	int bh = imax(6, (int)lroundf((float)ph * scale));
	int x0 = area.x0 + (aw - bw) / 2;
	int y0 = area.y0 + (ah - bh) / 2;
	return rect_xywh(x0, y0, bw, bh);
}

static void draw_preset_tile(App *a, Rect card, const Preset *p, int idx, bool *do_create) {
	Ui *u = &a->ui;
	Tokens *t = &u->t;
	bool sel = ((int)a->new_w == p->w && (int)a->new_h == p->h);
	bool hov = ui_hover(u, card);
	uint32_t id = uid("new.tile", idx);
	fill_rrect(&u->fb, card, t->radius_sm, sel ? t->row_selected : (hov ? t->hover : t->field));
	stroke_rrect(&u->fb, card, t->radius_sm, 1.0f, sel ? t->accent : t->card_border);

	int inset = S(u, 10.0f);
	int txt_h = S(u, 36.0f);
	Rect prev_area = rect_make(card.x0 + inset, card.y0 + inset, card.x1 - inset, card.y1 - txt_h);
	Rect paper = fit_aspect_box(prev_area, p->w, p->h);
	fill_rrect(&u->fb, paper, 2.0f, rgb(226, 226, 232));
	stroke_rrect(&u->fb, paper, 2.0f, 1.0f, sel ? t->accent : t->text_faint);

	Rect name_r = rect_make(card.x0 + S(u, 4.0f), card.y1 - txt_h + S(u, 2.0f),
		card.x1 - S(u, 4.0f), card.y1 - S(u, 18.0f));
	draw_text(&u->fb, name_r, p->name, FONT_MEDIUM, t->text, ALIGN_CENTER);

	char dims[40];
	snprintf(dims, sizeof dims, "%d x %d px", p->w, p->h);
	Rect dim_r = rect_make(card.x0 + S(u, 4.0f), card.y1 - S(u, 19.0f),
		card.x1 - S(u, 4.0f), card.y1 - S(u, 4.0f));
	draw_text(&u->fb, dim_r, dims, FONT_SMALL, t->text_dim, ALIGN_CENTER);

	if (ui_clicked(u, id, card)) {
		double tnow = now_ms();
		bool dbl = (g_last_tile == idx && (tnow - g_last_tile_ms) < 450.0);
		g_last_tile = idx;
		g_last_tile_ms = tnow;
		a->new_w = (float)p->w;
		a->new_h = (float)p->h;
		a->new_dpi = (float)p->dpi;
		if (dbl && !a->dlg_readonly) *do_create = true;
	}
}

static void draw_left_gallery(App *a, Rect left, bool *do_create) {
	Ui *u = &a->ui;
	Tokens *t = &u->t;
	int tab_h = S(u, 26.0f);
	Rect strip = rect_make(left.x0, left.y0, left.x1, left.y0 + tab_h);
	fill_rrect(&u->fb, strip, t->radius_sm, t->tab_strip);

	int tw = rect_w(strip) / CAT_COUNT;
	for (int c = 0; c < CAT_COUNT; c++) {
		int x0 = strip.x0 + c * tw;
		int x1 = (c == CAT_COUNT - 1) ? strip.x1 : x0 + tw;
		Rect tr = rect_make(x0, strip.y0, x1, strip.y1);
		bool active = (g_cat == c), thov = ui_hover(u, tr);
		if (active) {
			fill_rrect(&u->fb, tr, t->radius_sm, t->row_selected);
			fill_rect(&u->fb, rect_make(tr.x0 + S(u, 4.0f), tr.y1 - S(u, 2.0f),
				tr.x1 - S(u, 4.0f), tr.y1), t->accent);
		} else if (thov) {
			fill_rrect(&u->fb, tr, t->radius_sm, t->hover);
		}
		draw_text(&u->fb, tr, CAT_NAMES[c], active ? FONT_MEDIUM : FONT_BODY,
			active ? t->text : t->text_dim, ALIGN_CENTER);
		if (ui_clicked(u, uid("new.cat", c), tr)) g_cat = c;
	}

	Rect grid = rect_make(left.x0, strip.y1 + S(u, 10.0f), left.x1, left.y1);
	if (g_cat == CAT_RECENT && g_nrecent == 0) {
		fill_rrect(&u->fb, grid, t->radius_sm, t->field);
		draw_text(&u->fb, grid, "No recent projects yet", FONT_BODY, t->text_faint, ALIGN_CENTER);
		return;
	}

	int cols = 3, rows = 2, gap = S(u, 8.0f);
	int cw = (rect_w(grid) - gap * (cols - 1)) / cols;
	int ch = (rect_h(grid) - gap * (rows - 1)) / rows;
	int count = (g_cat == CAT_RECENT) ? g_nrecent : TILES_PER_CAT;
	for (int i = 0; i < count; i++) {
		int col = i % cols, row = i / cols;
		Rect card = rect_xywh(grid.x0 + col * (cw + gap), grid.y0 + row * (ch + gap), cw, ch);
		Preset p;
		if (g_cat == CAT_RECENT) {
			static char rlbl[TILES_PER_CAT][24];
			snprintf(rlbl[i], sizeof rlbl[i], "Recent %d", i + 1);
			p = (Preset){ rlbl[i], g_recent[i].w, g_recent[i].h, g_recent[i].dpi };
		} else {
			p = GALLERY[g_cat][i];
		}
		draw_preset_tile(a, card, &p, g_cat * TILES_PER_CAT + i, do_create);
	}
}

static void draw_right_form(App *a, Rect right, int *action) {
	Ui *u = &a->ui;
	Tokens *t = &u->t;
	int y = right.y0;
	int lw = S(u, 76.0f), rh = S(u, 26.0f), step = S(u, 34.0f);
	int fw = rect_w(right) - lw;
	int num_w = fw - S(u, 30.0f);

	draw_text(&u->fb, rect_xywh(right.x0, y, lw, rh), "Name:", FONT_BODY, t->text_dim, ALIGN_LEFT);
	Rect name_r = rect_xywh(right.x0 + lw, y, fw, rh);
	uint32_t name_id = uid("new.name", 0);
	if (u->focus != name_id && ui_clicked(u, name_id, name_r)) {
		u->focus = name_id;
		snprintf(u->edit, sizeof u->edit, "%s", g_name);
		u->edit_fresh = true;
	}
	bool name_commit = false;
	ui_text_field(u, name_id, name_r, g_name, sizeof g_name, &name_commit);
	y += step;

	draw_text(&u->fb, rect_xywh(right.x0, y, lw, rh), "Width:", FONT_BODY, t->text_dim, ALIGN_LEFT);
	ui_number(u, uid("new.w", 0), rect_xywh(right.x0 + lw, y, num_w, rh), &a->new_w, 1, 30000, 4, " px", 0);
	Rect swap_r = rect_xywh(right.x1 - rh, y, rh, rh);
	if (ui_icon_button(u, uid("new.swap", 0), swap_r, "arrow-left-right", false, true)) {
		float tmp = a->new_w; a->new_w = a->new_h; a->new_h = tmp;
	}
	ui_tip(u, ui_hover(u, swap_r), uid("new.swaptip", 0), swap_r, "Swap Width and Height");
	y += step;

	draw_text(&u->fb, rect_xywh(right.x0, y, lw, rh), "Height:", FONT_BODY, t->text_dim, ALIGN_LEFT);
	ui_number(u, uid("new.h", 0), rect_xywh(right.x0 + lw, y, num_w, rh), &a->new_h, 1, 30000, 4, " px", 0);
	y += step;

	draw_text(&u->fb, rect_xywh(right.x0, y, lw, rh), "DPI:", FONT_BODY, t->text_dim, ALIGN_LEFT);
	ui_number(u, uid("new.dpi", 0), rect_xywh(right.x0 + lw, y, num_w, rh), &a->new_dpi, 1, 1200, 1, " ppi", 0);
	y += step;

	static const char *bgs[] = { "White", "Black", "Transparent", "Background" };
	draw_text(&u->fb, rect_xywh(right.x0, y, lw, rh), "Background:", FONT_BODY, t->text_dim, ALIGN_LEFT);
	ui_dropdown(u, uid("new.bg", 0), rect_xywh(right.x0 + lw, y, fw, rh), bgs, 4, &a->new_bg, NULL);
	y += step + S(u, 4.0f);

	draw_text(&u->fb, rect_xywh(right.x0, y, lw, rh), "Profile:", FONT_BODY, t->text_dim, ALIGN_LEFT);
	draw_text(&u->fb, rect_xywh(right.x0 + lw, y, fw, rh), "RGB  /  8 bit  /  sRGB", FONT_BODY, t->text_dim, ALIGN_LEFT);

	int bh = S(u, 28.0f), bw = S(u, 82.0f), gap = S(u, 8.0f);
	int by = right.y1 - bh;
	Rect create_r = rect_xywh(right.x1 - bw, by, bw, bh);
	Rect cancel_r = rect_xywh(create_r.x0 - gap - bw, by, bw, bh);
	if (ui_text_button(u, uid("new.cancel", 0), cancel_r, "Cancel", false, true)) *action = -1;
	if (ui_text_button(u, uid("new.create", 0), create_r, "Create", true, !a->dlg_readonly)) *action = 1;
}

void gui_dlg_new(App *a) {
	Ui *u = &a->ui;
	int y;
	Rect c = gui_dialog_begin(a, "New Project", S(u, 650.0f), S(u, 420.0f), &y);
	int pad = S(u, 16.0f);
	int left_w = S(u, 378.0f);
	Rect left = rect_make(c.x0 + pad, y, c.x0 + pad + left_w, c.y1 - pad);
	int div_x = left.x1 + S(u, 12.0f);
	fill_rect(&u->fb, rect_make(div_x, y, div_x + 1, c.y1 - pad), u->t.separator);
	Rect right = rect_make(div_x + S(u, 12.0f), y, c.x1 - pad, c.y1 - pad);

	bool do_create = false;
	int action = 0;
	draw_left_gallery(a, left, &do_create);
	draw_right_form(a, right, &action);

	if (u->popup.kind == POPUP_NONE) {
		if (ui_key(u, VK_ESCAPE)) action = -1;
		else if (ui_key(u, VK_RETURN) && !a->dlg_readonly) action = 1;
	}
	if (do_create && !a->dlg_readonly) action = 1;

	if (action == 1) create_doc_now(a);
	else if (action == -1) { a->discard_action = 0; a->dialog = DLG_NONE; }
}
