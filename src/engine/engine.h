/* Session: the open document, history, colours, tool state, and the command registry (port of the
 * photocraft-engine idea: every user-visible action is a command with a stable id, and the menu,
 * shortcuts and toolbar all dispatch by id). Headless: no UI code in here. */
#ifndef PC_ENGINE_H
#define PC_ENGINE_H

#include "doc.h"
#include "compose.h"
#include "paint.h"
#include "ops.h"
#include "filters.h"
#include "filters_gallery.h"

typedef enum {
	TOOL_MOVE,
	TOOL_RECT_MARQUEE, TOOL_ELLIPSE_MARQUEE, TOOL_LASSO, TOOL_POLY_LASSO,
	TOOL_CROP, TOOL_PERSPECTIVE_CROP,
	TOOL_BRUSH, TOOL_PENCIL, TOOL_ERASER,
	TOOL_GRADIENT, TOOL_BUCKET,
	TOOL_EYEDROPPER,
	TOOL_HAND, TOOL_ZOOM,
	TOOL_WAND, TOOL_MAG_LASSO, TOOL_OBJECT_SELECT, TOOL_QUICK_SELECT,
	TOOL_SPOT_HEALING, TOOL_REMOVE, TOOL_HEALING, TOOL_CLONE_STAMP,
	TOOL_BLUR, TOOL_SHARPEN, TOOL_SMUDGE,
	TOOL_DODGE, TOOL_BURN, TOOL_SPONGE,
	TOOL_ROTATE_VIEW,
	TOOL_TYPE, TOOL_TYPE_VERT, TOOL_TYPE_MASK,
	TOOL_SHAPE_RECT, TOOL_SHAPE_ELLIPSE, TOOL_SHAPE_TRIANGLE, TOOL_SHAPE_POLYGON, TOOL_SHAPE_STAR, TOOL_SHAPE_LINE, TOOL_SHAPE_CUSTOM,
	TOOL_SHAPE_FLOWER, TOOL_SHAPE_RING, TOOL_SHAPE_SPIRAL, TOOL_SHAPE_WAVE, /* in the order of ShapeKind, from TOOL_SHAPE_RECT */
	TOOL_PEN, TOOL_PEN_FREEFORM, TOOL_PEN_ADD, TOOL_PEN_DEL, TOOL_PEN_CONVERT, TOOL_PATH_SEL, TOOL_DIRECT_SEL,
	TOOL_FEATHER_ERASER, TOOL_BLEND_ERASER,
	TOOL_MEDIA, /* the pencils and watercolors of the Paint mode: Session.media says which */
	TOOL_COUNT
} Tool;

static inline bool tool_is_eraser(Tool t) {
	return t == TOOL_ERASER || t == TOOL_FEATHER_ERASER || t == TOOL_BLEND_ERASER;
}

/* What it draws follows the pointer: it needs every point of the way, not just the last one. */
static inline bool tool_draws_freehand(Tool t) {
	return t == TOOL_BRUSH || t == TOOL_PENCIL || t == TOOL_MEDIA || tool_is_eraser(t) || t == TOOL_LASSO || t == TOOL_QUICK_SELECT || t == TOOL_PEN_FREEFORM
		|| (t >= TOOL_SPOT_HEALING && t <= TOOL_SPONGE);
}

enum { MEDIA_PENCIL, MEDIA_SHADE, MEDIA_WATER, MEDIA_WASH, MEDIA_SUGI_LINE, MEDIA_SUGI_COLOR, MEDIA_COUNT };

const char *tool_name(Tool t);
const char *tool_icon(Tool t);   /* PhotoCraft icon id (assets/icons/<id>.svg) */
const char *tool_key(Tool t);    /* shortcut letter */

typedef struct { Document doc; uint64_t id; int64_t bytes; char label[64]; } HistState;
#define HIST_MIN_LEVELS 6
typedef struct { Document *doc; char name[64]; } HistSnapshot;

#define HISTORY_STATES 50
#define MAX_SNAPSHOTS 8

/* Platform services the app injects (PhotoCraft's `Services`): dialogs live in the UI. */
typedef struct {
	bool (*pick_open_path)(void *app, wchar_t *out, int cap);
	bool (*pick_save_path)(void *app, wchar_t *out, int cap, const char *suggested_name, bool flat);
	void (*new_document_dialog)(void *app);
	void (*message)(void *app, const char *title, const char *text);
	bool (*rasterize_text)(void *app, const TextData *td, float doc_dpi, uint8_t **out_rgba, int *out_w, int *out_h, int *out_x, int *out_y);
	/* The font's glyph outlines as a path (plat_text_glyphs_win32.c), for Text to Vectors. */
	bool (*text_glyph_path)(void *app, const TextData *td, float doc_dpi, PathData *out);
	void *app;
	bool polls; /* a window that polls: saves and layer effects finish after the command (session_save_poll, session_fx_later_poll) */
} Services;

#define FX_CLIP_PATS (FX_MAX_EFFECTS * 2)

typedef struct Session {
	Document *doc;          /* NULL: start screen */
	HistState hist[HISTORY_STATES];
	int nhist, hist_pos;
	int saved_pos;          /* the state the file on disk holds, or -1 when no state matches it */
	/* history_group_begin/end: every push inside a group after the first amends that first step */
	int hist_group_depth, hist_group_step;
	uint32_t edit_serial;   /* bumps on every history push and restore: cached views of layers check it */
	struct TfChain *tf_chain; /* engine_transform.c: the layers before a run of committed transforms */
	bool modified;
	bool saving;            /* engine_save.c: a worker is writing a snapshot; modified stays set until it is done */
	bool save_ok;           /* how the last one ended */
	CompCache cache;
	Services sv;

	float fg[4], bg[4];
	Tool tool;
	BrushSettings brush, pencil, eraser;
	BrushSettings feather_eraser, blend_eraser;
	BucketOptions bucket;
	GradientOptions grad;
	SelOp sel_op;
	bool sel_aa;
	bool sample_all;        /* eyedropper: All Layers */
	bool move_auto_select;
	bool move_auto_select_group; /* Move > Auto-Select: false = Layer, true = Group */
	int jpeg_quality;

	char status[256];
	double lock_warn_ms;
	char lock_warn_msg[128];

	/* interaction in progress */
	bool dragging;
	Tool drag_tool;
	double ax, ay, px, py;  /* anchor and last pointer, document coords */
	StrokeRenderer stroke;
	SymmetryConfig symmetry;
	Surface move_pre, move_sel_pre;
	bool move_pre_ok;       /* move_pre holds this drag's pixels; a marquee drag takes none to restore */
	bool move_has_sel;
	bool move_group;        /* the Move drag moves a set: several selected layers or a group's */
	bool move_marquee;      /* Move drag on empty space draws a marquee to multi-select layers */
	bool move_marquee_whole; /* Alt+drag: the marquee takes only layers fully inside it */
	bool move_marquee_add;  /* Shift held when starting Move marquee: add to current selection */
	int *move_idx, move_n;  /* that set's layers holding content, by index (fixed during the drag) */
	int *move_base;         /* that set's ox, oy at press (2 per layer): a retained offset stays */
	int move_old_ox, move_old_oy; /* active layer ox, oy at press for a single-layer move */
	int move_dx, move_dy;
	Rect move_src;          /* tile bounds of the moving layer at press (no-selection move) */
	Rect move_last;         /* region the last move step repainted */
	SelOp drag_op;          /* selection op chosen by the modifiers at press */
	bool has_last_paint;    /* Shift-click draws a line from here */
	double last_paint_x, last_paint_y;
	float *lasso;           /* xy pairs */
	int nlasso, caplasso;
	float *mag_preview;     /* live Livewire curve from last anchor to cursor (xy pairs) */
	int nmag_preview;
	float mag_width;        /* Magnetic Lasso edge detection radius (px) */
	float mag_contrast;     /* Magnetic Lasso edge contrast sensitivity (1..100%) */
	float mag_frequency;    /* Magnetic Lasso auto-fastening rate (1..100) */
	bool poly_active;       /* polygonal lasso: points placed, waiting for close */
	Rect damage;            /* union since the UI last looked; for overlay redraws */
	bool sel_changed;
	bool mask_edit;         /* painting goes to the active layer's mask instead of its pixels */
	uint64_t auto_layer_id; /* the layer this drag made to paint on (can_edit_pixels); a cancel removes it */
	int auto_raster_pos;    /* history state before a Smart Object auto-rasterize still owed to this action, or -1 */
	bool auto_raster_was_modified; /* s->modified before it, so an action that never happened leaves the file clean */

	/* clipboard (engine_clip.c) */
	double paste_cx, paste_cy; /* where a paste centres when there is no selection: the app sets the view centre */
	uint32_t clip_seq;      /* clipboard sequence number after our last copy */
	int clip_x, clip_y;     /* document position of that copy, for Paste in Place */
	Fx clip_layer_fx;       /* layer effects captured on Copy/Cut for Paste */
	bool has_clip_layer_fx;
	ColorGrade color_grade; /* Copy Color Grade / Match Palette clipboard (works across documents) */

	/* M1 everyday tools + edit/select commands */
	WandOptions wand;
	bool ai_sample_all;     /* AI Object Select / Select Subject: false = active layer only (default), true = all layers */
	PatternTile custom_pat;
	int last_fill_kind;
	float last_fill_opacity, last_fill_scale, last_fill_angle;
	BlendMode last_fill_mode;
	bool last_fill_preserve;
	float last_stroke_width, last_stroke_opacity;
	int last_stroke_pos;
	BlendMode last_stroke_mode;
	bool fade_eligible;      /* Edit > Fade applies to the last history step */
	bool fade_arm;           /* an op recorded a fade source: the next history push becomes eligible */
	Surface fade_orig;
	uint64_t fade_layer_id;
	bool fade_mask;
	bool has_clip_fx;
	Fx clip_fx;
	DocPattern clip_fx_pats[FX_CLIP_PATS];
	int n_clip_fx_pats;
	DocPattern clip_layer_fx_pats[FX_CLIP_PATS]; /* the patterns clip_layer_fx paints */
	int n_clip_layer_fx_pats;
	Layer *clip_layers;      /* CoW layer/group clipboard for Ctrl+C / Ctrl+V */
	int clip_nlayers;

	/* M3 retouch & view state */
	BrushSettings retouch_brush;
	int media;                              /* the brush of TOOL_MEDIA */
	BrushSettings media_brush[MEDIA_COUNT]; /* size and opacity (its density), and whether pressure counts (pressure_size) */
	struct MediaStroke *media_stroke;
	bool has_clone_src;
	double clone_src_x, clone_src_y;
	double clone_anchor_x, clone_anchor_y;
	bool clone_has_anchor;
	bool clone_aligned;
	int clone_sample_mode;  /* 0: Current Layer, 1: Current & Below, 2: All Layers */
	int spot_type;          /* 0: Content-Aware, 1: Create Texture, 2: Proximity Match */
	bool retouch_sample_all;
	int dodge_range;        /* 0: Shadows, 1: Midtones, 2: Highlights */
	float dodge_exposure;   /* 0.01..1.0 */
	bool dodge_protect;
	bool sponge_saturate;
	bool sponge_vibrance;
	float focus_strength;   /* 0.01..1.0 */
	bool focus_protect;
	float smudge_strength;  /* 0.01..1.0 */
	bool smudge_finger;
	BlendMode smudge_mode;
	void *retouch_ctx;

	/* M3 panels: snapshots & channels */
	HistSnapshot snaps[MAX_SNAPSHOTS];
	int nsnaps, active_snap;
	bool chan_rgb_vis[3];
	int active_channel; /* -1 RGB, 0..2 R/G/B, -2 layer mask, >=100 alpha 100+i */

	/* FE3 Quick Selection */
	float quick_size;
	bool quick_sample_all;
	float *quick_pts;
	int quick_npts, quick_cap;

	/* FE5 Pen tilt/rotation */
	float pen_tilt_x, pen_tilt_y, pen_rotation;

	/* Live gradient drag preview */
	uint64_t grad_prev_id;
	bool grad_prev_new;
	int grad_prev_active;
	FxGradient grad_prev_saved;
} Session;

void session_init(Session *s, Services sv);
void session_set_document(Session *s, Document *d, const char *label);
void session_lock_warn(Session *s, const char *msg);
void session_close_document(Session *s);
void session_new_document(Session *s, int w, int h, int bg_kind /* 0 white, 1 black, 2 transparent, 3 background colour */, const char *name);
bool session_open_path(Session *s, const wchar_t *path);
bool session_save_path(Session *s, const wchar_t *path); /* returns when the file is written */
/* File > Save, Save As, Export, Save a Copy: at once, the file is written in the background (engine_save.c). */
bool session_save_start(Session *s, const wchar_t *path, bool copy);
bool session_save_poll(Session *s);
void session_save_finish(Session *s);
bool session_saving(const Session *s);
const wchar_t *session_save_target(const Session *s);
bool doc_save_snapshot(Document *d, const wchar_t *path, int quality, char *err, size_t cap); /* any thread; d is a doc_clone */

void history_push(Session *s, const char *label);
void history_amend(Session *s); /* the newest step takes the document as it is now (one action, one step) */
/* Everything pushed between begin and end becomes one history step (an LLM call is one undo).
 * end relabels that step when label is not NULL; groups nest. */
void history_group_begin(Session *s);
void history_group_end(Session *s, const char *label);
bool history_undo(Session *s);
bool history_redo(Session *s);
void history_jump(Session *s, int pos);
bool history_new_snapshot(Session *s, const char *name);
void history_select_snapshot(Session *s, int idx);
void history_delete_snapshot(Session *s, int idx);

void session_invalidate(Session *s, Rect r);
/* engine_inval.c: invalidation by set of tiles */
/* The view may show a layer from its recipe or small copies while its pixels are computed (doc_recipe.h): marks the ones
 * whose pixels are there now to be drawn from them. True: something was. */
bool session_pixels_poll(Session *s);
bool session_pixels_pending(const Session *s);
void session_invalidate_layer(Session *s, const Layer *l);   /* every composite tile the layer can affect */
Rect move_shown_rect(const Session *s, int dx, int dy);
void session_invalidate_diff(Session *s, const Document *a, const Document *b); /* where two snapshots differ */
void session_set_tool(Session *s, Tool t);
bool session_lasso_pop_point(Session *s);
BrushSettings *session_brush(Session *s);   /* settings of the current painting tool, or NULL */

/* Pointer input in document coordinates. mods: bit0 shift, bit1 ctrl, bit2 alt. */
enum { KMOD_SHIFT = 1, KMOD_CTRL = 2, KMOD_ALT = 4 };
void tool_down(Session *s, double x, double y, float pressure, int mods);
void tool_move(Session *s, double x, double y, float pressure, int mods);
void tool_up(Session *s, double x, double y, int mods);
void tool_double_click(Session *s, double x, double y);
void tool_cancel(Session *s);
SelOp sel_op_for_mods(Session *s, int mods);

/* ---- commands ---- */
typedef struct {
	const char *id;
	const char *label;
	const char *shortcut; /* display text */
	void (*run)(Session *s);
	bool (*enabled)(Session *s);
} Command;

/* engine_clip.c */
void cmd_copy(Session *s);
void cmd_copy_merged(Session *s);
void cmd_cut(Session *s);
void cmd_paste(Session *s);
void cmd_paste_in_place(Session *s);
bool cmd_can_copy(Session *s);
bool cmd_can_cut(Session *s);
bool cmd_can_paste(Session *s);

extern const Command COMMANDS[];
extern const int COMMAND_COUNT;
extern const Command EXTRA_COMMANDS[];
extern const int EXTRA_COMMAND_COUNT;
const Command *cmd_find(const char *id);
bool cmd_enabled(Session *s, const char *id);
bool cmd_run(Session *s, const char *id);

/* engine_image.c (UX1 & shared crop/transform helpers) */
typedef enum { EXT_BACKGROUND, EXT_FOREGROUND, EXT_WHITE, EXT_BLACK, EXT_GRAY, EXT_TRANSPARENT } ExtColorKind;
typedef enum { TRIM_TRANSPARENT, TRIM_TOP_LEFT, TRIM_BOTTOM_RIGHT } TrimBasedOn;

void engine_bake_offset(const Document *d, Layer *l);
void engine_bake_all_offsets(Document *d);
void session_resize_cache(Session *s);
bool session_crop_rect(Session *s, Rect r, bool delete_pixels, bool keep_background, const char *label);
bool engine_crop_with_angle(Session *s, Rect r, double frame_deg_cw, bool delete_pixels, InterpMode interp);
const char *engine_persp_crop_refusal(const Document *d);
bool engine_perspective_crop(Session *s, const double corners[4][2], double opt_w, double opt_h, float opt_dpi, InterpMode interp, char *err, size_t err_cap);
bool session_image_size(Session *s, int nw, int nh, float dpi, bool resample, ResampleMode mode, bool scale_styles);
bool session_canvas_size(Session *s, int nw, int nh, int ax, int ay, ExtColorKind ext);
bool session_rotate_canvas_90(Session *s, int turns_cw);
bool session_rotate_canvas_arbitrary(Session *s, double deg_cw, InterpMode interp);
bool session_trim(Session *s, TrimBasedOn based, bool top, bool bottom, bool left, bool right);
bool session_reveal_all(Session *s);
bool session_convert_mode(Session *s, ColorMode mode);
bool session_convert_depth(Session *s, SampleType depth);

/* engine_transform.c (TO2 Free Transform & Edit > Transform) */
typedef enum { TF_FREE, TF_SCALE, TF_ROTATE, TF_SKEW, TF_DISTORT, TF_PERSPECTIVE } TransformMode;

bool engine_transform_can_start(const Session *s, char *err, size_t err_cap);
void engine_warm_bounds(const Document *d);
/* engine_mask_warp.c: a G8 mask (layer offset ox, oy) through h for a preview, nearest, into out (computed within clip) */
void engine_warp_mask_fast(const Surface *src, const Homography *h, int ox, int oy, Rect clip, Surface *out);
Rect engine_transform_bounds(const Document *d, const Layer *l);
Rect engine_fill_transform_bounds(const Document *d, const Layer *l);
void engine_transform_split_selected(const Surface *src, const Surface *sel, Surface *lifted, Surface *rest);
bool engine_transform_apply_quad(Session *s, const double src_rect[4], const double quad[4][2], InterpMode interp, const char *label);
bool engine_transform_apply_quad_layers(Session *s, const int *idx, int n, const double src_rect[4], const double quad[4][2],
	InterpMode interp, const char *label);
bool engine_transform_flip_rotate_layer(Session *s, bool flip_h, bool flip_v, double rot_deg_cw, const char *label);
/* Auto-commit chains: when the last history step is a transform of these same layers, reopening
 * puts their pixels from before the first transform back (no history step) and hands out that
 * frame and the quad they were committed to, so the next commit resamples the originals once
 * instead of resampling a resample. Abort puts the committed result back (cancel, undo). */
bool engine_transform_chain_resume(Session *s, const int *idx, int n, double rect[4], double quad[4][2]);
void engine_transform_chain_abort(Session *s);
void engine_transform_chain_drop(Session *s);
void engine_transform_chain_settle(Session *s);

/* engine_transform_layer.c: one layer, off the session (a job may call these, except text_prepare) */
typedef struct { uint8_t *rgba; int w, h, x, y; } TextBitmap; /* drawn glyphs: straight RGBA8, placed at x, y */
void engine_transform_ensure_alpha(const Document *d, Layer *l);
void engine_transform_text_prepare(Session *s, Layer *l, const Homography *h, TextBitmap *out);
Rect engine_transform_warp_layer(const Document *d, Layer *l, const Homography *h, InterpMode interp, bool sel, TextBitmap *text);
uint64_t engine_transform_warp_cost(const Layer *l, const Homography *h);

/* A commit off the UI thread: prepare and finish on the UI thread, run on any. NULL from prepare:
 * a whole-pixel move or a refusal, which engine_transform_apply_quad_layers handles at once. */
typedef struct TfBgWork TfBgWork;
TfBgWork *engine_transform_bg_prepare(Session *s, const int *idx, int n, const double src_rect[4],
	const double quad[4][2], InterpMode interp, const char *label);
void engine_transform_bg_run(TfBgWork *w);
bool engine_transform_bg_finish(Session *s, TfBgWork *w);
void engine_transform_bg_free(TfBgWork *w);
bool engine_transform_bg_done(const TfBgWork *w);
float engine_transform_bg_progress(const TfBgWork *w);
void engine_transform_bg_cancel(TfBgWork *w);
/* S2: live Layer.xf background bake */
void engine_xf_bake_start(Session *s, int idx);
void engine_xf_bake_poll(Session *s);
void engine_xf_bake_wait(Session *s);
bool engine_bg_bake_pending(void);
bool engine_xf_bake_running(void); /* a live transform's pixels are still being baked on a worker */ /* a live-transform bake or a group-effects rebuild has not landed yet */
void session_tile_mem_note(const Session *s, char *out, size_t cap);
/* T5.2: Background ancestor group FX rebuild after Move */

/* Layer panel operations that take arguments (the panel calls these). */
void layer_set_visible(Session *s, int index, bool visible);
void layer_set_opacity(Session *s, int index, float opacity, bool commit);
void layer_set_fill(Session *s, int index, float fill, bool commit);
void layer_set_blend(Session *s, int index, BlendMode m);
void layer_select(Session *s, int index);
/* Painting, fills and filters go to l's mask (mask_edit is only a wish: the layer may have none). */
bool session_paints_mask(const Session *s, const Layer *l);
/* The Channels panel's selected row, with a stale choice dropped: the mask row (-2) only while the
 * active layer has a mask, an alpha row (100+i) only while channel i exists; else -1 (RGB). */
int session_active_channel(const Session *s);
void layer_rename(Session *s, int index, const char *name);
void layer_reorder(Session *s, int from, int to);
void layer_reorder_selected(Session *s, int slot);
void layer_toggle_lock(Session *s, int index, int which /* 0 transparent, 1 pixels, 2 position, 3 all */);
void layer_unlock_all(Session *s, int index);

/* Layer masks: grayscale coverage in the layer's pixel space, 1 = shown. */
void layer_add_mask(Session *s, bool hide_all);
void layer_delete_mask(Session *s);
void layer_apply_mask(Session *s);
void layer_toggle_mask(Session *s);

/* Adjustment layers (adjust.h): inserted above the active layer and edited live. */
void layer_new_adjustment(Session *s, AdjustKind kind);
void layer_new_adjustment_with(Session *s, const Adjust *a);
bool engine_adjust_pixels(Session *s, const Adjust *a, const char *label, char *err, size_t err_cap);
void layer_adjust_set(Session *s, int index, const Adjust *a, bool commit);
typedef enum { MASK_FROM_GRAY, MASK_FROM_GRAY_INVERTED, MASK_FROM_ALPHA } MaskFrom;
/* Writes src's coverage (its gray, its gray inverted, or its alpha) over r of a mask, one tile at a
 * time: no document-sized buffer to run out of memory on. */
void engine_mask_from(Surface *mask, const Surface *src, Rect r, MaskFrom from);
void layer_new_fill(Session *s, FillKind kind, const float rgba[4], const FxGradient *grad, int pat_kind, float pat_scale, float pat_angle);
void layer_fill_set(Session *s, int index, const Layer *src_fill, bool commit);
void layer_fill_translate(Layer *l, int dx, int dy);
void layer_fill_transform(Layer *l, const Homography *h);
bool session_tone_shadows_highlights(Session *s, const ShadowsHighlightsParams *p);
bool session_tone_hdr_toning(Session *s, const HdrToningParams *p);
bool session_tone_match_color(Session *s, const MatchColorParams *p);
bool session_tone_replace_color(Session *s, const ReplaceColorParams *p);
bool session_tone_equalize(Session *s);
bool session_puppet_warp(Session *s, const PuppetWarpParams *p);
bool session_mesh_warp(Session *s, const float cp[16][2]);
void layer_set_color_tag(Session *s, int idx, uint8_t tag);
bool session_copy_color_grade(Session *s);
bool session_apply_color_grade(Session *s, const ColorGrade *grade, ColorMatchMode mode,
	float luminance, float intensity, float fade, float palette_smooth, bool neutralize);

/* Layer effects (engine_fx.c): edited live and rebuilt when the layer's shape or style changes. */
void session_refresh_layer_fx(Session *s, Layer *l);
/* the layer's own effects only, not its parent groups' (a caller moving several layers refreshes
 * those once, with session_refresh_parents_fx) */
bool engine_layer_has_fx(const Layer *l);
void engine_brush_add(Session *s, StrokePoint p); /* one pointer sample of the stroke in s->stroke */
void engine_brush_up(Session *s);
void session_refresh_layer_fx_own(Session *s, Layer *l);
void session_refresh_parents_fx(Session *s, const int *idx, int n);
void session_refresh_ancestor_group_fx(Session *s, uint64_t parent_id);
void session_refresh_all_fx(Session *s);
void session_fx_settle(Session *s); /* before something reads the finished picture: waits for effects still being built */
void session_fx_settle_layers(Session *s, const int *idx, int n);
void session_fx_settle_range(Session *s, int lo, int hi);
void session_fx_settle_visible(Session *s);
void session_refresh_fx_but(Session *s, const uint8_t *keep);
uint64_t session_fx_group_fp(const Document *d, uint64_t gid); /* everything a group's effects follow */
uint8_t *session_fx_movable(const Session *s, Rect area, bool cut);
void session_fx_moved(Session *s, uint8_t *keep, int dx, int dy);
bool layer_fx_needs_rebuild_on_move(const Document *d, const Layer *l);
void layer_fx_set(Session *s, int index, const Fx *fx, bool commit);
void layer_fx_clear(Session *s, int index);
void layer_fx_toggle_all(Session *s, int index);
void layer_fx_toggle_one(Session *s, int index, int effect_index);
void fx_pats_keep(const Document *d, const Fx *fx, DocPattern *arr, int *n);
void fx_pats_give(Document *d, const DocPattern *arr, int n);
bool layer_fx_copy(Session *s, int index);
bool layer_fx_paste(Session *s, int index);
bool layer_fx_scale(Session *s, int index, float factor);
bool layer_fx_create_layers(Session *s, int index);
void doc_fx_hide_all(Session *s, bool hide);
void doc_set_global_light(Session *s, float angle, float altitude, bool commit);
int doc_group_span(const Document *d, int idx);
int layer_new_group(Session *s, const char *name, BlendMode blend, float opacity, bool from_active);
bool layer_ungroup(Session *s, int idx);
bool layer_merge_group(Session *s, int idx);
bool layer_rasterize_style(Session *s, int idx);
bool layer_group_duplicate(Session *s, int idx);
bool layer_group_delete(Session *s, int idx);
bool layer_group_reorder(Session *s, int from, int to);
bool layer_move_into_group(Session *s, int from, int group_idx);
void layer_move_selected_into_group(Session *s, int group_idx);
/* Move tool (engine_move_commit.c): a layer shown shifted by (ox, oy) gets its pixels, mask, effect planes
 * and vector origin translated once and the offset cleared; a group's layers all take one offset;
 * what a group's move can change. */
void layer_commit_offset(Session *s, Layer *l);
/* Several selected layers (engine_group.c). The active layer is always selected; Ctrl-click
 * toggles, Shift-click selects the run from the active layer; layer_select selects one again, and
 * anything else that makes another layer active does too. */
bool layer_is_selected(const Document *d, int i);
int layer_selected_count(const Document *d);
void layer_select_toggle(Session *s, int i);
void layer_select_range(Session *s, int i);
void layer_select_keep(Session *s, int i);   /* a press on a row already among several keeps them */
bool layer_in_move_set(const Document *d, int k); /* selected, or inside a selected group */
int layer_pick_at(const Document *d, int px, int py); /* auto-select: locked/hidden clicked through */
int layer_select_in_rect(Session *s, Rect box, bool add, bool pick_group, bool whole);
Rect move_set_bounds(const Document *d, const int *idx, int n);
int layer_delete_selected(Session *s);       /* layers deleted; 0: not several selected */
int layer_group_selected(Session *s);        /* the new group's index; -1: not several selected */
/* After a layer lands at index i in the list: it joins the group it was dropped into (the row
 * above is an open group, or a layer in one), or leaves one; a drop under a closed group's row
 * goes below its contents. Returns the layer's index. */
int layer_settle_parent(Document *d, int i);
int fx_find_kind(const Fx *fx, FxKind kind);
FxEffect *fx_ensure_kind(Fx *fx, FxKind kind);
void fx_remove_kind(Fx *fx, FxKind kind);

void swap_colors(Session *s);
void default_colors(Session *s);

bool session_has_doc(const Session *s);
bool session_can_edit_pixels(Session *s, const char *what);
/* as session_can_edit_pixels, but for a tool that changes pixels already there (eraser, retouch):
 * on a layer without paintable pixels it refuses instead of painting on a new layer above */
bool session_can_edit_existing_pixels(Session *s, const char *what);
Layer *session_edit_begin(Session *s, Layer *stand);
void session_edit_end(Session *s, const Layer *t);
void session_status(Session *s, const char *fmt, const char *arg);
void session_record_fade(Session *s, const Layer *l, const Surface *orig, bool is_mask);

/* engine_clip.c */
void cmd_paste_into(Session *s);
void cmd_paste_outside(Session *s);
bool layer_duplicate_selected(Session *s);

/* engine_select.c */
bool sel_push_if_changed(Session *s, const char *label);
void engine_select_reselect(Session *s);
void engine_select_expand(Session *s, float radius);
void engine_select_contract(Session *s, float radius, bool canvas_bounds);
void engine_select_border(Session *s, float width);
void engine_select_smooth(Session *s, float radius);
void engine_select_feather(Session *s, float radius, bool canvas_bounds);
void engine_select_grow(Session *s, float tolerance);
void engine_select_similar(Session *s, float tolerance);
void engine_select_color_range(Session *s, const ColorRangeOptions *o);
void engine_select_subject(Session *s);
void engine_ai_prewarm(void);
Rect op_select_subject(Document *d, SelOp op, bool aa);
Rect op_object_select_box(Document *d, Rect box, SelOp op, bool aa);
Rect op_object_select_point(Document *d, int sx, int sy, SelOp op, bool aa);
Rect op_select_subject_cached(Document *d, const CompCache *cache, bool all_layers, SelOp op, bool aa);
Rect op_object_select_box_cached(Document *d, const CompCache *cache, bool all_layers, Rect box, SelOp op, bool aa);
Rect op_object_select_point_cached(Document *d, const CompCache *cache, bool all_layers, int sx, int sy, SelOp op, bool aa);

typedef struct AiBgWork AiBgWork;
AiBgWork *engine_ai_bg_prepare(Session *s, int kind, Rect box, int px, int py, SelOp op, bool aa);
void engine_ai_bg_run(AiBgWork *w);
bool engine_ai_bg_done(const AiBgWork *w);
bool engine_ai_bg_finish(Session *s, AiBgWork *w);
void engine_ai_bg_free(AiBgWork *w);
bool engine_save_selection(Session *s, const char *name, int channel_idx, int op);
bool engine_load_selection(Session *s, int channel_idx, bool invert, SelOp op);
bool engine_select_refine(Session *s, const RefineParams *p, int output_mode);

/* engine_edit.c */
void engine_fill_advanced(Session *s, int kind, const float color[4], float opacity, BlendMode mode, bool preserve_alpha, float pat_scale, float pat_angle);
void engine_stroke_selection(Session *s, float width, int position, const float color[4], float opacity, BlendMode mode, bool preserve_alpha);
void engine_define_pattern(Session *s);

/* engine_filter.c */
bool engine_filter_target_rect(const Session *s, FilterKind k, Rect *out_r, bool *out_masked);
bool engine_filter_apply(Session *s, const FilterExParams *pin, bool push_hist, char *err, size_t err_cap);
bool engine_filter_apply_gallery(Session *s, const GalleryStack *st, bool push_hist, char *err, size_t err_cap);
bool engine_can_fade(const Session *s);
void engine_fade_preview(Session *s, float opacity, BlendMode mode);
void engine_fade_commit(Session *s, float opacity, BlendMode mode);
void engine_fade_cancel(Session *s);
void engine_purge(Session *s, int what);

/* engine_retouch.c */
bool engine_is_retouch_tool(Tool t);
bool engine_retouch_down(Session *s, double x, double y, float pressure, int mods);
void engine_retouch_move(Session *s, double x, double y, float pressure, int mods);
void engine_retouch_up(Session *s, double x, double y, int mods);
void engine_retouch_cancel(Session *s);

/* engine_smart.c (EN4 Smart Objects & Smart Filters) */
void smart_rebuild_layer(const Document *d, Layer *l);
void smart_rebuild_layer_force(const Document *d, Layer *l);
bool smart_rebuild_layer_roi(const Document *d, Layer *l, Rect dirty_roi);
bool layer_smart_set_filter_mask(Session *s, int idx, int f_idx, const Surface *mask);
bool smart_render_below_filter(const Document *d, const Layer *l, int f_idx, Surface *out);
void layer_smart_offset(Layer *l, int dx, int dy);
bool layer_smart_after_move(const Document *d, Layer *l);
void layer_smart_warp(const Document *d, Layer *l, const Homography *h, InterpMode interp);
bool layer_smart_transform_quad(Session *s, Layer *l, const double src_rect[4], const double quad[4][2]);
bool layer_smart_transform_quad_ex(Session *s, Layer *l, const double src_rect[4], const double quad[4][2], InterpMode interp);
bool layer_convert_to_smart(Session *s, int idx);
bool layer_new_smart_via_copy(Session *s, int idx);
bool layer_smart_reset_transform(Session *s, int idx);
bool layer_rasterize_smart(Session *s, int idx);
/* An action that needs pixels (paint, fill, clear, invert...) rasterizes the active Smart Object
 * first, as its own "Rasterize Smart Object" step, instead of refusing (Rob's rule: no prompt).
 * Not on its mask, and not when the layer or a parent group is locked. */
bool session_can_auto_rasterize(const Session *s);
bool session_auto_rasterize(Session *s);
/* Keeps the rasterize when the action made a history step of its own, otherwise gives it back:
 * a cancelled or empty stroke and a command that refused leave the Smart Object as it was. */
void session_auto_raster_settle(Session *s, bool force_drop);
bool session_open_as_smart_object(Session *s, const wchar_t *path);
bool layer_smart_replace_contents(Session *s, int idx, const wchar_t *path); /* keeps transform, filters, filter mask */
bool smart_load_image(const wchar_t *path, const Document *ref_doc, SmartData **out_sd);
/* engine_smart_contents.c: layered contents, Edit Contents */
bool smart_load_contents(const wchar_t *path, const Document *ref, SmartData **out);
bool layer_smart_update_from_file(Session *s, uint64_t layer_id, const wchar_t *path);
bool layer_smart_write_edit_file(Session *s, int idx, wchar_t *path, size_t cap);
bool layer_convert_selection_to_smart(Session *s); /* a group or several layers, kept as layers inside */
bool layer_smart_convert_to_layers(Session *s, int idx);
void engine_doc_translate(Document *d, int dx, int dy); /* every layer, mask and the selection (engine_image.c) */
bool layer_smart_export_contents(Session *s, int idx, const wchar_t *path);
bool layer_smart_add_filter(Session *s, int idx, int kind, const char *name, const void *params_ex, size_t params_sz);
bool layer_smart_set_filter(Session *s, int idx, int f_idx, const void *params_ex, size_t params_sz);
bool layer_smart_set_filter_blend(Session *s, int idx, int f_idx, BlendMode blend, float opacity);
bool layer_smart_toggle_filter(Session *s, int idx, int f_idx);
bool layer_smart_toggle_all_filters(Session *s, int idx);
bool layer_smart_delete_filter(Session *s, int idx, int f_idx);
bool layer_smart_clear_filters(Session *s, int idx);
bool layer_smart_delete_filter_mask(Session *s, int idx);
bool layer_smart_toggle_filter_mask(Session *s, int idx);
bool layer_smart_preview_filter(Session *s, int idx, int *f_idx_io, int kind, const char *name, const void *params_ex, size_t params_sz);
void layer_smart_preview_cancel(Session *s, int idx, int f_idx, bool is_new, const void *restore_params, size_t params_sz);

/* engine_vector.c (TO7 Type, TO8 Shapes, TO9 Pen + Paths) */
void text_translate(TextData *td, double dx, double dy);
void text_apply_homography(TextData *td, const Homography *h);
void layer_text_draw(Session *s, const TextData *td, TextBitmap *out);
Rect layer_text_write(Layer *l, TextBitmap *tb);
Rect layer_text_rebuild(Session *s, Layer *l); /* returns the area whose pixels changed */

/* M2 Type commands (engine_text_cmds.c): each changes the active text layer in one history step. */
bool text_set_box(Session *s, bool paragraph);
bool text_set_orientation(Session *s, bool vertical);
bool text_set_warp(Session *s, int style, float bend, float h_dist, float v_dist);
bool text_insert_lorem(Session *s, size_t at, bool have_at);
int text_find_replace_all(Session *s, const char *find, const char *repl, int *out_count);
const char *text_lorem(void);
bool text_to_work_path(Session *s);
bool text_to_shape(Session *s);
bool layer_new_text(Session *s, const TextData *td);
bool layer_text_set(Session *s, int idx, const TextData *td, bool commit);
uint64_t layer_text_begin(Session *s, const TextData *td);
void layer_text_discard(Session *s, uint64_t layer_id);
void layer_text_commit(Session *s, uint64_t layer_id, const char *label);
bool layer_rasterize_text(Session *s, int idx);
void layer_shape_rebuild(const Document *d, Layer *l);
bool layer_shape_after_move(const Document *d, Layer *l, int dx, int dy, uint64_t old_ver);
bool layer_new_shape(Session *s, const ShapeData *sd, const char *name);
bool layer_shape_begin(Session *s, const ShapeData *sd, const char *name); /* the same while it is being drawn: no step in History */
bool layer_shape_set(Session *s, int idx, const ShapeData *sd, bool commit); /* the layer's shapes become these; only what changed is drawn again */
bool layer_shape_put(Session *s, int idx, const ShapeData *sd, const char *step); /* step: the name in History, NULL while a drag goes on */
bool layer_rasterize_shape(Session *s, int idx);
int doc_add_path(Session *s, const char *name);
bool doc_delete_path(Session *s, int p_idx);
bool doc_drop_path(Session *s, int p_idx); /* no step in History */
bool path_add_anchor(Session *s, int p_idx, float ax, float ay, float ix, float iy, float ox, float oy, bool has_handles, bool smooth);
bool path_put_anchor(Session *s, int p_idx, float ax, float ay, float ix, float iy, float ox, float oy, bool has_handles, bool smooth); /* no step in History */
bool path_close_subpath(Session *s, int p_idx);
bool path_move_anchor(Session *s, int p_idx, int sub, int pt, float ax, float ay, int handle_mode);
bool path_delete_anchor(Session *s, int p_idx, int sub, int pt);
bool path_to_selection(Session *s, int p_idx, SelOp op, bool aa);
bool path_fill(Session *s, int p_idx);
bool path_stroke(Session *s, int p_idx, float width);
bool selection_to_path(Session *s, float tolerance);
bool path_to_shape_layer(Session *s, int p_idx, int fill_kind, const char *name);
bool selection_to_shape_layer(Session *s, float tolerance);

/* M3 (engine_m3.c): Place/Linked, stack modes, Combine Shapes, locks, matting, duplicate, export. */
bool m3_place(Session *s, const wchar_t *path, bool linked);
bool m3_relink(Session *s, const wchar_t *path);
int m3_refresh_linked(Session *s);
int m3_embed_linked(Session *s, bool all);
bool m3_convert_to_linked(Session *s, const wchar_t *path);
int m3_stack_mode_of(const Session *s); /* the active Smart Object's mode, -1 if none */
bool m3_is_linked(const Layer *l);
bool m3_stack_mode(Session *s, int kind);
bool m3_combine_shapes(Session *s, int op);
bool m3_lock_layers(Session *s, const Locks *lock);
bool m3_defringe(Session *s, float width);
bool m3_remove_matte(Session *s, bool black);
bool m3_duplicate_doc_write(Session *s, bool merged, wchar_t *out, size_t cap); /* the copy, for a second window */
bool m3_export_layer_as(Session *s, const wchar_t *path);
int m3_export_layers_to_dir(Session *s, const wchar_t *dir, bool jpeg, int quality, bool selected_only);

/* M5 (engine_m5.c): Content-Aware Fill over the selection. Returns the pixels rebuilt, 0 on fail. */
bool m5_content_aware_fill(Session *s);

#endif
