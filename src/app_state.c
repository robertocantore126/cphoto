/* The app's interaction state, named in one place (docs/STATE-MACHINES.md):
 *   overlays   what is drawn above the canvas and owns the pointer where it lies (R2)
 *   gesture    what a press-drag on the canvas is doing: App.gesture (R3)
 *   edit mode  which modal edit (transform, crop, type) sits over the document (R4)
 *   ticks      whether something needs frames while there is no input (R5)
 * Each question has one answer here, so a new overlay, gesture or mode is one line in this file
 * instead of a check to remember in every caller. app_state_describe() prints all four for the
 * F12 HUD, so a screenshot or a trace shows which state the app was in. */
#define PC_MEM_TAG MEM_UI
#include "app.h"
#include "app_type.h"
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
static bool menu_open(App *a) { (void)a; return gui_menu_open(); }
static bool flyout_open(App *a) { (void)a; return gui_tools_flyout_open(); }
static bool flyout_at(App *a, int x, int y) { (void)a; return gui_tools_flyout_at(x, y); }
static bool search_open(App *a) { return app_search_is_open(a); }
static bool search_at(App *a, int x, int y) { return app_search_at(a, x, y); }

/* Order is only for naming: the first one open (or under the point) is the one reported. */
static const Overlay OVERLAYS[] = {
	{ "dialog",  dialog_open,           NULL,                true },
	{ "popup",   popup_open,            NULL,                true },  /* dropdowns, context menus */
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
	if (app_transform_active(a)) return EDIT_TRANSFORM;
	if (app_crop_pending(a)) return EDIT_CROP;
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
		app_crop_sync(a);
	}
	if (app_type_editing()) type_check_alive(a);
}

/* ---------------- ticks ---------------- */

/* Frames keep coming on the 120 ms timer while this is true (main.c update_ants_timer): marching
 * ants, a drag, background compose/refine, a held toolbox button, stale thumbnails, a job, a
 * background transform commit, the text caret. Anything new that waits on a tick goes here. */
bool app_wants_ticks(App *a) {
	Session *s = &a->s;
	if (s->doc && (s->doc->has_selection || s->dragging || s->poly_active ||
		cache_bg_pending(&s->cache) || cache_refine_pending(&s->cache))) return true;
	return a->ui_hold || a->thumbs_pending || a->job_active || app_transform_busy(a) || app_type_editing();
}

/* ---------------- one line for humans and agents ---------------- */

void app_state_describe(App *a, char *buf, size_t cap) {
	const char *ov = app_overlay_open(a);
	snprintf(buf, cap, "overlay %s  gesture %s  edit %s  ticks %s",
		ov ? ov : "none", app_gesture_name(a->gesture), app_edit_mode_name(app_edit_mode(a)),
		app_wants_ticks(a) ? "on" : "off");
}
