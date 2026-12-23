/* Shared by the two halves of the Windows clipboard (plat_clipboard_win32.c, plat_clipboard_late_win32.c). */
#pragma once
#include "plat.h"

enum { CLIP_NFORMATS = 3 };
/* The i-th format an image is offered in, best first, and the picture in it: a GlobalAlloc handle, NULL without memory. */
unsigned clip_format(int i);
void *clip_encode(int i, int w, int h, const uint8_t *rgba);

/* When what is on the clipboard is a picture this program offered and has not lost: */
bool clip_late_sequence(uint32_t *seq);                /* the number the clipboard had when it was offered */
bool clip_late_read(int *w, int *h, uint8_t **rgba);   /* its pixels, without encoding them */
