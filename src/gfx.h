/* Software 2D drawing into a 32-bit DIB: anti-aliased rects, rounded rects, lines, circles,
 * tinted alpha masks (icons), and text through GDI with PhotoCraft's Inter font. */
#ifndef PC_GFX_H
#define PC_GFX_H

#include "base.h"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

typedef uint32_t Color; /* 0xAARRGGBB, matches the DIB's BGRA bytes */

static inline Color rgb(int r, int g, int b) { return 0xFF000000u | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b; }
static inline Color rgba(int r, int g, int b, int a) { return ((uint32_t)a << 24) | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b; }
static inline Color with_alpha(Color c, int a) { return (c & 0x00FFFFFFu) | ((uint32_t)a << 24); }
static inline Color color_f(const float c[4]) {
	return rgb((int)(fclamp(c[0], 0, 1) * 255 + 0.5f), (int)(fclamp(c[1], 0, 1) * 255 + 0.5f), (int)(fclamp(c[2], 0, 1) * 255 + 0.5f));
}

typedef struct {
	uint32_t *px;
	int w, h;
	HDC dc;
	HBITMAP bmp, old;
	Rect clip;
} Fb;

void fb_resize(Fb *fb, int w, int h);
void fb_set_clip(Fb *fb, Rect r);
void fb_reset_clip(Fb *fb);

void fill_rect(Fb *fb, Rect r, Color c);
void fill_rrect(Fb *fb, Rect r, float radius, Color c);
void stroke_rrect(Fb *fb, Rect r, float radius, float width, Color c);
void draw_line(Fb *fb, float x0, float y0, float x1, float y1, float width, Color c);
void fill_circle(Fb *fb, float cx, float cy, float r, Color c);
void stroke_circle(Fb *fb, float cx, float cy, float r, float width, Color c);
void draw_mask(Fb *fb, int x, int y, const uint8_t *a, int w, int h, Color c);
void blend_px(Fb *fb, int x, int y, Color c, int cov);

typedef enum { FONT_BODY, FONT_MEDIUM, FONT_SEMIBOLD, FONT_SMALL, FONT_HEADING, FONT_MONO, FONT_COUNT } FontId;
enum { ALIGN_LEFT, ALIGN_CENTER, ALIGN_RIGHT };

void gfx_load_fonts(const wchar_t *dir);
void gfx_set_scale(float scale);
int text_width(FontId f, const char *utf8);
int text_height(FontId f);
/* Text vertically centred in r; clipped to r and the current clip. */
void draw_text(Fb *fb, Rect r, const char *utf8, FontId f, Color c, int align);

#endif
