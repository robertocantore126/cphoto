/* A picture put on the clipboard without being made (plat_clipboard_offer_image): Windows is told the
 * formats, and asks for the bytes when some program wants them (delayed rendering). A thread of its own
 * owns the clipboard, so whoever asks (another program, the clipboard history) never stops this
 * program's window. */
#define PC_MEM_TAG MEM_IO
#include "plat_clipboard_win32.h"
#include "base.h"
#include "trace/trace.h"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

typedef struct {
	int w, h;
	ClipImageFn make;
	void (*drop)(void *);
	void *ctx;
	uint32_t seq;
} Offer;
enum { MSG_OFFER = WM_APP + 1, MSG_FINISH, TIMER_PIXELS = 1, KEEP_PIXELS_MS = 3000 };

/* g_lock covers g_now: written by the clipboard thread only, read by the others. */
static SRWLOCK g_lock = SRWLOCK_INIT;
static Offer g_now;
static HWND g_wnd;
static uint8_t *g_px; /* of g_now, between one format and the next; the clipboard thread's */

static void drop_pixels(HWND wnd) {
	KillTimer(wnd, TIMER_PIXELS);
	pc_free(g_px);
	g_px = NULL;
}

static void drop_offer(HWND wnd) {
	drop_pixels(wnd);
	AcquireSRWLockExclusive(&g_lock);
	Offer old = g_now;
	g_now = (Offer){ 0 };
	ReleaseSRWLockExclusive(&g_lock);
	if (old.make) old.drop(old.ctx);
}

static bool open_clipboard(HWND wnd) {
	for (int i = 0; i < 20; i++) {
		if (OpenClipboard(wnd)) return true;
		Sleep(5); /* another program is reading it */
	}
	return false;
}

static void render(HWND wnd, unsigned format) {
	if (!g_now.make) return;
	PC_ZONE_BEGIN("clipboard.render", CAT_IO);
	if (!g_px) g_px = g_now.make(g_now.ctx);
	for (int i = 0; g_px && i < CLIP_NFORMATS; i++) {
		if (clip_format(i) != format) continue;
		void *g = clip_encode(i, g_now.w, g_now.h, g_px);
		if (g && !SetClipboardData(format, g)) GlobalFree(g);
	}
	SetTimer(wnd, TIMER_PIXELS, KEEP_PIXELS_MS, NULL); /* the next format is usually asked for at once */
	PC_ZONE_END();
}

static bool offer(HWND wnd, const Offer *o) {
	if (!open_clipboard(wnd)) return false;
	EmptyClipboard(); /* what was offered before goes: WM_DESTROYCLIPBOARD, below */
	for (int i = 0; i < CLIP_NFORMATS; i++) SetClipboardData(clip_format(i), NULL);
	CloseClipboard();
	AcquireSRWLockExclusive(&g_lock);
	g_now = *o;
	g_now.seq = GetClipboardSequenceNumber();
	ReleaseSRWLockExclusive(&g_lock);
	return true;
}

/* The program ends: what was promised is made now, or it is lost to the others. */
static void render_all(HWND wnd) {
	if (!g_now.make || !open_clipboard(wnd)) return;
	if (GetClipboardOwner() == wnd)
		for (int i = 0; i < CLIP_NFORMATS; i++) render(wnd, clip_format(i));
	CloseClipboard();
}

static LRESULT CALLBACK clip_proc(HWND wnd, UINT msg, WPARAM wp, LPARAM lp) {
	switch (msg) {
	case MSG_OFFER: return offer(wnd, (const Offer *)lp);
	case WM_RENDERFORMAT: render(wnd, (unsigned)wp); return 0;
	case WM_DESTROYCLIPBOARD: drop_offer(wnd); return 0;
	case WM_TIMER: drop_pixels(wnd); return 0;
	case MSG_FINISH: render_all(wnd); drop_offer(wnd); return 0;
	}
	return DefWindowProcW(wnd, msg, wp, lp);
}

static void clip_thread(void *ready) {
	WNDCLASSW wc = { .lpfnWndProc = clip_proc, .hInstance = GetModuleHandleW(NULL), .lpszClassName = L"cphoto clipboard" };
	RegisterClassW(&wc);
	g_wnd = CreateWindowExW(0, wc.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, wc.hInstance, NULL);
	plat_event_set(ready);
	if (!g_wnd) return;
	MSG m;
	while (GetMessageW(&m, NULL, 0, 0) > 0) DispatchMessageW(&m);
}

bool plat_clipboard_offer_image(int w, int h, ClipImageFn make, void *ctx, void (*drop)(void *)) {
	static bool started;
	if (!started) {
		void *ready = plat_event_create();
		started = ready && plat_thread_start(clip_thread, ready, "clipboard");
		if (started) plat_event_wait(ready, INFINITE);
	}
	Offer o = { .w = w, .h = h, .make = make, .drop = drop, .ctx = ctx };
	if (g_wnd && SendMessageW(g_wnd, MSG_OFFER, 0, (LPARAM)&o)) return true;
	drop(ctx);
	return false;
}

void plat_clipboard_finish(void) { if (g_wnd) SendMessageW(g_wnd, MSG_FINISH, 0, 0); }

bool clip_late_sequence(uint32_t *seq) {
	AcquireSRWLockShared(&g_lock);
	bool ours = g_now.make != NULL;
	if (ours) *seq = g_now.seq;
	ReleaseSRWLockShared(&g_lock);
	return ours;
}

bool clip_late_read(int *w, int *h, uint8_t **rgba) {
	AcquireSRWLockShared(&g_lock); /* another program that takes the clipboard waits until the pixels are read */
	uint8_t *px = g_now.make ? g_now.make(g_now.ctx) : NULL;
	if (px) { *w = g_now.w; *h = g_now.h; *rgba = px; }
	ReleaseSRWLockShared(&g_lock);
	return px != NULL;
}
