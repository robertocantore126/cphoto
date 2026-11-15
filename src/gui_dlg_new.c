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

static void right_panel(App *a, Rect c, int y) {
	Ui *u = &a->ui;
	int rx = c.x1 - S(u, 150);
	fill_rect(&u->fb, rect_make(rx - S(u, 10), y, c.x1 - S(u, 18), c.y1 - S(u, 54)), u->t.field);
	draw_text(&u->fb, rect_make(rx, y + S(u, 8), c.x1 - S(u, 24), y + S(u, 28)), "Recent", FONT_MEDIUM, u->t.text_dim, ALIGN_LEFT);
	for (int i = 0; i < 4; i++) {
		draw_text(&u->fb, rect_make(rx, y + S(u, 32) + i * S(u, 20), c.x1 - S(u, 24), y + S(u, 52) + i * S(u, 20)),
			i == 0 ? "Untitled-1" : "", FONT_SMALL, u->t.text_faint, ALIGN_LEFT);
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
	int mode = a->new_mode;
	ui_dropdown(u, uid("nd.mode", 0), mr, modes, 4, &mode, NULL);
	a->new_mode = mode;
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
		session_new_document(&a->s, (int)a->new_w, (int)a->new_h, a->new_bg, name);
		a->dialog = DLG_NONE;
		app_after_document(a);
	} else if (res < 0) {
		a->dialog = DLG_NONE;
	}
}
