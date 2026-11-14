#define PC_MEM_TAG MEM_UI
#include "gfx.h"
#include <stdio.h>

void fb_resize(Fb *fb, int w, int h) {
	if (w < 1) w = 1;
	if (h < 1) h = 1;
	if (fb->dc && fb->w == w && fb->h == h) return;
	if (!fb->dc) {
		HDC screen = GetDC(NULL);
		fb->dc = CreateCompatibleDC(screen);
		ReleaseDC(NULL, screen);
		SetBkMode(fb->dc, TRANSPARENT);
	}
	if (fb->bmp) {
		SelectObject(fb->dc, fb->old);
		DeleteObject(fb->bmp);
	}
	BITMAPINFO bi = { 0 };
	bi.bmiHeader.biSize = sizeof bi.bmiHeader;
	bi.bmiHeader.biWidth = w;
	bi.bmiHeader.biHeight = -h; /* top-down */
	bi.bmiHeader.biPlanes = 1;
	bi.bmiHeader.biBitCount = 32;
	bi.bmiHeader.biCompression = BI_RGB;
	void *bits = NULL;
	fb->bmp = CreateDIBSection(fb->dc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
	fb->old = SelectObject(fb->dc, fb->bmp);
	fb->px = bits;
	fb->w = w;
	fb->h = h;
	fb_reset_clip(fb);
}

void fb_set_clip(Fb *fb, Rect r) {
	fb->clip = rect_isect(r, rect_make(0, 0, fb->w, fb->h));
	HRGN rg = CreateRectRgn(fb->clip.x0, fb->clip.y0, fb->clip.x1, fb->clip.y1);
	SelectClipRgn(fb->dc, rg);
	DeleteObject(rg);
}

void fb_reset_clip(Fb *fb) {
	fb->clip = rect_make(0, 0, fb->w, fb->h);
	SelectClipRgn(fb->dc, NULL);
}

void blend_px(Fb *fb, int x, int y, Color c, int cov) {
	if (!rect_contains(fb->clip, x, y)) return;
	int a = (int)((c >> 24) * cov + 127) / 255;
	if (a <= 0) return;
	uint32_t *p = &fb->px[(size_t)y * fb->w + x];
	if (a >= 255) { *p = c | 0xFF000000u; return; }
	uint32_t d = *p;
	int ia = 255 - a;
	int r = (((c >> 16) & 255) * a + ((d >> 16) & 255) * ia + 127) / 255;
	int g = (((c >> 8) & 255) * a + ((d >> 8) & 255) * ia + 127) / 255;
	int b = ((c & 255) * a + (d & 255) * ia + 127) / 255;
	*p = 0xFF000000u | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
}

void fill_rect(Fb *fb, Rect r, Color c) {
	GdiFlush();
	r = rect_isect(r, fb->clip);
	if (rect_is_empty(r)) return;
	if ((c >> 24) == 255) {
		for (int y = r.y0; y < r.y1; y++) {
			uint32_t *p = fb->px + (size_t)y * fb->w + r.x0;
			for (int x = r.x0; x < r.x1; x++) *p++ = c;
		}
		return;
	}
	for (int y = r.y0; y < r.y1; y++)
		for (int x = r.x0; x < r.x1; x++) blend_px(fb, x, y, c, 255);
}

/* Signed distance to a rounded rect (negative inside). */
static float rrect_sd(float px, float py, float x0, float y0, float x1, float y1, float rad) {
	float cx = (x0 + x1) * 0.5f, cy = (y0 + y1) * 0.5f;
	float hx = (x1 - x0) * 0.5f - rad, hy = (y1 - y0) * 0.5f - rad;
	float qx = fabsf(px - cx) - hx, qy = fabsf(py - cy) - hy;
	float ox = fmax2(qx, 0), oy = fmax2(qy, 0);
	return sqrtf(ox * ox + oy * oy) + fmin2(fmax2(qx, qy), 0) - rad;
}

void fill_rrect(Fb *fb, Rect r, float rad, Color c) {
	GdiFlush();
	rad = fmin2(rad, fmin2(rect_w(r), rect_h(r)) * 0.5f);
	if (rad <= 0.5f) { fill_rect(fb, r, c); return; }
	int ir = (int)ceilf(rad);
	/* the middle band is plain */
	fill_rect(fb, rect_make(r.x0, r.y0 + ir, r.x1, r.y1 - ir), c);
	Rect bands[2] = { rect_make(r.x0, r.y0, r.x1, r.y0 + ir), rect_make(r.x0, r.y1 - ir, r.x1, r.y1) };
	for (int k = 0; k < 2; k++) {
		Rect b = rect_isect(bands[k], fb->clip);
		for (int y = b.y0; y < b.y1; y++)
			for (int x = b.x0; x < b.x1; x++) {
				float d = rrect_sd(x + 0.5f, y + 0.5f, (float)r.x0, (float)r.y0, (float)r.x1, (float)r.y1, rad);
				float cov = fclamp(0.5f - d, 0, 1);
				if (cov > 0) blend_px(fb, x, y, c, (int)(cov * 255));
			}
	}
}

void stroke_rrect(Fb *fb, Rect r, float rad, float width, Color c) {
	GdiFlush();
	rad = fmin2(rad, fmin2(rect_w(r), rect_h(r)) * 0.5f);
	Rect b = rect_isect(r, fb->clip);
	float inset = width * 0.5f;
	for (int y = b.y0; y < b.y1; y++) {
		bool edge_row = y < r.y0 + rad + width + 1 || y >= r.y1 - rad - width - 1;
		for (int x = b.x0; x < b.x1; x++) {
			if (!edge_row && x >= r.x0 + width + 1 && x < r.x1 - width - 1) { x = r.x1 - (int)width - 2; continue; }
			float d = rrect_sd(x + 0.5f, y + 0.5f, r.x0 + inset, r.y0 + inset, r.x1 - inset, r.y1 - inset, fmax2(rad - inset, 0));
			float cov = fclamp(inset + 0.5f - fabsf(d), 0, 1);
			if (cov > 0) blend_px(fb, x, y, c, (int)(cov * 255));
		}
	}
}

void draw_line(Fb *fb, float x0, float y0, float x1, float y1, float width, Color c) {
	GdiFlush();
	float hw = width * 0.5f;
	int bx0 = (int)floorf(fmin2(x0, x1) - hw - 1), bx1 = (int)ceilf(fmax2(x0, x1) + hw + 1);
	int by0 = (int)floorf(fmin2(y0, y1) - hw - 1), by1 = (int)ceilf(fmax2(y0, y1) + hw + 1);
	Rect b = rect_isect(rect_make(bx0, by0, bx1, by1), fb->clip);
	float dx = x1 - x0, dy = y1 - y0, l2 = dx * dx + dy * dy;
	for (int y = b.y0; y < b.y1; y++)
		for (int x = b.x0; x < b.x1; x++) {
			float px = x + 0.5f, py = y + 0.5f;
			float t = l2 > 0 ? fclamp(((px - x0) * dx + (py - y0) * dy) / l2, 0, 1) : 0;
			float ex = x0 + dx * t - px, ey = y0 + dy * t - py;
			float cov = fclamp(hw + 0.5f - sqrtf(ex * ex + ey * ey), 0, 1);
			if (cov > 0) blend_px(fb, x, y, c, (int)(cov * 255));
		}
}

void fill_circle(Fb *fb, float cx, float cy, float r, Color c) {
	GdiFlush();
	Rect b = rect_isect(rect_make((int)floorf(cx - r - 1), (int)floorf(cy - r - 1), (int)ceilf(cx + r + 1), (int)ceilf(cy + r + 1)), fb->clip);
	for (int y = b.y0; y < b.y1; y++)
		for (int x = b.x0; x < b.x1; x++) {
			float d = hypotf(x + 0.5f - cx, y + 0.5f - cy);
			float cov = fclamp(r + 0.5f - d, 0, 1);
			if (cov > 0) blend_px(fb, x, y, c, (int)(cov * 255));
		}
}

void stroke_circle(Fb *fb, float cx, float cy, float r, float width, Color c) {
	GdiFlush();
	float hw = width * 0.5f;
	Rect b = rect_isect(rect_make((int)floorf(cx - r - hw - 1), (int)floorf(cy - r - hw - 1), (int)ceilf(cx + r + hw + 1), (int)ceilf(cy + r + hw + 1)), fb->clip);
	for (int y = b.y0; y < b.y1; y++) {
		float dy = y + 0.5f - cy;
		for (int x = b.x0; x < b.x1; x++) {
			float d = sqrtf((x + 0.5f - cx) * (x + 0.5f - cx) + dy * dy);
			float cov = fclamp(hw + 0.5f - fabsf(d - r), 0, 1);
			if (cov > 0) blend_px(fb, x, y, c, (int)(cov * 255));
		}
	}
}

void draw_mask(Fb *fb, int x0, int y0, const uint8_t *a, int w, int h, Color c) {
	GdiFlush();
	for (int y = 0; y < h; y++)
		for (int x = 0; x < w; x++) {
			int v = a[y * w + x];
			if (v) blend_px(fb, x0 + x, y0 + y, c, v);
		}
}

/* ---- text ---- */

static HFONT g_fonts[FONT_COUNT];
static float g_scale = 1.0f;
static bool g_inter = false;

void gfx_load_fonts(const wchar_t *dir) {
	const wchar_t *files[] = { L"Inter-Regular.ttf", L"Inter-Medium.ttf", L"Inter-SemiBold.ttf" };
	int ok = 0;
	for (int i = 0; i < 3; i++) {
		wchar_t p[MAX_PATH];
		swprintf(p, MAX_PATH, L"%s\\%s", dir, files[i]);
		if (AddFontResourceExW(p, FR_PRIVATE, 0) > 0) ok++;
	}
	g_inter = ok > 0;
}

void gfx_set_scale(float scale) {
	g_scale = scale;
	for (int i = 0; i < FONT_COUNT; i++) if (g_fonts[i]) DeleteObject(g_fonts[i]);
	const wchar_t *face = g_inter ? L"Inter" : L"Segoe UI";
	struct { float size; int weight; } spec[FONT_COUNT] = {
		[FONT_BODY] = { 12.0f, FW_NORMAL },
		[FONT_MEDIUM] = { 12.0f, FW_MEDIUM },
		[FONT_SEMIBOLD] = { 12.0f, FW_SEMIBOLD },
		[FONT_SMALL] = { 10.5f, FW_NORMAL },
		[FONT_HEADING] = { 15.0f, FW_SEMIBOLD },
	};
	for (int i = 0; i < FONT_COUNT; i++) {
		if (i == FONT_MONO) {
			g_fonts[i] = CreateFontW(-(int)lroundf(11.5f * scale), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
				OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, FIXED_PITCH, L"Consolas");
			continue;
		}
		g_fonts[i] = CreateFontW(-(int)lroundf(spec[i].size * scale * 1.08f), 0, 0, 0, spec[i].weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
			OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, face);
	}
}

static int to_wide(const char *s, wchar_t *out, int cap) {
	int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, out, cap);
	return n > 0 ? n - 1 : 0;
}

static HDC measure_dc(void) {
	static HDC dc;
	if (!dc) dc = CreateCompatibleDC(NULL);
	return dc;
}

int text_width(FontId f, const char *s) {
	wchar_t w[512];
	int n = to_wide(s, w, 512);
	HDC dc = measure_dc();
	HGDIOBJ old = SelectObject(dc, g_fonts[f]);
	SIZE sz = { 0 };
	GetTextExtentPoint32W(dc, w, n, &sz);
	SelectObject(dc, old);
	return sz.cx;
}

int text_height(FontId f) {
	HDC dc = measure_dc();
	HGDIOBJ old = SelectObject(dc, g_fonts[f]);
	TEXTMETRICW tm;
	GetTextMetricsW(dc, &tm);
	SelectObject(dc, old);
	return tm.tmHeight;
}

void draw_text(Fb *fb, Rect r, const char *s, FontId f, Color c, int align) {
	wchar_t w[512];
	int n = to_wide(s, w, 512);
	if (!n) return;
	Rect cr = rect_isect(r, fb->clip);
	if (rect_is_empty(cr)) return;
	HGDIOBJ old = SelectObject(fb->dc, g_fonts[f]);
	SetTextColor(fb->dc, RGB((c >> 16) & 255, (c >> 8) & 255, c & 255));
	RECT rc = { r.x0, r.y0, r.x1, r.y1 };
	UINT fmt = DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS |
		(align == ALIGN_CENTER ? DT_CENTER : align == ALIGN_RIGHT ? DT_RIGHT : DT_LEFT);
	HRGN rg = CreateRectRgn(cr.x0, cr.y0, cr.x1, cr.y1);
	SelectClipRgn(fb->dc, rg);
	DrawTextW(fb->dc, w, n, &rc, fmt);
	DeleteObject(rg);
	/* restore the frame clip */
	HRGN fr = CreateRectRgn(fb->clip.x0, fb->clip.y0, fb->clip.x1, fb->clip.y1);
	SelectClipRgn(fb->dc, fr);
	DeleteObject(fr);
	SelectObject(fb->dc, old);
	GdiFlush();
}
