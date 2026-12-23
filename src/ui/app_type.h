#pragma once
#include "app.h"
#include "doc_text.h"
#include "plat_dwrite_win32.h"

#define TYPE_UNDO_MAX 64

typedef struct {
	TextData td;
	size_t cursor, anchor;
} TypeUndoEntry;

typedef struct {
	bool editing;
	bool created_new;
	bool mask_mode;
	bool dragging_sel;
	uint64_t layer_id;
	uint64_t doc_id;     /* the document being edited: another one ends the edit */
	wchar_t pending_hi;  /* high surrogate waiting for its pair (emoji come as two WM_CHARs) */
	bool typing_run;     /* consecutive typed characters share one undo step, split at spaces */
	TextData cur;
	TextData orig;
	TextRun typing_style;
	size_t cursor, anchor;
	float preferred_x;
	double blink_t0;
	int click_count;
	double last_click_t;
	TypeUndoEntry undo[TYPE_UNDO_MAX];
	int undo_n, undo_pos;
} TypeEditorState;

extern TypeEditorState g_type;

double type_now(void);
bool app_type_rasterize(void *app, const TextData *td, float doc_dpi, uint8_t **out_rgba, int *out_w, int *out_h, int *out_x, int *out_y);
bool app_type_glyph_path(void *app, const TextData *td, float doc_dpi, PathData *out);
void type_init_defaults(const App *a);
void type_sync_active(App *a, bool commit);
void type_commit(App *a);
void type_cancel(App *a);
bool type_check_alive(App *a);
int type_wchar_to_utf8(wchar_t *pending_hi, wchar_t c, char out[8]);

void type_undo_clear(void);
void type_undo_push(void);
bool type_undo_step(App *a, int dir);

void type_copy_sel(bool cut, App *a);
void type_paste_clip(App *a);
void type_toggle_style_bit(App *a, uint32_t mask);
void type_apply_run_edit(App *a, const TextRun *st, uint32_t mask, bool commit);
void type_apply_para_edit(App *a, const TextPara *p, uint32_t mask, bool commit);
