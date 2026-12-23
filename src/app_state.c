/* The app's interaction state, named in one place:
 *   overlays   what is drawn above the canvas and owns the pointer where it lies (R2)
 *   gesture    what a press-drag on the canvas is doing: App.gesture (R3)
 *   edit mode  which modal edit (transform, crop, type) sits over the document (R4)
 *   ticks      whether something needs frames while there is no input (R5)
 * Each question has one answer here, so a new overlay, gesture or mode is one line in this file
 * instead of a check to remember in every caller. app_state_describe() prints all four for the
 * F12 HUD, so a screenshot or a trace shows which state the app was in. */
#define PC_MEM_TAG MEM_UI
#include "app.h"
#include "app_drag_view.h"
#include "raster_defer.h"
#include "app_type.h"
#include "gui_dialog.h"
#include "gui_blur_pins.h"
#include <stdio.h>

/* ---------------- overlays ---------------- */

typedef struct {
	const char *name;
	bool (*open)(App *a);
	bool (*at)(App *a, int x, int y); /* NULL: while open it owns the whole window (modal) */
	bool chrome;                      /* drawn over the chrome: redraw it while open and once after */
} Overlay;

static bool dialog_open(App *a) { return a->dialog != 0; }
static bool popup_open(App *a) { return ui_popup_open(&a->ui); }
static bool radial_open(App *a) { return gui_radial_is_open(a); }
static bool menu_open(App *a) { (void)a; return gui_menu_open(); }
static bool flyout_open(App *a) { (void)a; return gui_tools_flyout_open(); }
static bool flyout_at(App *a, int x, int y) { (void)a; return gui_tools_flyout_at(x, y); }
static bool search_open(App *a) { return app_search_is_open(a); }
static bool search_at(App *a, int x, int y) { return app_search_at(a, x, y); }

/* Blur Gallery's pins: while its dialog is open they own the canvas (gui_blur_pins.c) */
static bool blur_pins_open(App *a) { return a->dialog == DLG_FILTER && gui_blur_pins_kind((FilterKind)a->filter); }
static bool blur_pins_at(App *a, int x, int y) { return rect_contains(a->canvas_r, x, y); }

/* Order is only for naming: the first one open (or under the point) is the one reported. */
static const Overlay OVERLAYS[] = {
	{ "blurPins", blur_pins_open,       blur_pins_at,        true },
	{ "dialog",  dialog_open,           NULL,                true },
	{ "popup",   popup_open,            NULL,                true },  /* dropdowns, context menus */
	{ "radial",  radial_open,           NULL,                true },  /* GTA-style radial wheel */
	{ "menu",    menu_open,             NULL,                true },  /* the menu bar's menus */
	{ "popover", gui_opts_popover_open, gui_opts_popover_at, true },  /* options bar: brush, gradient */
	{ "flyout",  flyout_open,           flyout_at,           true },  /* toolbox long-press list */
	{ "search",  search_open,           search_at,           false }, /* Ctrl+F box, drawn with the canvas */
};
#define NOVERLAYS ((int)(sizeof OVERLAYS / sizeof OVERLAYS[0]))

const char *app_overlay_at(App *a, int x, int y) {
	for (int i = 0; i < NOVERLAYS; i++) {
		const Overlay *o = &OVERLAYS[i];
		if (o->open(a) && (!o->at || o->at(a, x, y))) return o->name;
	}
	return NULL;
}

const char *app_overlay_open(App *a) {
	for (int i = 0; i < NOVERLAYS; i++)
		if (OVERLAYS[i].open(a)) return OVERLAYS[i].name;
	return NULL;
}

bool app_overlay_needs_chrome(App *a) {
	for (int i = 0; i < NOVERLAYS; i++)
		if (OVERLAYS[i].chrome && OVERLAYS[i].open(a)) return true;
	return false;
}

bool app_canvas_hover(App *a, int sx, int sy) {
	return a->s.doc && rect_contains(a->canvas_r, sx, sy) && !app_overlay_at(a, sx, sy);
}

/* ---------------- gesture ---------------- */

const char *app_gesture_name(CanvasGesture g) {
	static const char *names[GESTURE_COUNT] = { "none", "tool", "pan", "rotate", "zoom" };
	return (unsigned)g < GESTURE_COUNT ? names[g] : "?";
}

/* ---------------- edit mode ---------------- */

/* Derived from each mode's own state, never stored: there is no copy to fall out of step. */
EditMode app_edit_mode(App *a) {
	if (app_transform_active(a) || app_puppet_active(a)) return EDIT_TRANSFORM;
	if (app_crop_pending(a) || app_persp_crop_pending(a)) return EDIT_CROP;
	if (app_type_editing()) return EDIT_TYPE;
	return EDIT_NONE;
}

const char *app_edit_mode_name(EditMode m) {
	static const char *names[EDIT_COUNT] = { "none", "transform", "crop", "type" };
	return (unsigned)m < EDIT_COUNT ? names[m] : "?";
}

/* Once per frame, before drawing: every mode checks that its document, layer and tool still
 * exist, and commits or drops itself otherwise. Type editing used to check only on its next key
 * or click, so a switched tool or closed document left it live until then. */
void app_edit_sync(App *a) {
	if (a->s.doc) {
		app_transform_sync(a);
		app_puppet_sync(a);
		app_crop_sync(a);
		app_persp_crop_sync(a);
	}
	if (app_type_editing()) type_check_alive(a);
}

/* ---------------- ticks ---------------- */

/* Frames keep coming on the 120 ms timer while this is true (main.c update_ants_timer): marching
 * ants, a drag, background compose/refine, a held toolbox button, stale thumbnails, a job, a
 * background transform commit, the text caret. Anything new that waits on a tick goes here. */
bool app_wants_ticks(App *a) {
	if (defer_fill_busy() || a->s.saving || app_drag_view_pending() || session_pixels_pending(&a->s) || app_rough_view_pending()) return true; /* app_rough_view_poll, session_pixels_poll, app_save_poll */
	Session *s = &a->s;
	if (a->dialog == DLG_COLOR_RANGE) return true;
	if (s->doc && (s->doc->has_selection || s->dragging || s->poly_active ||
		(!a->gpu_canvas_active && (cache_bg_pending(&s->cache) || cache_refine_pending(&s->cache))) ||
		compose_gpu_view_pending(&s->cache))) return true;
	return a->ui_hold || app_later_any() || a->thumbs_pending || a->job_active || app_transform_busy(a) || engine_bg_bake_pending() || app_type_editing() ||
		app_smart_watching(a) || /* app_tick polls the edited contents (redraws only when they changed) */
		(a->ui.tip_live && a->ui.tip_shown != a->ui.tip_cand);
}

/* ---------------- chrome redraw ---------------- */

/* The panels, toolbox, bars and menus are drawn only when something can have changed them (PF2.1);
 * otherwise the frame redraws just the canvas. A missing reason here is UI that never gets drawn,
 * as the flyout was. The first reason is returned so the HUD can say why a frame was not cheap. */
uint64_t app_chrome_active_id(const App *a) {
	const Document *d = a->s.doc;
	return (d && d->active >= 0 && d->active < d->nlayers) ? d->layers[d->active]->id : 0;
}

const char *app_chrome_redraw_reason(App *a, int w, int h) {
	Ui *u = &a->ui;
	uint64_t doc = a->s.doc ? a->s.doc->id : 0;
	if (!a->chrome_valid) return "first";
	if (a->dirty_chrome) return "dirty";
	if (a->chrome_overlay_prev) return "overlay-closed";
	if (w != a->chrome_w || h != a->chrome_h || a->theme != a->chrome_theme) return "window";
	if (a->dialog || app_overlay_needs_chrome(a)) return "overlay";
	if (a->hud) return "hud";
	if (a->job_active) return "job";
	if (a->thumbs_pending) return "thumbs";
	if (u->pressed || u->released || u->down || u->active != 0 || u->wheel != 0.0f) return "pointer";
	if (u->nkeys > 0 || u->nchars > 0 || u->focus != 0) return "keys";
	if (doc != a->chrome_doc_id || a->s.edit_serial != a->chrome_serial) return "document";
	if (a->s.tool != a->chrome_tool) return "tool";
	/* a canvas click (Move Auto-Select, Ctrl+click) changes the layer without touching the panel's
	 * input or the document's serial: without this the Layers panel waited for the pointer to
	 * leave the canvas before it showed (and scrolled to) the new layer */
	if (app_chrome_active_id(a) != a->chrome_active_id ||
		(a->s.doc ? layer_selected_count(a->s.doc) : 0) != a->chrome_nsel) return "layer";
	if (!rect_contains(a->canvas_r, u->mx, u->my) && u->mx > -5000) return "hover";
	return NULL;
}

/* ---------------- temporary tool ---------------- */

/* Before, Alt and the pen's eraser end each kept their own "previous tool", so one could hand back
 * the other's temporary tool, and losing focus with Alt held (Alt+Tab) dropped the flag without
 * giving the tool back: the app came back on the Eyedropper. */
bool app_tool_swap_begin(App *a, ToolSwap kind, Tool t) {
	if (kind == TOOL_SWAP_NONE) return false;
	if (a->tool_swap != TOOL_SWAP_NONE) return a->tool_swap == kind;
	a->tool_swap = kind;
	a->tool_swap_prev = a->s.tool;
	a->tool_swap_to = t;
	if (a->s.tool != t) session_set_tool(&a->s, t);
	return true;
}

void app_tool_swap_end(App *a, ToolSwap kind) {
	if (kind == TOOL_SWAP_NONE || a->tool_swap != kind) return;
	a->tool_swap = TOOL_SWAP_NONE;
	/* the user picked another tool meanwhile: that choice stays */
	if (a->s.tool == a->tool_swap_to) session_set_tool(&a->s, a->tool_swap_prev);
}

static const char *tool_swap_name(ToolSwap k) {
	static const char *names[TOOL_SWAP_COUNT] = { "none", "alt-eyedropper", "pen-eraser" };
	return (unsigned)k < TOOL_SWAP_COUNT ? names[k] : "?";
}

/* ---------------- one line for humans and agents ---------------- */

void app_state_describe(App *a, char *buf, size_t cap) {
	const char *ov = app_overlay_open(a);
	snprintf(buf, cap, "overlay %s  gesture %s  edit %s  swap %s  ticks %s  chrome %s",
		ov ? ov : "none", app_gesture_name(a->gesture), app_edit_mode_name(app_edit_mode(a)),
		tool_swap_name(a->tool_swap), app_wants_ticks(a) ? "on" : "off", a->chrome_reason ? a->chrome_reason : "kept");
}
