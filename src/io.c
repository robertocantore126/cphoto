#include "io.h"
#include "compose.h"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <wchar.h>

/* ---- GDI+ flat API (gdiplus.dll ships with Windows) ---- */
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
#define PIXEL_FORMAT_32BPP_ARGB 0x26200A
static const CLSID PNG_ENCODER = { 0x557cf406, 0x1a04, 0x11d3, { 0x9a, 0x73, 0x00, 0x00, 0xf8, 0x1e, 0xf3, 0x2e } };
static const CLSID JPG_ENCODER = { 0x557cf401, 0x1a04, 0x11d3, { 0x9a, 0x73, 0x00, 0x00, 0xf8, 0x1e, 0xf3, 0x2e } };
static const GUID ENCODER_QUALITY = { 0x1d5be4b5, 0xfa4a, 0x452d, { 0x9c, 0xdd, 0x5d, 0xb3, 0x51, 0x05, 0xe7, 0xeb } };

void io_init(void) {
	static ULONG_PTR token;
	GdiplusStartupInput in = { 1, NULL, FALSE, FALSE };
	GdiplusStartup(&token, &in, NULL);
}

static const wchar_t *ext_of(const wchar_t *p) {
	const wchar_t *dot = wcsrchr(p, L'.');
	return dot ? dot + 1 : L"";
}

bool io_is_native(const wchar_t *path) { return _wcsicmp(ext_of(path), L"pcc") == 0; }

static void base_name(const wchar_t *path, char *out, size_t cap) {
	const wchar_t *s = wcsrchr(path, L'\\');
	const wchar_t *f = wcsrchr(path, L'/');
	if (f > s) s = f;
	s = s ? s + 1 : path;
	WideCharToMultiByte(CP_UTF8, 0, s, -1, out, (int)cap, NULL, NULL);
}

/* ---- native .pcc ---- */

#define PCC_MAGIC "PCCDOC01"

static bool wr(FILE *f, const void *p, size_t n) { return fwrite(p, 1, n, f) == n; }
static bool rd(FILE *f, void *p, size_t n) { return fread(p, 1, n, f) == n; }

static bool save_native(const Document *d, const wchar_t *path) {
	FILE *f = _wfopen(path, L"wb");
	if (!f) return false;
	bool ok = wr(f, PCC_MAGIC, 8);
	int32_t hdr[6] = { d->w, d->h, (int32_t)d->mode, (int32_t)d->depth, d->nlayers, d->active };
	ok = ok && wr(f, hdr, sizeof hdr) && wr(f, &d->dpi, sizeof d->dpi);
	for (int i = 0; ok && i < d->nlayers; i++) {
		const Layer *l = &d->layers[i];
		uint8_t flags[8] = { l->visible, l->locks.transparent, l->locks.pixels, l->locks.position, l->locks.all, l->clipped, l->is_background, (uint8_t)l->kind };
		int32_t blend = (int32_t)l->blend;
		int32_t count = l->pixels.count;
		ok = ok && wr(f, l->name, sizeof l->name) && wr(f, flags, 8) && wr(f, &blend, 4) && wr(f, &l->opacity, 4) && wr(f, &l->fill_opacity, 4) && wr(f, &count, 4);
		size_t tb = surface_tile_bytes(&l->pixels);
		for (int s = 0; ok && s < l->pixels.cap; s++) {
			const TileSlot *e = &l->pixels.slots[s];
			if (!e->t) continue;
			int32_t xy[2] = { e->x, e->y };
			ok = wr(f, xy, 8) && wr(f, e->t->data, tb);
		}
	}
	if (fclose(f) != 0) ok = false;
	return ok;
}

static Document *open_native(const wchar_t *path, char *err, size_t errcap) {
	FILE *f = _wfopen(path, L"rb");
	if (!f) { snprintf(err, errcap, "Could not open the file."); return NULL; }
	char magic[8];
	int32_t hdr[6];
	float dpi;
	if (!rd(f, magic, 8) || memcmp(magic, PCC_MAGIC, 8) != 0 || !rd(f, hdr, sizeof hdr) || !rd(f, &dpi, 4) ||
		hdr[0] <= 0 || hdr[1] <= 0 || hdr[0] > 300000 || hdr[1] > 300000 || hdr[4] < 0 || hdr[4] > 100000) {
		fclose(f);
		snprintf(err, errcap, "Not a PhotoCraft C document.");
		return NULL;
	}
	char name[260];
	base_name(path, name, sizeof name);
	Document *d = doc_new(hdr[0], hdr[1], (ColorMode)hdr[2], (SampleType)hdr[3], NULL, name);
	doc_remove_layer(d, 0);
	d->dpi = dpi;
	bool ok = true;
	for (int i = 0; ok && i < hdr[4]; i++) {
		Layer l;
		layer_init(&l, d, "");
		uint8_t flags[8];
		int32_t blend, count;
		ok = rd(f, l.name, sizeof l.name) && rd(f, flags, 8) && rd(f, &blend, 4) && rd(f, &l.opacity, 4) && rd(f, &l.fill_opacity, 4) && rd(f, &count, 4);
		l.name[sizeof l.name - 1] = 0;
		l.visible = flags[0]; l.locks.transparent = flags[1]; l.locks.pixels = flags[2]; l.locks.position = flags[3];
		l.locks.all = flags[4]; l.clipped = flags[5]; l.is_background = flags[6]; l.kind = (LayerKind)flags[7];
		l.blend = (blend >= 0 && blend < BLEND_COUNT) ? (BlendMode)blend : BLEND_NORMAL;
		size_t tb = surface_tile_bytes(&l.pixels);
		for (int t = 0; ok && t < count; t++) {
			int32_t xy[2];
			ok = rd(f, xy, 8);
			if (ok) ok = rd(f, surface_tile_mut(&l.pixels, xy[0], xy[1]), tb);
		}
		doc_insert_layer(d, d->nlayers, &l);
	}
	fclose(f);
	if (!ok || d->nlayers == 0) {
		doc_free(d);
		snprintf(err, errcap, "The document is damaged or truncated.");
		return NULL;
	}
	d->active = iclamp(hdr[5], 0, d->nlayers - 1);
	wcsncpy(d->path, path, 519);
	return d;
}

/* ---- flat images ---- */

Document *io_open(const wchar_t *path, char *err, size_t errcap) {
	if (io_is_native(path)) return open_native(path, err, errcap);
	void *bmp = NULL;
	if (GdipCreateBitmapFromFile(path, &bmp) != 0 || !bmp) {
		snprintf(err, errcap, "Could not read the image (unsupported format or damaged file).");
		return NULL;
	}
	UINT w = 0, h = 0;
	GdipGetImageWidth(bmp, &w);
	GdipGetImageHeight(bmp, &h);
	GpRect rc = { 0, 0, (INT)w, (INT)h };
	GpBitmapData data;
	if (w == 0 || h == 0 || GdipBitmapLockBits(bmp, &rc, 1, PIXEL_FORMAT_32BPP_ARGB, &data) != 0) {
		GdipDisposeImage(bmp);
		snprintf(err, errcap, "Could not decode the image.");
		return NULL;
	}
	char name[260];
	base_name(path, name, sizeof name);
	Document *d = doc_new((int)w, (int)h, MODE_RGB, SAMPLE_U8, NULL, name);
	Layer *l = &d->layers[0];
	snprintf(l->name, sizeof l->name, "Background");
	bool opaque = true;
	/* write straight into the U8 RGBA tiles */
	for (int ty = 0; ty < ((int)h + TILE_SIZE - 1) / TILE_SIZE; ty++) {
		for (int tx = 0; tx < ((int)w + TILE_SIZE - 1) / TILE_SIZE; tx++) {
			uint8_t *t = surface_tile_mut(&l->pixels, tx, ty);
			Rect r = rect_isect(tile_rect(tx, ty), rect_make(0, 0, w, h));
			for (int y = r.y0; y < r.y1; y++) {
				const uint8_t *s = (const uint8_t *)data.Scan0 + (size_t)y * data.Stride + (size_t)r.x0 * 4;
				uint8_t *o = t + ((size_t)(y & 255) * TILE_SIZE + (r.x0 & 255)) * 4;
				for (int x = r.x0; x < r.x1; x++, s += 4, o += 4) {
					o[0] = s[2]; o[1] = s[1]; o[2] = s[0]; o[3] = s[3];
					if (s[3] != 255) opaque = false;
				}
			}
		}
	}
	GdipBitmapUnlockBits(bmp, &data);
	GdipDisposeImage(bmp);
	if (opaque) {
		l->is_background = true;
		l->locks.position = true;
		l->locks.transparent = true;
	} else {
		snprintf(l->name, sizeof l->name, "Layer 0");
	}
	wcsncpy(d->path, path, 519);
	return d;
}

typedef struct { const Document *d; uint8_t *bgra; } FlatJob;

static void flat_band(void *ctx, int i) {
	FlatJob *j = ctx;
	int w = j->d->w;
	Rect b = rect_make(0, i * TILE_SIZE, w, imin((i + 1) * TILE_SIZE, j->d->h));
	size_t n = (size_t)rect_w(b) * rect_h(b);
	float *buf = xmalloc(n * 4 * sizeof(float));
	compose_region(j->d, b, buf);
	uint8_t *o = j->bgra + (size_t)b.y0 * w * 4;
	for (size_t k = 0; k < n; k++) {
		o[k * 4 + 0] = (uint8_t)(fclamp(buf[k * 4 + 2], 0, 1) * 255 + 0.5f);
		o[k * 4 + 1] = (uint8_t)(fclamp(buf[k * 4 + 1], 0, 1) * 255 + 0.5f);
		o[k * 4 + 2] = (uint8_t)(fclamp(buf[k * 4 + 0], 0, 1) * 255 + 0.5f);
		o[k * 4 + 3] = (uint8_t)(fclamp(buf[k * 4 + 3], 0, 1) * 255 + 0.5f);
	}
	free(buf);
}

bool io_save(const Document *d, const wchar_t *path, int jpeg_quality, char *err, size_t errcap) {
	if (io_is_native(path)) {
		if (!save_native(d, path)) { snprintf(err, errcap, "Could not write the document."); return false; }
		return true;
	}
	const wchar_t *ext = ext_of(path);
	bool jpg = _wcsicmp(ext, L"jpg") == 0 || _wcsicmp(ext, L"jpeg") == 0;
	uint8_t *bgra = xmalloc((size_t)d->w * d->h * 4);
	FlatJob job = { d, bgra };
	par_for((d->h + TILE_SIZE - 1) / TILE_SIZE, flat_band, &job);
	if (jpg) { /* JPEG has no alpha: flatten over white, as Photoshop's export does */
		for (size_t k = 0; k < (size_t)d->w * d->h; k++) {
			uint8_t *p = bgra + k * 4;
			int a = p[3];
			for (int c = 0; c < 3; c++) p[c] = (uint8_t)((p[c] * a + 255 * (255 - a) + 127) / 255);
			p[3] = 255;
		}
	}
	void *bmp = NULL;
	bool ok = GdipCreateBitmapFromScan0(d->w, d->h, d->w * 4, PIXEL_FORMAT_32BPP_ARGB, bgra, &bmp) == 0;
	if (ok) {
		ULONG q = (ULONG)iclamp(jpeg_quality, 1, 100);
		GpEncoderParameters params = { 1, { { ENCODER_QUALITY, 1, 4 /* EncoderParameterValueTypeLong */, &q } } };
		ok = GdipSaveImageToFile(bmp, path, jpg ? &JPG_ENCODER : &PNG_ENCODER, jpg ? &params : NULL) == 0;
		GdipDisposeImage(bmp);
	}
	free(bgra);
	if (!ok) snprintf(err, errcap, "Could not write the image.");
	return ok;
}
