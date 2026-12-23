/* Immediate-mode widgets in PhotoCraft's Pro look (ui-egui theme.rs tokens): icon buttons,
 * scrubbable number fields, dropdowns, checkboxes, menus and popups. */
#ifndef PC_UI_H
#define PC_UI_H

#include "gfx.h"
#include "svg.h"

typedef struct {
	Color chrome, canvas, dock, card, card_border, field, field_border, hover, pressed;
	Color text, text_dim, text_faint, icon, accent, accent_soft, separator, tab_strip, row_selected;
	float radius_sm, radius;
} Tokens;

enum { THEME_PRO_DARK, THEME_PRO_MEDIUM, THEME_PHOTOPEA, THEME_COUNT };
Tokens tokens_for(int theme);
const char *theme_label(int theme);

#define POPUP_MAX 1024 /* the font list holds every installed family; the popup scrolls */
enum { POPUP_NONE, POPUP_MENU, POPUP_DROPDOWN };

typedef struct {
	int kind;
	uint32_t owner;
	Rect anchor, r;
	int n;
	int max_tw, nsep; /* widest item and separator count so far: adding an item is O(1) */
	const char *label[POPUP_MAX];
	const char *shortcut[POPUP_MAX];
	bool enabled[POPUP_MAX];
	bool sep_before[POPUP_MAX];
	bool checked[POPUP_MAX];
	int hovered;
	int item_h;
	int content_h;
	int scroll;
	bool scroll_drag;
} Popup;

typedef struct {
	Fb fb;
	float sc;
	Tokens t;
	int mx, my;
	bool down, pressed, released, rdown, rpressed, rreleased, dbl;
	int mods;          /* KMOD_SHIFT | KMOD_CTRL | KMOD_ALT */
	float wheel;
	int keys[32], nkeys;
	wchar_t chars[64];
	int nchars;
	uint32_t hot, active, focus;
	int press_x, press_y;
	float drag_v0;
	bool dragged;
	/* text editing of the focused field */
	char edit[128];
	bool edit_fresh;   /* first keystroke replaces the text */
	bool edit_commit, edit_cancel;
	/* popup (menus, dropdowns): drawn last, takes input first */
	Popup popup;
	bool popup_done;
	uint32_t popup_done_owner;
	int popup_result;
	bool press_consumed;
	int disabled;         /* depth of ui_disabled_push: every widget is grey and inert */
	bool off_stack[8];    /* what each push asked for */
	int off_depth;
	wchar_t asset_dir[MAX_PATH];
	LPCWSTR cursor;
	/* tooltips: the label a control shows once the pointer rests on it */
	uint32_t tip_cand, tip_shown;
	Rect tip_anchor;
	char tip_text[96];
	double tip_since;
	int tip_live;      /* some control asked for a tip this frame */
} Ui;

/* A control's tooltip: hovered, the control's id (so moving between controls restarts the delay),
 * the rect the label hangs from, and its text. The label appears after UI_TIP_DELAY_MS, as the
 * reference editor's do. */
#define UI_TIP_DELAY_MS 450.0
void ui_tip(Ui *u, bool hovered, uint32_t id, Rect anchor, const char *text);
/* Draws the pending label; true when what is on screen changed, so the caller repaints the chrome. */
bool ui_draw_tip(Ui *u);

static inline int S(Ui *u, float v) { return (int)lroundf(v * u->sc); }
uint32_t uid(const char *s, int i);

void ui_begin(Ui *u);
void ui_end(Ui *u);
bool ui_hover(Ui *u, Rect r);     /* pointer over r and not over an open popup */
bool ui_clicked(Ui *u, uint32_t id, Rect r);
bool ui_key(Ui *u, int vk);       /* consumes a key pressed this frame */

void ui_icon(Ui *u, const char *name, int cx, int cy, int size, Color c);
bool ui_icon_button(Ui *u, uint32_t id, Rect r, const char *icon, bool selected, bool enabled);
bool ui_text_button(Ui *u, uint32_t id, Rect r, const char *label, bool primary, bool enabled);
bool ui_checkbox(Ui *u, uint32_t id, Rect r, const char *label, bool *v);
/* Returns 1 while the value changes (scrub/wheel), 2 when an edit is committed. */
int ui_number(Ui *u, uint32_t id, Rect r, float *v, float lo, float hi, float per_px, const char *suffix, int decimals);
/* Thin-track slider with a round knob; double click resets. Returns like ui_number. */
int ui_slider(Ui *u, uint32_t id, Rect r, float *v, float lo, float hi, float reset, int decimals);
bool ui_text_field(Ui *u, uint32_t id, Rect r, char *buf, int cap, bool *committed);
/* Dropdown showing items[*sel]; returns true when the user picked another item. */
bool ui_dropdown(Ui *u, uint32_t id, Rect r, const char **items, int n, int *sel, const bool *sep_before);
void ui_tab(Ui *u, Rect r, const char *label, bool selected);
void ui_separator_v(Ui *u, int x, int y0, int y1);

/* A disabled block: ui_hover is false, no click, drag, wheel, focus or key reaches the widgets
 * inside, and they draw text and borders in the theme's text_faint (PhotoCraft's add_enabled(false)). */
void ui_disabled_push(Ui *u, bool off);
void ui_disabled_pop(Ui *u);

void ui_open_popup(Ui *u, int kind, uint32_t owner, Rect anchor);
void ui_popup_item(Ui *u, const char *label, const char *shortcut, bool enabled, bool sep_before, bool checked);
bool ui_popup_result(Ui *u, uint32_t owner, int *index);
void ui_draw_popup(Ui *u);
bool ui_popup_open(Ui *u);
void ui_close_popup(Ui *u);

#endif
