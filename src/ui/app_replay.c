#define PC_MEM_TAG MEM_UI
#include "app_replay.h"
#include "plat.h"
#include "trace/trace.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windowsx.h>

/* ---- recorder ---- */

static FILE *g_rec;
static uint64_t g_rec_t0;

static int rec_ms(void) {
	return (int)((double)(plat_ticks() - g_rec_t0) * 1000.0 / (double)plat_tick_freq());
}

void app_replay_record_start(const wchar_t *path, int win_w, int win_h, const wchar_t *doc_path) {
	g_rec = _wfopen(path, L"wb");
	if (!g_rec) return;
	g_rec_t0 = plat_ticks();
	fprintf(g_rec, "# cphoto replay v1\nwindow %d %d\n", win_w, win_h);
	if (doc_path && doc_path[0]) {
		char u8[512];
		plat_utf16_to_utf8(doc_path, u8, sizeof u8);
		fprintf(g_rec, "doc file %s\n", u8);
	}
	fflush(g_rec);
}

void app_replay_record_msg(UINT msg, WPARAM wp, LPARAM lp, int mods) {
	if (!g_rec) return;
	int t = rec_ms();
	int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
	switch (msg) {
	case WM_MOUSEMOVE:   fprintf(g_rec, "%d move %d %d %d\n", t, x, y, mods); break;
	case WM_LBUTTONDOWN: fprintf(g_rec, "%d ldown %d %d %d\n", t, x, y, mods); break;
	case WM_LBUTTONUP:   fprintf(g_rec, "%d lup %d %d %d\n", t, x, y, mods); break;
	case WM_LBUTTONDBLCLK: fprintf(g_rec, "%d ldbl %d %d %d\n", t, x, y, mods); break;
	case WM_RBUTTONDOWN: fprintf(g_rec, "%d rdown %d %d %d\n", t, x, y, mods); break;
	case WM_RBUTTONUP:   fprintf(g_rec, "%d rup %d %d %d\n", t, x, y, mods); break;
	case WM_MBUTTONDOWN: fprintf(g_rec, "%d mdown %d %d %d\n", t, x, y, mods); break;
	case WM_MBUTTONUP:   fprintf(g_rec, "%d mup %d %d %d\n", t, x, y, mods); break;
	case WM_MOUSEWHEEL: {
		POINT p = { x, y };
		ScreenToClient(GetActiveWindow(), &p);
		fprintf(g_rec, "%d wheel %d %d %d %d\n", t, (int)p.x, (int)p.y, (int)GET_WHEEL_DELTA_WPARAM(wp), mods);
		break;
	}
	case WM_KEYDOWN:     fprintf(g_rec, "%d keydown %u %d 0\n", t, (unsigned)wp, mods); break;
	case WM_KEYUP:       fprintf(g_rec, "%d keyup %u %d 0\n", t, (unsigned)wp, mods); break;
	case WM_CHAR:        fprintf(g_rec, "%d char %u 0 0\n", t, (unsigned)wp); break;
	default: break;
	}
}

void app_replay_record_stop(void) {
	if (g_rec) { fclose(g_rec); g_rec = NULL; }
}

/* ---- replayer ---- */

static bool g_mods_override;
static int g_mods_val;

bool app_replay_mods_active(int *mods_out) {
	if (!g_mods_override) return false;
	if (mods_out) *mods_out = g_mods_val;
	return true;
}

bool app_replay_peek_window(const wchar_t *path, int *w_out, int *h_out) {
	FILE *f = _wfopen(path, L"rb");
	if (!f) return false;
	char line[512];
	bool found = false;
	while (fgets(line, sizeof line, f)) {
		int w = 0, h = 0;
		if (sscanf(line, "window %d %d", &w, &h) == 2 && w > 0 && h > 0) {
			*w_out = w; *h_out = h; found = true; break;
		}
	}
	fclose(f);
	return found;
}

static void pump_paint(App *a, HWND hwnd) {
	MSG m;
	while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) {
		TranslateMessage(&m);
		DispatchMessageW(&m);
	}
	/* Force a paint through WM_PAINT so hidden-window --replay-check executes app_frame & layout. */
	SendMessageW(hwnd, WM_PAINT, 0, 0);
	(void)a;
}

static uint64_t hash_composite(Session *s) {
	if (!s || !s->doc) return 0;
	cache_async_wait(&s->cache);
	while (!rect_is_empty(cache_update(&s->cache, s->doc))) {}
	cache_refine_all(&s->cache, s->doc);
	uint64_t h = 14695981039346656037ULL;
	if (s->cache.lvl[0]) {
		size_t n = (size_t)s->doc->w * s->doc->h * 4;
		for (size_t i = 0; i < n; i++) { h ^= s->cache.lvl[0][i]; h *= 1099511628211ULL; }
	}
	return h;
}

static void dispatch_event(App *a, HWND hwnd, const char *verb, int a1, int a2, int a3, int a4) {
	if (!strcmp(verb, "move")) {
		g_mods_val = a3;
		SendMessageW(hwnd, WM_MOUSEMOVE, (a3 & KMOD_SHIFT) ? MK_SHIFT : 0, MAKELPARAM(a1, a2));
	} else if (!strcmp(verb, "ldown")) {
		g_mods_val = a3;
		SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(a1, a2));
	} else if (!strcmp(verb, "lup")) {
		g_mods_val = a3;
		SendMessageW(hwnd, WM_LBUTTONUP, 0, MAKELPARAM(a1, a2));
	} else if (!strcmp(verb, "ldbl")) {
		g_mods_val = a3;
		SendMessageW(hwnd, WM_LBUTTONDBLCLK, MK_LBUTTON, MAKELPARAM(a1, a2));
	} else if (!strcmp(verb, "rdown")) {
		g_mods_val = a3;
		SendMessageW(hwnd, WM_RBUTTONDOWN, MK_RBUTTON, MAKELPARAM(a1, a2));
	} else if (!strcmp(verb, "rup")) {
		g_mods_val = a3;
		SendMessageW(hwnd, WM_RBUTTONUP, 0, MAKELPARAM(a1, a2));
	} else if (!strcmp(verb, "mdown")) {
		g_mods_val = a3;
		SendMessageW(hwnd, WM_MBUTTONDOWN, MK_MBUTTON, MAKELPARAM(a1, a2));
	} else if (!strcmp(verb, "mup")) {
		g_mods_val = a3;
		SendMessageW(hwnd, WM_MBUTTONUP, 0, MAKELPARAM(a1, a2));
	} else if (!strcmp(verb, "wheel")) {
		g_mods_val = a4;
		POINT p = { a1, a2 };
		ClientToScreen(hwnd, &p);
		SendMessageW(hwnd, WM_MOUSEWHEEL, MAKEWPARAM(0, (short)a3), MAKELPARAM(p.x, p.y));
	} else if (!strcmp(verb, "keydown")) {
		g_mods_val = a2;
		SendMessageW(hwnd, WM_KEYDOWN, (WPARAM)a1, 0);
	} else if (!strcmp(verb, "keyup")) {
		g_mods_val = a2;
		SendMessageW(hwnd, WM_KEYUP, (WPARAM)a1, 0);
	} else if (!strcmp(verb, "char")) {
		SendMessageW(hwnd, WM_CHAR, (WPARAM)a1, 0);
	} else if (!strcmp(verb, "layer") && a->s.doc && a1 >= 0 && a1 < a->s.doc->nlayers) {
		a->s.doc->active = a1;
		layer_select(&a->s, a1);
	} else if (!strcmp(verb, "wait") && a1 > 0) {
		plat_sleep((uint32_t)a1);
	}
}

static int verify_expected(const wchar_t *rec_path, App *a, bool update_expected) {
	uint64_t hash = hash_composite(&a->s);
	int tool = (int)a->s.tool;
	int active = a->s.doc ? a->s.doc->active : -1;
	int hist = a->s.nhist;
	wchar_t exp_path[560];
	swprintf(exp_path, 560, L"%s.expected", rec_path);
	if (update_expected) {
		FILE *ef = _wfopen(exp_path, L"wb");
		if (!ef) { printf("replay-check: cannot write %ls\n", exp_path); return 1; }
		fprintf(ef, "hash %016llx\ntool %d\nactive %d\nhistory %d\n",
			(unsigned long long)hash, tool, active, hist);
		fclose(ef);
		printf("replay-check: wrote %ls (hash=%016llx tool=%d active=%d history=%d)\n",
			exp_path, (unsigned long long)hash, tool, active, hist);
		return 0;
	}
	FILE *ef = _wfopen(exp_path, L"rb");
	if (!ef) {
		printf("replay-check: missing %ls (got hash=%016llx tool=%d active=%d history=%d)\n",
			exp_path, (unsigned long long)hash, tool, active, hist);
		return 1;
	}
	unsigned long long e_hash = 0;
	int e_tool = -1, e_active = -1, e_hist = -1;
	char line[256];
	while (fgets(line, sizeof line, ef)) {
		sscanf(line, "hash %llx", &e_hash);
		sscanf(line, "tool %d", &e_tool);
		sscanf(line, "active %d", &e_active);
		sscanf(line, "history %d", &e_hist);
	}
	fclose(ef);
	bool ok = (hash == (uint64_t)e_hash) && (tool == e_tool) && (active == e_active) && (hist == e_hist);
	printf("replay-check %ls: %s (hash=%016llx/%016llx tool=%d/%d active=%d/%d hist=%d/%d)\n",
		rec_path, ok ? "OK" : "FAIL",
		(unsigned long long)hash, e_hash, tool, e_tool, active, e_active, hist, e_hist);
	return ok ? 0 : 1;
}

int app_replay_run(App *a, HWND hwnd, const wchar_t *path, const wchar_t *trace_out,
	bool check_mode, bool update_expected) {
	FILE *f = _wfopen(path, L"rb");
	if (!f) { printf("replay: cannot open %ls\n", path); return 1; }
	trace_set_enabled(true);
	if (trace_out && trace_out[0]) trace_capture_start();

	g_mods_override = true;
	g_mods_val = 0;
	char line[512];
	int prev_t = 0;
	while (fgets(line, sizeof line, f)) {
		char *p = line;
		while (*p == ' ' || *p == '\t') p++;
		if (*p == '#' || *p == '\n' || *p == '\r' || *p == 0) continue;
		if (strncmp(p, "window ", 7) == 0) continue;
		if (strncmp(p, "doc new ", 8) == 0) {
			int w = 512, h = 512;
			sscanf(p + 8, "%d %d", &w, &h);
			session_new_document(&a->s, w, h, 0, "replay");
			app_after_document(a);
			pump_paint(a, hwnd);
			continue;
		}
		if (strncmp(p, "doc file ", 9) == 0) {
			char *nl = strpbrk(p + 9, "\r\n");
			if (nl) *nl = 0;
			if (!a->s.doc) {
				wchar_t wp[512];
				MultiByteToWideChar(CP_UTF8, 0, p + 9, -1, wp, 512);
				if (session_open_path(&a->s, wp)) app_after_document(a);
				pump_paint(a, hwnd);
			}
			continue;
		}
		int t_ms = 0, a1 = 0, a2 = 0, a3 = 0, a4 = 0;
		char verb[32] = "";
		int got = sscanf(p, "%d %31s %d %d %d %d", &t_ms, verb, &a1, &a2, &a3, &a4);
		if (got < 2) continue;
		if (!check_mode && t_ms > prev_t) {
			int dt = t_ms - prev_t;
			if (dt > 0 && dt < 5000) plat_sleep((uint32_t)dt);
		}
		prev_t = t_ms;
		dispatch_event(a, hwnd, verb, a1, a2, a3, a4);
		pump_paint(a, hwnd);
	}
	fclose(f);
	g_mods_override = false;
	g_mods_val = 0;

	if (trace_out && trace_out[0]) {
		char sum[256] = "";
		trace_capture_stop(trace_out, sum, sizeof sum);
	}
	if (check_mode) return verify_expected(path, a, update_expected);
	return 0;
}
