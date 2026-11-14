/* Text with PhotoCraft's Inter font. Each (font, string) is rasterised once by GDI into a
 * grayscale coverage mask and cached; drawing tints and blits the mask. Measured before this
 * cache: 53 DrawText calls per frame at ~40 us each were 2.1 ms of a 3 ms panel frame. */
#define PC_MEM_TAG MEM_CACHE
#include "gfx.h"
#include "trace/trace.h"
#include <stdio.h>

static HFONT g_fonts[FONT_COUNT];
static int g_font_height[FONT_COUNT];
static bool g_inter = false;

/* ---- cache ---- */

typedef struct {
	uint32_t hash;
	int font;
	char *s;
	int w, h;
	uint8_t *mask;
} TextEntry;

#define TEXT_SLOTS 8192
#define TEXT_MAX 6000
static TextEntry g_text[TEXT_SLOTS];
static int g_ntext;

static void cache_clear(void) {
	int dropped = 0;
	for (int i = 0; i < TEXT_SLOTS; i++) {
		if (!g_text[i].s) continue;
		xfree(g_text[i].s);
		xfree(g_text[i].mask);
		dropped++;
	}
	memset(g_text, 0, sizeof g_text);
	g_ntext = 0;
	PC_COUNT(C_TEXT_EVICT, dropped);
}

/* ---- fonts ---- */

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

static HDC measure_dc(void) {
	static HDC dc;
	if (!dc) dc = CreateCompatibleDC(NULL);
	return dc;
}

void gfx_set_scale(float scale) {
	for (int i = 0; i < FONT_COUNT; i++) if (g_fonts[i]) DeleteObject(g_fonts[i]);
	const wchar_t *face = g_inter ? L"Inter" : L"Segoe UI";
	struct { float size; int weight; } spec[FONT_COUNT] = {
		[FONT_BODY] = { 12.0f, FW_NORMAL },
		[FONT_MEDIUM] = { 12.0f, FW_MEDIUM },
		[FONT_SEMIBOLD] = { 12.0f, FW_SEMIBOLD },
		[FONT_SMALL] = { 10.5f, FW_NORMAL },
		[FONT_HEADING] = { 15.0f, FW_SEMIBOLD },
	};
	/* grayscale anti-aliasing: the coverage becomes the mask's alpha */
	for (int i = 0; i < FONT_COUNT; i++) {
		if (i == FONT_MONO)
			g_fonts[i] = CreateFontW(-(int)lroundf(11.5f * scale), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
				OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, FIXED_PITCH, L"Consolas");
		else
			g_fonts[i] = CreateFontW(-(int)lroundf(spec[i].size * scale * 1.08f), 0, 0, 0, spec[i].weight, FALSE, FALSE, FALSE,
				DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, face);
		HDC dc = measure_dc();
		HGDIOBJ old = SelectObject(dc, g_fonts[i]);
		TEXTMETRICW tm;
		GetTextMetricsW(dc, &tm);
		SelectObject(dc, old);
		g_font_height[i] = tm.tmHeight;
	}
	cache_clear();
}

static int to_wide(const char *s, wchar_t *out, int cap) {
	int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, out, cap);
	return n > 0 ? n - 1 : 0;
}

/* ---- rasterising a miss ---- */

static HDC g_rdc;
static HBITMAP g_rbmp;
static uint32_t *g_rbits;
static int g_rw, g_rh;

static void raster_target(int w, int h) {
	if (g_rdc && w <= g_rw && h <= g_rh) return;
	if (!g_rdc) g_rdc = CreateCompatibleDC(NULL);
	if (g_rbmp) DeleteObject(g_rbmp);
	g_rw = imax(w, g_rw);
	g_rh = imax(h, g_rh);
	BITMAPINFO bi = { 0 };
	bi.bmiHeader.biSize = sizeof bi.bmiHeader;
	bi.bmiHeader.biWidth = g_rw;
	bi.bmiHeader.biHeight = -g_rh;
	bi.bmiHeader.biPlanes = 1;
	bi.bmiHeader.biBitCount = 32;
	bi.bmiHeader.biCompression = BI_RGB;
	void *bits = NULL;
	g_rbmp = CreateDIBSection(g_rdc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
	SelectObject(g_rdc, g_rbmp);
	g_rbits = bits;
	SetBkMode(g_rdc, TRANSPARENT);
	SetTextColor(g_rdc, RGB(255, 255, 255));
}

static uint32_t text_hash(int font, const char *s) {
	uint32_t h = 2166136261u ^ (uint32_t)font;
	for (; *s; s++) h = (h ^ (uint8_t)*s) * 16777619u;
	return h ? h : 1;
}

static const TextEntry *lookup(FontId f, const char *s) {
	uint32_t h = text_hash(f, s);
	uint32_t i = h & (TEXT_SLOTS - 1);
	for (; g_text[i].s; i = (i + 1) & (TEXT_SLOTS - 1))
		if (g_text[i].hash == h && g_text[i].font == (int)f && strcmp(g_text[i].s, s) == 0) {
			PC_COUNT(C_TEXT_HIT, 1);
			return &g_text[i];
		}
	PC_COUNT(C_TEXT_MISS, 1);
	PC_ZONE_BEGIN("gfx.text_raster", CAT_UI);
	if (g_ntext >= TEXT_MAX) { /* full: start over (counted as evictions) */
		cache_clear();
		i = h & (TEXT_SLOTS - 1);
	}
	wchar_t w[512];
	int n = to_wide(s, w, 512);
	HDC md = measure_dc();
	HGDIOBJ old = SelectObject(md, g_fonts[f]);
	SIZE sz = { 0 };
	GetTextExtentPoint32W(md, w, n, &sz);
	SelectObject(md, old);
	TextEntry *e = &g_text[i];
	e->hash = h;
	e->font = f;
	e->s = xstrdup(s);
	e->w = sz.cx;
	e->h = g_font_height[f];
	e->mask = xcalloc((size_t)imax(1, e->w) * imax(1, e->h), 1);
	if (e->w > 0 && n > 0) {
		raster_target(e->w, e->h);
		memset(g_rbits, 0, (size_t)g_rw * g_rh * 4);
		HGDIOBJ o2 = SelectObject(g_rdc, g_fonts[f]);
		TextOutW(g_rdc, 0, 0, w, n);
		SelectObject(g_rdc, o2);
		GdiFlush();
		for (int y = 0; y < e->h; y++)
			for (int x = 0; x < e->w; x++) {
				uint32_t p = g_rbits[(size_t)y * g_rw + x];
				int r = (p >> 16) & 255, g = (p >> 8) & 255, b = p & 255;
				e->mask[(size_t)y * e->w + x] = (uint8_t)imax(r, imax(g, b));
			}
	}
	g_ntext++;
	PC_ZONE_END();
	return e;
}

int text_width(FontId f, const char *s) { return *s ? lookup(f, s)->w : 0; }
int text_height(FontId f) { return g_font_height[f]; }

/* GDI path with an end ellipsis, for strings wider than their rect (rare, counted). */
static void draw_text_gdi(Fb *fb, Rect r, const char *s, FontId f, Color c, int align, Rect cr) {
	wchar_t w[512];
	int n = to_wide(s, w, 512);
	GdiFlush();
	HGDIOBJ old = SelectObject(fb->dc, g_fonts[f]);
	SetTextColor(fb->dc, RGB((c >> 16) & 255, (c >> 8) & 255, c & 255));
	RECT rc = { r.x0, r.y0, r.x1, r.y1 };
	UINT fmt = DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS |
		(align == ALIGN_CENTER ? DT_CENTER : align == ALIGN_RIGHT ? DT_RIGHT : DT_LEFT);
	HRGN rg = CreateRectRgn(cr.x0, cr.y0, cr.x1, cr.y1);
	SelectClipRgn(fb->dc, rg);
	DrawTextW(fb->dc, w, n, &rc, fmt);
	DeleteObject(rg);
	HRGN fr = CreateRectRgn(fb->clip.x0, fb->clip.y0, fb->clip.x1, fb->clip.y1);
	SelectClipRgn(fb->dc, fr);
	DeleteObject(fr);
	SelectObject(fb->dc, old);
	GdiFlush();
}

void draw_text(Fb *fb, Rect r, const char *s, FontId f, Color c, int align) {
	if (!*s) return;
	Rect cr = rect_isect(r, fb->clip);
	if (rect_is_empty(cr)) return;
	PC_ZONE_BEGIN("gfx.text", CAT_UI);
	const TextEntry *e = lookup(f, s);
	if (e->w > rect_w(r)) {
		PC_COUNT(C_TEXT_FALLBACK, 1);
		draw_text_gdi(fb, r, s, f, c, align, cr);
		PC_ZONE_END();
		return;
	}
	int x0 = align == ALIGN_CENTER ? (r.x0 + r.x1 - e->w) / 2 : align == ALIGN_RIGHT ? r.x1 - e->w : r.x0;
	int y0 = r.y0 + (rect_h(r) - e->h) / 2;
	Rect dst = rect_isect(rect_xywh(x0, y0, e->w, e->h), cr);
	int cr_ = (c >> 16) & 255, cg = (c >> 8) & 255, cb = c & 255, ca = (int)(c >> 24);
	for (int y = dst.y0; y < dst.y1; y++) {
		const uint8_t *m = e->mask + (size_t)(y - y0) * e->w + (dst.x0 - x0);
		uint32_t *p = fb->px + (size_t)y * fb->w + dst.x0;
		for (int x = dst.x0; x < dst.x1; x++, m++, p++) {
			int a = (*m * ca + 127) / 255;
			if (!a) continue;
			uint32_t d = *p;
			int ia = 255 - a;
			int rr = (cr_ * a + ((d >> 16) & 255) * ia + 127) / 255;
			int gg = (cg * a + ((d >> 8) & 255) * ia + 127) / 255;
			int bb = (cb * a + (d & 255) * ia + 127) / 255;
			*p = 0xFF000000u | ((uint32_t)rr << 16) | ((uint32_t)gg << 8) | (uint32_t)bb;
		}
	}
	PC_ZONE_END();
}
