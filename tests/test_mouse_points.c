/* Gate: a stroke gets every point the mouse passed since the last message, once and in order (plat_mouse_win32.c). */
#define PC_MEM_TAG MEM_MISC
#include "plat_mouse.h"
#include <stdbool.h>
#include <stdio.h>

static int g_bad;
static void same(const char *what, const MousePoint *got, int n, const int (*want)[2], int m) {
	bool ok = n == m;
	for (int i = 0; ok && i < n; i++) ok = got[i].x == want[i][0] && got[i].y == want[i][1];
	if (!ok) { g_bad++; printf("  FAIL %s: %d points\n", what, n); }
}

int main(void) {
	MousePoint out[MOUSE_POINTS_MAX], last = { 10, 10, 100 }, now = { 40, 30, 124 };
	MousePoint h[] = { { 40, 30, 124 }, { 35, 28, 116 }, { 35, 28, 116 }, { 22, 19, 108 }, { 10, 10, 100 }, { 5, 5, 92 } };
	same("the way between two messages", out, mouse_points_new(h, 6, last, now, out), (const int[][2]){ { 22, 19 }, { 35, 28 }, { 40, 30 } }, 3);
	same("no history", out, mouse_points_new(h, 0, last, now, out), (const int[][2]){ { 40, 30 } }, 1);
	same("history that stops at the last point", out, mouse_points_new(h + 4, 2, last, now, out), (const int[][2]){ { 40, 30 } }, 1);
	MousePoint old[] = { { 40, 30, 124 }, { 90, 90, 80 } };
	same("older than the button press", out, mouse_points_new(old, 2, last, now, out), (const int[][2]){ { 40, 30 } }, 1);
	MousePoint wl = { 1, 1, 0xFFFFFFF0u }, wn = { 3, 3, 8 }, wrap[] = { { 3, 3, 8 }, { 2, 2, 2 }, { 1, 1, 0xFFFFFFF0u } };
	same("the clock starts over", out, mouse_points_new(wrap, 3, wl, wn, out), (const int[][2]){ { 2, 2 }, { 3, 3 } }, 2);
	MousePoint left[] = { { -20, 5, 124 }, { -9, 7, 112 }, { 10, 10, 100 } };
	same("a screen to the left", out, mouse_points_new(left, 3, last, left[0], out), (const int[][2]){ { -9, 7 }, { -20, 5 } }, 2);
	printf(g_bad ? "test_mouse_points: %d FAILED\n" : "test_mouse_points: ok\n", g_bad);
	return g_bad != 0;
}
