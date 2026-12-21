#define PC_MEM_TAG MEM_UI
/* cphoto: Win32 entry point. Owns the window, turns mouse/pen/keyboard messages into
 * app calls, and provides the platform services (file dialogs, messages) the engine asks for. */
#include "app.h"
#include "app_llm.h"
#include "app_replay.h"
#include "bench.h"
#include "io.h"
#include "plat.h"
#include "trace/trace.h"
#include <stdio.h>
#include <stdlib.h>
#include <commdlg.h>
#include <shellapi.h>
#include <dwmapi.h>

static App g_app;
static HWND g_hwnd;
static uint64_t g_input_tick; /* first input not yet shown on screen, for G_INPUT_LATENCY_MS */

static void note_input(void) {
	if (!g_input_tick) g_input_tick = plat_ticks();
}
#define ANTS_TIMER 1

static int key_mods(void) {
	int m = 0;
	if (app_replay_mods_active(&m)) return m;
	if (GetKeyState(VK_SHIFT) & 0x8000) m |= KMOD_SHIFT;
	if (GetKeyState(VK_CONTROL) & 0x8000) m |= KMOD_CTRL;
	if (GetKeyState(VK_MENU) & 0x8000) m |= KMOD_ALT;
	return m;
}

/* ---- services ---- */

static bool pick_open(void *app, wchar_t *out, int cap) {
	App *a = app;
	OPENFILENAMEW ofn = { sizeof ofn };
	out[0] = 0;
	ofn.hwndOwner = a->hwnd;
	ofn.lpstrFilter = L"All supported\0*.pcc;*.psd;*.psb;*.png;*.jpg;*.jpeg;*.bmp;*.gif;*.tif;*.tiff\0cphoto (*.pcc)\0*.pcc\0Photoshop (*.psd, *.psb)\0*.psd;*.psb\0Images\0*.png;*.jpg;*.jpeg;*.bmp;*.gif;*.tif;*.tiff\0All files\0*.*\0";
	ofn.lpstrFile = out;
	ofn.nMaxFile = cap;
	ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
	return GetOpenFileNameW(&ofn) != 0;
}

static bool append_ext_safe(wchar_t *out, int cap, const wchar_t *ext) {
	size_t len = wcslen(out), elen = wcslen(ext);
	if (len + elen >= (size_t)cap) return false;
	memcpy(out + len, ext, (elen + 1) * sizeof(wchar_t));
	return true;
}

static bool pick_save(void *app, wchar_t *out, int cap, const char *name, bool flat) {
	App *a = app;
	OPENFILENAMEW ofn = { sizeof ofn };
	MultiByteToWideChar(CP_UTF8, 0, name, -1, out, cap);
	ofn.hwndOwner = a->hwnd;
	bool psd_save_ok = !flat && cphoto_env_on("CPHOTO_PSD_SAVE");
	ofn.lpstrFilter = flat ? L"PNG (*.png)\0*.png\0JPEG (*.jpg)\0*.jpg\0"
		: (psd_save_ok ? L"cphoto (*.pcc)\0*.pcc\0Photoshop (*.psd)\0*.psd\0Large Document (*.psb)\0*.psb\0" : L"cphoto (*.pcc)\0*.pcc\0");
	ofn.lpstrDefExt = NULL;
	ofn.lpstrFile = out;
	ofn.nMaxFile = cap;
	ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
	if (!GetSaveFileNameW(&ofn)) return false;
	/* the filter decides the extension only when the name has none of this dialog's: a typed
	 * "photo.jpg" under the PNG filter stays a JPEG, as before (io_save goes by the extension) */
	const wchar_t *want = NULL;
	const wchar_t *dot = wcsrchr(out, L'.');
	const wchar_t *slash = wcsrchr(out, L'\\');
	if (dot && slash && dot < slash) dot = NULL;
	bool png = dot && !_wcsicmp(dot, L".png"), jpg = dot && (!_wcsicmp(dot, L".jpg") || !_wcsicmp(dot, L".jpeg"));
	bool pcc = dot && !_wcsicmp(dot, L".pcc"), psd = dot && (!_wcsicmp(dot, L".psd") || !_wcsicmp(dot, L".psb"));
	if (flat) {
		if (!png && !jpg) want = ofn.nFilterIndex == 2 ? L".jpg" : L".png";
	} else if (!pcc && !(psd && psd_save_ok)) {
		want = psd_save_ok && ofn.nFilterIndex == 3 ? L".psb" : psd_save_ok && ofn.nFilterIndex == 2 ? L".psd" : L".pcc";
	}
	if (want) {
		if (!append_ext_safe(out, cap, want)) return false;
		if (GetFileAttributesW(out) != INVALID_FILE_ATTRIBUTES) {
			if (MessageBoxW(a->hwnd, L"The target file already exists. Replace it?", L"Save As", MB_YESNO | MB_ICONWARNING) != IDYES)
				return false;
		}
	}
	return true;
}

static void new_dialog(void *app) {
	App *a = app;
	a->dialog = 1;
}

/* Button-up releases the capture before it handles the release: WM_CAPTURECHANGED (sent during
 * ReleaseCapture) must not treat that as capture lost to someone else. */
static bool g_own_release;
static void release_own_capture(void) {
	g_own_release = true;
	ReleaseCapture();
	g_own_release = false;
}

static void message(void *app, const char *title, const char *text) {
	App *a = app;
	wchar_t t[128], m[600];
	MultiByteToWideChar(CP_UTF8, 0, title, -1, t, 128);
	MultiByteToWideChar(CP_UTF8, 0, text, -1, m, 600);
	if (GetCapture() == a->hwnd) ReleaseCapture();
	MessageBoxW(a->hwnd, m, t, MB_OK | MB_ICONINFORMATION);
}

/* ---- painting ---- */

static void paint_now(HWND hwnd) {
	RedrawWindow(hwnd, NULL, NULL, RDW_INVALIDATE | RDW_UPDATENOW);
}

/* The loading bar of a long open (io_progress): drawn straight on the window over the canvas,
 * at most every 50 ms, while the open runs on this thread. PeekMessage tells Windows the app is
 * alive, so it does not grey the window out as "Not responding" during a 50-second PSB. */
static void open_progress(void *ctx, float frac, const char *what) {
	static unsigned long long last;
	static const char *last_what;
	App *a = ctx;
	MSG m;
	PeekMessageW(&m, NULL, 0, 0, PM_NOREMOVE);
	if (!what || !g_hwnd) { last_what = NULL; return; }
	unsigned long long now = GetTickCount64();
	if (frac > 0.0f && frac < 0.999f && what == last_what && now - last < 33) return;
	last = now;
	last_what = what;
	RECT cr;
	GetClientRect(g_hwnd, &cr);
	Rect c = rect_is_empty(a->canvas_r) ? rect_make(cr.left, cr.top, cr.right, cr.bottom) : a->canvas_r;
	int pw = imin(S(&a->ui, 400), rect_w(c) - 24), ph = S(&a->ui, 76);
	Rect panel = rect_xywh((c.x0 + c.x1 - pw) / 2, (c.y0 + c.y1 - ph) / 2, pw, ph);
	int pad = S(&a->ui, 16);
	Rect bar = rect_make(panel.x0 + pad, panel.y1 - pad - S(&a->ui, 10), panel.x1 - pad, panel.y1 - pad);
	float f = fclamp(frac, 0.0f, 1.0f);
	Rect done = rect_make(bar.x0, bar.y0, bar.x0 + (int)(rect_w(bar) * f), bar.y1);
	Rect tr = rect_make(panel.x0 + pad, panel.y0 + pad - S(&a->ui, 2), panel.x1 - pad, bar.y0 - S(&a->ui, 6));
	if (a->ui.fb.px && a->ui.fb.w > 0 && a->ui.fb.h > 0) {
		char label[128];
		snprintf(label, sizeof label, "%s...  %d%%", what, (int)(f * 100.0f + 0.5f));
		fb_reset_clip(&a->ui.fb);
		Rect sh = rect_make(panel.x0 + 3, panel.y0 + 4, panel.x1 + 3, panel.y1 + 4);
		fill_rrect(&a->ui.fb, sh, (float)S(&a->ui, 10), rgba(0, 0, 0, 130));
		fill_rrect(&a->ui.fb, panel, (float)S(&a->ui, 10), rgb(44, 48, 56));
		stroke_rrect(&a->ui.fb, panel, (float)S(&a->ui, 10), 1.5f, rgb(88, 146, 232));
		fill_rrect(&a->ui.fb, bar, (float)S(&a->ui, 5), rgb(24, 26, 30));
		if (rect_w(done) > 0) fill_rrect(&a->ui.fb, done, (float)S(&a->ui, 5), rgb(72, 152, 245));
		draw_text(&a->ui.fb, tr, label, FONT_MEDIUM, rgb(242, 245, 250), ALIGN_LEFT);
		if (plat_present_d3d11(g_hwnd, a->ui.fb.px, a->ui.fb.w, a->ui.fb.h)) return;
		HDC dc = GetDC(g_hwnd);
		BitBlt(dc, panel.x0, panel.y0, rect_w(panel), rect_h(panel), a->ui.fb.dc, panel.x0, panel.y0, SRCCOPY);
		ReleaseDC(g_hwnd, dc);
		return;
	}
	RECT rp = { panel.x0, panel.y0, panel.x1, panel.y1 };
	RECT rb = { bar.x0, bar.y0, bar.x1, bar.y1 };
	RECT rd = { done.x0, done.y0, done.x1, done.y1 };
	RECT rt = { tr.x0, tr.y0, tr.x1, tr.y1 };
	HDC dc = GetDC(g_hwnd);
	HBRUSH bg = CreateSolidBrush(RGB(50, 50, 50)), track = CreateSolidBrush(RGB(30, 30, 30)), fill = CreateSolidBrush(RGB(64, 140, 230));
	FillRect(dc, &rp, bg);
	FillRect(dc, &rb, track);
	FillRect(dc, &rd, fill);
	wchar_t label[128];
	_snwprintf(label, 128, L"%hs...  %d%%", what, (int)(f * 100.0f + 0.5f)); /* ASCII: cl reads the source as cp1252 */
	SetBkMode(dc, TRANSPARENT);
	SetTextColor(dc, RGB(230, 230, 230));
	HGDIOBJ old = SelectObject(dc, GetStockObject(DEFAULT_GUI_FONT));
	DrawTextW(dc, label, -1, &rt, DT_LEFT | DT_SINGLELINE | DT_VCENTER);
	SelectObject(dc, old);
	DeleteObject(bg); DeleteObject(track); DeleteObject(fill);
	ReleaseDC(g_hwnd, dc);
}

static void update_ants_timer(void) {
	bool want = app_wants_ticks(&g_app); /* what needs ticks is listed there (app_state.c) */
	if (want != g_app.ants_timer) {
		if (want) SetTimer(g_hwnd, ANTS_TIMER, 120, NULL);
		else KillTimer(g_hwnd, ANTS_TIMER);
		g_app.ants_timer = want;
	}
}

static void open_file(const wchar_t *path) {
	if (!app_wants_close(&g_app)) return;
	if (session_open_path(&g_app.s, path)) app_after_document(&g_app);
	paint_now(g_hwnd);
}

/* Files dropped on the canvas of an open document are placed in it, one Place Embedded layer each,
 * as PhotoCraft's canvas::window_drop does (an open Free Transform is applied first, #4833);
 * dropped anywhere else (panels, the Home screen, over a dialog) the first one opens. */
static void drop_files(HWND hwnd, HDROP hd) {
	App *a = &g_app;
	POINT pt = { 0, 0 };
	bool in_client = DragQueryPoint(hd, &pt) != 0;
	bool on_canvas = in_client && a->s.doc && !a->dialog && rect_contains(a->canvas_r, pt.x, pt.y);
	UINT n = DragQueryFileW(hd, 0xFFFFFFFF, NULL, 0);
	wchar_t path[MAX_PATH];
	SetForegroundWindow(hwnd); /* the drop brings the window up, as Photoshop does */
	if (!on_canvas) {
		if (n > 0 && DragQueryFileW(hd, 0, path, MAX_PATH)) open_file(path);
		return;
	}
	if (app_transform_active(a)) app_transform_commit(a);
	if (app_transform_busy(a)) app_transform_wait(a);
	for (UINT i = 0; i < n; i++)
		if (DragQueryFileW(hd, i, path, MAX_PATH) && !m3_place(&a->s, path, false)) break;
	paint_now(hwnd);
}

/* ---- pen input (WM_POINTER): pressure and the coalesced samples between messages ---- */

static bool g_pen_ui; /* this pen contact started outside the canvas: let Windows turn it into mouse input */

static void pen_point(HWND hwnd, const POINTER_PEN_INFO *pi, double *x, double *y, float *pressure) {
	POINT p = pi->pointerInfo.ptPixelLocation;
	ScreenToClient(hwnd, &p);
	/* HIMETRIC location gives sub-pixel precision when the device reports it */
	*x = p.x;
	*y = p.y;
	*pressure = (pi->penMask & PEN_MASK_PRESSURE) ? pi->pressure / 1024.0f : 1.0f;
	{
		g_app.pen_tilt_x = (pi->penMask & PEN_MASK_TILT_X) ? (float)pi->tiltX / 90.0f : 0.0f;
		g_app.pen_tilt_y = (pi->penMask & PEN_MASK_TILT_Y) ? (float)pi->tiltY / 90.0f : 0.0f;
		g_app.pen_rotation = (pi->penMask & PEN_MASK_ROTATION) ? (float)pi->rotation : 0.0f;
		g_app.s.pen_tilt_x = g_app.pen_tilt_x;
		g_app.s.pen_tilt_y = g_app.pen_tilt_y;
		g_app.s.pen_rotation = g_app.pen_rotation;
	}
}

static void pen_sync_eraser(const POINTER_PEN_INFO *pi) {
	bool eraser = (pi->penFlags & (PEN_FLAG_INVERTED | PEN_FLAG_ERASER)) != 0;
	if (eraser) app_tool_swap_begin(&g_app, TOOL_SWAP_PEN_ERASER, TOOL_ERASER);
	else app_tool_swap_end(&g_app, TOOL_SWAP_PEN_ERASER);
}

static LRESULT handle_pointer(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
	UINT32 id = GET_POINTERID_WPARAM(wp);
	POINTER_INPUT_TYPE type;
	if (!GetPointerType(id, &type) || type != PT_PEN) return DefWindowProcW(hwnd, msg, wp, lp);
	POINTER_PEN_INFO pi;
	if (!GetPointerPenInfo(id, &pi)) return DefWindowProcW(hwnd, msg, wp, lp);
	double x, y;
	float pr;
	pen_point(hwnd, &pi, &x, &y, &pr);
	pen_sync_eraser(&pi);
	Ui *u = &g_app.ui;
	u->mx = (int)x;
	u->my = (int)y;
	if (msg == WM_POINTERDOWN) {
		bool barrel = (pi.penFlags & PEN_FLAG_BARREL) != 0;
		if (barrel) {
			if (app_canvas_press(&g_app, (int)x, (int)y, 2, pr, key_mods(), true)) {
				g_pen_ui = true;
				paint_now(hwnd);
				return 0;
			}
		}
		if (!barrel && app_canvas_press(&g_app, (int)x, (int)y, 0, pr, key_mods(), true)) {
			g_pen_ui = false;
			SetCapture(hwnd);
			update_ants_timer();
			paint_now(hwnd);
			return 0;
		}
		g_pen_ui = true;
		return DefWindowProcW(hwnd, msg, wp, lp);
	}
	if (msg == WM_POINTERUPDATE) {
		if (g_pen_ui || g_app.gesture == GESTURE_NONE) return DefWindowProcW(hwnd, msg, wp, lp);
		UINT32 count = 0;
		POINTER_PEN_INFO hist[64];
		count = 64;
		note_input();
		if (GetPointerPenInfoHistory(id, &count, hist) && count > 1) {
			if (count > 64) count = 64;
			for (int i = (int)count - 1; i >= 0; i--) { /* oldest first */
				double hx, hy;
				float hp;
				pen_point(hwnd, &hist[i], &hx, &hy, &hp);
				app_canvas_motion(&g_app, hx, hy, hp, key_mods());
			}
		} else {
			app_canvas_motion(&g_app, x, y, pr, key_mods());
		}
		InvalidateRect(hwnd, NULL, FALSE);
		return 0;
	}
	if (msg == WM_POINTERUP) {
		if (g_pen_ui) { g_pen_ui = false; return DefWindowProcW(hwnd, msg, wp, lp); }
		release_own_capture();
		app_canvas_release(&g_app, (int)x, (int)y, key_mods());
		update_ants_timer();
		paint_now(hwnd);
		return 0;
	}
	return DefWindowProcW(hwnd, msg, wp, lp);
}

/* ---- window procedure ---- */

static bool g_shutdown_blocked;
static void update_shutdown_block(HWND hwnd, const App *a) {
	bool want = a && a->s.doc && a->s.modified;
	if (want && !g_shutdown_blocked) g_shutdown_blocked = ShutdownBlockReasonCreate(hwnd, L"Unsaved changes") != FALSE;
	else if (!want && g_shutdown_blocked) { ShutdownBlockReasonDestroy(hwnd); g_shutdown_blocked = false; }
}
static LRESULT handle_query_endsession(HWND hwnd, const App *a) {
	update_shutdown_block(hwnd, a);
	return g_shutdown_blocked ? FALSE : TRUE;
}

static LRESULT CALLBACK wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
	app_replay_record_msg(msg, wp, lp, key_mods());
	App *a = &g_app;
	Ui *u = &a->ui;
	switch (msg) {
	case WM_PAINT: {
		PAINTSTRUCT ps;
		HDC dc = BeginPaint(hwnd, &ps);
		if (u->fb.w > 0 && u->fb.h > 0) plat_present_ensure(hwnd, u->fb.w, u->fb.h);
		app_frame(a);
		{
			PC_ZONE_BEGIN("present", CAT_UI);
			bool ok = a->gpu_canvas_active
				? plat_present_d3d11_view(hwnd, u->fb.px, u->fb.w, u->fb.h, a->gpu_canvas_rect, plat_present_gpu())
				: plat_present_d3d11(hwnd, u->fb.px, u->fb.w, u->fb.h);
			if (!ok)
				BitBlt(dc, 0, 0, u->fb.w, u->fb.h, u->fb.dc, 0, 0, SRCCOPY);
			PC_ZONE_END();
		}
		EndPaint(hwnd, &ps);
		if (a->s.doc && (a->s.cache.slice_pending || compose_gpu_view_pending(&a->s.cache))) InvalidateRect(hwnd, NULL, FALSE);
		if (g_input_tick) {
			trace_gauge(G_INPUT_LATENCY_MS, (double)(plat_ticks() - g_input_tick) * 1000.0 / (double)plat_tick_freq());
			g_input_tick = 0;
		}
		trace_gauge(G_FRAME_MS, a->frame_ms);
		PC_COUNT(C_FRAMES, 1);
		trace_frame_end();
		update_shutdown_block(hwnd, a);
		update_ants_timer();
		return 0;
	}
	case WM_ERASEBKGND:
		return 1;
	case WM_SIZE:
		InvalidateRect(hwnd, NULL, FALSE);
		return 0;
	case WM_GETMINMAXINFO: {
		MINMAXINFO *mm = (MINMAXINFO *)lp;
		float sc = a->ui.sc > 0.0f ? a->ui.sc : 1.0f;
		mm->ptMinTrackSize.x = (LONG)(900 * sc);
		mm->ptMinTrackSize.y = (LONG)(600 * sc);
		return 0;
	}
	case WM_DPICHANGED: {
		app_set_scale(a, HIWORD(wp) / 96.0f);
		a->dirty_chrome = true;
		RECT *r = (RECT *)lp;
		SetWindowPos(hwnd, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
		InvalidateRect(hwnd, NULL, FALSE);
		return 0;
	}
	case WM_POINTERDOWN: case WM_POINTERUPDATE: case WM_POINTERUP:
		return handle_pointer(hwnd, msg, wp, lp);
	case WM_MOUSEMOVE: {
		int x = (short)LOWORD(lp), y = (short)HIWORD(lp), mods = key_mods();
		if (x == u->mx && y == u->my && mods == u->mods && a->gesture == GESTURE_NONE)
			return 0;
		u->mx = x;
		u->my = y;
		u->mods = mods;
		if (a->gesture != GESTURE_NONE && !a->pen_active) app_canvas_motion(a, x, y, 1.0f, u->mods);
		note_input();
		InvalidateRect(hwnd, NULL, FALSE);
		return 0;
	}
	case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: case WM_MBUTTONDOWN: case WM_RBUTTONDOWN: {
		int x = (short)LOWORD(lp), y = (short)HIWORD(lp);
		app_tool_swap_end(a, TOOL_SWAP_PEN_ERASER); /* the mouse is back: the pen's eraser end let go */
		u->mx = x;
		u->my = y;
		u->mods = key_mods();
		SetCapture(hwnd);
		int button = msg == WM_MBUTTONDOWN ? 1 : msg == WM_RBUTTONDOWN ? 2 : 0;
		if (button == 2) u->rdown = true;
		if (msg == WM_LBUTTONDBLCLK && a->s.poly_active && app_canvas_wants(a, x, y)) {
			tool_double_click(&a->s, x, y);
			paint_now(hwnd);
			return 0;
		}
		if (app_canvas_press(a, x, y, button, 1.0f, u->mods, false)) {
			a->pen_active = false;
			update_ants_timer();
			paint_now(hwnd);
			return 0;
		}
		if (button == 0) {
			u->down = true;
			u->pressed = true;
			u->dbl = msg == WM_LBUTTONDBLCLK;
			u->press_x = x;
			u->press_y = y;
		} else if (button == 2) {
			u->rpressed = true;
		}
		paint_now(hwnd);
		update_ants_timer(); /* a held toolbox button (ui_hold, set by that frame) opens its flyout on the timer */
		return 0;
	}
	case WM_LBUTTONUP: case WM_MBUTTONUP: case WM_RBUTTONUP: {
		int x = (short)LOWORD(lp), y = (short)HIWORD(lp);
		release_own_capture();
		u->mx = x;
		u->my = y;
		u->mods = key_mods();
		if (a->gesture != GESTURE_NONE) {
			app_canvas_release(a, x, y, u->mods);
		} else if (msg == WM_LBUTTONUP) {
			u->down = false;
			u->released = true;
		} else if (msg == WM_RBUTTONUP) {
			u->rdown = false;
			u->rreleased = true;
		}
		update_ants_timer();
		paint_now(hwnd);
		return 0;
	}
	case WM_CAPTURECHANGED:
		/* our own release on button-up: the up handler finishes the click; resetting here would
		 * forget which button was pressed, and no toolbox or panel button could ever fire */
		if (g_own_release) return 0;
		if (a->gesture != GESTURE_NONE && (HWND)lp != hwnd) {
			/* capture lost mid-stroke (e.g. a dialog): finish the stroke where it is */
			app_canvas_release(a, u->mx, u->my, 0);
		}
		if ((HWND)lp != hwnd) { u->down = false; u->active = 0; }
		return 0;
	case WM_KILLFOCUS:
		a->space = false;
		app_tool_swap_end(a, a->tool_swap); /* Alt+Tab: the key-up never comes, give the tool back now */
		u->down = false;
		u->active = 0;
		return 0;
	case WM_MOUSEWHEEL: case WM_MOUSEHWHEEL: {
		POINT p = { (short)LOWORD(lp), (short)HIWORD(lp) };
		ScreenToClient(hwnd, &p);
		float delta = (short)HIWORD(wp) / 120.0f;
		if (msg == WM_MOUSEHWHEEL) delta = -delta;
		app_wheel(a, p.x, p.y, delta, key_mods(), msg == WM_MOUSEHWHEEL);
		u->mods = key_mods();
		InvalidateRect(hwnd, NULL, FALSE);
		return 0;
	}
	case WM_KEYDOWN: case WM_SYSKEYDOWN: {
		int vk = (int)wp;
		int mods = key_mods();
		u->mods = mods;
		if (vk == VK_SPACE && (lp & (1 << 30))) return 0; /* auto-repeat */
		if (app_key(a, vk, mods)) {
			update_ants_timer();
			paint_now(hwnd);
			return 0;
		}
		if (u->nkeys < 32) u->keys[u->nkeys++] = vk;
		paint_now(hwnd);
		if (msg == WM_SYSKEYDOWN && vk != VK_F4) return 0;
		return msg == WM_SYSKEYDOWN ? DefWindowProcW(hwnd, msg, wp, lp) : 0;
	}
	case WM_KEYUP: case WM_SYSKEYUP:
		app_key_up(a, (int)wp);
		u->mods = key_mods();
		InvalidateRect(hwnd, NULL, FALSE);
		return msg == WM_SYSKEYUP ? 0 : 0;
	case WM_SYSCHAR:
		return 0; /* no beep for Alt shortcuts */
	case WM_CHAR:
		if (u->focus && u->nchars < 64) {
			u->chars[u->nchars++] = (wchar_t)wp;
			paint_now(hwnd);
		} else if (app_char(a, (wchar_t)wp)) {
			paint_now(hwnd);
		}
		return 0;
	case WM_TIMER:
		if (wp == ANTS_TIMER) {
			if (app_tick(a)) InvalidateRect(hwnd, NULL, FALSE);
			update_ants_timer();
		}
		return 0;
	case WM_SETCURSOR:
		if (LOWORD(lp) == HTCLIENT) {
			if (app_cursor_hidden()) SetCursor(NULL);
			else SetCursor(LoadCursorW(NULL, u->cursor ? u->cursor : IDC_ARROW));
			return TRUE;
		}
		break;
	case WM_DROPFILES: {
		drop_files(hwnd, (HDROP)wp);
		DragFinish((HDROP)wp);
		return 0;
	}
	case WM_APP_LLM_REQ:
		app_llm_handle_msg(a, hwnd);
		return 0;
	case WM_QUERYENDSESSION:
		return handle_query_endsession(hwnd, a);
	case WM_CLOSE:
		if (app_wants_close(a)) DestroyWindow(hwnd);
		return 0;
	case WM_DESTROY:
		update_shutdown_block(hwnd, NULL);
		plat_present_shutdown();
		PostQuitMessage(0);
		return 0;
	}
	return DefWindowProcW(hwnd, msg, wp, lp);
}

/* The bench talks to the parent console when there is one: this is a WINDOWS-subsystem binary. */
static void bench_console(void) {
	if (AttachConsole(ATTACH_PARENT_PROCESS)) {
		(void)!freopen("CONOUT$", "w", stdout);
		(void)!freopen("CONOUT$", "w", stderr);
	}
}

/* cphoto.exe --bench <script> [--repeat N] [--json out.json] [--baseline baseline.txt]
 * Headless: no window, no interaction. Exit code 1 when the script fails or the baseline regresses
 * (docs/RULES.md 2.3). The counters are the first repetition's; the times are p50/p95 over N. */
static int run_bench_cli(int argc, wchar_t **argv, int at) {
	bench_console();
	if (at >= argc) {
		printf("usage: cphoto.exe --bench <script> [--repeat N] [--json out.json] [--baseline baseline.txt]\n");
		return 2;
	}
	trace_set_enabled(true); /* the counters the bench reports are the tracer's (RULES 2.3) */
	const wchar_t *script = argv[at];
	const wchar_t *json = L"obj/bench.json";
	const wchar_t *baseline = NULL;
	int reps = 5;
	for (int i = at + 1; i < argc; i++) {
		if (!wcscmp(argv[i], L"--repeat") && i + 1 < argc) { reps = _wtoi(argv[++i]); continue; }
		if (!wcscmp(argv[i], L"--json") && i + 1 < argc) { json = argv[++i]; continue; }
		if (!wcscmp(argv[i], L"--baseline") && i + 1 < argc) { baseline = argv[++i]; continue; }
		printf("bench: unknown option %ls\n", argv[i]);
		return 2;
	}
	Session *s = xmalloc(sizeof *s);
	BenchResult *r = xmalloc(sizeof *r);
	session_init(s, (Services){ 0 });
	bool ok = bench_run_file(s, script, reps, r);
	if (!ok) {
		printf("bench: %s: %s\n", r->script[0] ? r->script : "(script)", r->error[0] ? r->error : "the run failed");
	} else if (!bench_write_json(r, json)) {
		printf("bench: could not write the JSON summary\n");
		ok = false;
	} else {
		for (int i = 0; i < r->nsteps; i++) {
			const BenchStep *st = &r->step[i];
			printf("%-36.36s tiles %6lld  allocs %6lld  p50 %7.2f ms  p95 %7.2f ms\n", st->name,
				(long long)st->tiles_composed, (long long)st->allocs,
				bench_pct(st->ms, r->reps, 50), bench_pct(st->ms, r->reps, 95));
		}
		printf("total p50 %.2f ms  p95 %.2f ms  over %d repetition(s)\n",
			bench_pct(r->total_ms, r->reps, 50), bench_pct(r->total_ms, r->reps, 95), r->reps);
	}
	if (ok && baseline) {
		char report[4096];
		if (bench_check_baseline(r, baseline, report, sizeof report) > 0) ok = false;
		printf("%s\n", report);
	}
	session_close_document(s);
	xfree(r);
	xfree(s);
	return ok ? 0 : 1;
}

/* cphoto.exe --run <script.txt> [doc.psd] [--out out.psd] */
static int run_headless_cli(int argc, wchar_t **argv, int at) {
	bench_console();
	if (at >= argc) {
		printf("usage: cphoto.exe --run <script.txt> [doc.psd] [--out out.psd]\n");
		return 2;
	}
	const wchar_t *script = argv[at];
	const wchar_t *doc_path = NULL;
	const wchar_t *out_path = NULL;
	for (int i = at + 1; i < argc; i++) {
		if (!wcscmp(argv[i], L"--out") && i + 1 < argc) { out_path = argv[++i]; continue; }
		if (!doc_path) { doc_path = argv[i]; continue; }
		printf("run: unknown option %ls\n", argv[i]);
		return 2;
	}
	Session *s = xmalloc(sizeof *s);
	session_init(s, (Services){ 0 });
	char err[256] = "";
	bool ok = headless_run_file(s, script, doc_path, out_path, err, sizeof err);
	if (!ok) printf("run: %s\n", err[0] ? err : "failed");
	session_close_document(s);
	xfree(s);
	return ok ? 0 : 1;
}

/* Scratch disk: tile bytes beyond the budget go to a file. Defaults
 * to E:\cphoto-scratch when E: exists (C: is nearly full on this PC), else %TEMP%, with half the
 * physical memory for tiles. --scratch <dir> and --tile-budget-mb <n> override; 0 turns it off. */
static void start_scratch(void) {
	wchar_t dir[MAX_PATH] = L"";
	int64_t budget = (int64_t)(plat_physical_memory() / 2);
	bool explicit_budget = false;
	int argc = 0;
	wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
	for (int i = 1; argv && i + 1 < argc; i++) {
		if (wcscmp(argv[i], L"--scratch") == 0) wcsncpy(dir, argv[i + 1], MAX_PATH - 1);
		if (wcscmp(argv[i], L"--tile-budget-mb") == 0) { budget = _wtoi64(argv[i + 1]) << 20; explicit_budget = true; }
	}
	if (argv) LocalFree(argv);
	if (!explicit_budget) budget = spill_default_budget();
	if (budget <= 0) return;
	if (!dir[0]) {
		if (plat_dir_exists(L"E:\\")) wcscpy(dir, L"E:\\cphoto-scratch");
		else if (!GetTempPathW(MAX_PATH, dir)) return;
	}
	CreateDirectoryW(dir, NULL); /* may exist; a real failure is reported by spill_configure */
	spill_configure(dir, budget); /* on failure the reason shows in the HUD and tiles stay in memory */
}

/* The window's flags and the document named on the command line; returns the opened path. */
/* The live LLM pipe is off unless asked for (--llm-pipe or CPHOTO_LLM_PIPE=1): while it is on,
 * any process of this user can drive the editor. */
static bool llm_pipe_wanted(int argc, wchar_t **argv) {
	wchar_t env[8] = L"";
	if (GetEnvironmentVariableW(L"CPHOTO_LLM_PIPE", env, 8) > 0 && env[0] == L'1') return true;
	for (int i = 1; argv && i < argc; i++)
		if (!wcscmp(argv[i], L"--llm-pipe")) return true;
	return false;
}

static const wchar_t *open_args(int argc, wchar_t **argv) {
	const wchar_t *opened_doc = NULL;
	for (int i = 1; argv && i < argc; i++) {
		if (!wcscmp(argv[i], L"--trace")) { g_app.hud = true; trace_set_enabled(true); continue; }
		if (!wcscmp(argv[i], L"--verify-canvas")) { g_app.verify_canvas = true; continue; }
		if (!wcscmp(argv[i], L"--record") || !wcscmp(argv[i], L"--replay") || !wcscmp(argv[i], L"--replay-check") ||
			!wcscmp(argv[i], L"--trace-out") || !wcscmp(argv[i], L"--scratch") || !wcscmp(argv[i], L"--tile-budget-mb")) { i++; continue; }
		if (!wcscmp(argv[i], L"--update-expected") || !wcscmp(argv[i], L"--llm-pipe")) continue;
		/* --untitled <file>: Image > Duplicate's copy opens with no path, unsaved */
		bool untitled = !wcscmp(argv[i], L"--untitled") && i + 1 < argc;
		if (untitled) i++;
		if (session_open_path(&g_app.s, argv[i])) {
			if (untitled) { g_app.s.doc->path[0] = 0; g_app.s.modified = true; g_app.s.saved_pos = -1; }
			app_after_document(&g_app);
			opened_doc = argv[i];
		}
	}
	return opened_doc;
}

/* The interactive app runs with the perf/trace-plan features cphoto-optin.bat used to turn on
 * (not CPHOTO_CPU_PYR: 2.5-6x slower CPU tiles). A variable already set, to 0 or 1, wins. Bench,
 * headless, MCP, self-test, record and replay runs keep the engine defaults the gates check.
 * Must run before anything reads a switch: env_lookup caches the first answer. */
static void app_default_switches(void) {
	int argc = 0;
	wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
	static const wchar_t *const tool_args[] = { L"--bench", L"--run", L"--mcp", L"--llm-selftest",
		L"--record", L"--replay", L"--replay-check", L"--dump-config" };
	for (int i = 1; argv && i < argc; i++) {
		if (wcscmp(argv[i], L"--no-simd") == 0) _putenv_s("CPHOTO_NO_SIMD", "1");
		for (size_t k = 0; k < sizeof tool_args / sizeof tool_args[0]; k++)
			if (wcscmp(argv[i], tool_args[k]) == 0) { LocalFree(argv); return; }
	}
	if (argv) LocalFree(argv);
	static const char *const on[] = { "CPHOTO_GRAPH", "CPHOTO_LIVE_XF", "CPHOTO_RENDER_THREAD",
		"CPHOTO_RAM_TIER", "CPHOTO_GPU_LAYER_MIPS", "CPHOTO_ZOOM_PREFETCH", "CPHOTO_MOVE_BG_GROUP_FX",
		"CPHOTO_LAZY_PCC", "CPHOTO_LIVE_MOVE" }; /* retained Move offsets: a plain raster layer keeps ox/oy */
	for (size_t k = 0; k < sizeof on / sizeof on[0]; k++)
		if (!getenv(on[k])) _putenv_s(on[k], "1");
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, PWSTR cmd, int show) {
	(void)prev; (void)cmd; app_default_switches();
	SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
	trace_init();
	plat_crash_handler_install();
	par_init();
	io_init();
	start_scratch();

	/* the bench runs before any window exists: no UI, no assets, no interaction */
	int argc = 0;
	wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
	if (argv) {
		for (int i = 1; i < argc; i++) {
			if (!wcscmp(argv[i], L"--bench")) { int rc = run_bench_cli(argc, argv, i + 1); LocalFree(argv); return rc; }
			if (!wcscmp(argv[i], L"--run")) { int rc = run_headless_cli(argc, argv, i + 1); LocalFree(argv); return rc; }
			if (!wcscmp(argv[i], L"--mcp")) { int rc = app_llm_run_cli(argc, argv, i + 1); LocalFree(argv); return rc; }
			if (!wcscmp(argv[i], L"--llm-selftest")) { int rc = app_llm_selftest_cli(argc, argv, i + 1); LocalFree(argv); return rc; }
			if (!wcscmp(argv[i], L"--dump-config")) { bench_console(); pc_log_dump_config(stdout); LocalFree(argv); return 0; }
		}
	}

	/* assets live next to the executable */
	plat_temp_cleanup_old(L"cphoto-smart", 7);
	wchar_t exe[MAX_PATH], dir[MAX_PATH];
	GetModuleFileNameW(NULL, exe, MAX_PATH);
	wcscpy(dir, exe);
	wchar_t *slash = wcsrchr(dir, L'\\');
	if (slash) *slash = 0;
	swprintf(g_app.ui.asset_dir, MAX_PATH, L"%s\\assets", dir);
	wchar_t fonts[MAX_PATH];
	swprintf(fonts, MAX_PATH, L"%s\\fonts", g_app.ui.asset_dir);
	gfx_load_fonts(fonts);

	WNDCLASSEXW wc = { sizeof wc };
	wc.style = CS_DBLCLKS;
	wc.lpfnWndProc = wndproc;
	wc.hInstance = inst;
	wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
	wc.hIcon = LoadIconW(NULL, IDI_APPLICATION);
	wc.lpszClassName = L"cphoto";
	RegisterClassExW(&wc);

	const wchar_t *rec_path = NULL, *rep_path = NULL, *trace_out = L"traces\\replay.json";
	bool rep_check = false, rep_update = false;
	int win_w = 1600, win_h = 1000;
	bool llm_pipe = llm_pipe_wanted(argc, argv);
	for (int i = 1; argv && i < argc; i++) {
		if (!wcscmp(argv[i], L"--record") && i + 1 < argc) rec_path = argv[++i];
		else if (!wcscmp(argv[i], L"--replay") && i + 1 < argc) rep_path = argv[++i];
		else if (!wcscmp(argv[i], L"--replay-check") && i + 1 < argc) { rep_path = argv[++i]; rep_check = true; }
		else if (!wcscmp(argv[i], L"--update-expected")) rep_update = true;
		else if (!wcscmp(argv[i], L"--trace-out") && i + 1 < argc) trace_out = argv[++i];
	}
	if (rep_path) {
		app_replay_peek_window(rep_path, &win_w, &win_h);
		if (rep_check) bench_console();
	}

	g_hwnd = CreateWindowExW(WS_EX_ACCEPTFILES, L"cphoto", L"cphoto", WS_OVERLAPPEDWINDOW,
		CW_USEDEFAULT, CW_USEDEFAULT, win_w, win_h, NULL, NULL, inst, NULL);
	BOOL dark = TRUE;
	DwmSetWindowAttribute(g_hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof dark);
	float scale = GetDpiForWindow(g_hwnd) / 96.0f;
	app_init(&g_app, g_hwnd, scale);
	Services sv = { pick_open, pick_save, new_dialog, message, app_type_rasterize, app_type_glyph_path, &g_app };
	session_init(&g_app.s, sv);
	g_app.s.move_auto_select = true; /* Rob: the Move tool picks the layer under the pointer by default */
	snprintf(g_app.s.status, sizeof g_app.s.status, "Ready");
	io_set_progress(open_progress, &g_app);

	/* the window first, so a file named on the command line opens with its loading bar showing */
	if (rep_check) {
		ShowWindow(g_hwnd, SW_HIDE);
	} else if (rep_path) {
		ShowWindow(g_hwnd, SW_SHOWNORMAL);
		UpdateWindow(g_hwnd);
	} else {
		ShowWindow(g_hwnd, show == SW_SHOWDEFAULT || show == SW_SHOWNORMAL ? SW_SHOWMAXIMIZED : show);
		UpdateWindow(g_hwnd);
	}
	const wchar_t *opened_doc = open_args(argc, argv);
	if (rec_path) {
		RECT wr; GetWindowRect(g_hwnd, &wr);
		app_replay_record_start(rec_path, wr.right - wr.left, wr.bottom - wr.top, opened_doc);
	}
	if (rep_path) {
		int rc = app_replay_run(&g_app, g_hwnd, rep_path, rep_check ? NULL : trace_out, rep_check, rep_update);
		if (argv) LocalFree(argv);
		session_close_document(&g_app.s);
		app_ai_shutdown();
		return rc;
	}
	if (argv) LocalFree(argv);
	InvalidateRect(g_hwnd, NULL, FALSE);
	if (llm_pipe) app_llm_server_start(&g_app, g_hwnd, NULL);

	MSG m;
	while (GetMessageW(&m, NULL, 0, 0) > 0) {
		TranslateMessage(&m);
		DispatchMessageW(&m);
	}
	app_llm_server_stop();
	app_replay_record_stop();
	app_ai_shutdown();
	return 0;
}
