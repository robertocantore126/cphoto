/* Every point of a mouse stroke (plat_mouse_win32.c). */
#ifndef CPHOTO_PLAT_MOUSE_H
#define CPHOTO_PLAT_MOUSE_H
#include <stdint.h>

enum { MOUSE_POINTS_MAX = 64 };
typedef struct { int x, y; uint32_t time; } MousePoint; /* time: milliseconds, as a message's */

void plat_mouse_begin(void *hwnd, int x, int y); /* the button went down here (client pixels) */
/* The points since the last call, oldest first, the last one x, y itself; client pixels. Called for each message. */
int plat_mouse_points(void *hwnd, int x, int y, MousePoint out[MOUSE_POINTS_MAX]);
/* For it: those of n that came after last, then now. */
int mouse_points_new(const MousePoint *newest_first, int n, MousePoint last, MousePoint now, MousePoint *out);
#endif
