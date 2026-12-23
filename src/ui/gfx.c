#define PC_MEM_TAG MEM_UI
#include "gfx.h"
#include <stdio.h>
#include "trace/trace.h"
#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
#include <emmintrin.h>
#define GFX_SSE2 1
#endif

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
	if (!fb->bmp || !bits) { /* Windows has none left: nothing is drawn, and the next frame tries again */
		if (fb->bmp) DeleteObject(fb->bmp);
		fb->bmp = NULL; fb->px = NULL; fb->w = fb->h = 0;
		fb_reset_clip(fb);
		return;
	}
	fb->old = SelectObject(fb->dc, fb->bmp);
	fb->px = bits;
	fb->w = w;
	fb->h = h;
	fb_reset_clip(fb);
}

void fb_set_clip(Fb *fb, Rect r) {
	Rect nr = rect_isect(r, rect_make(0, 0, fb->w, fb->h));
	if (nr.x0 == fb->clip.x0 && nr.y0 == fb->clip.y0 && nr.x1 == fb->clip.x1 && nr.y1 == fb->clip.y1) return;
	fb->clip = nr;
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
	r = rect_isect(r, fb->clip);
	if (rect_is_empty(r)) return;
	uint32_t ca = c >> 24;
	if (ca == 0) return;
	int rw = r.x1 - r.x0;
	if (ca == 255) {
#ifdef GFX_SSE2
		__m128i vc = _mm_set1_epi32((int)c);
#endif
		for (int y = r.y0; y < r.y1; y++) {
			uint32_t *p = fb->px + (size_t)y * fb->w + r.x0;
			int x = 0;
#ifdef GFX_SSE2
			for (; x + 4 <= rw; x += 4) _mm_storeu_si128((__m128i *)(p + x), vc);
#endif
			for (; x < rw; x++) p[x] = c;
		}
		return;
	}
	int a = (int)ca, ia = 255 - a;
	int sr = (int)((c >> 16) & 255) * a, sg = (int)((c >> 8) & 255) * a, sb = (int)(c & 255) * a;
#ifdef GFX_SSE2
	__m128i vz = _mm_setzero_si128(), via = _mm_set1_epi16((short)ia);
	__m128i vs = _mm_set_epi16(0, (short)sr, (short)sg, (short)sb, 0, (short)sr, (short)sg, (short)sb);
	__m128i v128 = _mm_set1_epi16(128), vff = _mm_set1_epi32((int)0xFF000000u);
#endif
	for (int y = r.y0; y < r.y1; y++) {
		uint32_t *p = fb->px + (size_t)y * fb->w + r.x0;
		int x = 0;
#ifdef GFX_SSE2
		for (; x + 2 <= rw; x += 2) {
			__m128i d16 = _mm_unpacklo_epi8(_mm_loadl_epi64((const __m128i *)(p + x)), vz);
			__m128i s16 = _mm_add_epi16(_mm_add_epi16(vs, _mm_mullo_epi16(d16, via)), v128);
			s16 = _mm_srli_epi16(_mm_add_epi16(s16, _mm_srli_epi16(s16, 8)), 8);
			_mm_storel_epi64((__m128i *)(p + x), _mm_or_si128(_mm_packus_epi16(s16, vz), vff));
		}
#endif
		for (; x < rw; x++) {
			uint32_t d = p[x];
			int dr = (sr + (int)((d >> 16) & 255) * ia + 127) / 255;
			int dg = (sg + (int)((d >> 8) & 255) * ia + 127) / 255;
			int db = (sb + (int)(d & 255) * ia + 127) / 255;
			p[x] = 0xFF000000u | ((uint32_t)dr << 16) | ((uint32_t)dg << 8) | (uint32_t)db;
		}
	}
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
	PC_ZONE_BEGIN("gfx.fill_rrect", CAT_UI);
	rad = fmin2(rad, fmin2(rect_w(r), rect_h(r)) * 0.5f);
	if (rad <= 0.5f) { fill_rect(fb, r, c); PC_ZONE_END(); return; }
	int ir = (int)ceilf(rad);
	/* the middle band is plain */
	fill_rect(fb, rect_make(r.x0, r.y0 + ir, r.x1, r.y1 - ir), c);
	Rect bands[2] = { rect_make(r.x0, r.y0, r.x1, r.y0 + ir), rect_make(r.x0, r.y1 - ir, r.x1, r.y1) };
	int lx1 = r.x0 + ir, rx0 = r.x1 - ir;
	if (rx0 > lx1) {
		fill_rect(fb, rect_make(lx1, bands[0].y0, rx0, bands[0].y1), c);
		fill_rect(fb, rect_make(lx1, bands[1].y0, rx0, bands[1].y1), c);
	}
	for (int k = 0; k < 2; k++) {
		Rect b = rect_isect(bands[k], fb->clip);
		if (rect_is_empty(b)) continue;
		int l_end = imin(b.x1, lx1), r_beg = imax(b.x0, imax(lx1, rx0));
		for (int y = b.y0; y < b.y1; y++) {
			for (int x = b.x0; x < l_end; x++) {
				float d = rrect_sd(x + 0.5f, y + 0.5f, (float)r.x0, (float)r.y0, (float)r.x1, (float)r.y1, rad);
				float cov = fclamp(0.5f - d, 0, 1);
				if (cov > 0) blend_px(fb, x, y, c, (int)(cov * 255));
			}
			for (int x = r_beg; x < b.x1; x++) {
				float d = rrect_sd(x + 0.5f, y + 0.5f, (float)r.x0, (float)r.y0, (float)r.x1, (float)r.y1, rad);
				float cov = fclamp(0.5f - d, 0, 1);
				if (cov > 0) blend_px(fb, x, y, c, (int)(cov * 255));
			}
		}
	}
	PC_ZONE_END();
}

void stroke_rrect(Fb *fb, Rect r, float rad, float width, Color c) {
	PC_ZONE_BEGIN("gfx.stroke_rrect", CAT_UI);
	if (rad <= 0.0f && width >= 1.0f && width == (float)(int)width) {
		int w = (int)width;
		fill_rect(fb, rect_make(r.x0, r.y0, r.x1, r.y0 + w), c);
		fill_rect(fb, rect_make(r.x0, r.y1 - w, r.x1, r.y1), c);
		fill_rect(fb, rect_make(r.x0, r.y0 + w, r.x0 + w, r.y1 - w), c);
		fill_rect(fb, rect_make(r.x1 - w, r.y0 + w, r.x1, r.y1 - w), c);
		PC_ZONE_END();
		return;
	}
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
	PC_ZONE_END();
}

void draw_line(Fb *fb, float x0, float y0, float x1, float y1, float width, Color c) {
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
	Rect b = rect_isect(rect_make((int)floorf(cx - r - 1), (int)floorf(cy - r - 1), (int)ceilf(cx + r + 1), (int)ceilf(cy + r + 1)), fb->clip);
	for (int y = b.y0; y < b.y1; y++)
		for (int x = b.x0; x < b.x1; x++) {
			float d = hypotf(x + 0.5f - cx, y + 0.5f - cy);
			float cov = fclamp(r + 0.5f - d, 0, 1);
			if (cov > 0) blend_px(fb, x, y, c, (int)(cov * 255));
		}
}

void stroke_circle(Fb *fb, float cx, float cy, float r, float width, Color c) {
	float hw = width * 0.5f;
	Rect b = rect_isect(rect_make((int)floorf(cx - r - hw - 1), (int)floorf(cy - r - hw - 1), (int)ceilf(cx + r + hw + 1), (int)ceilf(cy + r + hw + 1)), fb->clip);
	/* visit only the ring: per row, the x spans between the inner and outer radius */
	float ro = r + hw + 1.0f, ri = fmax2(0.0f, r - hw - 1.0f);
	for (int y = b.y0; y < b.y1; y++) {
		float dy = y + 0.5f - cy, dy2 = dy * dy;
		if (dy2 > ro * ro) continue;
		float xo = sqrtf(ro * ro - dy2), xi = dy2 < ri * ri ? sqrtf(ri * ri - dy2) : 0.0f;
		int spans[2][2] = {
			{ (int)floorf(cx - xo - 0.5f), (int)ceilf(cx - xi + 0.5f) },
			{ (int)floorf(cx + xi - 0.5f), (int)ceilf(cx + xo + 0.5f) },
		};
		int ns = xi > 0.0f ? 2 : 1;
		if (ns == 1) spans[0][1] = spans[1][1];
		for (int k = 0; k < ns; k++) {
			int x0 = imax(spans[k][0], b.x0), x1 = imin(spans[k][1], b.x1);
			for (int x = x0; x < x1; x++) {
				float d = sqrtf((x + 0.5f - cx) * (x + 0.5f - cx) + dy2);
				float cov = fclamp(hw + 0.5f - fabsf(d - r), 0, 1);
				if (cov > 0) blend_px(fb, x, y, c, (int)(cov * 255));
			}
		}
	}
}

void draw_mask(Fb *fb, int x0, int y0, const uint8_t *a, int w, int h, Color c) {
	PC_ZONE_BEGIN("gfx.icon", CAT_UI);
	for (int y = 0; y < h; y++)
		for (int x = 0; x < w; x++) {
			int v = a[y * w + x];
			if (v) blend_px(fb, x0 + x, y0 + y, c, v);
		}
	PC_ZONE_END();
}
