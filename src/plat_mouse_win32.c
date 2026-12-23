/* The points of a mouse stroke that no message brought. Windows keeps only the newest WM_MOUSEMOVE while a frame is
 * being drawn, so a fast stroke came out as straight pieces with corners; it does remember where the mouse went. */
#define PC_MEM_TAG MEM_UI
#include "plat_mouse.h"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

static MousePoint g_last; /* the newest point handed on, screen pixels */

int mouse_points_new(const MousePoint *newest_first, int n, MousePoint last, MousePoint now, MousePoint *out) {
	int k = 0, m = 0;
	while (k < n && !(newest_first[k].x == last.x && newest_first[k].y == last.y && newest_first[k].time <= last.time)
		&& (int32_t)(newest_first[k].time - last.time) >= 0) k++;
	for (int i = k - 1; i >= 0; i--) {
		MousePoint p = newest_first[i], q = m ? out[m - 1] : last;
		if (p.x == q.x && p.y == q.y) continue;
		if (i == 0 && p.x == now.x && p.y == now.y) break;
		out[m++] = p;
	}
	out[m++] = now;
	return m;
}

static MousePoint on_screen(HWND hwnd, int x, int y) {
	POINT p = { x, y };
	ClientToScreen(hwnd, &p);
	return (MousePoint){ p.x, p.y, (uint32_t)GetMessageTime() };
}

void plat_mouse_begin(void *hwnd, int x, int y) { g_last = on_screen(hwnd, x, y); }

int plat_mouse_points(void *hwnd, int x, int y, MousePoint out[MOUSE_POINTS_MAX]) {
	MousePoint now = on_screen(hwnd, x, y), hist[MOUSE_POINTS_MAX - 1];
	MOUSEMOVEPOINT at = { .x = now.x & 0xFFFF, .y = now.y & 0xFFFF, .time = now.time }, got[MOUSE_POINTS_MAX - 1];
	int n = GetMouseMovePointsEx(sizeof at, &at, got, MOUSE_POINTS_MAX - 1, GMMP_USE_DISPLAY_POINTS), k = 0;
	for (; k < n; k++) hist[k] = (MousePoint){ (int16_t)got[k].x, (int16_t)got[k].y, got[k].time }; /* 16 bits: a screen to the left is negative */
	int m = mouse_points_new(hist, k, g_last, now, out);
	g_last = now;
	POINT o = { 0, 0 };
	ClientToScreen(hwnd, &o);
	for (int i = 0; i < m; i++) { out[i].x -= o.x; out[i].y -= o.y; }
	return m;
}
