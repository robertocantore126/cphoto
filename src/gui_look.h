/* LightCraft Edit-panel widgets (L6): chrome, 52px section bars, 30px subgroups,
 * 40px flyout rows, 45px 7-style slider rows, and interactive color wheels. */
#ifndef PC_GUI_LOOK_H
#define PC_GUI_LOOK_H

#include "app.h"
#include "adjust_look_map.h"

/* Measured LightCraft palette (docs/PLAN-EDIT-PANEL-PARITY.md §1.1) */
#define LC_BG       rgb(0x2d, 0x2d, 0x2d)
#define LC_DIV      rgb(0x1c, 0x1c, 0x1c)
#define LC_BTN      rgb(0x24, 0x24, 0x24)
#define LC_BTN_HOV  rgb(0x36, 0x36, 0x36)
#define LC_BTN_ACT  rgb(0x3a, 0x52, 0x72)
#define LC_BTN_BDR  rgb(0x4c, 0x4c, 0x4c)
#define LC_TEXT     rgb(0xe2, 0xe2, 0xe2)
#define LC_LABEL    rgb(0xbc, 0xbc, 0xbc)
#define LC_DIM      rgb(0x9a, 0x9a, 0x9a)
#define LC_OFF      rgb(0x66, 0x66, 0x66)
#define LC_TRACK    rgb(0x44, 0x44, 0x44)
#define LC_FILL     rgb(0xa4, 0xa4, 0xa4)
#define LC_KNOB     rgb(0xdc, 0xdc, 0xdc)
#define LC_FLY_BG   rgb(0x25, 0x25, 0x25)
#define LC_FLY_HOV  rgb(0x32, 0x32, 0x32)
#define LC_SEC_HOV  rgb(0x33, 0x33, 0x33)

enum {
	LC_SEC_ACT_NONE = 0,
	LC_SEC_ACT_TOGGLE,
	LC_SEC_ACT_SOLO,
	LC_SEC_ACT_EYE,
	LC_SEC_ACT_SOLO_MODE,
	LC_SEC_ACT_RESET,
};

void gui_look_divider(Ui *u, int x0, int x1, int y);
bool gui_look_pill(Ui *u, uint32_t id, Rect r, const char *label, bool active, bool enabled, const char *tip);
void gui_look_section_header(Ui *u, int sec, Rect r, const char *title, bool open, bool is_off,
	bool solo_mode, bool can_eye, int *out_action);
void gui_look_subtitle(Ui *u, Rect r, const char *title);
bool gui_look_flyout_row(Ui *u, uint32_t id, Rect r, int flyout_id, const char *title,
	bool open, bool enabled, const char *tip);
bool gui_look_radio3(Ui *u, uint32_t id, Rect r, const char *l0, const char *l1, const char *l2,
	int *val, bool enabled, const char *tip);
void gui_look_disabled_checkbox(Ui *u, uint32_t id, Rect r, const char *label, const char *tip);

/* Returns 0 (unchanged), 1 (scrubbing/dragging), 2 (committed: 1 undo step). */
int gui_look_slider_row(Ui *u, uint32_t id, Rect r, const char *label,
	float *val, float lo, float hi, float def, int dec, const char *suf,
	LookTrackStyle track, uint32_t col_lo, uint32_t col_hi, bool enabled, const char *tip);

/* Circular color grading wheel; hue [0..360], sat [0..100]. Returns 0/1/2. */
int gui_look_color_wheel(Ui *u, uint32_t id, Rect r, const char *label,
	float *hue, float *sat, bool show_rings);

#endif
