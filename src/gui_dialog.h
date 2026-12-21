/* The dialog kit (dialogs/*.rs in PhotoCraft): a centred modal card with a title, an aligned label
 * column, OK / Cancel / Preview, Alt turning Cancel into Reset, Enter for OK and Escape for Cancel,
 * and remembered values. Every dialog in the shell is built from it. */
#ifndef PC_GUI_DIALOG_H
#define PC_GUI_DIALOG_H

#include "app.h"

/* Dialog kinds in App.dialog (1..7 and 3 belong to the engine's own dialogs). */
enum {
	DLG_NONE = 0, DLG_NEW = 1, DLG_FILTER = 2, DLG_FX = 3,
	DLG_IMAGE_SIZE = 4, DLG_CANVAS_SIZE = 5, DLG_ROTATE = 6, DLG_TRIM = 7,
	DLG_COLOR = 8, DLG_SAVE_PROMPT = 9, DLG_NEW_LAYER = 10, DLG_DUP_LAYER = 11,
	DLG_FILL = 12, DLG_STROKE = 13, DLG_FEATHER = 14, DLG_COLOR_RANGE = 15,
	DLG_EXPORT_AS = 16, DLG_PREFS = 17, DLG_NEW_GROUP = 18, DLG_SOLID = 19, DLG_PATTERN = 20,
	DLG_GLOBAL_LIGHT = 21, DLG_SCALE_FX = 22,
	DLG_GRADIENT_FILL = 23, DLG_TONE_SH = 24, DLG_TONE_HDR = 25, DLG_TONE_MATCH = 26, DLG_TONE_REPLACE = 27,
	DLG_LIQUIFY = 28, DLG_SELECT_MASK = 29, DLG_GRADIENT_EDITOR = 30,
	DLG_SMART_BLEND = 31, DLG_SHORTCUTS = 32, DLG_FILTER_GALLERY = 33,
	DLG_WARP = 34, DLG_FIND_TEXT = 35, DLG_LOCK = 36, DLG_DEFRINGE = 37, DLG_DUPLICATE = 38,
	DLG_RECOVER = 39,
};

/* The card; *y receives the first row's top. */
Rect gui_dialog_begin(App *a, const char *title, int w, int h, int *y);
/* Same card without the backdrop scrim, so the full canvas stays clear behind it. */
Rect gui_dialog_begin_nodim(App *a, const char *title, int w, int h, int *y);
/* Where a w x h dialog sits: centred plus where its title strip (grip_h tall) was dragged to. */
Rect gui_dialog_place(App *a, int w, int h, int grip_h);
/* 1 OK, -1 Cancel, 2 Reset (Alt+Cancel); 0 while the dialog is open. */
int gui_dialog_buttons(App *a, Rect c, uint32_t id);
int gui_dialog_label_col(App *a);   /* width of the label column */
Rect gui_dialog_field(App *a, Rect c, int *y, const char *label, int w);
Rect gui_dialog_row(App *a, Rect c, int *y, int h);

/* The dialog of a dead menu item, in read-only preview (CPHOTO_GUI_PREVIEW=1). */
bool gui_dlg_preview(App *a, const char *id);
void app_open_color_dialog(App *a, int target); /* 0 foreground, 1 background */
/* The picker on any three-float colour (a Layer Style swatch); it goes back to return_dialog on OK
 * or Cancel and sets a->dlg_color_dirty, which that dialog takes as a change. */
void app_open_color_for(App *a, float *rgb, int return_dialog);

/* Each dialog's body, called by app_frame while App.dialog holds its kind. */
void gui_dlg_new(App *a);
void gui_dlg_filter(App *a);
void gui_dlg_color(App *a);
void gui_dlg_save_prompt(App *a);
void gui_dlg_recover(App *a);       /* app_autosave.c */
void gui_dlg_new_layer(App *a);
void gui_dlg_duplicate_layer(App *a);
void gui_dlg_stub(App *a);          /* Fill, Stroke, Feather, Color Range, Export As, ... */
void app_open_tone_dialog(App *a, int dlg);
void app_draw_tone_dialog(App *a);
bool app_pick_lut_file(App *a, char *out, size_t cap);
bool gui_filter_handle_command(App *a, const char *id);
void gui_dlg_filter_ex(App *a);
void gui_open_liquify_dialog(App *a);
void gui_dlg_liquify(App *a);
void gui_dlg_select_mask(App *a);
void gui_open_filter_gallery(App *a);
void gui_open_filter_gallery_smart(App *a, int layer_idx, int f_idx);
void gui_dlg_filter_gallery(App *a);
/* Type > Warp Text and Edit > Find and Replace Text (app_type_cmds.c) */
void app_type_warp_open(App *a);
void app_type_find_open(App *a);
void app_type_dialog(App *a);
void app_m3_dialog(App *a);
bool app_type_cmd(App *a, const char *id);
bool gui_gallery_replay_last(App *a);

#endif
