/* Internal state shared between gui_dlg_gallery.c and gui_dlg_gallery_ui.c (L6). */
#ifndef PC_GUI_DLG_GALLERY_H
#define PC_GUI_DLG_GALLERY_H

#include "gui_dialog.h"
#include "filters_gallery.h"

#define FG_THUMB_W 80
#define FG_THUMB_H 56
#define FG_PROXY_MAX 480

typedef struct {
	bool active, dirty, fit_mode, panning;
	GalleryStack stack, orig_stack;
	int sel_idx;
	float stack_scroll; /* the Effect Layers list, px */
	int stack_shown_sel; /* the selection last scrolled into view */
	bool cat_open[FG_CAT_COUNT];
	float zoom, pan_x, pan_y;
	int pan_start_mx, pan_start_my;
	float pan_start_x, pan_start_y;
	int smart_layer, smart_idx;
	bool masked;
	Rect target_rect, doc_rect;
	float fg[4], bg[4];
	float *src_rgba, *dst_rgba;
	int pw, ph;
	float browser_scroll;
	bool thumb_src_ready;
	float thumb_src[FG_THUMB_W * FG_THUMB_H * 4];
	bool thumb_ready[FG_FILTER_COUNT];
	uint32_t thumb_px[FG_FILTER_COUNT][FG_THUMB_W * FG_THUMB_H];
} GalleryDlgState;

extern GalleryDlgState g_gal;

void gui_gallery_free(void);
void gui_gallery_render_preview(void);
const uint32_t *gui_gallery_get_thumb(GalleryFilterKind k);
void gui_gallery_reset_stack(void);
void gui_gallery_apply_colors(GalleryEffect *e);
void gui_gallery_commit(App *a);

#endif
