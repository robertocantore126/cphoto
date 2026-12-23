/* The desktop shell: PhotoCraft's Pro workspace (menu bar, options bar, two-column toolbar,
 * document tab, canvas, right dock with its rail, status bar). The pieces live in gui_*.c: the
 * menu tree in gui_menu.c, the toolbox in gui_tools.c, the bars in gui_opts*.c, the dock and
 * panels in gui_dock.c and gui_panel*.c, the dialogs in gui_dialog.c and gui_dlg*.c. */
#ifndef PC_APP_H
#define PC_APP_H

#include "ui.h"
#include "engine.h"
#include "filters.h"

/* What the canvas buffer was drawn for: any difference means a full redraw. */
typedef struct {
	double zoom, panx, pany;
	double angle;
	uint32_t chan_mask;
	Rect cr;
	uint64_t doc_id;
	int dw, dh;
	const void *lvl0;
	Color bg;
	float sc;
} CanvasView;

typedef struct {
	char title[80];
	char body[160];
	double shown_ms;
	bool error, active;
} AppToast;

/* Layers panel rows, unscaled px: a layer, and an effect or smart filter under it (Rob: compact,
 * as Photopea's, so more layers show) */
typedef enum { PREVIEW_SMALL, PREVIEW_MEDIUM, PREVIEW_LARGE, PREVIEW_COUNT } PreviewSize; /* the Layers panel's: 40, 64 or 112 px */
#define PREVIEW_PAD 8 /* a layer row is this much taller than its preview */
#define LAYER_SUBROW_H 20

/* What a press on the canvas is doing until its release (app_state.c).
 * TOOL covers the active tool and the canvas extras (transform, crop, type, guides, shapes, pen,
 * gradient), and stays set between clicks of a polygonal lasso. One value, so two gestures can
 * never both be live. */
typedef enum { GESTURE_NONE, GESTURE_TOOL, GESTURE_PAN, GESTURE_ROTATE, GESTURE_ZOOM, GESTURE_COUNT } CanvasGesture;

/* The modal edit sitting over the document, derived from each mode's state (app_edit_mode). */
typedef enum { EDIT_NONE, EDIT_TRANSFORM, EDIT_CROP, EDIT_TYPE, EDIT_COUNT } EditMode;

/* A tool chosen for as long as something is held, then given back (app_state.c): Alt on a painting
 * tool picks colour, the pen's eraser end erases. One at a time, so the tool given back is always
 * the one the user chose. */
typedef enum { TOOL_SWAP_NONE, TOOL_SWAP_ALT_EYEDROPPER, TOOL_SWAP_PEN_ERASER, TOOL_SWAP_COUNT } ToolSwap;

typedef struct App {
	Ui ui;
	Session s;
	HWND hwnd;
	int theme;

	/* view: screen = (doc - pan) * zoom + canvas origin */
	double zoom, panx, pany;
	bool view_fitted;
	Rect canvas_r;

	/* canvas pointer: set only in app_canvas_press / app_canvas_release / app_canvas_gesture_end */
	CanvasGesture gesture;
	double hand_sx, hand_sy, pan0x, pan0y;
	bool space;
	bool pen_active;
	float pressure;

	/* menus (open state lives in gui_menu.c: gui_menu_open()) */
	Rect menu_bar;

	/* dock: which groups are open and which tab each group shows */
	bool show_color, show_history, show_layers;
	bool show_props, show_character, show_navigator, show_brushes;
	/* Window > Options / Tools (panel toggles): hide the options bar and the toolbox */
	bool show_options, show_toolbox;
	/* View menu: the pixel grid, the selection outline, and Ctrl+H's Extras (all of them at once) */
	bool show_pixel_grid, show_selection_edges, show_extras;
	/* View > Screen Mode: 0 standard, 1 full screen with menu bar, 2 full screen (F cycles) */
	int screen_mode;
	int dock_tab[7];

	/* color panel */
	int color_target;   /* 0 foreground, 1 background */
	float hsv[3];
	bool hsv_drag;

	/* layers */
	int rename_index;
	char rename_buf[96];
	int drag_layer, drag_target, drag_into_group;
	bool layer_dragging;
	int layer_scroll;
	float opacity_live, fill_live;
	PreviewSize layer_previews;
	int layer_filter;
	uint64_t last_reveal_doc_id, last_reveal_layer_id;
	int fx_drag_src;

	/* dialogs */
	int dialog;          /* 0 none, see gui_dialog.h's DLG_* */
	bool dlg_readonly;   /* the shell is open in preview: OK is dead */
	const char *dlg_variant; /* which menu entry opened a one-field dialog (Feather/Expand/...) */
	float new_w, new_h, new_dpi;
	int new_bg, new_mode;
	int after_save;      /* the same action, waiting for a save that runs in the background */
	int save_action;     /* what to do once the unsaved-changes prompt is answered */
	int discard_action;  /* action the user agreed to discard unsaved edits for (consumed on use/cancel) */
	char layer_name[96];
	int layer_mode;
	float layer_opacity;
	float stub_opacity;
	int dlg_color_target;
	float dlg_hsv[3];
	/* the colour picker's target: three floats it edits live, what Cancel puts back, the dialog
	 * it returns to, and whether that dialog must take the new colour (gui_dlg_color.c) */
	float *dlg_color_ptr;
	float dlg_color_work[4], dlg_color_saved[3];
	int dlg_color_return;
	bool dlg_color_dirty;
	bool ui_hold;        /* a toolbox button is held: keep frames coming for the long-press flyout */
	bool thumbs_pending; /* a layer thumbnail is stale and waiting for a frame (gui_thumbs.c) */
	bool move_show_transform; /* Move > Show Transform Controls (on by default, app_transform.c) */
	/* the filter dialog, kept between uses as Photoshop's dialogs are */
	int filter;          /* FilterKind */
	float f_radius, f_amount, f_threshold;
	int f_gauss, f_mono, f_seed;
	int f_seen;          /* a bit per filter: its defaults have been put in place */
	bool f_seen_ex[FILTER_KIND_COUNT];
	FilterExParams f_mem[FILTER_KIND_COUNT];
	FilterExParams f_cur;
	bool has_last_filter;
	bool last_filter_is_gallery;
	int last_filter_kind;
	FilterExParams last_filter_params;
	bool f_preview, f_snap_active, f_snap_mask;
	float *f_snap_buf;
	int f_snap_x, f_snap_y, f_snap_w, f_snap_h;
	float *f_displace_map;
	int f_displace_w, f_displace_h;
	bool f_smart_editing, f_smart_prev_active;
	int f_smart_edit_idx, f_smart_prev_idx;
	FilterExParams f_smart_saved;
	/* the Layer Style dialog (app_fx.c) */
	int fx_layer;        /* layer index being styled */
	int fx_page;         /* -1 Blending Options, else FxKind */
	int fx_sel_idx;      /* active FxEffect index inside layer->fx->e[] */
	int fx_blend_if_ch;  /* 0 Gray, 1 R, 2 G, 3 B */
	bool fx_preview;     /* live canvas preview while editing */
	Fx fx_saved;         /* snapshot of layer->fx when dialog opened (restored on Cancel) */
	BlendMode fx_saved_blend;
	float fx_saved_op, fx_saved_fill;
	int fx_saved_ko;
	bool fx_saved_bi, fx_saved_bc, fx_saved_ts, fx_saved_mh;
	uint8_t fx_saved_b_if[4][8];

	/* Properties panel (app_props.c) */
	int props_tab;       /* 0 Properties, 1 Adjustments */
	int adj_channel;     /* Levels/Curves: 0 composite, 1..3 red, green, blue; Color Balance: the tone */
	int props_scroll;    /* rows scrolled under the header, in pixels */
	struct {
		const Document *doc;
		int open_mask;   /* bit per LookSection */
		int flyout_mask; /* bit per LookFlyoutId */
		bool solo_mode;
		int scroll;
		int mixer_tab;   /* 0 Mixer, 1 Point Color */
		int mixer_mode;  /* 0 HSL, 1 Color */
		int mixer_grp;   /* 0 Hue, 1 Saturation, 2 Luminance, 3 All */
		int mixer_band;  /* 0..7 */
		int grade_tab;   /* 0 3-Way, 1 Shadows, 2 Midtones, 3 Highlights */
		bool profile_mgr;
		char profile_name[64];
	} look_ui;
	int adj_range;       /* Hue/Saturation: 0 Master, 1..6 reds .. magentas */
	int curve_point;     /* Curves: the selected point of the selected channel */
	bool curve_drag;     /* Curves: a point is being dragged */
	int adj_grad_stop;   /* Gradient Map: selected stop index (EN5) */
	int preview_tool;    /* preview mode: the dead toolbox slot whose bar is shown (-1 none) */
	ToolSwap tool_swap;  /* a held key or pen end has the tool (app_tool_swap_begin/end) */
	Tool tool_swap_prev, tool_swap_to;

	/* selection outline cache (sparse document-space boundary segments, ops_boundary.c) */
	BoundaryList sel_bounds;
	int ants_phase;
	bool ants_timer;

	/* Type > Warp Text and Edit > Find and Replace Text (app_type_cmds.c): the dialog's own values,
	 * in percent as the dialog shows them */
	int warp_style;
	float warp_bend, warp_h, warp_v;
	char find_buf[128], repl_buf[128];

	double frame_ms;
	bool hud;            /* F12: the tracer's live readout */

	/* canvas view buffer (app_canvas.c) */
	uint32_t *cbuf;
	int cbw, cbh;
	CanvasView cview;
	uint32_t *ants;      /* screen pixels of the selection outline, (y << 16) | x */
	int nants, capants;
	bool ants_valid;
	bool verify_canvas;  /* --verify-canvas */
	bool gpu_canvas_active;
	Rect gpu_canvas_rect;

	/* M3-C: real panels & status/jobs/toasts */
	bool nav_drag;
	uint64_t hist_gen, hist_doc_id;
	int hist_chan;
	uint32_t hist_bins[4][256];
	float hist_mean[4], hist_std[4];
	int hist_median[4];
	int64_t hist_px;
	uint32_t user_swatches[32];
	int n_user_swatches, sel_swatch, grad_preset, pat_preset;
	int chan_scroll, hist_scroll;
	int status_mode; /* 0 dimensions, 1 sizes, 2 scratch */
	bool job_active, job_cancel_req;
	float job_progress;
	char job_label[64];
	AppToast toasts[3];
	char last_import_toast[200];

	/* M3-D: rotated canvas navigation & Windows Ink pen */
	double view_angle;

	/* PF2.1: dirty-chrome tracking for partial UI redraw */
	bool dirty_chrome, chrome_valid, chrome_overlay_prev;
	const char *chrome_reason; /* why this frame redraws the chrome, NULL if it does not (app_state.c) */
	int chrome_w, chrome_h, chrome_theme, chrome_tool;
	uint64_t chrome_serial, chrome_doc_id;
	uint64_t chrome_active_id; /* the active layer and selection the panels were drawn with */
	int chrome_nsel;
	double chrome_zoom;
	double rot_start_mouse_ang, rot_start_view_ang;
	bool scrubby_zoom, zoom_moved;
	int zoom_sx, zoom_sy;
	double zoom_start;
	float pen_tilt_x, pen_tilt_y, pen_rotation;
} App;

void app_scr_to_doc(const App *a, double sx, double sy, double *dx, double *dy);
void app_doc_to_scr(const App *a, double dx, double dy, double *sx, double *sy);
static inline double app_to_doc_x(const App *a, double sx) { return (sx - a->canvas_r.x0) / a->zoom + a->panx; }
static inline double app_to_doc_y(const App *a, double sy) { return (sy - a->canvas_r.y0) / a->zoom + a->pany; }
static inline double app_to_scr_x(const App *a, double dx) { return (dx - a->panx) * a->zoom + a->canvas_r.x0; }
static inline double app_to_scr_y(const App *a, double dy) { return (dy - a->pany) * a->zoom + a->canvas_r.y0; }

/* app_canvas.c */
void app_render_canvas(App *a);
void app_draw_overlays(App *a);

/* app_props.c: the Properties | Adjustments group and the Layers footer's adjustment menu */
void app_draw_properties_panel(App *a, Rect body);
void app_draw_photo_look_panel(App *a, Rect body, Layer *l);
void app_adjustment_menu_button(App *a, Rect r);

/* app_props_curves.c: Curves' graph editor and the selected point's Input/Output fields */
void app_props_curves(App *a, Rect body, Rect content, int *y, Adjust *next, bool *changed, bool *commit);
void app_props_photo_look(App *a, Rect body, Rect content, int *yp, int pad, int fh, Adjust *next, bool *changed, bool *commit);

/* app_fx.c: the Layers footer's fx menu, effect sub-rows and the Layer Style dialog */
void app_fx_menu_button(App *a, Rect r);
void app_open_fx_dialog(App *a, int layer_index, int page);
void app_draw_fx_dialog(App *a);
bool app_fx_can_style(const Session *s);
void app_layer_row_clicks(App *a, int i, Layer *l, Rect th, Rect mth, Rect nr);
int app_layer_fx_subrows(const Layer *l);
int gui_layer_thumb_x(App *a, int x0, int layer_index); /* where a layer row's thumbnail starts (sub-rows indent from it) */
void app_draw_layer_fx_badge(App *a, Rect row, int layer_index, Layer *l, int *right_x);
int app_draw_layer_fx_rows(App *a, Rect list, int x0, int y, int w, int layer_index, const Layer *l);
void app_draw_global_light_dialog(App *a);
void app_draw_scale_fx_dialog(App *a);
bool app_fx_draw_advanced_blending(App *a, Layer *l, int rx, int *ry, int rw);
bool app_fx_draw_pattern_overlay(App *a, FxEffect *e, int x, int *y, int w);
bool app_fx_draw_stroke_fill(App *a, FxEffect *e, int x, int *y, int w);
bool app_fx_draw_bevel_extra(App *a, FxEffect *e, int x, int *y, int w);
bool app_fx_contour_row(Ui *u, uint32_t id, const char *label, int x, int *y, FxContour *c);
bool app_fx_contour_aa_row(Ui *u, uint32_t id, const char *label, int x, int *y, FxContour *c, bool *aa);
bool app_fx_draw_shadow_tail(Ui *u, FxEffect *e, int x, int *y, int w, bool inner);
bool app_fx_draw_global_light_chk(App *a, FxEffect *e, int x, int *y, int w);
void app_layers_panel_menu(App *a, Rect under); /* the panel's "...": the size of the previews */
void app_layer_context_menu(App *a, int layer_idx);
void app_layer_context_menu_classic(App *a, int layer_idx);
void app_canvas_context_menu(App *a, int sx, int sy);
void app_canvas_context_menu_classic(App *a, int sx, int sy);
void app_context_menu_poll(App *a);
bool gui_radial_is_open(const App *a);
void gui_radial_close(App *a);
void gui_radial_open_canvas(App *a, int sx, int sy);
void gui_radial_open_layer(App *a, int sx, int sy, int layer_idx);
void gui_radial_draw_and_poll(App *a);
bool app_fx_slider_row(Ui *u, uint32_t id, const char *label, int x, int *y, int w, float *v, float lo, float hi, float reset, const char *suf, int dec);
bool app_fx_pct_row(Ui *u, uint32_t id, const char *label, int x, int *y, int w, float *v01, float reset_pct);
bool app_fx_color_row(App *a, uint32_t id, const char *label, int x, int *y, int w, float rgb_v[3]);
bool app_fx_gradient_swatch_row(App *a, uint32_t id, const char *label, int x, int *y, int w, FxGradient *g);
bool app_fx_blend_row(Ui *u, uint32_t id, const char *label, int x, int *y, int w, int *mode);
bool app_fx_drop_row(Ui *u, uint32_t id, const char *label, int x, int *y, const char **items, int n, int *sel);
void app_fx_open_instance(App *a, int layer_index, int fx_idx);
FxEffect app_fx_initial_effect(const Document *d, FxKind kind);
FxEffect *app_fx_ensure_kind(const Document *d, Fx *fx, FxKind kind);
void app_fx_remember_fx(const Fx *fx);

/* app_smart.c: Smart Object dialogs & Layers panel Smart Filter rows (EN4) */
int app_smart_filter_subrows(const Layer *l);
int app_draw_smart_filter_rows(App *a, Rect list, int x0, int y, int w, int layer_index, const Layer *l);
void app_open_smart_filter_blend(App *a, int layer_idx, int f_idx);
void app_draw_smart_dialog(App *a);
bool app_smart_command(App *a, const char *id);
bool app_m3_cmd(App *a, const char *id); /* app_m3_cmds.c: M3 dialogs and dispatch */
bool app_m3_stack_checked(App *a, const char *suffix); /* the active Smart Object's Stack Mode row */
void app_smart_edit_contents(App *a, int idx); /* Edit Contents: another window, saves come back */
bool app_smart_watching(const App *a);
bool app_smart_poll(App *a, bool now);
void app_autosave_poll(App *a);     /* the timer: save when it is time */
void app_autosave_frame(App *a);    /* after a frame: drop the file once it is not needed */
void app_autosave_offer(App *a);    /* at start: offer what a crash left */
void app_autosave_shutdown(void);
void app_smart_open_filter_edit(App *a, int layer_idx, int f_idx);

/* app_type.c / app_type_edit.c / app_type_panels.c (TO7), app_search.c, app_shapes.c (TO8), app_pen.c (TO9) */
bool app_type_editing(void);
bool app_type_rasterize(void *app, const TextData *td, float doc_dpi, uint8_t **out_rgba, int *out_w, int *out_h, int *out_x, int *out_y);
bool app_type_glyph_path(void *app, const TextData *td, float doc_dpi, PathData *out);
bool app_type_options_bar(App *a, Rect bar, int x);
bool app_type_press(App *a, int sx, int sy, int button, int mods);
bool app_type_motion(App *a, double sx, double sy, int mods);
bool app_type_release(App *a, int sx, int sy, int mods);
bool app_type_key(App *a, int vk, int mods);
bool app_type_char(App *a, wchar_t c);
void app_type_draw_overlay(App *a);
void app_type_panel_character(App *a, Rect body);
void app_type_panel_paragraph(App *a, Rect body);
bool app_search_key(App *a, int vk, int mods);
bool app_search_char(App *a, wchar_t c);
bool app_search_press(App *a, int sx, int sy, int button);
bool app_search_is_open(const App *a);
bool app_search_at(const App *a, int sx, int sy);
void app_search_draw_overlay(App *a);

bool app_shapes_options_bar(App *a, Rect bar, int x);
bool app_shapes_press(App *a, int sx, int sy, int button, int mods);
bool app_shapes_motion(App *a, double sx, double sy, int mods);
bool app_shapes_release(App *a, int sx, int sy, int mods);
void app_shapes_draw_overlay(App *a);
void app_shapes_properties(App *a, Rect body, Layer *l);
void app_shape_from_selection(App *a);
void app_vec_forget(void); /* another document: a drag on a shape of the old one is over */
bool app_vec_key(App *a, int vk, int mods);
LPCWSTR app_vec_cursor(App *a);

bool app_pen_options_bar(App *a, Rect bar, int x);
bool app_pen_press(App *a, int sx, int sy, int button, int mods);
bool app_pen_motion(App *a, double sx, double sy, int mods);
bool app_pen_release(App *a, int sx, int sy, int mods);
bool app_pen_key(App *a, int vk, int mods);
void app_pen_draw_overlay(App *a);
void app_pen_panel_paths(App *a, Rect body);

/* UX8/UX9/UX10/IN9 */
void app_files_add(const wchar_t *path);
void app_files_clear(void);
void app_files_draw_recent(App *a, Rect r);
void app_prefs_load(App *a);
void app_prefs_open(App *a, int tab);
void app_set_layer_previews(App *a, PreviewSize s); /* and saves it */
int app_prefs_autosave_minutes(void); /* 0: off */
bool gui_dlg_prefs_live(App *a);
void app_guides_draw(App *a);
bool app_guides_press(App *a, int sx, int sy, int button);
bool app_guides_motion(App *a, double sx, double sy);
bool app_guides_release(App *a, int sx, int sy);
bool app_guides_command(App *a, const char *id);
bool app_guides_checked(const App *a, const char *id);
bool app_view_command(App *a, const char *id);
bool app_shortcuts_dispatch(App *a, int vk, int mods);
void app_shortcuts_open(App *a);
void gui_dlg_shortcuts(App *a);

/* app_hud.c: tracer HUD and trace capture */
void app_draw_hud(App *a);
void app_toggle_hud(App *a);
void app_toggle_capture(App *a);
void app_download_trace_json(App *a);

/* app_menus.c & app_image.c & app_crop.c & app_transform.c */
const char *app_extra_shortcut(const char *id);
bool app_extra_menu_enabled(App *a, const char *id);
bool app_extra_menu_checked(App *a, const char *id);
bool app_extra_command(App *a, const char *id);
void app_extra_dialog(App *a);
bool app_extra_key(App *a, int vk, int mods);
void app_extra_key_up(App *a, int vk);
bool app_extra_char(App *a, wchar_t c);
bool app_extra_options_bar(App *a, Rect bar, int x);
bool app_extra_canvas_press(App *a, int sx, int sy, int button, float pressure, int mods);
bool app_extra_canvas_motion(App *a, double sx, double sy, float pressure, int mods);
bool app_extra_canvas_release(App *a, int sx, int sy, int mods);
void app_extra_overlays(App *a);
LPCWSTR app_extra_cursor(App *a, bool modal);

bool app_crop_pending(const App *a);
void app_crop_cancel(App *a);
bool app_crop_commit(App *a);
void app_crop_sync(App *a);
bool app_crop_options_bar(App *a, Rect bar, int x);
bool app_crop_press(App *a, int sx, int sy, int button, int mods);
bool app_crop_motion(App *a, double sx, double sy, int mods);
bool app_crop_release(App *a, int sx, int sy, int mods);
void app_crop_draw(App *a);
bool app_crop_key(App *a, int vk, int mods);
LPCWSTR app_crop_cursor(App *a);

bool app_persp_crop_pending(const App *a);
bool app_persp_crop_has_quad(const App *a);
bool app_persp_crop_blocks_menu(const App *a, const char *id);
void app_persp_crop_cancel(App *a);
bool app_persp_crop_commit(App *a);
void app_persp_crop_sync(App *a);
bool app_persp_crop_options_bar(App *a, Rect bar, int x);
bool app_persp_crop_press(App *a, int sx, int sy, int button, int mods);
bool app_persp_crop_motion(App *a, double sx, double sy, int mods);
bool app_persp_crop_release(App *a, int sx, int sy, int mods);
void app_persp_crop_draw(App *a);
bool app_persp_crop_key(App *a, int vk, int mods);
LPCWSTR app_persp_crop_cursor(App *a);

bool app_transform_active(const App *a);
bool app_transform_dragging(const App *a);
bool app_transform_start(App *a, TransformMode mode);
void app_transform_cancel(App *a);
void app_transform_commit(App *a);
bool app_transform_scripted(App *a, double scale, double angle_deg, double dx, double dy, bool commit, char *err, size_t err_cap);
void app_transform_poll(App *a);
bool app_transform_busy(const App *a);
void app_transform_wait(App *a);
/* app_later.c: what comes while a transform is being applied */
bool app_later_settle(App *a);                    /* waits a moment; false: it takes longer */
bool app_later_command(App *a, const char *id);   /* true: kept, it runs when the transform is there */
void app_later_frame(App *a);                     /* before a frame's input is used */
bool app_later_any(void);
void app_tell_failures(App *a);                   /* gui_status_jobs.c: memory, reading and background faults */
void app_transform_sync(App *a);
bool app_transform_options_bar(App *a, Rect bar, int x);
bool app_transform_press(App *a, int sx, int sy, int button, int mods);
bool app_transform_motion(App *a, double sx, double sy, int mods);
bool app_transform_release(App *a, int sx, int sy, int mods);
void app_transform_draw(App *a);
bool app_transform_key(App *a, int vk, int mods);
LPCWSTR app_transform_cursor(App *a);
bool app_transform_controls_press(App *a, int sx, int sy, int button, int mods);
void app_transform_controls_draw(App *a);
LPCWSTR app_transform_controls_cursor(App *a);

/* app_puppet.c: Puppet Warp & 4x4 Bezier Mesh Warp */
bool app_puppet_active(const App *a);
void app_puppet_start(App *a);
void app_mesh_warp_start(App *a);
void app_puppet_cancel(App *a);
bool app_puppet_commit(App *a);
void app_puppet_sync(App *a);
bool app_puppet_options_bar(App *a, Rect bar, int x);
bool app_puppet_press(App *a, int sx, int sy, int button, int mods);
bool app_puppet_motion(App *a, double sx, double sy, int mods);
bool app_puppet_release(App *a, int sx, int sy, int mods);
void app_puppet_draw(App *a);
bool app_puppet_key(App *a, int vk, int mods);
LPCWSTR app_puppet_cursor(App *a);
/* app_tf_preview.c: an open transform's layers shown as the document composes them */
bool tf_preview_begin(App *a, const int *idx, int n, bool use_sel, Rect frame);
void tf_preview_update(App *a, const double rect[4], const double quad[4][2]);
/* app_tf_premask.c: the preview of layers whose commit moves only their mask (fill, adjustment, group) */
bool tfp_all_sharp(const Document *d, const int *idx, int n, int tex_max, double scale); /* app_tf_flat.c */
bool tfp_can_flatten(const Document *d, const int *idx, int n, bool any, int *out_rep, int *out_grp, int *out_lo, int *out_hi);
int tfm_begin(Document *d, const int *idx, int n, int *keep);
void tfm_update(Session *s, const Homography *h);
void tfm_end(Session *s);
void tfm_swap_saved(Document *d);
int tfm_indices(int *out);
void tfm_range(int *lo, int *hi);
void tf_preview_swap_saved(App *a, bool to_saved);
void tf_preview_end(App *a);
bool tf_preview_to_cpu(App *a);

/* gui_live.c: liveness, catalogue id aliases, preview mode */
bool cmd_live(const char *id);
const char *gui_alias(const char *id);
bool gui_preview(void);

/* gui_menu.c */
void gui_menu_bar(App *a);
bool gui_menu_takes_press(App *a);
bool gui_menu_open(void);
bool gui_menu_key(App *a, int vk, int mods);

/* gui_tools.c */
int gui_toolbox_width(const App *a);
void gui_toolbox(App *a, Rect r);
bool gui_tool_key(App *a, int vk, int mods);
bool gui_tool_live(int index);
bool gui_tools_flyout_open(void);
bool gui_tools_flyout_at(int x, int y);

/* gui_opts*.c */
void gui_opts_init(void);
void gui_options_bar(App *a, Rect bar);
void gui_opts_overlay(App *a);
bool gui_opts_takes_press(App *a);
bool gui_opts_popover_open(App *a);
bool gui_opts_popover_at(App *a, int x, int y);
void gui_opts_paint_overlay(App *a);
bool gui_opts_paint_popover_open(App *a);
bool gui_opts_paint_popover_at(App *a, int x, int y);
void gui_opts_grad_overlay(App *a);
bool gui_opts_grad_popover_open(App *a);
bool gui_opts_grad_popover_at(App *a, int x, int y);
int gui_grad_editor(App *a, uint32_t id_base, Rect r, FxGradient *g, bool *changed, bool *commit);
void app_open_color_for(App *a, float *rgb, int return_dialog);
bool app_gradient_press(App *a, int sx, int sy, int button, int mods);
bool app_gradient_motion(App *a, double sx, double sy, int mods);
bool app_gradient_release(App *a, int sx, int sy, int mods);
void app_gradient_draw_overlay(App *a);
void gui_opts_brush_pill(App *a, Rect bar, int *x, const BrushSettings *b);
bool gui_blend_dropdown(App *a, uint32_t id, Rect r, BlendMode *mode);
bool gui_blend_dropdown_group(App *a, uint32_t id, Rect r, BlendMode *mode);
int gui_label_at(App *a, int x, Rect bar, const char *label);
/* Option-bar control widths in logical px, from the reference at 100 % (see gui_opts.c). */
#define OPT_MENU_W 109
/* Width that fits a sample value + unit exactly as draw_field renders it. */
int gui_field_w(App *a, const char *sample, const char *unit);
Rect gui_field_at(App *a, int *x, Rect bar, int w);
int gui_bar_icon(App *a, Rect bar, const char *icon);
void gui_opts_paint(App *a, Rect bar);
void gui_opts_retouch(App *a, Rect bar);
void gui_opts_select(App *a, Rect bar);
void gui_opts_gradient(App *a, Rect bar);
void gui_opts_bucket(App *a, Rect bar);

/* gui_dock.c */
void gui_dock(App *a, Rect strip, Rect dock);
bool gui_dock_command(App *a, const char *id);

/* gui_panel*.c: the panels' bodies (their headers belong to the dock) */
void gui_panel_color(App *a, Rect body);
void gui_panel_swatches(App *a, Rect body);
void gui_panel_gradients(App *a, Rect body);
void gui_panel_patterns(App *a, Rect body);
void gui_panel_history(App *a, Rect body);
void gui_panel_layers(App *a, Rect body);
void gui_panel_navigator(App *a, Rect body);
void gui_panel_histogram(App *a, Rect body);
void gui_panel_info(App *a, Rect body);
void gui_panel_character(App *a, Rect body);
void gui_panel_paragraph(App *a, Rect body);
void gui_panel_actions(App *a, Rect body);
void gui_panel_comps(App *a, Rect body);
void gui_panel_brushes(App *a, Rect body);
void gui_panel_channels(App *a, Rect body);
void gui_panel_paths(App *a, Rect body);

/* gui_panels_real.c */
void gui_panels_real_navigator(App *a, Rect body);
void gui_panels_real_histogram(App *a, Rect body);
void gui_panels_real_info(App *a, Rect body);
void gui_panels_real_swatches(App *a, Rect body);
void gui_panels_real_gradients(App *a, Rect body);
void gui_panels_real_patterns(App *a, Rect body);
void gui_panels_real_channels(App *a, Rect body);
void gui_panels_real_history(App *a, Rect body);

/* gui_status.c & gui_status_jobs.c */
void gui_status_bar(App *a, Rect r);
void gui_status_bar_real(App *a, Rect r);
void app_post_toast(App *a, const char *title, const char *body, bool error);
void app_draw_toasts(App *a);
void app_job_begin(App *a, const char *label);
void app_job_update(App *a, float progress);
void app_job_end(App *a);
void gui_doc_tab(App *a, Rect r);
void gui_start_screen(App *a, Rect r);
/* gui_thumbs.c: cached Layers panel thumbnails */
int gui_preview_px(PreviewSize s); /* at 100% scale */
void gui_thumbs_frame(App *a);
bool gui_thumb_draw(App *a, Rect r, const Layer *l, int kind);
Rect gui_thumb_rect(const Document *d, Rect r);

void app_init(App *a, HWND hwnd, float dpi_scale);
void app_frame(App *a);                   /* lay out, handle input, draw into a->ui.fb */
void app_set_scale(App *a, float scale);

/* Canvas pointer from the window procedure (client coordinates). Returns true if the canvas took it. */
bool app_canvas_press(App *a, int sx, int sy, int button, float pressure, int mods, bool pen);
void app_canvas_motion(App *a, double sx, double sy, float pressure, int mods);
void app_canvas_release(App *a, int sx, int sy, int mods);
bool app_canvas_wants(App *a, int sx, int sy);
void app_canvas_gesture_end(App *a);      /* drop the gesture without a release (document switch) */

/* app_state.c: the interaction state in one place */
/* The canvas is what the pointer is over: no overlay covers it. The brush outline, the OS cursor,
 * the wheel and canvas presses all ask this one question. */
bool app_canvas_hover(App *a, int sx, int sy);
const char *app_overlay_at(App *a, int x, int y); /* the overlay owning the point, or NULL */
const char *app_overlay_open(App *a);             /* the first overlay open, or NULL */
bool app_overlay_needs_chrome(App *a);            /* one drawn over the chrome is open */
const char *app_gesture_name(CanvasGesture g);
EditMode app_edit_mode(App *a);
const char *app_edit_mode_name(EditMode m);
void app_edit_sync(App *a);                       /* each frame: modes end when their doc/layer/tool goes */
bool app_wants_ticks(App *a);
bool app_rough_view_pending(void);
uint64_t app_chrome_active_id(const App *a);
const char *app_chrome_redraw_reason(App *a, int w, int h); /* NULL: the chrome can stay as drawn */                     /* keep the 120 ms frame timer running */
bool app_tool_swap_begin(App *a, ToolSwap kind, Tool t); /* false: another swap holds the tool */
void app_tool_swap_end(App *a, ToolSwap kind);          /* gives the tool back unless the user changed it */
void app_state_describe(App *a, char *buf, size_t cap);
void app_wheel(App *a, int sx, int sy, float delta, int mods, bool horizontal);
bool app_key(App *a, int vk, int mods);   /* global shortcuts; true if handled */
void app_key_up(App *a, int vk);
bool app_char(App *a, wchar_t c);
bool app_tick(App *a);                    /* marching ants */
void app_fit(App *a);
void app_zoom_at(App *a, double factor_or_level, int sx, int sy, bool absolute);
void app_command(App *a, const char *id);
bool app_wants_close(App *a);
bool app_save_poll(App *a);     /* gui_dlg_save.c: a background save ended */
void app_ai_shutdown(void);
void app_after_document(App *a);
bool app_cursor_hidden(void);
void plat_present_ensure(void *hwnd, int w, int h);
bool plat_present_d3d11(void *hwnd, const uint32_t *px, int w, int h);
bool plat_present_d3d11_view(void *hwnd, const uint32_t *ui_px, int w, int h, Rect canvas_rect, PlatGpu *g);
void plat_present_shutdown(void);

#endif
