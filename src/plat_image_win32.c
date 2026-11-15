/* Image codecs through the GDI+ flat API (gdiplus.dll ships with Windows). */
#define PC_MEM_TAG MEM_IO
#include "plat.h"
#include "base.h"
#include "trace/trace.h"
#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#include <windows.h>
#include <objbase.h>

typedef struct { UINT32 GdiplusVersion; void *DebugEventCallback; BOOL SuppressBackgroundThread; BOOL SuppressExternalCodecs; } GdiplusStartupInput;
typedef struct { INT X, Y, Width, Height; } GpRect;
typedef struct { UINT Width, Height; INT Stride; INT PixelFormat; void *Scan0; UINT_PTR Reserved; } GpBitmapData;
typedef struct { GUID Guid; ULONG NumberOfValues; ULONG Type; void *Value; } GpEncoderParameter;
typedef struct { UINT Count; GpEncoderParameter Parameter[1]; } GpEncoderParameters;
int __stdcall GdiplusStartup(ULONG_PTR *token, const GdiplusStartupInput *input, void *output);
int __stdcall GdipCreateBitmapFromScan0(INT width, INT height, INT stride, INT format, BYTE *scan0, void **bitmap);
int __stdcall GdipCreateBitmapFromFile(const WCHAR *filename, void **bitmap);
int __stdcall GdipSaveImageToFile(void *image, const WCHAR *filename, const CLSID *encoder, const GpEncoderParameters *params);
int __stdcall GdipGetImageWidth(void *image, UINT *width);
int __stdcall GdipGetImageHeight(void *image, UINT *height);
int __stdcall GdipBitmapLockBits(void *bitmap, const GpRect *rect, UINT flags, INT format, GpBitmapData *data);
int __stdcall GdipBitmapUnlockBits(void *bitmap, GpBitmapData *data);
int __stdcall GdipDisposeImage(void *image);
int __stdcall GdipCreateBitmapFromStream(IStream *stream, void **bitmap);
int __stdcall GdipSaveImageToStream(void *image, IStream *stream, const CLSID *encoder, const GpEncoderParameters *params);
#define PIXEL_FORMAT_32BPP_ARGB 0x26200A
static const CLSID PNG_ENCODER = { 0x557cf406, 0x1a04, 0x11d3, { 0x9a, 0x73, 0x00, 0x00, 0xf8, 0x1e, 0xf3, 0x2e } };
static const CLSID JPG_ENCODER = { 0x557cf401, 0x1a04, 0x11d3, { 0x9a, 0x73, 0x00, 0x00, 0xf8, 0x1e, 0xf3, 0x2e } };
static const GUID ENCODER_QUALITY = { 0x1d5be4b5, 0xfa4a, 0x452d, { 0x9c, 0xdd, 0x5d, 0xb3, 0x51, 0x05, 0xe7, 0xeb } };

void plat_image_init(void) {
	static ULONG_PTR token;
	GdiplusStartupInput in = { 1, NULL, FALSE, FALSE };
	GdiplusStartup(&token, &in, NULL);
}

/* A GDI+ bitmap as straight RGBA8 rows. */
static bool bitmap_to_rgba(void *bmp, int *w, int *h, uint8_t **rgba) {
	UINT iw = 0, ih = 0;
	GpBitmapData data;
	GdipGetImageWidth(bmp, &iw);
	GdipGetImageHeight(bmp, &ih);
	GpRect rc = { 0, 0, (INT)iw, (INT)ih };
	if (iw == 0 || ih == 0 || GdipBitmapLockBits(bmp, &rc, 1 /* read */, PIXEL_FORMAT_32BPP_ARGB, &data) != 0) return false;
	uint8_t *out = xmalloc((size_t)iw * ih * 4);
	for (UINT y = 0; y < ih; y++) {
		const uint8_t *s = (const uint8_t *)data.Scan0 + (size_t)y * data.Stride;
		uint8_t *o = out + (size_t)y * iw * 4;
		for (UINT x = 0; x < iw; x++, s += 4, o += 4) { o[0] = s[2]; o[1] = s[1]; o[2] = s[0]; o[3] = s[3]; }
	}
	GdipBitmapUnlockBits(bmp, &data);
	*w = (int)iw;
	*h = (int)ih;
	*rgba = out;
	return true;
}

bool plat_image_decode(const wchar_t *path, int *w, int *h, uint8_t **rgba) {
	PC_ZONE_BEGIN("io.decode", CAT_IO);
	void *bmp = NULL;
	bool ok = GdipCreateBitmapFromFile(path, &bmp) == 0 && bmp && bitmap_to_rgba(bmp, w, h, rgba);
	if (bmp) GdipDisposeImage(bmp);
	PC_ZONE_END();
	return ok;
}

bool plat_image_decode_memory(const void *bytes, size_t n, int *w, int *h, uint8_t **rgba) {
	PC_ZONE_BEGIN("io.decode_memory", CAT_IO);
	bool ok = false;
	HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, n);
	if (g) {
		void *p = GlobalLock(g);
		memcpy(p, bytes, n);
		GlobalUnlock(g);
		IStream *st = NULL;
		if (CreateStreamOnHGlobal(g, TRUE, &st) == S_OK) { /* the stream frees g */
			void *bmp = NULL;
			ok = GdipCreateBitmapFromStream(st, &bmp) == 0 && bmp && bitmap_to_rgba(bmp, w, h, rgba);
			if (bmp) GdipDisposeImage(bmp);
			IStream_Release(st);
		} else {
			GlobalFree(g);
		}
	}
	PC_ZONE_END();
	return ok;
}

/* straight RGBA rows -> a GDI+ ARGB bitmap over a BGRA copy the caller frees */
static void *rgba_bitmap(int w, int h, const uint8_t *rgba, uint8_t **bgra) {
	*bgra = xmalloc((size_t)w * h * 4);
	for (size_t k = 0; k < (size_t)w * h; k++) {
		const uint8_t *s = rgba + k * 4;
		uint8_t *o = *bgra + k * 4;
		o[0] = s[2]; o[1] = s[1]; o[2] = s[0]; o[3] = s[3];
	}
	void *bmp = NULL;
	if (GdipCreateBitmapFromScan0(w, h, w * 4, PIXEL_FORMAT_32BPP_ARGB, *bgra, &bmp) != 0) return NULL;
	return bmp;
}

bool plat_image_encode_png_memory(int w, int h, const uint8_t *rgba, uint8_t **out, size_t *n) {
	PC_ZONE_BEGIN("io.encode_memory", CAT_IO);
	bool ok = false;
	uint8_t *bgra = NULL;
	void *bmp = rgba_bitmap(w, h, rgba, &bgra);
	IStream *st = NULL;
	if (bmp && CreateStreamOnHGlobal(NULL, TRUE, &st) == S_OK) {
		if (GdipSaveImageToStream(bmp, st, &PNG_ENCODER, NULL) == 0) {
			ULARGE_INTEGER pos;
			LARGE_INTEGER zero = { 0 };
			IStream_Seek(st, zero, STREAM_SEEK_CUR, &pos);
			HGLOBAL g = NULL;
			if (GetHGlobalFromStream(st, &g) == S_OK) {
				*n = (size_t)pos.QuadPart;
				*out = xmalloc(*n);
				memcpy(*out, GlobalLock(g), *n);
				GlobalUnlock(g);
				ok = true;
			}
		}
		IStream_Release(st);
	}
	if (bmp) GdipDisposeImage(bmp);
	xfree(bgra);
	PC_ZONE_END();
	return ok;
}

bool plat_image_encode(const wchar_t *path, int w, int h, const uint8_t *rgba, bool jpeg, int quality) {
	PC_ZONE_BEGIN("io.encode", CAT_IO);
	if (!path || !rgba || w <= 0 || h <= 0 || (size_t)w > SIZE_MAX / 4 / (size_t)h) {
		PC_ZONE_END();
		return false;
	}
	wchar_t tmp[600];
	if (!plat_atomic_temp_path(path, tmp, 600)) {
		PC_ZONE_END();
		return false;
	}
	uint8_t *bgra = xmalloc((size_t)w * h * 4);
	for (size_t k = 0; k < (size_t)w * h; k++) {
		const uint8_t *s = rgba + k * 4;
		uint8_t *o = bgra + k * 4;
		o[0] = s[2]; o[1] = s[1]; o[2] = s[0]; o[3] = s[3];
	}
	void *bmp = NULL;
	bool ok = GdipCreateBitmapFromScan0(w, h, w * 4, PIXEL_FORMAT_32BPP_ARGB, bgra, &bmp) == 0;
	if (ok) {
		ULONG q = (ULONG)iclamp(quality, 1, 100);
		GpEncoderParameters params = { 1, { { ENCODER_QUALITY, 1, 4 /* EncoderParameterValueTypeLong */, &q } } };
		ok = GdipSaveImageToFile(bmp, tmp, jpeg ? &JPG_ENCODER : &PNG_ENCODER, jpeg ? &params : NULL) == 0;
		GdipDisposeImage(bmp);
	}
	xfree(bgra);
	if (ok) ok = plat_atomic_replace(tmp, path);
	else plat_file_delete(tmp);
	PC_ZONE_END();
	return ok;
}
