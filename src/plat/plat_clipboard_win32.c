/* Clipboard images (plat.h). Reads, in order: the registered "PNG" format browsers and most image
 * apps write (keeps alpha), CF_DIBV5 / CF_DIB (24 or 32 bit), or CF_HDROP (an image file copied in
 * Explorer). Writes "PNG", CF_DIBV5 (32-bit with alpha) and CF_DIB (24-bit over white, for apps
 * that ignore alpha). */
#define PC_MEM_TAG MEM_IO
#include "plat_clipboard_win32.h"
#include "base.h"
#include "trace/trace.h"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>

static UINT png_format(void) {
	static UINT f;
	if (!f) f = RegisterClipboardFormatW(L"PNG");
	return f;
}

uint32_t plat_clipboard_sequence(void) { /* Windows counts an offered picture again when somebody asks for it */
	uint32_t seq;
	return clip_late_sequence(&seq) ? seq : GetClipboardSequenceNumber();
}

bool plat_clipboard_has_image(void) {
	return IsClipboardFormatAvailable(png_format()) || IsClipboardFormatAvailable(CF_DIBV5) || IsClipboardFormatAvailable(CF_DIB) ||
		IsClipboardFormatAvailable(CF_HDROP);
}

/* ---- reading ---- */

static bool read_png(int *w, int *h, uint8_t **rgba) {
	HANDLE hd = GetClipboardData(png_format());
	if (!hd) return false;
	const void *p = GlobalLock(hd);
	if (!p) return false;
	bool ok = plat_image_decode_memory(p, GlobalSize(hd), w, h, rgba);
	GlobalUnlock(hd);
	return ok;
}

static uint32_t mask_shift(uint32_t m) { uint32_t s = 0; while (m && !(m & 1)) { m >>= 1; s++; } return s; }

/* A bitfield channel scaled to 0..255: a 10-bit (10:10:10:2) or 5-bit field shifted down alone
 * wraps or comes out dark. */
static uint8_t mask_channel(uint32_t v, uint32_t m) {
	if (!m) return 0;
	uint32_t sh = mask_shift(m), top = m >> sh, f = (v & m) >> sh;
	return top == 255 ? (uint8_t)f : (uint8_t)(((uint64_t)f * 255 + top / 2) / top);
}

static bool read_dib(UINT format, int *w, int *h, uint8_t **rgba) {
	HANDLE hd = GetClipboardData(format);
	if (!hd) return false;
	const uint8_t *p = GlobalLock(hd);
	size_t size = GlobalSize(hd);
	if (!p || size < sizeof(BITMAPINFOHEADER)) { if (p) GlobalUnlock(hd); return false; }
	const BITMAPINFOHEADER *bi = (const BITMAPINFOHEADER *)p;
	int bw = bi->biWidth, bh = bi->biHeight, bpp = bi->biBitCount;
	bool top_down = bh < 0;
	if (top_down) {
		if (bh == INT_MIN) { GlobalUnlock(hd); return false; }
		bh = -bh;
	}
	bool ok = bw > 0 && bh > 0 && bi->biSize >= sizeof(BITMAPINFOHEADER) && bi->biSize <= size &&
		(bpp == 24 || bpp == 32) && (bi->biCompression == BI_RGB || bi->biCompression == BI_BITFIELDS);
	if (!ok) { GlobalUnlock(hd); return false; }
	uint32_t rm = 0x00FF0000, gm = 0x0000FF00, bm = 0x000000FF, am = 0;
	size_t off = bi->biSize;
	if (bi->biCompression == BI_BITFIELDS) {
		size_t moff = bi->biSize >= sizeof(BITMAPV4HEADER) ? 40 : bi->biSize;
		size_t mneed = bi->biSize >= sizeof(BITMAPV4HEADER) ? 16 : 12;
		if (moff + mneed > size) { GlobalUnlock(hd); return false; }
		const uint32_t *m = (const uint32_t *)(p + moff);
		rm = m[0]; gm = m[1]; bm = m[2];
		if (bi->biSize >= sizeof(BITMAPV4HEADER)) am = m[3];
		if (bi->biSize == sizeof(BITMAPINFOHEADER)) off += 12;
	} else if (bpp == 32 && bi->biSize >= sizeof(BITMAPV4HEADER)) {
		am = 0xFF000000;
	}
	off += (size_t)bi->biClrUsed * 4;
	size_t stride = ((size_t)bw * bpp / 8 + 3) & ~(size_t)3;
	if (off + stride * bh > size) { GlobalUnlock(hd); return false; }
	uint8_t *out = xmalloc((size_t)bw * bh * 4);
	bool any_alpha = false;
	for (int y = 0; y < bh; y++) {
		const uint8_t *row = p + off + stride * (size_t)(top_down ? y : bh - 1 - y);
		uint8_t *o = out + (size_t)y * bw * 4;
		for (int x = 0; x < bw; x++, o += 4) {
			if (bpp == 24) {
				const uint8_t *s = row + x * 3;
				o[0] = s[2]; o[1] = s[1]; o[2] = s[0]; o[3] = 255;
				continue;
			}
			uint32_t v = ((const uint32_t *)row)[x];
			o[0] = mask_channel(v, rm);
			o[1] = mask_channel(v, gm);
			o[2] = mask_channel(v, bm);
			/* 32-bit BI_RGB keeps alpha in the top byte by convention; many writers leave it 0 */
			o[3] = am ? mask_channel(v, am) : (uint8_t)(v >> 24);
			if (o[3]) any_alpha = true;
		}
	}
	if (bpp == 32 && !any_alpha) /* an all-zero alpha channel means "no alpha" */
		for (size_t k = 0; k < (size_t)bw * bh; k++) out[k * 4 + 3] = 255;
	GlobalUnlock(hd);
	*w = bw;
	*h = bh;
	*rgba = out;
	return true;
}

static bool read_file_drop(int *w, int *h, uint8_t **rgba) {
	HANDLE hd = GetClipboardData(CF_HDROP);
	if (!hd) return false;
	wchar_t path[MAX_PATH];
	UINT n = DragQueryFileW((HDROP)hd, 0xFFFFFFFF, NULL, 0);
	for (UINT i = 0; i < n; i++)
		if (DragQueryFileW((HDROP)hd, i, path, MAX_PATH) && plat_image_decode(path, w, h, rgba)) return true;
	return false;
}

bool plat_clipboard_get_image(int *w, int *h, uint8_t **rgba) {
	if (clip_late_read(w, h, rgba)) return true;
	PC_ZONE_BEGIN("clipboard.get", CAT_IO);
	bool ok = false;
	if (OpenClipboard(NULL)) {
		ok = (IsClipboardFormatAvailable(png_format()) && read_png(w, h, rgba)) ||
			(IsClipboardFormatAvailable(CF_DIBV5) && read_dib(CF_DIBV5, w, h, rgba)) ||
			(IsClipboardFormatAvailable(CF_DIB) && read_dib(CF_DIB, w, h, rgba)) ||
			(IsClipboardFormatAvailable(CF_HDROP) && read_file_drop(w, h, rgba));
		CloseClipboard();
	}
	PC_ZONE_END();
	return ok;
}

/* ---- writing ---- */

static HGLOBAL global_copy(const void *data, size_t n) {
	HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, n);
	if (!g) return NULL;
	void *p = GlobalLock(g);
	if (!p) { GlobalFree(g); return NULL; }
	memcpy(p, data, n);
	GlobalUnlock(g);
	return g;
}

static HGLOBAL make_dibv5(int w, int h, const uint8_t *rgba) {
	size_t px = (size_t)w * h * 4;
	HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, sizeof(BITMAPV5HEADER) + px);
	if (!g) return NULL;
	uint8_t *p = GlobalLock(g);
	if (!p) { GlobalFree(g); return NULL; }
	BITMAPV5HEADER *v = (BITMAPV5HEADER *)p;
	memset(v, 0, sizeof *v);
	v->bV5Size = sizeof *v;
	v->bV5Width = w;
	v->bV5Height = h; /* bottom-up, the convention readers expect */
	v->bV5Planes = 1;
	v->bV5BitCount = 32;
	v->bV5Compression = BI_BITFIELDS;
	v->bV5SizeImage = (DWORD)px;
	v->bV5RedMask = 0x00FF0000;
	v->bV5GreenMask = 0x0000FF00;
	v->bV5BlueMask = 0x000000FF;
	v->bV5AlphaMask = 0xFF000000;
	v->bV5CSType = LCS_sRGB;
	v->bV5Intent = LCS_GM_IMAGES;
	uint8_t *o = p + sizeof *v;
	for (int y = 0; y < h; y++) {
		const uint8_t *s = rgba + (size_t)(h - 1 - y) * w * 4;
		for (int x = 0; x < w; x++, s += 4, o += 4) { o[0] = s[2]; o[1] = s[1]; o[2] = s[0]; o[3] = s[3]; }
	}
	GlobalUnlock(g);
	return g;
}

static HGLOBAL make_dib24(int w, int h, const uint8_t *rgba) {
	size_t stride = ((size_t)w * 3 + 3) & ~(size_t)3;
	HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(BITMAPINFOHEADER) + stride * h);
	if (!g) return NULL;
	uint8_t *p = GlobalLock(g);
	if (!p) { GlobalFree(g); return NULL; }
	BITMAPINFOHEADER *bi = (BITMAPINFOHEADER *)p;
	bi->biSize = sizeof *bi;
	bi->biWidth = w;
	bi->biHeight = h;
	bi->biPlanes = 1;
	bi->biBitCount = 24;
	bi->biCompression = BI_RGB;
	bi->biSizeImage = (DWORD)(stride * h);
	for (int y = 0; y < h; y++) {
		const uint8_t *s = rgba + (size_t)(h - 1 - y) * w * 4;
		uint8_t *o = p + sizeof *bi + stride * y;
		for (int x = 0; x < w; x++, s += 4, o += 3) {
			int a = s[3];
			for (int c = 0; c < 3; c++) o[2 - c] = (uint8_t)((s[c] * a + 255 * (255 - a) + 127) / 255); /* over white */
		}
	}
	GlobalUnlock(g);
	return g;
}

unsigned clip_format(int i) { return i == 0 ? png_format() : i == 1 ? CF_DIBV5 : CF_DIB; }

void *clip_encode(int i, int w, int h, const uint8_t *rgba) {
	if (i == 1) return make_dibv5(w, h, rgba);
	if (i == 2) return make_dib24(w, h, rgba);
	uint8_t *png = NULL;
	size_t n = 0;
	HGLOBAL g = plat_image_encode_png_memory(w, h, rgba, &png, &n) ? global_copy(png, n) : NULL;
	xfree(png);
	return g;
}

bool plat_clipboard_set_image(int w, int h, const uint8_t *rgba) {
	PC_ZONE_BEGIN("clipboard.set", CAT_IO);
	bool ok = OpenClipboard(NULL);
	if (ok) {
		EmptyClipboard();
		for (int i = 0; i < CLIP_NFORMATS; i++) {
			HGLOBAL g = clip_encode(i, w, h, rgba);
			if (!g || !SetClipboardData(clip_format(i), g)) { if (g) GlobalFree(g); ok = false; }
		}
		CloseClipboard();
	}
	PC_ZONE_END();
	return ok;
}

static UINT html_format(void) {
	static UINT f;
	if (!f) f = RegisterClipboardFormatW(L"HTML Format");
	return f;
}

bool plat_clipboard_set_text(const char *utf8, const char *html_fragment) {
	if (!utf8) utf8 = "";
	int wlen = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, NULL, 0);
	if (wlen <= 0) return false;
	HGLOBAL hw = GlobalAlloc(GMEM_MOVEABLE, (size_t)wlen * sizeof(wchar_t));
	if (!hw) return false;
	wchar_t *wp = GlobalLock(hw);
	if (!wp) { GlobalFree(hw); return false; }
	MultiByteToWideChar(CP_UTF8, 0, utf8, -1, wp, wlen);
	GlobalUnlock(hw);

	HGLOBAL hh = NULL;
	if (html_fragment && html_fragment[0]) {
		const char *pre = "Version:0.9\r\nStartHTML:00000097\r\nEndHTML:%08zu\r\nStartFragment:00000129\r\nEndFragment:%08zu\r\n<html><body><!--StartFragment-->";
		const char *post = "<!--EndFragment--></body></html>";
		size_t flen = strlen(html_fragment);
		size_t hdr_len = 129; /* the header up to and including <!--StartFragment--> */
		size_t end_frag = hdr_len + flen;
		size_t end_html = end_frag + strlen(post);
		char *buf = xmalloc(end_html + 1);
		snprintf(buf, end_html + 1, pre, end_html, end_frag);
		memcpy(buf + hdr_len, html_fragment, flen);
		memcpy(buf + end_frag, post, strlen(post) + 1);
		hh = global_copy(buf, end_html + 1);
		xfree(buf);
	}

	bool ok = false;
	if (OpenClipboard(NULL)) {
		EmptyClipboard();
		ok = SetClipboardData(CF_UNICODETEXT, hw) != NULL;
		if (ok && hh && !SetClipboardData(html_format(), hh)) { GlobalFree(hh); hh = NULL; }
		CloseClipboard();
	}
	if (!ok) {
		GlobalFree(hw);
		if (hh) GlobalFree(hh);
	}
	return ok;
}

bool plat_clipboard_get_text(char **out_utf8, char **out_html) {
	if (out_utf8) *out_utf8 = NULL;
	if (out_html) *out_html = NULL;
	if (!IsClipboardFormatAvailable(CF_UNICODETEXT) && !IsClipboardFormatAvailable(html_format())) return false;
	if (!OpenClipboard(NULL)) return false;
	bool got = false;
	if (out_utf8 && IsClipboardFormatAvailable(CF_UNICODETEXT)) {
		HANDLE h = GetClipboardData(CF_UNICODETEXT);
		const wchar_t *ws = h ? (const wchar_t *)GlobalLock(h) : NULL;
		if (ws) {
			int n = WideCharToMultiByte(CP_UTF8, 0, ws, -1, NULL, 0, NULL, NULL);
			if (n > 0) {
				*out_utf8 = xmalloc((size_t)n);
				WideCharToMultiByte(CP_UTF8, 0, ws, -1, *out_utf8, n, NULL, NULL);
				got = true;
			}
			GlobalUnlock(h);
		}
	}
	if (out_html && IsClipboardFormatAvailable(html_format())) {
		HANDLE h = GetClipboardData(html_format());
		const char *hs = h ? (const char *)GlobalLock(h) : NULL;
		if (hs) {
			SIZE_T sz = GlobalSize(h);
			*out_html = xmalloc(sz + 1);
			memcpy(*out_html, hs, sz);
			(*out_html)[sz] = 0;
			got = true;
			GlobalUnlock(h);
		}
	}
	CloseClipboard();
	return got;
}
