/* The frame: layout, the workspace pieces (all in gui_*.c), input routing and the command switch.
 * Nothing here draws a menu, a toolbar, a panel or a dialog body: it only places them. */
#define PC_MEM_TAG MEM_UI
#include "app.h"
#include "app_drag_view.h"
#include "engine_fx_later.h"
#include "job.h"
#include "gui_dialog.h"
#include "gui_dlg_gradient.h"
#include "gui_grad_presets.h"
#include "filters.h"
#include "io.h"
#include "plat.h"
#include "raster_defer.h"
#include "trace/trace.h"
#include <stdio.h>

/* Layout in logical pixels (scaled by DPI), 1:1 with the reference editor: menu 32 + options 32
 * = 63 px of top chrome, a 34 px single-column tool strip with a 33 px tile pitch, a 300 px dock. */
#define MENU_H 32
#define OPT_H 32
#define STATUS_H 24
#define TOOLBAR_W 34
#define STRIP_W 24
#define DOCK_W 336
#define TAB_H 30

static const double ZOOM_STEPS[] = {
	0.01, 0.015, 0.02, 0.03, 0.04, 0.05, 0.0625, 0.0833, 0.125, 0.1667, 0.25, 0.3333, 0.5, 0.6667,
	1, 2, 3, 4, 5, 6, 7, 8, 12, 16, 20, 24, 32, 40, 48, 56, 64,
};
#define NZOOM (int)(sizeof ZOOM_STEPS / sizeof ZOOM_STEPS[0])

static uint64_t g_last_doc_id;

/* ---------------- view ---------------- */

void app_fit(App *a) {
	Document *d = a->s.doc;
	if (!d || rect_is_empty(a->canvas_r)) return;
	double cw = rect_w(a->canvas_r) - S(&a->ui, 40), ch = rect_h(a->canvas_r) - S(&a->ui, 40);
	double z = fmin(cw / d->w, ch / d->h);
	if (z > 1) z = 1;
	if (z <= 0) z = 0.01;
	a->zoom = z;
	a->panx = d->w / 2.0 - rect_w(a->canvas_r) / 2.0 / z;
	a->pany = d->h / 2.0 - rect_h(a->canvas_r) / 2.0 / z;
	a->view_fitted = true;
}

void app_zoom_at(App *a, double v, int sx, int sy, bool absolute) {
	if (!a->s.doc) return;
	double z = absolute ? v : a->zoom * v;
	z = fmin(fmax(z, 0.01), 64.0);
	double dx, dy;
	app_scr_to_doc(a, sx, sy, &dx, &dy);
	double ux = sx, uy = sy;
	if (a->view_angle != 0.0) {
		double cx = (a->canvas_r.x0 + a->canvas_r.x1) * 0.5;
		double cy = (a->canvas_r.y0 + a->canvas_r.y1) * 0.5;
		double c = cos(a->view_angle), s = sin(a->view_angle);
		double rx = sx - cx, ry = sy - cy;
		ux = cx + rx * c + ry * s;
		uy = cy - rx * s + ry * c;
	}
	a->zoom = z;
	a->panx = dx - (ux - a->canvas_r.x0) / z;
	a->pany = dy - (uy - a->canvas_r.y0) / z;
	compose_gpu_note_zoom();
}

static void zoom_step(App *a, int dir, int sx, int sy) {
	double z = a->zoom, next = z;
	if (dir > 0) { for (int i = 0; i < NZOOM; i++) if (ZOOM_STEPS[i] > z * 1.001) { next = ZOOM_STEPS[i]; break; } }
	else { for (int i = NZOOM - 1; i >= 0; i--) if (ZOOM_STEPS[i] < z * 0.999) { next = ZOOM_STEPS[i]; break; } }
	app_zoom_at(a, next, sx, sy, true);
}

static void zoom_center(App *a, int dir) {
	zoom_step(a, dir, (a->canvas_r.x0 + a->canvas_r.x1) / 2, (a->canvas_r.y0 + a->canvas_r.y1) / 2);
}

/* ---------------- frame ---------------- */

void app_set_scale(App *a, float scale) {
	a->ui.sc = scale;
	gfx_set_scale(scale);
}

void app_init(App *a, HWND hwnd, float scale) {
	a->hwnd = hwnd;
	a->theme = THEME_PHOTOPEA;
	a->ui.t = tokens_for(a->theme);
	a->zoom = 1;
	a->rename_index = -1;
	a->fx_drag_src = -1;
	a->move_show_transform = true; /* Rob: the Move tool frames the layer with handles by default */
	/* Only Layers starts open by default, filling the dock; other panels open on demand from the rail. */
	a->show_props = false;
	a->show_color = false;
	a->show_history = false;
	a->show_layers = true;
	a->show_character = false;
	a->show_navigator = false;
	a->show_brushes = false;
	a->show_options = true;
	a->show_toolbox = true;
	a->show_pixel_grid = true;
	a->show_selection_edges = true;
	a->show_extras = true;
	a->screen_mode = 0;
	/* each group opens on its first tab: dock_tab is a position inside the group (gui_dock.c) */
	for (int g = 0; g < 7; g++) a->dock_tab[g] = 0;
	a->preview_tool = -1;
	a->sel_swatch = -1;
	a->scrubby_zoom = true;
	a->new_w = 1920;
	a->new_h = 1080;
	a->new_dpi = 72;
	a->layer_mode = BLEND_NORMAL;
	a->layer_opacity = 100;
	a->stub_opacity = 100;
	gui_opts_init();
	app_set_scale(a, scale);
	app_prefs_load(a);
	grad_presets_init();
}

void app_after_document(App *a) {
	app_drag_view_off();
	a->view_fitted = false;
	a->view_angle = 0.0;
	if (a->gesture == GESTURE_ROTATE || a->gesture == GESTURE_ZOOM) app_canvas_gesture_end(a);
	a->zoom_moved = false;
	a->fx_drag_src = -1;
	a->last_reveal_doc_id = 0;
	a->last_reveal_layer_id = 0;
	a->s.sel_changed = true;
	a->layer_scroll = 0;
	g_last_doc_id = a->s.doc ? a->s.doc->id : 0;
	if (a->s.doc && a->s.doc->path[0]) app_files_add(a->s.doc->path);
	const char *notes = io_last_import_notes();
	if (a->s.doc && notes && notes[0]) app_post_toast(a, "PSD Import Notes", notes, false);
}

static void draw_dialogs(App *a) {
	switch (a->dialog) {
	case DLG_NEW: gui_dlg_new(a); break;
	case DLG_FILTER: gui_dlg_filter(a); break;
	case DLG_FX: app_draw_fx_dialog(a); break;
	case DLG_IMAGE_SIZE: case DLG_CANVAS_SIZE: case DLG_ROTATE: case DLG_TRIM:
	case DLG_GLOBAL_LIGHT: case DLG_SCALE_FX:
		app_extra_dialog(a);
		break;
	case DLG_COLOR: gui_dlg_color(a); break;
	case DLG_SAVE_PROMPT: gui_dlg_save_prompt(a); break;
	case DLG_RECOVER: gui_dlg_recover(a); break;
	case DLG_NEW_LAYER: gui_dlg_new_layer(a); break;
	case DLG_DUP_LAYER: gui_dlg_duplicate_layer(a); break;
	case DLG_FILL: case DLG_STROKE: case DLG_FEATHER: case DLG_COLOR_RANGE: case DLG_EXPORT_AS:
	case DLG_PREFS: case DLG_NEW_GROUP: case DLG_SOLID: case DLG_PATTERN:
		gui_dlg_stub(a);
		break;
	case DLG_GRADIENT_FILL: case DLG_TONE_SH: case DLG_TONE_HDR: case DLG_TONE_MATCH: case DLG_TONE_REPLACE:
		app_draw_tone_dialog(a);
		break;
	case DLG_LIQUIFY: gui_dlg_liquify(a); break;
	case DLG_SELECT_MASK: gui_dlg_select_mask(a); break;
	case DLG_GRADIENT_EDITOR: gui_dlg_gradient(a); break;
	case DLG_SMART_BLEND: app_draw_smart_dialog(a); break;
	case DLG_SHORTCUTS: gui_dlg_shortcuts(a); break;
	case DLG_FILTER_GALLERY: gui_dlg_filter_gallery(a); break;
	case DLG_WARP: case DLG_FIND_TEXT: app_type_dialog(a); break;
	case DLG_LOCK: case DLG_DEFRINGE: case DLG_DUPLICATE: app_m3_dialog(a); break;
	default: break;
	}
}

static AiBgWork *g_bg_ai;

static void ai_bg_job(void *ctx, int i) {
	(void)i;
	engine_ai_bg_run((AiBgWork *)ctx);
}

static void app_ai_poll(App *a) {
	if (!g_bg_ai || !engine_ai_bg_done(g_bg_ai)) return;
	AiBgWork *w = g_bg_ai;
	g_bg_ai = NULL;
	engine_ai_bg_finish(&a->s, w);
	engine_ai_bg_free(w);
	app_job_end(a);
	/* without ONNX Runtime the colour fallback answers silently: say so, it looks like a model bug */
	if (!plat_ai_available())
		snprintf(a->s.status, sizeof a->s.status, "AI models not found (onnxruntime.dll + models\\ beside cphoto.exe): colour fallback used");
	a->dirty_chrome = true;
}

static bool app_ai_start(App *a, int kind, Rect box, int px, int py, SelOp op, const char *lbl) {
	if (g_bg_ai) return false;
	AiBgWork *w = engine_ai_bg_prepare(&a->s, kind, box, px, py, op, a->s.sel_aa);
	if (!w) return false;
	g_bg_ai = w;
	app_job_begin(a, lbl);
	JobDesc desc = { JOB_PRIO_COMMIT, 1, ai_bg_job, NULL, w, 0, NULL };
	JobHandle h = job_submit(&desc);
	if (h.seq == 0 && !engine_ai_bg_done(w)) {
		engine_ai_bg_run(w);
		app_ai_poll(a);
	}
	return true;
}

static void app_check_lazy_error(App *a) {
	char failed[96];
	if (layer_lazy_take_failure(failed, sizeof failed)) {
		snprintf(a->s.status, sizeof a->s.status, "Could not read layer \"%s\" from disk", failed);
		a->dirty_chrome = true;
	}
}

static void app_kick_lazy_prefetch(App *a) {
	static uint64_t last_doc_id;
	if (!a->s.doc || a->s.dragging || a->s.cache.slice_pending || !a->chrome_valid) return;
	if (a->s.doc->id == last_doc_id) return;
	last_doc_id = a->s.doc->id;
	doc_lazy_prefetch_kick(a->s.doc);
}

static void app_draw_chrome(App *a, Rect tab, Rect tools, Rect strip, Rect dock, Rect opt, Rect status, bool menu_owns_press) {
	app_check_lazy_error(a);
	app_kick_lazy_prefetch(a);
	Ui *u = &a->ui;
	PC_ZONE_BEGIN_ID(panels, "ui.panels", CAT_UI);
	if (!rect_is_empty(tab)) { PC_ZONE_BEGIN("ui.tab", CAT_UI); gui_doc_tab(a, tab); PC_ZONE_END(); }
	if (rect_w(tools) > 0) { PC_ZONE_BEGIN("ui.toolbar", CAT_UI); gui_toolbox(a, tools); PC_ZONE_END(); }
	if (rect_w(dock) > 0) { PC_ZONE_BEGIN("ui.dock", CAT_UI); gui_dock(a, strip, dock); PC_ZONE_END(); }
	if (rect_h(opt) > 0) { PC_ZONE_BEGIN("ui.options", CAT_UI); gui_options_bar(a, opt); PC_ZONE_END(); }
	if (rect_h(status) > 0) { PC_ZONE_BEGIN("ui.status", CAT_UI); gui_status_bar(a, status); PC_ZONE_END(); }
	PC_ZONE_END_ID(panels);
	if (menu_owns_press) u->press_consumed = false;
	if (rect_h(a->menu_bar) > 0) { PC_ZONE_BEGIN("ui.menubar", CAT_UI); gui_menu_bar(a); PC_ZONE_END(); }
	a->chrome_valid = true;
	a->dirty_chrome = false;
	a->chrome_w = u->fb.w;
	a->chrome_h = u->fb.h;
	a->chrome_theme = a->theme;
	a->chrome_doc_id = a->s.doc ? a->s.doc->id : 0;
	a->chrome_serial = a->s.edit_serial;
	a->chrome_tool = a->s.tool;
	a->chrome_active_id = app_chrome_active_id(a);
	a->chrome_nsel = a->s.doc ? layer_selected_count(a->s.doc) : 0;
	a->chrome_zoom = a->zoom;
}

/* The document's frame: the reference editor surrounds the page with a 1 px edge so it reads as a
 * sheet lying on the workspace instead of bleeding into it. */
static void app_draw_doc_border(App *a) {
	Document *d = a->s.doc;
	Ui *u = &a->ui;
	if (!d || a->view_angle != 0.0 || rect_is_empty(a->canvas_r)) return; /* a rotated view has no axis-aligned page frame */
	Rect r = rect_make((int)floor(app_to_scr_x(a, 0.0)) - 1, (int)floor(app_to_scr_y(a, 0.0)) - 1,
		(int)ceil(app_to_scr_x(a, (double)d->w)) + 1, (int)ceil(app_to_scr_y(a, (double)d->h)) + 1);
	if (rect_is_empty(rect_isect(r, a->canvas_r))) return;
	fb_set_clip(&u->fb, a->canvas_r);
	stroke_rrect(&u->fb, r, 0, fmax2(1.0f, u->sc), u->t.separator);
	fb_reset_clip(&u->fb);
}

void app_frame(App *a) {
	PC_ZONE_BEGIN("ui.frame", CAT_UI);
	double t0 = now_ms();
	Ui *u = &a->ui;
	Fb *fb = &u->fb;
	RECT cr;
	GetClientRect(a->hwnd, &cr);
	fb_resize(fb, cr.right, cr.bottom);
	fb_reset_clip(fb);
	u->t = tokens_for(a->theme);
	if ((a->s.doc ? a->s.doc->id : 0) != g_last_doc_id) app_after_document(a);
	app_transform_poll(a);
	app_ai_poll(a);
	/* input while a transform commits in the background: the layers still hold the preview, so
	 * let the commit land before any panel, key or wheel acts on them */
	if (app_transform_busy(a) && (u->pressed || u->nkeys > 0 || (u->wheel != 0.0f && !rect_contains(a->canvas_r, u->mx, u->my))))
		app_transform_wait(a);
	gui_thumbs_frame(a);

	/* a modal dialog takes the input: hide it from the workspace widgets */
	bool modal = a->dialog != 0;
	bool sv_pressed = u->pressed, sv_released = u->released, sv_dbl = u->dbl;
	float sv_wheel = u->wheel;
	int sv_nkeys = u->nkeys, sv_nchars = u->nchars;
	int sv_mx = u->mx, sv_my = u->my;
	bool menu_owns_press = false, opts_owns_press = false;
	if (modal) {
		u->pressed = u->released = u->dbl = false;
		u->wheel = 0;
		u->nkeys = u->nchars = 0;
		u->mx = u->my = -10000;
		u->hot = 0;
		u->cursor = NULL;
		u->press_consumed = false;
	} else {
		ui_begin(u);
		menu_owns_press = gui_menu_takes_press(a);
		opts_owns_press = gui_opts_takes_press(a);
		if (menu_owns_press || opts_owns_press || gui_radial_is_open(a)) u->press_consumed = true;
	}

	int W = fb->w, H = fb->h;
	/* Window > Options / Tools and View > Screen Mode hide bars: a hidden bar gets an empty rect,
	 * so the canvas takes the space and nothing of it draws or takes a press */
	bool bars = a->screen_mode == 0;
	a->menu_bar = rect_make(0, 0, W, a->screen_mode >= 2 ? 0 : S(u, MENU_H));
	Rect opt = rect_make(0, a->menu_bar.y1, W, a->menu_bar.y1 + ((bars && a->show_options) ? S(u, OPT_H) : 0));
	Rect status = rect_make(0, H - (bars ? S(u, STATUS_H) : 0), W, H);
	Rect tools = rect_make(0, opt.y1, (bars && a->show_toolbox) ? gui_toolbox_width(a) : 0, status.y0);
	Rect dock = rect_make(W - (bars ? S(u, DOCK_W) : 0), opt.y1, W, status.y0);
	Rect strip = rect_make(dock.x0 - (bars ? S(u, STRIP_W) : 0), opt.y1, dock.x0, status.y0);
	Rect tab = rect_make(tools.x1, opt.y1, strip.x0, opt.y1 + S(u, TAB_H));
	a->canvas_r = rect_make(tools.x1, tab.y1, strip.x0, status.y0);

	a->chrome_reason = app_chrome_redraw_reason(a, W, H);
	bool need_chrome = a->chrome_reason != NULL;

	fb_set_clip(fb, a->canvas_r);
	app_edit_sync(a);
	if (a->s.doc) {
		if (!a->view_fitted) app_fit(a);
		app_render_canvas(a);
		app_draw_doc_border(a);
		app_draw_overlays(a);
	} else {
		gui_start_screen(a, a->canvas_r);
	}
	fb_reset_clip(fb);

	if (need_chrome) {
		app_draw_chrome(a, tab, tools, strip, dock, opt, status, menu_owns_press);
	} else if (a->zoom != a->chrome_zoom || rect_contains(a->canvas_r, u->mx, u->my)) {
		PC_ZONE_BEGIN("ui.status", CAT_UI);
		gui_status_bar(a, status);
		PC_ZONE_END();
		a->chrome_zoom = a->zoom;
	}
	app_draw_toasts(a);
	if (a->hud) app_draw_hud(a);
	if (!modal) {
		if (opts_owns_press && !menu_owns_press) u->press_consumed = false;
		gui_opts_overlay(a);
		app_context_menu_poll(a);
		ui_draw_popup(u);
		gui_radial_draw_and_poll(a);
	}
	/* Tooltip sits over chrome and under modal dialogs; timer ticks reveal it without busy spinning. */
	if (modal) u->tip_live = 0;
	if (ui_draw_tip(u)) a->dirty_chrome = true;
	a->chrome_overlay_prev = modal || app_overlay_needs_chrome(a) || a->hud || (u->tip_shown != 0);
	if (modal) {
		u->pressed = sv_pressed; u->released = sv_released; u->dbl = sv_dbl;
		u->wheel = sv_wheel; u->nkeys = sv_nkeys; u->nchars = sv_nchars;
		u->mx = sv_mx; u->my = sv_my;
		ui_begin(u);
		uint64_t dg0 = a->s.doc ? a->s.cache.gpu_dirty_gen : 0;
		draw_dialogs(a);
		if (a->s.doc && a->s.cache.gpu_dirty_gen != dg0) InvalidateRect(a->hwnd, NULL, FALSE);
		ui_draw_popup(u);
	}
	/* cursor */
	if (!u->cursor) {
		LPCWSTR xc = app_extra_cursor(a, modal);
		if (xc) u->cursor = xc;
		else if (!modal && app_canvas_hover(a, u->mx, u->my)) {
			Tool t = a->s.tool;
			if (a->space || a->gesture == GESTURE_PAN || t == TOOL_HAND) u->cursor = IDC_SIZEALL;
			else if (t == TOOL_MOVE || (t == TOOL_ROTATE_VIEW)) u->cursor = t == TOOL_MOVE && (u->mods & KMOD_ALT) && !a->s.dragging ? IDC_CROSS : IDC_SIZEALL;
			else if (t == TOOL_EYEDROPPER || t == TOOL_BUCKET || t == TOOL_GRADIENT || t == TOOL_RECT_MARQUEE ||
				t == TOOL_ELLIPSE_MARQUEE || t == TOOL_LASSO || t == TOOL_POLY_LASSO ||
				t == TOOL_WAND || t == TOOL_MAG_LASSO || t == TOOL_OBJECT_SELECT || t == TOOL_QUICK_SELECT || t == TOOL_ZOOM) u->cursor = IDC_CROSS;
			else u->cursor = IDC_ARROW;
		} else {
			u->cursor = IDC_ARROW;
		}
	}
	ui_end(u);
	a->frame_ms = now_ms() - t0;
	PC_ZONE_END();
}

/* ---------------- input ---------------- */

bool app_canvas_wants(App *a, int sx, int sy) {
	return app_canvas_hover(a, sx, sy) && a->ui.focus == 0;
}

bool app_canvas_press(App *a, int sx, int sy, int button, float pressure, int mods, bool pen) {
	if (!app_canvas_wants(a, sx, sy)) return false;
	cache_async_wait(&a->s.cache);
	if (app_transform_busy(a)) app_transform_wait(a); /* a stroke must not land on the preview */
	Session *s = &a->s;
	a->gesture = GESTURE_TOOL; /* narrowed below; NONE again if the press finished at once */
	a->pen_active = pen;
	if (button == 1 || a->space || s->tool == TOOL_HAND) { /* middle button, Space or Hand: pan */
		a->gesture = GESTURE_PAN;
		a->hand_sx = sx;
		a->hand_sy = sy;
		a->pan0x = a->panx;
		a->pan0y = a->pany;
		return true;
	}
	if (s->tool == TOOL_ROTATE_VIEW && button == 0) {
		double cx = (a->canvas_r.x0 + a->canvas_r.x1) * 0.5, cy = (a->canvas_r.y0 + a->canvas_r.y1) * 0.5;
		a->gesture = GESTURE_ROTATE;
		a->rot_start_mouse_ang = atan2(sy - cy, sx - cx);
		a->rot_start_view_ang = a->view_angle;
		return true;
	}
	if (s->tool == TOOL_ZOOM) {
		if (button == 0 && a->scrubby_zoom) {
			a->gesture = GESTURE_ZOOM;
			a->zoom_moved = false;
			a->zoom_sx = sx;
			a->zoom_sy = sy;
			a->zoom_start = a->zoom;
			return true;
		}
		if (mods & KMOD_ALT) zoom_step(a, -1, sx, sy);
		else zoom_step(a, 1, sx, sy);
		a->gesture = GESTURE_NONE;
		return true;
	}
	if (app_extra_canvas_press(a, sx, sy, button, pressure, mods)) return true;
	if (button != 0) { a->gesture = GESTURE_NONE; return true; }
	double dx, dy;
	app_scr_to_doc(a, sx + 0.5, sy + 0.5, &dx, &dy);
	tool_down(s, dx, dy, pressure, mods);
	app_drag_view_pressed(a);
	if (!s->dragging && !s->poly_active) a->gesture = GESTURE_NONE;
	return true;
}

void app_canvas_gesture_end(App *a) {
	a->gesture = GESTURE_NONE;
	a->zoom_moved = false;
}

void app_canvas_motion(App *a, double sx, double sy, float pressure, int mods) {
	if (!a->s.doc) return;
	if (a->gesture == GESTURE_PAN) {
		double dsx = sx - a->hand_sx, dsy = sy - a->hand_sy;
		if (a->view_angle != 0.0) {
			double c = cos(a->view_angle), s = sin(a->view_angle);
			double ux = dsx * c + dsy * s, uy = -dsx * s + dsy * c;
			dsx = ux; dsy = uy;
		}
		a->panx = a->pan0x - dsx / a->zoom;
		a->pany = a->pan0y - dsy / a->zoom;
		return;
	}
	if (a->gesture == GESTURE_ROTATE) {
		double cx = (a->canvas_r.x0 + a->canvas_r.x1) * 0.5, cy = (a->canvas_r.y0 + a->canvas_r.y1) * 0.5;
		double ang = a->rot_start_view_ang + (atan2(sy - cy, sx - cx) - a->rot_start_mouse_ang);
		const double pi = 3.14159265358979323846;
		while (ang > pi) ang -= 2.0 * pi;
		while (ang < -pi) ang += 2.0 * pi;
		if (mods & KMOD_SHIFT) ang = round(ang / (pi / 12.0)) * (pi / 12.0);
		a->view_angle = ang;
		return;
	}
	if (a->gesture == GESTURE_ZOOM) {
		if (!a->zoom_moved && (fabs(sx - a->zoom_sx) + fabs(sy - a->zoom_sy)) > 3.0) a->zoom_moved = true;
		if (a->zoom_moved) {
			double factor = exp((sx - a->zoom_sx) * 0.008);
			app_zoom_at(a, a->zoom_start * factor, a->zoom_sx, a->zoom_sy, true);
		}
		return;
	}
	if (app_extra_canvas_motion(a, sx, sy, pressure, mods)) return;
	double dx, dy;
	app_scr_to_doc(a, sx + 0.5, sy + 0.5, &dx, &dy);
	tool_move(&a->s, dx, dy, pressure, mods);
}

void app_canvas_release(App *a, int sx, int sy, int mods) {
	CanvasGesture g = a->gesture;
	if (g == GESTURE_NONE) return;
	if (g == GESTURE_ZOOM && !a->zoom_moved) zoom_step(a, (mods & KMOD_ALT) ? -1 : 1, a->zoom_sx, a->zoom_sy);
	app_canvas_gesture_end(a);
	if (g != GESTURE_TOOL) return;
	if (app_extra_canvas_release(a, sx, sy, mods)) return;
	if (a->s.doc) {
		double dx, dy;
		app_scr_to_doc(a, sx + 0.5, sy + 0.5, &dx, &dy);
		if (a->s.dragging && a->s.drag_tool == TOOL_OBJECT_SELECT) {
			Session *s = &a->s;
			Rect r = rect_isect(rect_make((int)floor(fmin(s->ax, dx)), (int)floor(fmin(s->ay, dy)),
				(int)ceil(fmax(s->ax, dx)), (int)ceil(fmax(s->ay, dy))), doc_bounds(s->doc));
			int kind = (rect_w(r) < 4 && rect_h(r) < 4) ? 2 : 1;
			s->dragging = false;
			if (!app_ai_start(a, kind, r, (int)floor(dx), (int)floor(dy), s->drag_op, "Object Selection"))
				snprintf(s->status, sizeof s->status, "Object Selection in progress...");
			return;
		}
		uint64_t serial = a->s.edit_serial;
		if (a->s.dragging || a->s.poly_active) tool_up(&a->s, dx, dy, mods);
		app_drag_view_released(a, serial);
	}
}

void app_wheel(App *a, int sx, int sy, float delta, int mods, bool horizontal) {
	if (!app_canvas_hover(a, sx, sy)) {
		a->ui.wheel += delta;
		return;
	}
	if (mods & (KMOD_CTRL | KMOD_ALT)) {
		zoom_step(a, delta > 0 ? 1 : -1, sx, sy);
		return;
	}
	double step = 60.0 * a->ui.sc / a->zoom * (delta > 0 ? -1 : 1);
	double vx = (horizontal || (mods & KMOD_SHIFT)) ? (horizontal ? -step : step) : 0.0;
	double vy = (horizontal || (mods & KMOD_SHIFT)) ? 0.0 : step;
	if (a->view_angle != 0.0) {
		double c = cos(a->view_angle), s = sin(a->view_angle);
		a->panx += vx * c + vy * s;
		a->pany += -vx * s + vy * c;
	} else {
		a->panx += vx;
		a->pany += vy;
	}
}

/* The unsaved-changes prompt, in the shell; `action` says what to do once it is answered. */
static bool ask_save(App *a, int action) {
	if (session_saving(&a->s) && a->discard_action != action) { /* goes on by itself when the file is written (app_save_poll) */
		a->after_save = action;
		snprintf(a->s.status, sizeof a->s.status, "Finishing the save first...");
		return false;
	}
	if (!a->s.doc || !a->s.modified) { a->discard_action = 0; return true; }
	if (a->discard_action == action) { a->discard_action = 0; return true; }
	a->save_action = action;
	a->dialog = DLG_SAVE_PROMPT;
	a->ui.focus = 0;
	return false;
}

/* At exit: an AI selection still running ends (and is dropped) before the models are unloaded. */
void app_ai_shutdown(void) {
	while (g_bg_ai && !engine_ai_bg_done(g_bg_ai)) Sleep(2);
	engine_ai_bg_free(g_bg_ai);
	g_bg_ai = NULL;
	plat_ai_shutdown();
}

bool app_wants_close(App *a) {
	app_transform_wait(a); /* a transform still being applied is an unsaved change */
	cache_async_wait(&a->s.cache);
	return ask_save(a, 4);
}

void app_command(App *a, const char *raw) {
	cache_async_wait(&a->s.cache);
	a->dirty_chrome = true;
	Session *s = &a->s;
	Rect c = a->canvas_r;
	const char *id = gui_alias(raw);
	if (app_persp_crop_blocks_menu(a, id)) return;
	/* an open transform shows its layers swapped for a preview (app_tf_preview.c): no command may
	 * see that. Undo cancels it; anything else but the view and the transform's own applies it. */
	if (app_transform_busy(a) && strncmp(id, "view.", 5) && strncmp(id, "window.", 7) && strncmp(id, "help.", 5)) {
		if (!strcmp(id, "edit.undo") || !strncmp(id, "file.", 5)) app_transform_wait(a);
		else { snprintf(s->status, sizeof s->status, "Finishing transform..."); return; }
	}
	if (app_puppet_active(a) && strncmp(id, "view.", 5) && strncmp(id, "window.", 7) && strncmp(id, "help.", 5) &&
		strcmp(id, "edit.puppetWarp") && strcmp(id, "edit.transform.warp")) {
		if (!strcmp(id, "edit.undo")) { app_puppet_cancel(a); return; }
		app_puppet_commit(a);
	}
	if (app_transform_active(a) && strncmp(id, "view.", 5) && strncmp(id, "window.", 7) && strncmp(id, "help.", 5) &&
		strcmp(id, "edit.freeTransform") && strncmp(id, "edit.transform.", 15)) {
		if (!strcmp(id, "edit.undo")) { app_transform_cancel(a); return; }
		app_transform_commit(a);
		app_transform_wait(a); /* it lands in the background: the command acts on its result, not the preview */
	}
	if (!strcmp(id, "view.zoomIn")) zoom_center(a, 1);
	else if (!strcmp(id, "view.zoomOut")) zoom_center(a, -1);
	else if (!strcmp(id, "view.fit")) app_fit(a);
	else if (!strcmp(id, "view.actual")) app_zoom_at(a, 1.0, (c.x0 + c.x1) / 2, (c.y0 + c.y1) / 2, true);
	else if (!strcmp(id, "window.theme.pro")) a->theme = THEME_PRO_DARK;
	else if (!strcmp(id, "window.theme.proMedium")) a->theme = THEME_PRO_MEDIUM;
	else if (!strcmp(id, "window.theme.photo")) a->theme = THEME_PHOTOPEA;
	else if (!strncmp(id, "window.", 7)) gui_dock_command(a, id);
	else if (!strcmp(id, "help.about"))
		MessageBoxW(a->hwnd, L"cphoto\n\nA port of PhotoCraft's engine (tiled copy-on-write surfaces, W3C blend modes, "
			L"the round-tip brush engine) and its Pro workspace to C.\n\nPhotoCraft is MIT/Apache-2.0; icons from Lucide (ISC); Inter (OFL).",
			L"About cphoto", MB_OK | MB_ICONINFORMATION);
	else if (!strcmp(id, "file.exit")) PostMessageW(a->hwnd, WM_CLOSE, 0, 0);
	else if (!strcmp(id, "layer.new")) {
		if (s->doc) cmd_run(s, "layer.new");
	}
	else if (!strcmp(id, "layer.style.blending")) {
		if (s->doc) app_open_fx_dialog(a, s->doc->active, -1);
	}
	else if (!strncmp(id, "layer.adjustment.", 17)) {
		/* the new layer's settings open in Properties, as in Photoshop: no modal dialog */
		if (cmd_run(s, id)) {
			a->show_props = true;
			a->props_tab = 0;
			a->props_scroll = 0;
			/* Levels opens on RGB, Color Balance on Midtones (Photoshop) */
			a->adj_channel = !strcmp(id, "layer.adjustment.colorBalance") ? 1 : 0;
		}
	}
	else if (!strncmp(id, "filter.", 7) && !cmd_find(id)) {
		/* Photoshop's Filter menu opens a modal dialog and applies on OK */
		if (!s->doc) return;
		gui_filter_handle_command(a, id);
	}
	else if (!strcmp(id, "file.new")) { if (ask_save(a, 1)) { a->dialog = DLG_NEW; a->dlg_readonly = false; a->ui.focus = 0; } }
	else if (!strcmp(id, "file.revert")) {
		/* Photoshop asks first: Save keeps the file and then reverts to it */
		if (a->s.doc && ask_save(a, 5)) cmd_run(s, "file.revert");
	}
	else if (!strcmp(id, "file.open") || !strcmp(id, "file.close") || !strcmp(id, "file.closeAll")) {
		/* one document per window: Close All is Close, with the same unsaved-changes prompt */
		if (ask_save(a, !strcmp(id, "file.open") ? 2 : 3)) {
			uint64_t before = s->doc ? s->doc->id : 0;
			cmd_run(s, !strcmp(id, "file.closeAll") ? "file.close" : id);
			if ((s->doc ? s->doc->id : 0) != before) app_after_document(a);
		}
	} else if (!strcmp(id, "select.subject") && s->doc) {
		if (!app_ai_start(a, 0, rect_make(0, 0, 0, 0), 0, 0, s->sel_op, "Select Subject"))
			snprintf(s->status, sizeof s->status, "Select Subject in progress...");
	} else if (!app_extra_command(a, id)) {
		if (!strncmp(id, "edit.paste", 10) && s->doc) { /* paste lands in the middle of the view */
			app_scr_to_doc(a, (c.x0 + c.x1) / 2.0, (c.y0 + c.y1) / 2.0, &s->paste_cx, &s->paste_cy);
		}
		uint64_t before = s->doc ? s->doc->id : 0;
		cmd_run(s, id);
		if ((s->doc ? s->doc->id : 0) != before) app_after_document(a);
	}
}

bool app_key(App *a, int vk, int mods) {
	Session *s = &a->s;
	Ui *u = &a->ui;
	bool ctrl = mods & KMOD_CTRL, shift = mods & KMOD_SHIFT, alt = mods & KMOD_ALT;
	if (vk == VK_F12) { app_toggle_hud(a); return true; }
	if (ctrl && alt && vk == 'P') { app_toggle_capture(a); return true; }
	if (gui_menu_key(a, vk, mods)) return true;
	if (u->focus || a->dialog || ui_popup_open(u)) return false;
	if (app_extra_key(a, vk, mods)) return true;
	if (ctrl) {
		switch (vk) {
		case 'N': app_command(a, shift ? "layer.new" : "file.new"); return true;
		case 'O': app_command(a, "file.open"); return true;
		case 'W': app_command(a, (shift && alt) ? "file.export" : "file.close"); return true;
		case 'S': app_command(a, shift ? "file.saveAs" : "file.save"); return true;
		case 'Q': app_command(a, "file.exit"); return true;
		case 'Z': app_command(a, shift ? "edit.redo" : "edit.undo"); return true;
		case 'Y': app_command(a, "edit.redo"); return true;
		case 'C': app_command(a, shift ? "edit.copyMerged" : "edit.copy"); return true;
		case 'X': app_command(a, "edit.cut"); return true;
		case 'V': app_command(a, shift ? "edit.pasteInPlace" : "edit.paste"); return true;
		case 'A': app_command(a, "select.all"); return true;
		case 'D': app_command(a, "select.deselect"); return true;
		case 'I': app_command(a, shift ? "select.inverse" : "image.adjustments.invert"); return true;
		case 'U': if (shift) { app_command(a, "image.adjustments.desaturate"); return true; } break;
		case 'J': app_command(a, "layer.duplicate"); return true;
		case 'E': app_command(a, "layer.mergeDown"); return true;
		case 'G': if (alt) { app_command(a, "layer.clippingMask"); return true; } break;
		case VK_OEM_6: app_command(a, "layer.bringForward"); return true;
		case VK_OEM_4: app_command(a, "layer.sendBackward"); return true;
		case '0': app_command(a, (alt) ? "view.actual" : "view.fit"); return true;
		case '1': app_command(a, "view.actual"); return true;
		case VK_OEM_PLUS: case VK_ADD: app_command(a, "view.zoomIn"); return true;
		case VK_OEM_MINUS: case VK_SUBTRACT: app_command(a, "view.zoomOut"); return true;
		case VK_BACK: app_command(a, "edit.fillBackground"); return true;
		}
		return false;
	}
	if (alt && vk == VK_BACK) { app_command(a, "edit.fillForeground"); return true; }
	if (vk == VK_MENU && !ctrl && !shift && a->gesture == GESTURE_NONE && a->tool_swap == TOOL_SWAP_NONE &&
		(s->tool == TOOL_BRUSH || s->tool == TOOL_PENCIL || tool_is_eraser(s->tool) || s->tool == TOOL_BUCKET || s->tool == TOOL_GRADIENT)) {
		app_tool_swap_begin(a, TOOL_SWAP_ALT_EYEDROPPER, TOOL_EYEDROPPER);
		return true;
	}
	if (!alt && gui_tool_key(a, vk, mods)) return true;
	switch (vk) {
	case VK_SPACE: a->space = true; return true;
	case VK_ESCAPE:
		/* what is in progress cancels first; only an idle Esc leaves the full screen modes */
		if (a->job_active) { a->job_cancel_req = true; return true; }
		if (s->tool == TOOL_ROTATE_VIEW && a->view_angle != 0.0) { a->view_angle = 0.0; return true; }
		if (a->screen_mode && !s->dragging && !s->poly_active) { app_command(a, "view.screenMode.standard"); return true; }
		tool_cancel(s);
		return true;
	case VK_RETURN: if (s->poly_active) { tool_double_click(s, 0, 0); return true; } return false;
	case VK_DELETE: case VK_BACK: app_command(a, "edit.clear"); return true;
	case 'X': swap_colors(s); return true;
	case 'D': default_colors(s); return true;
	}
	if (vk >= '0' && vk <= '9') { /* number keys: opacity (or Shift+digit: flow) of the painting tool */
		BrushSettings *b = session_brush(s);
		if (!b) return false;
		float v = vk == '0' ? 1.0f : (vk - '0') / 10.0f;
		if (shift) b->flow = v;
		else b->opacity = v;
		return true;
	}
	return false;
}

/* [ ] and { } come by character, so they work on every keyboard layout (on an Italian one they
 * are AltGr chords with no VK_OEM_4/6). */
bool app_char(App *a, wchar_t c) {
	if (a->ui.focus || a->dialog || ui_popup_open(&a->ui) || gui_menu_open()) return false;
	if (app_extra_char(a, c)) return true;
	BrushSettings *b = session_brush(&a->s);
	if (!b || (c != '[' && c != ']' && c != '{' && c != '}')) return false;
	if (c == '{' || c == '}') { /* Shift+[ ]: hardness (or feather for Feather Eraser) */
		if (a->s.tool == TOOL_FEATHER_ERASER) {
			float step = b->feather < 50 ? 10.0f : b->feather < 200 ? 25.0f : 50.0f;
			b->feather = fclamp(b->feather + (c == '}' ? step : -step), 0.0f, 2500.0f);
		} else {
			b->hardness = fclamp(b->hardness + (c == '}' ? 0.25f : -0.25f), 0, 1);
		}
		return true;
	}
	float sz = b->size, step = sz < 10 ? 1 : sz < 50 ? 5 : sz < 100 ? 10 : sz < 300 ? 25 : 50;
	if (c == '[' && sz <= step) step = sz < 2 ? 0 : 1;
	b->size = fclamp(sz + (c == ']' ? step : -step), 1, 5000);
	return true;
}

void app_key_up(App *a, int vk) {
	if (vk == VK_SPACE) a->space = false;
	if (vk == VK_MENU) app_tool_swap_end(a, TOOL_SWAP_ALT_EYEDROPPER);
	app_extra_key_up(a, vk);
}

/* A zoomed-out view of a filter still being computed was drawn from quick, rough copies (spill.h, tile_mini):
 * draw it again when the real ones are there. */
static int64_t g_rough_drawn;
bool app_rough_view_pending(void) { return tile_mini_refined() != g_rough_drawn; }

static bool app_rough_view_poll(App *a) {
	int64_t n = tile_mini_refined();
	if (n == g_rough_drawn || defer_fill_busy() || !a->s.doc || a->s.dragging) return false;
	g_rough_drawn = n;
	cache_invalidate_all(&a->s.cache);
	return true;
}

bool app_tick(App *a) {
	a->ants_phase = (a->ants_phase + 1) & 7;
	bool refined = session_fx_later_poll(&a->s);
	if (refined) app_drag_view_keep(a);
	app_transform_poll(a);
	app_ai_poll(a);
	app_check_lazy_error(a);
	if (app_smart_poll(a, false)) refined = true; /* an edited Smart Object's contents were saved */
	if (a->dirty_chrome) refined = true;
	if (app_rough_view_poll(a) || (!a->s.dragging && session_pixels_poll(&a->s))) refined = true;
	if (app_save_poll(a)) refined = true;
	if (a->s.doc && !a->s.dragging && !a->gpu_canvas_active) {
		int gen0 = a->s.cache.generation;
		if (!CPHOTO_SW(CPHOTO_SYNC_COMPOSE)) {
			if (cache_async_poll(&a->s.cache)) refined = true;
			if (!cache_async_busy(&a->s.cache) &&
				(cache_bg_pending(&a->s.cache) || cache_refine_pending(&a->s.cache)))
				cache_async_kick(&a->s.cache, a->s.doc);
		} else {
			uint64_t t0 = plat_ticks(), budget = plat_tick_freq() * 12 / 1000;
			while (cache_step_bg(&a->s.cache, a->s.doc, 2) && plat_ticks() - t0 < budget) {}
			double left = 8.0 - (double)(plat_ticks() - t0) * 1000.0 / (double)plat_tick_freq();
			if (left > 1.0) cache_refine_step(&a->s.cache, a->s.doc, left);
		}
		if (a->s.cache.generation != gen0) refined = true;
	}
	/* always pump damage */
	if (refined) return true;
	if (compose_gpu_view_pending(&a->s.cache)) return true; /* the resident GPU view is catching up */
	Session *s = &a->s;
	if (s->doc && (s->doc->has_selection || s->dragging || s->poly_active)) return true;
	return a->ui_hold || a->thumbs_pending || a->job_active || app_transform_busy(a) || engine_bg_bake_pending() || app_type_editing() ||
		(a->ui.tip_live && a->ui.tip_shown != a->ui.tip_cand);
}
