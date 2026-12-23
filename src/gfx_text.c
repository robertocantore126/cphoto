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

/* ---- LRU cache + per-glyph numeric fast path ---- */

typedef struct {
	uint32_t hash;
	int font, max_w;
	char *s;
	int w, h;
	uint8_t *mask;
	int prev, next;
	bool used;
} TextEntry;

typedef struct {
	bool ready;
	int w, h;
	uint8_t *mask;
} GlyphEntry;

#define TEXT_SLOTS 16384
#define TEXT_MAX 8192
static TextEntry g_entries[TEXT_MAX];
static int g_ht[TEXT_SLOTS];
static bool g_ht_init;
static int g_head = -1, g_tail = -1, g_ntext;
static GlyphEntry g_glyphs[FONT_COUNT][128];

static void ht_init_once(void) {
	if (!g_ht_init) {
		for (int i = 0; i < TEXT_SLOTS; i++) g_ht[i] = -1;
		g_ht_init = true;
	}
}

static void cache_clear(void) {
	ht_init_once();
	int dropped = 0;
	for (int i = 0; i < TEXT_MAX; i++) {
		if (!g_entries[i].used) continue;
		xfree(g_entries[i].s);
		xfree(g_entries[i].mask);
		g_entries[i].used = false;
		g_entries[i].s = NULL;
		g_entries[i].mask = NULL;
		dropped++;
	}
	for (int i = 0; i < TEXT_SLOTS; i++) g_ht[i] = -1;
	g_head = g_tail = -1;
	g_ntext = 0;
	for (int f = 0; f < FONT_COUNT; f++) {
		for (int c = 0; c < 128; c++) {
			xfree(g_glyphs[f][c].mask);
			g_glyphs[f][c].mask = NULL;
			g_glyphs[f][c].ready = false;
		}
	}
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
static HBITMAP g_rbmp, g_orig_bmp;
static uint32_t *g_rbits;
static int g_rw, g_rh;

static bool raster_target(int w, int h) {
	if (g_rdc && g_rbits && w <= g_rw && h <= g_rh) return true;
	if (!g_rdc) g_rdc = CreateCompatibleDC(NULL);
	if (g_rbmp) {
		if (g_orig_bmp) SelectObject(g_rdc, g_orig_bmp);
		DeleteObject(g_rbmp);
	}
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
	g_rbits = bits;
	if (!g_rbmp || !bits) { if (g_rbmp) DeleteObject(g_rbmp); g_rbmp = NULL; g_rbits = NULL; g_rw = g_rh = 0; return false; }
	HBITMAP prev = (HBITMAP)SelectObject(g_rdc, g_rbmp);
	if (!g_orig_bmp) g_orig_bmp = prev;
	SetBkMode(g_rdc, TRANSPARENT);
	SetTextColor(g_rdc, RGB(255, 255, 255));
	return true;
}

static uint32_t text_hash(int font, int max_w, const char *s) {
	uint32_t h = 2166136261u ^ (uint32_t)font ^ ((uint32_t)max_w * 2654435761u);
	for (; *s; s++) h = (h ^ (uint8_t)*s) * 16777619u;
	return h ? h : 1;
}

static void lru_unlink(int idx) {
	TextEntry *e = &g_entries[idx];
	if (e->prev >= 0) g_entries[e->prev].next = e->next; else g_head = e->next;
	if (e->next >= 0) g_entries[e->next].prev = e->prev; else g_tail = e->prev;
	e->prev = e->next = -1;
}

static void lru_push_front(int idx) {
	TextEntry *e = &g_entries[idx];
	e->prev = -1;
	e->next = g_head;
	if (g_head >= 0) g_entries[g_head].prev = idx;
	g_head = idx;
	if (g_tail < 0) g_tail = idx;
}

/* Linear probing without tombstones (backward-shift delete): a tombstone per eviction used up the
 * empty slots, and a lookup that finds no empty slot never ends. Each entry after the hole moves
 * back into it unless its home slot lies cyclically in (hole, entry]. */
static void ht_remove(uint32_t h, int idx) {
	const uint32_t m = TEXT_SLOTS - 1;
	uint32_t i = h & m;
	while (g_ht[i] != idx) {
		if (g_ht[i] == -1) return;
		i = (i + 1) & m;
	}
	for (uint32_t j = i;;) {
		j = (j + 1) & m;
		if (g_ht[j] == -1) break;
		uint32_t k = g_entries[g_ht[j]].hash & m;
		bool stays = i <= j ? (k > i && k <= j) : (k > i || k <= j);
		if (stays) continue;
		g_ht[i] = g_ht[j];
		i = j;
	}
	g_ht[i] = -1;
}

static void raster_mask(FontId f, const wchar_t *w, int n, int gw, int gh, int max_w, uint8_t *mask) {
	if (gw <= 0 || gh <= 0 || n <= 0) return;
	if (!raster_target(gw, gh)) { memset(mask, 0, (size_t)gw * gh); return; }
	for (int y = 0; y < gh; y++) memset(g_rbits + (size_t)y * g_rw, 0, (size_t)gw * 4);
	HGDIOBJ o2 = SelectObject(g_rdc, g_fonts[f]);
	if (max_w > 0) {
		RECT rc = { 0, 0, gw, gh };
		DrawTextW(g_rdc, w, n, &rc, DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
	} else {
		TextOutW(g_rdc, 0, 0, w, n);
	}
	SelectObject(g_rdc, o2);
	GdiFlush();
	for (int y = 0; y < gh; y++)
		for (int x = 0; x < gw; x++) {
			uint32_t p = g_rbits[(size_t)y * g_rw + x];
			int r = (p >> 16) & 255, g = (p >> 8) & 255, b = p & 255;
			mask[(size_t)y * gw + x] = (uint8_t)imax(r, imax(g, b));
		}
}

static const TextEntry *lookup_fit(FontId f, const char *s, int max_w) {
	ht_init_once();
	uint32_t h = text_hash(f, max_w, s);
	uint32_t i = h & (TEXT_SLOTS - 1);
	for (; g_ht[i] != -1; i = (i + 1) & (TEXT_SLOTS - 1)) {
		int idx = g_ht[i];
		if (g_entries[idx].hash == h && g_entries[idx].font == (int)f && g_entries[idx].max_w == max_w && strcmp(g_entries[idx].s, s) == 0) {
			PC_COUNT(C_TEXT_HIT, 1);
			if (idx != g_head) { lru_unlink(idx); lru_push_front(idx); }
			return &g_entries[idx];
		}
	}
	uint32_t slot = i;
	PC_COUNT(C_TEXT_MISS, 1);
	PC_ZONE_BEGIN("gfx.text_raster", CAT_UI);
	int idx;
	if (g_ntext >= TEXT_MAX) {
		idx = g_tail;
		lru_unlink(idx);
		ht_remove(g_entries[idx].hash, idx);
		xfree(g_entries[idx].s);
		xfree(g_entries[idx].mask);
		PC_COUNT(C_TEXT_EVICT, 1);
		/* the removal may have shifted entries: probe again for the first empty slot */
		for (slot = h & (TEXT_SLOTS - 1); g_ht[slot] != -1; slot = (slot + 1) & (TEXT_SLOTS - 1)) {}
	} else {
		idx = g_ntext++;
	}
	wchar_t w[512];
	int n = to_wide(s, w, 512);
	HDC md = measure_dc();
	HGDIOBJ old = SelectObject(md, g_fonts[f]);
	SIZE sz = { 0 };
	GetTextExtentPoint32W(md, w, n, &sz);
	SelectObject(md, old);
	TextEntry *e = &g_entries[idx];
	e->hash = h;
	e->font = f;
	e->max_w = max_w;
	e->s = xstrdup(s);
	e->w = (max_w > 0 && sz.cx > max_w) ? max_w : sz.cx;
	e->h = g_font_height[f];
	e->mask = xcalloc((size_t)imax(1, e->w) * imax(1, e->h), 1);
	e->used = true;
	raster_mask(f, w, n, e->w, e->h, max_w, e->mask);
	g_ht[slot] = idx;
	lru_push_front(idx);
	PC_ZONE_END();
	return e;
}

static const TextEntry *lookup(FontId f, const char *s) { return lookup_fit(f, s, 0); }

static bool is_num_char(uint8_t c) {
	return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'F') ||
	       c == 'X' || c == 'Y' || c == 'R' || c == 'G' || c == 'W' || c == 'H' || c == 'K' || c == 'M' ||
	       c == '.' || c == '-' || c == '+' || c == '%' || c == '#' || c == '(' || c == ')' || c == '=' ||
	       c == '~' || c == '|' || c == 'p' || c == 'x' || c == 'm' || c == 's' || c == 'f' || c == 'n' ||
	       c == 'u' || c == 'k' || c == 'b' || c == ' ' || c == ':' || c == ',' || c == '/';
}

static bool is_num_str(const char *s) {
	int len = 0;
	for (; s[len]; len++) {
		if (!is_num_char((uint8_t)s[len]) || len >= 64) return false;
	}
	return len > 0;
}

static const GlyphEntry *glyph_get(FontId f, uint8_t ch) {
	GlyphEntry *g = &g_glyphs[f][ch];
	if (g->ready) return g;
	wchar_t w[2] = { (wchar_t)ch, 0 };
	HDC md = measure_dc();
	HGDIOBJ old = SelectObject(md, g_fonts[f]);
	SIZE sz = { 0 };
	GetTextExtentPoint32W(md, w, 1, &sz);
	SelectObject(md, old);
	g->w = sz.cx;
	g->h = g_font_height[f];
	g->mask = xcalloc((size_t)imax(1, g->w) * imax(1, g->h), 1);
	raster_mask(f, w, 1, g->w, g->h, 0, g->mask);
	g->ready = true;
	return g;
}

static bool is_ascii(const char *s) {
	int len = 0;
	for (; s[len]; len++) if ((uint8_t)s[len] < 32 || (uint8_t)s[len] > 126) return false;
	return len > 0;
}

/* Readouts (the tracer HUD, coordinates, sizes) change every frame: drawn glyph by glyph they
 * never enter the string cache, where each value would evict a label that does repeat. */
static bool by_glyph(FontId f, const char *s) { return (f == FONT_MONO && is_ascii(s)) || is_num_str(s); }

int text_width(FontId f, const char *s) {
	if (!*s) return 0;
	if (by_glyph(f, s)) {
		int w = 0;
		for (const char *p = s; *p; p++) w += glyph_get(f, (uint8_t)*p)->w;
		return w;
	}
	return lookup(f, s)->w;
}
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

static void blit_mask(Fb *fb, int x0, int y0, int mw, int mh, const uint8_t *mask, Color c, Rect cr) {
	Rect dst = rect_isect(rect_xywh(x0, y0, mw, mh), cr);
	if (rect_is_empty(dst)) return;
	int cr_ = (c >> 16) & 255, cg = (c >> 8) & 255, cb = c & 255, ca = (int)(c >> 24);
	for (int y = dst.y0; y < dst.y1; y++) {
		const uint8_t *m = mask + (size_t)(y - y0) * mw + (dst.x0 - x0);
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
}

void draw_text(Fb *fb, Rect r, const char *s, FontId f, Color c, int align) {
	if (!*s) return;
	Rect cr = rect_isect(r, fb->clip);
	if (rect_is_empty(cr)) return;
	PC_ZONE_BEGIN("gfx.text", CAT_UI);
	if (by_glyph(f, s)) {
		int tw = text_width(f, s), th = g_font_height[f];
		if (tw <= rect_w(r)) {
			int x0 = align == ALIGN_CENTER ? (r.x0 + r.x1 - tw) / 2 : align == ALIGN_RIGHT ? r.x1 - tw : r.x0;
			int y0 = r.y0 + (rect_h(r) - th) / 2;
			for (const char *p = s; *p; p++) {
				const GlyphEntry *g = glyph_get(f, (uint8_t)*p);
				blit_mask(fb, x0, y0, g->w, g->h, g->mask, c, cr);
				x0 += g->w;
			}
			PC_COUNT(C_TEXT_HIT, 1);
			PC_ZONE_END();
			return;
		}
		PC_COUNT(C_TEXT_FALLBACK, 1);
		draw_text_gdi(fb, r, s, f, c, align, cr);
		PC_ZONE_END();
		return;
	}
	const TextEntry *e = lookup(f, s);
	if (e->w > rect_w(r)) {
		if (!CPHOTO_SW(CPHOTO_NO_TEXT_ELLIPSIS_CACHE) && rect_w(r) > 0) {
			e = lookup_fit(f, s, rect_w(r));
		} else {
			PC_COUNT(C_TEXT_FALLBACK, 1);
			draw_text_gdi(fb, r, s, f, c, align, cr);
			PC_ZONE_END();
			return;
		}
	}
	int x0 = align == ALIGN_CENTER ? (r.x0 + r.x1 - e->w) / 2 : align == ALIGN_RIGHT ? r.x1 - e->w : r.x0;
	int y0 = r.y0 + (rect_h(r) - e->h) / 2;
	blit_mask(fb, x0, y0, e->w, e->h, e->mask, c, cr);
	PC_ZONE_END();
}
