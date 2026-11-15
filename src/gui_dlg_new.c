/* New Document (dialogs/new_doc_ui.rs): presets, size, resolution, colour mode and background on
 * the left, the recent sizes on the right, as Photoshop's dialog. */
#define PC_MEM_TAG MEM_UI
#include "gui_dialog.h"
#include <stdio.h>

typedef struct { const char *name; float w, h, dpi; int bg; } NewPreset;
static const NewPreset PRESETS[] = {
	{ "Photo, 1920 x 1080", 1920, 1080, 300, 0 },
	{ "Print, A4", 2480, 3508, 300, 0 },
	{ "Web, 1280 x 720", 1280, 720, 72, 2 },
	{ "Mobile, 1080 x 1920", 1080, 1920, 72, 2 },
	{ "Film & Video, HDV 1080", 1440, 1080, 72, 1 },
};
#define NPRESETS ((int)(sizeof PRESETS / sizeof PRESETS[0]))

static int g_preset = 0;

/* The sizes made with this dialog in this session, newest first: Photoshop's Recent column. */
#define NRECENT 4
typedef struct { float w, h, dpi; int bg; } RecentSize;
static RecentSize g_recent[NRECENT];
static int g_nrecent;

static void remember(float w, float h, float dpi, int bg) {
	int k = 0;
	for (; k < g_nrecent; k++) if (g_recent[k].w == w && g_recent[k].h == h && g_recent[k].bg == bg) break;
	if (k == g_nrecent && g_nrecent < NRECENT) g_nrecent++;
	if (k >= NRECENT) k = NRECENT - 1;
	memmove(&g_recent[1], &g_recent[0], sizeof g_recent[0] * (size_t)k);
	g_recent[0] = (RecentSize){ w, h, dpi, bg };
}

static void right_panel(App *a, Rect c, int y) {
	Ui *u = &a->ui;
	int rx = c.x1 - S(u, 150);
	fill_rect(&u->fb, rect_make(rx - S(u, 10), y, c.x1 - S(u, 18), c.y1 - S(u, 54)), u->t.field);
	draw_text(&u->fb, rect_make(rx, y + S(u, 8), c.x1 - S(u, 24), y + S(u, 28)), "Recent", FONT_MEDIUM, u->t.text_dim, ALIGN_LEFT);
	if (g_nrecent == 0)
		draw_text(&u->fb, rect_make(rx, y + S(u, 32), c.x1 - S(u, 24), y + S(u, 52)), "None yet", FONT_SMALL, u->t.text_faint, ALIGN_LEFT);
	for (int i = 0; i < g_nrecent; i++) {
		Rect row = rect_make(rx - S(u, 6), y + S(u, 32) + i * S(u, 22), c.x1 - S(u, 22), y + S(u, 52) + i * S(u, 22));
		char t[48];
		snprintf(t, sizeof t, "%d \xC3\x97 %d px", (int)g_recent[i].w, (int)g_recent[i].h);
		if (ui_hover(u, row)) fill_rrect(&u->fb, row, u->t.radius_sm, u->t.hover);
		draw_text(&u->fb, rect_make(row.x0 + S(u, 6), row.y0, row.x1, row.y1), t, FONT_SMALL, u->t.text, ALIGN_LEFT);
		if (ui_clicked(u, uid("nd.recent", i), row)) {
			a->new_w = g_recent[i].w;
			a->new_h = g_recent[i].h;
			a->new_dpi = g_recent[i].dpi;
			a->new_bg = g_recent[i].bg;
		}
	}
}

void gui_dlg_new(App *a) {
	Ui *u = &a->ui;
	int w = S(u, 460), h = S(u, 300), y = 0;
	Rect c = gui_dialog_begin(a, "New Document", w, h, &y);
	ui_disabled_push(u, a->dlg_readonly);
	Rect preset = gui_dialog_field(a, c, &y, "Preset:", S(u, 170));
	static const char *names[NPRESETS];
	for (int i = 0; i < NPRESETS; i++) names[i] = PRESETS[i].name;
	int sel = g_preset;
	if (ui_dropdown(u, uid("nd.preset", 0), preset, names, NPRESETS, &sel, NULL) && sel != g_preset) {
		g_preset = sel;
		a->new_w = PRESETS[sel].w;
		a->new_h = PRESETS[sel].h;
		a->new_bg = PRESETS[sel].bg;
	}
	Rect wr = gui_dialog_field(a, c, &y, "Width:", S(u, 120));
	ui_number(u, uid("nd.w", 0), wr, &a->new_w, 1, 30000, 1, "px", 0);
	Rect hr = gui_dialog_field(a, c, &y, "Height:", S(u, 120));
	ui_number(u, uid("nd.h", 0), hr, &a->new_h, 1, 30000, 1, "px", 0);
	Rect rr = gui_dialog_field(a, c, &y, "Resolution:", S(u, 120));
	float dpi = a->new_dpi;
	ui_number(u, uid("nd.dpi", 0), rr, &dpi, 1, 10000, 0.5f, "ppi", 0);
	a->new_dpi = dpi;
	Rect mr = gui_dialog_field(a, c, &y, "Color Mode:", S(u, 150));
	static const char *modes[] = { "RGB Color", "Grayscale", "CMYK Color", "Lab Color" };
	int mode = 0; /* new documents are RGB: the other modes are shown, not made yet */
	ui_disabled_push(u, true);
	ui_dropdown(u, uid("nd.mode", 0), mr, modes, 4, &mode, NULL);
	ui_disabled_pop(u);
	a->new_mode = 0;
	Rect br = gui_dialog_field(a, c, &y, "Background:", S(u, 170));
	static const char *bgs[] = { "White", "Black", "Transparent", "Background Color" };
	ui_dropdown(u, uid("nd.bg", 0), br, bgs, 4, &a->new_bg, NULL);
	right_panel(a, c, c.y0 + S(u, 52));
	ui_disabled_pop(u);
	int res = gui_dialog_buttons(a, c, uid("nd.btn", 0));
	if (res > 0) {
		char name[64];
		static int counter = 1;
		snprintf(name, sizeof name, "Untitled-%d", counter++);
		remember(a->new_w, a->new_h, a->new_dpi, a->new_bg);
		session_new_document(&a->s, (int)a->new_w, (int)a->new_h, a->new_bg, name);
		if (a->s.doc) a->s.doc->dpi = a->new_dpi > 0 ? a->new_dpi : 72.0f; /* the Resolution field was read but never used */
		a->dialog = DLG_NONE;
		app_after_document(a);
	} else if (res < 0) {
		a->dialog = DLG_NONE;
	}
}
