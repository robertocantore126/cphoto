/* L6 MCP stdio server, GUI named-pipe server, --attach client, and ui_screenshot. */
#define PC_MEM_TAG MEM_UI
#include "app_llm.h"
#include "app_type.h"
#include "llm.h"
#include "menu_catalog.h"
#include "plat.h"
#include "trace/trace.h"
#include <stdio.h>
#include <string.h>

#define DEFAULT_PIPE_NAME L"\\\\.\\pipe\\cphoto-mcp"
#define MAX_MSG_BYTES (32u * 1024u * 1024u)

/* ---- stdio JSON-RPC framing (supports both newline-delimited and Content-Length) ---- */

static bool read_exact(HANDLE h, void *buf, size_t n) {
	uint8_t *p = buf;
	size_t got = 0;
	while (got < n) {
		DWORD chunk = 0;
		DWORD want = (DWORD)((n - got) > 65536 ? 65536 : (n - got));
		if (!ReadFile(h, p + got, want, &chunk, NULL) || chunk == 0) return false;
		got += chunk;
	}
	return true;
}

static bool write_exact(HANDLE h, const void *buf, size_t n) {
	const uint8_t *p = buf;
	size_t sent = 0;
	while (sent < n) {
		DWORD chunk = 0;
		DWORD want = (DWORD)((n - sent) > 65536 ? 65536 : (n - sent));
		if (!WriteFile(h, p + sent, want, &chunk, NULL) || chunk == 0) return false;
		sent += chunk;
	}
	return true;
}

static char *read_line(HANDLE h, size_t *out_len) {
	size_t cap = 1024, len = 0;
	char *buf = xmalloc(cap);
	for (;;) {
		char c = 0;
		DWORD got = 0;
		if (!ReadFile(h, &c, 1, &got, NULL) || got == 0) {
			if (len == 0) { xfree(buf); return NULL; }
			break;
		}
		if (c == '\n') break;
		if (c == '\r') continue;
		if (len + 2 > cap) { cap *= 2; buf = xrealloc(buf, cap); }
		buf[len++] = c;
	}
	buf[len] = 0;
	if (out_len) *out_len = len;
	return buf;
}

static char *mcp_read_message(HANDLE hin, size_t *out_len, bool *out_framed) {
	for (;;) {
		size_t len = 0;
		char *line = read_line(hin, &len);
		if (!line) return NULL;
		if (len == 0) { xfree(line); continue; }
		if (_strnicmp(line, "Content-Length:", 15) == 0) {
			size_t clen = (size_t)_atoi64(line + 15);
			xfree(line);
			for (;;) {
				size_t hlen = 0;
				char *hdr = read_line(hin, &hlen);
				if (!hdr) return NULL;
				xfree(hdr);
				if (hlen == 0) break;
			}
			if (clen == 0 || clen > MAX_MSG_BYTES) return NULL;
			char *body = xmalloc(clen + 1);
			if (!read_exact(hin, body, clen)) { xfree(body); return NULL; }
			body[clen] = 0;
			if (out_len) *out_len = clen;
			if (out_framed) *out_framed = true;
			return body;
		}
		if (out_len) *out_len = len;
		if (out_framed) *out_framed = false;
		return line;
	}
}

static bool mcp_write_message(HANDLE hout, const char *msg, size_t len, bool framed) {
	if (framed) {
		char hdr[64];
		int hn = snprintf(hdr, sizeof hdr, "Content-Length: %zu\r\n\r\n", len);
		if (!write_exact(hout, hdr, (size_t)hn)) return false;
		return write_exact(hout, msg, len);
	}
	if (!write_exact(hout, msg, len)) return false;
	return write_exact(hout, "\n", 1);
}

/* ---- length-prefixed pipe transport ---- */

static bool pipe_send_frame(HANDLE pipe, const char *data, uint32_t len) {
	if (!write_exact(pipe, &len, sizeof len)) return false;
	return len ? write_exact(pipe, data, len) : true;
}

static char *pipe_recv_frame(HANDLE pipe, uint32_t *out_len) {
	uint32_t len = 0;
	if (!read_exact(pipe, &len, sizeof len)) return NULL;
	if (len > MAX_MSG_BYTES) return NULL;
	char *buf = xmalloc((size_t)len + 1);
	if (len && !read_exact(pipe, buf, len)) { xfree(buf); return NULL; }
	buf[len] = 0;
	if (out_len) *out_len = len;
	return buf;
}

typedef struct {
	App *app;
	HWND hwnd;
	uint64_t prev_doc_id;
} GuiHostCtx;

/* ---- UI screenshot: the window as the screen shows it (PrintWindow with
 * PW_RENDERFULLCONTENT also captures the GPU-presented canvas, which App.ui.fb does not hold),
 * downscaled to max_dim and encoded as PNG ---- */

#ifndef PW_RENDERFULLCONTENT
#define PW_RENDERFULLCONTENT 0x00000002
#endif

static bool gui_ui_screenshot(void *ctx, int max_dim, uint8_t **out_png, size_t *out_len,
	int *out_w, int *out_h, char *err, size_t err_cap) {
	GuiHostCtx *g = ctx;
	RECT rc;
	if (!g || !g->hwnd || !GetClientRect(g->hwnd, &rc) || rc.right <= 0 || rc.bottom <= 0) {
		snprintf(err, err_cap, "the cphoto window is not available (minimized?)");
		return false;
	}
	int sw = rc.right, sh = rc.bottom;
	BITMAPINFO bi = { { sizeof(BITMAPINFOHEADER), sw, -sh, 1, 32, BI_RGB } };
	void *bits = NULL;
	HDC wdc = GetDC(g->hwnd);
	HDC mdc = CreateCompatibleDC(wdc);
	HBITMAP bmp = CreateDIBSection(wdc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
	bool captured = false;
	if (bmp && mdc) {
		HGDIOBJ old = SelectObject(mdc, bmp);
		captured = PrintWindow(g->hwnd, mdc, PW_CLIENTONLY | PW_RENDERFULLCONTENT) != 0;
		if (!captured) captured = BitBlt(mdc, 0, 0, sw, sh, wdc, 0, 0, SRCCOPY) != 0;
		GdiFlush();
		SelectObject(mdc, old);
	}
	ReleaseDC(g->hwnd, wdc);
	if (!captured || !bits) {
		if (bmp) DeleteObject(bmp);
		if (mdc) DeleteDC(mdc);
		snprintf(err, err_cap, "could not capture the window");
		return false;
	}
	int dw = sw, dh = sh;
	if (dw > max_dim || dh > max_dim) {
		if (dw >= dh) { dh = imax(1, (int)((int64_t)sh * max_dim / sw)); dw = max_dim; }
		else { dw = imax(1, (int)((int64_t)sw * max_dim / sh)); dh = max_dim; }
	}
	uint8_t *rgba = xmalloc_try((size_t)dw * (size_t)dh * 4);
	if (!rgba) { DeleteObject(bmp); DeleteDC(mdc); snprintf(err, err_cap, "out of memory for screenshot"); return false; }
	const uint32_t *px = bits;
	for (int dy = 0; dy < dh; dy++) {
		int sy = imin((int)((int64_t)dy * sh / dh), sh - 1);
		for (int dx = 0; dx < dw; dx++) {
			int sx = imin((int)((int64_t)dx * sw / dw), sw - 1);
			uint32_t c = px[(size_t)sy * sw + sx]; /* BGRA in memory */
			uint8_t *dst = rgba + ((size_t)dy * dw + dx) * 4;
			dst[0] = (uint8_t)((c >> 16) & 0xFF);
			dst[1] = (uint8_t)((c >> 8) & 0xFF);
			dst[2] = (uint8_t)(c & 0xFF);
			dst[3] = 255;
		}
	}
	DeleteObject(bmp);
	DeleteDC(mdc);
	bool ok = plat_image_encode_png_memory(dw, dh, rgba, out_png, out_len);
	xfree(rgba);
	if (!ok) { snprintf(err, err_cap, "PNG encoding failed"); return false; }
	if (out_w) *out_w = dw;
	if (out_h) *out_h = dh;
	return true;
}

/* A call must not land in the middle of what the person is doing. */
static const char *gui_busy(void *ctx) {
	GuiHostCtx *g = ctx;
	if (!g || !g->app) return NULL;
	if (g->app->dialog != 0) return "cphoto has a dialog open; it must be closed before an LLM call";
	if (g->app->s.dragging || g->app->layer_dragging) return "the user is dragging in cphoto; try again when the drag ends";
	/* a transform swaps the document's layers for a preview until it is applied or cancelled: a
	 * tool call would read and write that preview, not the document */
	if (app_transform_active(g->app) || app_transform_busy(g->app) || app_puppet_active(g->app))
		return "cphoto is in a transform; apply or cancel it before an LLM call";
	return NULL;
}

static bool gui_free_transform(void *ctx, double scale, double angle_deg, double dx, double dy, bool commit, char *err, size_t err_cap) {
	GuiHostCtx *g = ctx;
	if (!g || !g->app || !g->app->s.doc) { snprintf(err, err_cap, "no document"); return false; }
	if (g->app->dialog != 0) { snprintf(err, err_cap, "cphoto has a dialog open"); return false; }
	return app_transform_scripted(g->app, scale, angle_deg, dx, dy, commit, err, err_cap);
}

static void gui_after_dispatch(void *ctx) {
	GuiHostCtx *g = ctx;
	if (!g || !g->app) return;
	uint64_t cur_id = g->app->s.doc ? g->app->s.doc->id : 0;
	if (cur_id != g->prev_doc_id && g->app->s.doc) {
		app_after_document(g->app);
		g->prev_doc_id = cur_id;
	}
	g->app->dirty_chrome = true;
	if (g->hwnd) InvalidateRect(g->hwnd, NULL, FALSE);
}

/* ---- GUI named-pipe server ---- */

typedef struct {
	volatile long running;
	HWND hwnd;
	wchar_t pipe_name[128];
	HANDLE thread;
	HANDLE req_done_ev;
	CRITICAL_SECTION cs;
	char *pending_req;
	size_t pending_len;
	char *pending_resp;
	bool pending_has_reply;
} PipeServer;

static PipeServer g_srv;

void app_llm_handle_msg(App *a, HWND hwnd) {
	EnterCriticalSection(&g_srv.cs);
	char *req = g_srv.pending_req;
	size_t len = g_srv.pending_len;
	g_srv.pending_req = NULL;
	g_srv.pending_len = 0;
	LeaveCriticalSection(&g_srv.cs);
	if (!req) return;

	GuiHostCtx hctx = { a, hwnd, a->s.doc ? a->s.doc->id : 0 };
	LlmHost host = { gui_ui_screenshot, gui_after_dispatch, gui_busy, &hctx, gui_free_transform };
	bool has_reply = false;
	char *resp = llm_mcp_handle_request(&a->s, &host, req, len, &has_reply);
	xfree(req);

	if (hwnd) RedrawWindow(hwnd, NULL, NULL, RDW_INVALIDATE | RDW_UPDATENOW);

	EnterCriticalSection(&g_srv.cs);
	g_srv.pending_resp = resp;
	g_srv.pending_has_reply = has_reply;
	LeaveCriticalSection(&g_srv.cs);
	SetEvent(g_srv.req_done_ev);
}

static void serve_one_client(HANDLE pipe) {
	while (InterlockedCompareExchange(&g_srv.running, 1, 1) == 1) {
		uint32_t rlen = 0;
		char *req = pipe_recv_frame(pipe, &rlen);
		if (!req) break;

		EnterCriticalSection(&g_srv.cs);
		g_srv.pending_req = req;
		g_srv.pending_len = rlen;
		g_srv.pending_resp = NULL;
		g_srv.pending_has_reply = false;
		ResetEvent(g_srv.req_done_ev);
		LeaveCriticalSection(&g_srv.cs);

		if (!PostMessageW(g_srv.hwnd, WM_APP_LLM_REQ, 0, 0)) break;
		while (InterlockedCompareExchange(&g_srv.running, 1, 1) == 1) {
			if (WaitForSingleObject(g_srv.req_done_ev, 100) == WAIT_OBJECT_0) break;
		}
		if (InterlockedCompareExchange(&g_srv.running, 1, 1) != 1) break;

		EnterCriticalSection(&g_srv.cs);
		char *resp = g_srv.pending_resp;
		bool has_reply = g_srv.pending_has_reply;
		g_srv.pending_resp = NULL;
		LeaveCriticalSection(&g_srv.cs);

		bool ok = has_reply && resp
			? pipe_send_frame(pipe, resp, (uint32_t)strlen(resp))
			: pipe_send_frame(pipe, "", 0);
		xfree(resp);
		if (!ok) break;
	}
}

static DWORD WINAPI pipe_server_thread(LPVOID param) {
	(void)param;
	while (InterlockedCompareExchange(&g_srv.running, 1, 1) == 1) {
		/* one instance at a time, local clients only; FIRST_PIPE_INSTANCE fails when another
		 * process already holds the name, so nothing can sit in front of this server */
		HANDLE pipe = CreateNamedPipeW(g_srv.pipe_name,
			PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE,
			PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
			1, 65536, 65536, 0, NULL);
		if (pipe == INVALID_HANDLE_VALUE) { Sleep(1000); continue; }
		BOOL conn = ConnectNamedPipe(pipe, NULL) || GetLastError() == ERROR_PIPE_CONNECTED;
		if (conn && InterlockedCompareExchange(&g_srv.running, 1, 1) == 1)
			serve_one_client(pipe);
		FlushFileBuffers(pipe);
		DisconnectNamedPipe(pipe);
		CloseHandle(pipe);
	}
	return 0;
}

void app_llm_server_start(App *a, HWND hwnd, const wchar_t *pipe_name) {
	(void)a;
	if (g_srv.thread) return;
	InitializeCriticalSection(&g_srv.cs);
	g_srv.hwnd = hwnd;
	wcsncpy(g_srv.pipe_name, (pipe_name && pipe_name[0]) ? pipe_name : DEFAULT_PIPE_NAME, 127);
	g_srv.pipe_name[127] = 0;
	g_srv.req_done_ev = CreateEventW(NULL, FALSE, FALSE, NULL);
	InterlockedExchange(&g_srv.running, 1);
	g_srv.thread = CreateThread(NULL, 0, pipe_server_thread, NULL, 0, NULL);
}

void app_llm_server_stop(void) {
	if (!g_srv.thread) return;
	InterlockedExchange(&g_srv.running, 0);
	/* Poke the blocking ConnectNamedPipe so the thread exits promptly. */
	HANDLE poke = CreateFileW(g_srv.pipe_name, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
	if (poke != INVALID_HANDLE_VALUE) CloseHandle(poke);
	SetEvent(g_srv.req_done_ev);
	WaitForSingleObject(g_srv.thread, 1000);
	CloseHandle(g_srv.thread);
	CloseHandle(g_srv.req_done_ev);
	DeleteCriticalSection(&g_srv.cs);
	memset(&g_srv, 0, sizeof g_srv);
}

/* ---- CLI entry point: cphoto.exe --mcp [--attach] [--pipe <name>] ---- */

static int run_attach_client(HANDLE hin, HANDLE hout, const wchar_t *pipe_name) {
	HANDLE pipe = CreateFileW(pipe_name, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
	if (pipe == INVALID_HANDLE_VALUE) {
		if (WaitNamedPipeW(pipe_name, 2000))
			pipe = CreateFileW(pipe_name, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
	}
	for (;;) {
		size_t rlen = 0;
		bool framed = false;
		char *req = mcp_read_message(hin, &rlen, &framed);
		if (!req) break;
		if (pipe == INVALID_HANDLE_VALUE) {
			const char *err = "{\"jsonrpc\":\"2.0\",\"id\":null,\"error\":{\"code\":-32000,\"message\":\"no running cphoto GUI found on named pipe\"}}";
			mcp_write_message(hout, err, strlen(err), framed);
			xfree(req);
			continue;
		}
		if (!pipe_send_frame(pipe, req, (uint32_t)rlen)) { xfree(req); break; }
		xfree(req);
		uint32_t slen = 0;
		char *resp = pipe_recv_frame(pipe, &slen);
		if (!resp) break;
		if (slen > 0) mcp_write_message(hout, resp, slen, framed);
		xfree(resp);
	}
	if (pipe != INVALID_HANDLE_VALUE) CloseHandle(pipe);
	return 0;
}

int app_llm_run_cli(int argc, wchar_t **argv, int at) {
	bool attach = false;
	const wchar_t *pipe_name = DEFAULT_PIPE_NAME;
	for (int i = at; i < argc; i++) {
		if (!wcscmp(argv[i], L"--attach")) attach = true;
		else if (!wcscmp(argv[i], L"--pipe") && i + 1 < argc) pipe_name = argv[++i];
	}
	HANDLE hin = GetStdHandle(STD_INPUT_HANDLE);
	HANDLE hout = GetStdHandle(STD_OUTPUT_HANDLE);
	if (attach) return run_attach_client(hin, hout, pipe_name);

	Session *s = xmalloc(sizeof *s);
	Services sv = { NULL, NULL, NULL, NULL, app_type_rasterize, app_type_glyph_path, NULL };
	session_init(s, sv);
	for (;;) {
		size_t rlen = 0;
		bool framed = false;
		char *req = mcp_read_message(hin, &rlen, &framed);
		if (!req) break;
		bool has_reply = false;
		char *resp = llm_mcp_handle_request(s, NULL, req, rlen, &has_reply);
		xfree(req);
		if (has_reply && resp) mcp_write_message(hout, resp, strlen(resp), framed);
		xfree(resp);
	}
	session_close_document(s);
	xfree(s);
	return 0;
}

/* ---- cphoto.exe --llm-selftest [report]: run by build.bat on every build ---- */

int app_llm_selftest_cli(int argc, wchar_t **argv, int at) {
	const wchar_t *report_path = at < argc ? argv[at] : NULL;
	Services sv = { NULL, NULL, NULL, NULL, app_type_rasterize, app_type_glyph_path, NULL };
	size_t cap = 256 * 1024;
	char *report = xmalloc(cap);
	report[0] = 0;
	int nmenu = 0;
	const LlmMenuItem *menu = menu_catalog_llm_items(&nmenu);
	int fails = llm_selftest(sv, menu, nmenu, report, cap);
	if (report_path) {
		FILE *f = _wfopen(report_path, L"wb");
		if (f) { fputs(report, f); fclose(f); }
	}
	xfree(report);
	return fails;
}
