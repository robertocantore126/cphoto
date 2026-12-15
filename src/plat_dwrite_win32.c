/* DirectWrite + Direct2D WIC text layout, rendering, hit-testing, and font enumeration (L6). */
#define PC_MEM_TAG MEM_UI
#define COBJMACROS
#include <d2d1.h>
#include <wincodec.h>
#include "plat_dwrite_win32.h"
#include "plat_dwrite_c.h"
#include "plat_text_outline_win32.h"
#include "trace/trace.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const GUID IID_DWFactory = { 0xb859ee5a, 0xd838, 0x4b5b, { 0xa2, 0xe8, 0x1a, 0xdc, 0x7d, 0x93, 0xdb, 0x48 } };
static const GUID IID_DWTextLayout1 = { 0x9064d822, 0x80a7, 0x465c, { 0xa9, 0x86, 0xdf, 0x65, 0xf7, 0x8b, 0x8f, 0xeb } };
static const GUID IID_D2D1Factory = { 0x06152247, 0x6f50, 0x465a, { 0x92, 0x45, 0x11, 0x8b, 0xfd, 0x3b, 0x60, 0x07 } };

static IDWFactory *g_dw;
static ID2DFactory *g_d2d;
static IWICImagingFactory *g_wic;
static const char **g_font_names;
static int g_font_count;

static bool ensure_factories(void) {
	if (g_dw && g_d2d && g_wic) return true;
	CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
	if (!g_dw) {
		IUnknown *u = NULL;
		if (FAILED(DWriteCreateFactory(DW_FACTORY_SHARED, &IID_DWFactory, &u))) return false;
		g_dw = (IDWFactory *)u;
	}
	if (!g_d2d) {
		if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &IID_D2D1Factory, NULL, (void **)&g_d2d)))
			return false;
	}
	if (!g_wic) {
		if (FAILED(CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER,
			&IID_IWICImagingFactory, (void **)&g_wic))) return false;
	}
	return true;
}

static int cmp_str_ptr(const void *a, const void *b) {
	return _stricmp(*(const char *const *)a, *(const char *const *)b);
}

bool plat_text_fonts(const char ***out_names, int *out_count) {
	if (g_font_names) { *out_names = g_font_names; *out_count = g_font_count; return true; }
	if (!ensure_factories()) return false;
	IDWFontCollection *fc = NULL;
	if (FAILED(g_dw->lpVtbl->GetSystemFontCollection(g_dw, &fc, FALSE)) || !fc) return false;
	UINT32 n = fc->lpVtbl->GetFontFamilyCount(fc);
	const char **names = xcalloc(n ? n : 1, sizeof(char *));
	int count = 0;
	for (UINT32 i = 0; i < n; i++) {
		IDWFontFamily *ff = NULL;
		if (FAILED(fc->lpVtbl->GetFontFamily(fc, i, &ff)) || !ff) continue;
		IDWLocalizedStrings *ls = NULL;
		if (SUCCEEDED(ff->lpVtbl->GetFamilyNames(ff, &ls)) && ls) {
			UINT32 idx = 0; BOOL exists = FALSE;
			if (FAILED(ls->lpVtbl->FindLocaleName(ls, L"en-us", &idx, &exists)) || !exists) idx = 0;
			UINT32 len = 0;
			if (SUCCEEDED(ls->lpVtbl->GetStringLength(ls, idx, &len)) && len > 0 && len < 128) {
				WCHAR wbuf[128];
				if (SUCCEEDED(ls->lpVtbl->GetString(ls, idx, wbuf, 128))) {
					int ulen = WideCharToMultiByte(CP_UTF8, 0, wbuf, -1, NULL, 0, NULL, NULL);
					if (ulen > 1) {
						char *s = xmalloc((size_t)ulen);
						WideCharToMultiByte(CP_UTF8, 0, wbuf, -1, s, ulen, NULL, NULL);
						names[count++] = s;
					}
				}
			}
			ls->lpVtbl->Release(ls);
		}
		ff->lpVtbl->Release(ff);
	}
	fc->lpVtbl->Release(fc);
	if (count > 1) qsort(names, (size_t)count, sizeof(char *), cmp_str_ptr);
	g_font_names = names;
	g_font_count = count;
	*out_names = g_font_names;
	*out_count = g_font_count;
	return true;
}

typedef struct {
	wchar_t *wstr;
	UINT32 wlen;
	UINT32 *u8_to_u16;
	size_t *u16_to_u8;
	size_t u8_len;
	UINT32 prefix_wlen;
} Utf16Map;

static void utf16_map_free(Utf16Map *m) {
	xfree(m->wstr); xfree(m->u8_to_u16); xfree(m->u16_to_u8);
	memset(m, 0, sizeof *m);
}

static void build_utf16_map(const char *u8, size_t u8_len, const wchar_t *prefix, Utf16Map *m) {
	memset(m, 0, sizeof *m);
	m->u8_len = u8_len;
	UINT32 plen = prefix ? (UINT32)wcslen(prefix) : 0;
	m->prefix_wlen = plen;
	m->u8_to_u16 = xmalloc((u8_len + 1) * sizeof(UINT32));
	size_t max_w = plen + u8_len * 2 + 2;
	m->wstr = xmalloc(max_w * sizeof(wchar_t));
	m->u16_to_u8 = xmalloc(max_w * sizeof(size_t));
	for (UINT32 i = 0; i < plen; i++) { m->wstr[i] = prefix[i]; m->u16_to_u8[i] = 0; }
	UINT32 wi = plen;
	size_t bi = 0;
	while (bi < u8_len) {
		m->u8_to_u16[bi] = wi;
		unsigned char c = (unsigned char)u8[bi];
		uint32_t cp = 0xFFFD;
		size_t step = 1;
		if (c < 0x80) { cp = c; step = 1; }
		else if ((c & 0xE0) == 0xC0 && bi + 1 < u8_len) { cp = ((c & 0x1F) << 6) | (u8[bi + 1] & 0x3F); step = 2; }
		else if ((c & 0xF0) == 0xE0 && bi + 2 < u8_len) { cp = ((c & 0x0F) << 12) | ((u8[bi + 1] & 0x3F) << 6) | (u8[bi + 2] & 0x3F); step = 3; }
		else if ((c & 0xF8) == 0xF0 && bi + 3 < u8_len) { cp = ((c & 0x07) << 18) | ((u8[bi + 1] & 0x3F) << 12) | ((u8[bi + 2] & 0x3F) << 6) | (u8[bi + 3] & 0x3F); step = 4; }
		if (cp <= 0xFFFF) {
			m->u16_to_u8[wi] = bi;
			m->wstr[wi++] = (wchar_t)cp;
		} else {
			cp -= 0x10000;
			m->u16_to_u8[wi] = bi;
			m->wstr[wi++] = (wchar_t)(0xD800 | (cp >> 10));
			m->u16_to_u8[wi] = bi;
			m->wstr[wi++] = (wchar_t)(0xDC00 | (cp & 0x3FF));
		}
		for (size_t k = 1; k < step && bi + k < u8_len; k++) m->u8_to_u16[bi + k] = wi;
		bi += step;
	}
	m->u8_to_u16[u8_len] = wi;
	m->u16_to_u8[wi] = u8_len;
	m->wstr[wi] = 0;
	m->wlen = wi;
}

static float pt_to_px(float pt, float dpi) {
	return pt * (dpi > 0.0f ? dpi : 72.0f) / 72.0f;
}

typedef struct {
	IDWTextLayout *layout;
	Utf16Map map;
	float x, y, w, h;
	uint32_t start, end;
} ParaLayout;

static void apply_runs_to_layout(IDWTextLayout *lay, const TextData *td, uint32_t pstart, uint32_t pend,
	const Utf16Map *map, float dpi, ID2DRenderTarget *rt, IUnknown ***out_brushes, int *out_nb) {
	IDWTextLayout1 *lay1 = NULL;
	lay->lpVtbl->QueryInterface(lay, &IID_DWTextLayout1, (void **)&lay1);
	for (int i = 0; i < td->nruns; i++) {
		const TextRun *r = &td->runs[i];
		if (r->end <= pstart || r->start >= pend) continue;
		uint32_t rs = r->start > pstart ? r->start - pstart : 0;
		uint32_t re = r->end < pend ? r->end - pstart : pend - pstart;
		UINT32 u16_s = map->u8_to_u16[rs], u16_e = map->u8_to_u16[re];
		if (u16_e <= u16_s) continue;
		DW_TEXT_RANGE rng = { u16_s, u16_e - u16_s };
		WCHAR wfont[64] = L"Segoe UI";
		if (r->font_family[0]) MultiByteToWideChar(CP_UTF8, 0, r->font_family, -1, wfont, 64);
		lay->lpVtbl->SetFontFamilyName(lay, wfont, rng);
		lay->lpVtbl->SetFontSize(lay, pt_to_px(r->font_size > 0.0f ? r->font_size : td->font_size, dpi), rng);
		lay->lpVtbl->SetFontWeight(lay, r->bold ? DW_WEIGHT_BOLD : DW_WEIGHT_NORMAL, rng);
		lay->lpVtbl->SetFontStyle(lay, r->italic ? DW_STYLE_ITALIC : DW_STYLE_NORMAL, rng);
		lay->lpVtbl->SetUnderline(lay, r->underline ? TRUE : FALSE, rng);
		lay->lpVtbl->SetStrikethrough(lay, r->strikethrough ? TRUE : FALSE, rng);
		if (lay1 && fabsf(r->tracking) > 1e-4f) {
			float tr_px = (r->tracking / 1000.0f) * pt_to_px(r->font_size > 0.0f ? r->font_size : td->font_size, dpi);
			lay1->lpVtbl->SetCharacterSpacing(lay1, 0.0f, tr_px, 0.0f, rng);
		}
		if (rt && out_brushes && out_nb) {
			IUnknown *br = NULL;
			D2D1_COLOR_F col = { r->color[0], r->color[1], r->color[2], r->color[3] };
			if (SUCCEEDED(rt->lpVtbl->CreateSolidColorBrush(rt, &col, NULL, &br)) && br) {
				lay->lpVtbl->SetDrawingEffect(lay, br, rng);
				*out_brushes = xrealloc(*out_brushes, (size_t)(*out_nb + 1) * sizeof(IUnknown *));
				(*out_brushes)[(*out_nb)++] = br;
			}
		}
	}
	if (lay1) lay1->lpVtbl->Release((IDWTextLayout *)lay1);
}

static void free_para_layouts(ParaLayout *pl, int npl, IUnknown **brushes, int nb);

static bool build_para_layouts(const TextData *td, float dpi, ID2DRenderTarget *rt,
	ParaLayout **out_pl, int *out_npl, IUnknown ***out_brushes, int *out_nb,
	float *out_min_x, float *out_min_y, float *out_max_x, float *out_max_y) {
	if (!ensure_factories() || !td) return false;
	PC_ZONE_BEGIN("text.layout", CAT_CPU);
	int np = td->nparas > 0 ? td->nparas : 1;
	ParaLayout *pl = xcalloc((size_t)np, sizeof(ParaLayout));
	float cur_y = 0.0f;
	float min_x = 1e9f, min_y = 1e9f, max_x = -1e9f, max_y = -1e9f;
	WCHAR def_font[64] = L"Segoe UI";
	if (td->font_family[0]) MultiByteToWideChar(CP_UTF8, 0, td->font_family, -1, def_font, 64);
	float def_px = pt_to_px(td->font_size > 0.0f ? td->font_size : 48.0f, dpi);

	for (int i = 0; i < np; i++) {
		TextPara p = td->nparas > 0 ? td->paras[i] : (TextPara){ 0, (uint32_t)td->text_len, td->align, 0, 0, td->leading, 0 };
		cur_y += pt_to_px(p.space_before, dpi);
		float indent = p.bullet_level > 0 ? (float)p.bullet_level * pt_to_px(18.0f, dpi) : 0.0f;
		const wchar_t *prefix = p.bullet_level > 0 ? L"\x2022 " : NULL;
		const char *ptext = (td->text && p.end >= p.start) ? td->text + p.start : "";
		size_t plen = (td->text && p.end >= p.start) ? (size_t)(p.end - p.start) : 0;
		build_utf16_map(ptext, plen, prefix, &pl[i].map);
		pl[i].start = p.start; pl[i].end = p.end;

		IDWTextFormat *fmt = NULL;
		HRESULT hr = g_dw->lpVtbl->CreateTextFormat(g_dw, def_font, NULL,
			td->bold ? DW_WEIGHT_BOLD : DW_WEIGHT_NORMAL, td->italic ? DW_STYLE_ITALIC : DW_STYLE_NORMAL,
			DW_STRETCH_NORMAL, def_px, L"en-us", &fmt);
		if (FAILED(hr) || !fmt) { free_para_layouts(pl, np, NULL, 0); PC_ZONE_END(); return false; }
		DW_TEXT_ALIGN da = p.align == 1 ? DW_ALIGN_CENTER : p.align == 2 ? DW_ALIGN_TRAILING : DW_ALIGN_LEADING;
		fmt->lpVtbl->SetTextAlignment(fmt, da);
		fmt->lpVtbl->SetWordWrapping(fmt, td->wrap_width > 0.0f ? DW_WRAP_WRAP : DW_WRAP_NO_WRAP);
		if (td->vertical) {
			fmt->lpVtbl->SetReadingDirection(fmt, DW_READ_TTB);
			fmt->lpVtbl->SetFlowDirection(fmt, DW_FLOW_RTL);
		}
		float lead = p.leading > 0.0f ? p.leading : (td->leading > 0.0f ? td->leading : 1.2f);
		if (fabsf(lead - 1.0f) > 1e-3f) fmt->lpVtbl->SetLineSpacing(fmt, DW_LINE_PROPORTIONAL, lead, 0.8f);

		float max_w = td->wrap_width > 0.0f ? fmaxf(16.0f, td->wrap_width - indent) : 100000.0f;
		hr = g_dw->lpVtbl->CreateTextLayout(g_dw, pl[i].map.wstr, pl[i].map.wlen, fmt, max_w, 100000.0f, &pl[i].layout);
		fmt->lpVtbl->Release(fmt);
		if (FAILED(hr) || !pl[i].layout) { free_para_layouts(pl, np, NULL, 0); PC_ZONE_END(); return false; }

		apply_runs_to_layout(pl[i].layout, td, p.start, p.end, &pl[i].map, dpi, rt, out_brushes, out_nb);
		DW_TEXT_METRICS tm;
		DW_OVERHANG_METRICS ov = { 0 };
		pl[i].layout->lpVtbl->GetMetrics(pl[i].layout, &tm);
		pl[i].layout->lpVtbl->GetOverhangMetrics(pl[i].layout, &ov);
		pl[i].x = indent;
		/* vertical columns flow right to left from the far edge of the layout box (100000 px
		 * wide without a wrap): bring the first column back to the text's origin */
		if (td->vertical) pl[i].x -= tm.left;
		else if (td->wrap_width <= 0.0f) {
			if (p.align == 1) pl[i].x -= tm.width * 0.5f;
			else if (p.align == 2) pl[i].x -= tm.width;
		}
		pl[i].y = cur_y;
		pl[i].w = fmaxf(tm.width, tm.widthIncludingTrailingWhitespace);
		pl[i].h = tm.height;

		float x0 = pl[i].x + tm.left - fmaxf(0.0f, ov.left) - 4.0f;
		float y0 = pl[i].y + tm.top - fmaxf(0.0f, ov.top) - 4.0f;
		float x1 = pl[i].x + tm.left + pl[i].w + fmaxf(0.0f, ov.right) + 4.0f;
		float y1 = pl[i].y + tm.top + tm.height + fmaxf(0.0f, ov.bottom) + 4.0f;
		if (x0 < min_x) min_x = x0;
		if (y0 < min_y) min_y = y0;
		if (x1 > max_x) max_x = x1;
		if (y1 > max_y) max_y = y1;
		cur_y += tm.height + pt_to_px(p.space_after, dpi);
	}
	*out_pl = pl; *out_npl = np;
	if (out_min_x) *out_min_x = min_x;
	if (out_min_y) *out_min_y = min_y;
	if (out_max_x) *out_max_x = max_x;
	if (out_max_y) *out_max_y = max_y;
	PC_ZONE_END();
	return true;
}

static void free_para_layouts(ParaLayout *pl, int npl, IUnknown **brushes, int nb) {
	for (int i = 0; i < npl; i++) {
		if (pl[i].layout) pl[i].layout->lpVtbl->Release(pl[i].layout);
		utf16_map_free(&pl[i].map);
	}
	xfree(pl);
	for (int i = 0; i < nb; i++) if (brushes[i]) brushes[i]->lpVtbl->Release(brushes[i]);
	xfree(brushes);
}

static void transform_local_bounds(const TextData *td, float x0, float y0, float x1, float y1,
	int *out_ix0, int *out_iy0, int *out_w, int *out_h) {
	double xs[4] = { x0, x1, x1, x0 }, ys[4] = { y0, y0, y1, y1 };
	double dmin_x = 1e12, dmin_y = 1e12, dmax_x = -1e12, dmax_y = -1e12;
	double a = td->mat[0], b = td->mat[1], c = td->mat[2], d = td->mat[3];
	for (int i = 0; i < 4; i++) {
		double dx = td->x + a * xs[i] + c * ys[i];
		double dy = td->y + b * xs[i] + d * ys[i];
		if (dx < dmin_x) dmin_x = dx;
		if (dy < dmin_y) dmin_y = dy;
		if (dx > dmax_x) dmax_x = dx;
		if (dy > dmax_y) dmax_y = dy;
	}
	int ix0 = (int)floor(dmin_x) - 2, iy0 = (int)floor(dmin_y) - 2;
	int ix1 = (int)ceil(dmax_x) + 2, iy1 = (int)ceil(dmax_y) + 2;
	*out_ix0 = ix0; *out_iy0 = iy0;
	*out_w = imax(1, ix1 - ix0); *out_h = imax(1, iy1 - iy0);
}

bool plat_text_rasterize(const TextData *td, float doc_dpi, uint8_t **out_rgba, int *out_w, int *out_h, int *out_x, int *out_y) {
	if (!td || !td->text || !td->text[0] || !ensure_factories()) return false;
	PC_ZONE_BEGIN("text.rasterize", CAT_CPU);
	{ TraceCaller tc = trace_caller_get(); PC_ZONE_NOTE("caller=%s id=%lld", tc.caller ? tc.caller : "unknown", (long long)tc.id); }
	ParaLayout *pl = NULL; int npl = 0;
	float lx0, ly0, lx1, ly1;
	if (!build_para_layouts(td, doc_dpi, NULL, &pl, &npl, NULL, NULL, &lx0, &ly0, &lx1, &ly1)) {
		free_para_layouts(pl, npl, NULL, 0);
		PC_ZONE_END();
		return false;
	}
	int ox = 0, oy = 0, w = 1, h = 1;
	transform_local_bounds(td, lx0, ly0, lx1, ly1, &ox, &oy, &w, &h);
	if (w > 16384) w = 16384;
	if (h > 16384) h = 16384;

	IWICBitmap *wbmp = NULL;
	ID2DRenderTarget *rt = NULL;
	if (FAILED(IWICImagingFactory_CreateBitmap(g_wic, (UINT)w, (UINT)h, &GUID_WICPixelFormat32bppPBGRA,
		WICBitmapCacheOnDemand, &wbmp)) || !wbmp) {
		free_para_layouts(pl, npl, NULL, 0); PC_ZONE_END(); return false;
	}
	D2D1_RENDER_TARGET_PROPERTIES props = {
		D2D1_RENDER_TARGET_TYPE_SOFTWARE,
		{ DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED },
		96.0f, 96.0f, D2D1_RENDER_TARGET_USAGE_NONE, D2D1_FEATURE_LEVEL_DEFAULT
	};
	if (FAILED(g_d2d->lpVtbl->CreateWicBitmapRenderTarget(g_d2d, wbmp, &props, &rt)) || !rt) {
		IWICBitmap_Release(wbmp); free_para_layouts(pl, npl, NULL, 0); PC_ZONE_END(); return false;
	}

	/* Re-apply drawing effects with brushes created on this render target */
	IUnknown **brushes = NULL; int nb = 0;
	for (int i = 0; i < npl; i++)
		apply_runs_to_layout(pl[i].layout, td, pl[i].start, pl[i].end, &pl[i].map, doc_dpi, rt, &brushes, &nb);
	IUnknown *def_br = NULL;
	D2D1_COLOR_F def_col = { td->color[0], td->color[1], td->color[2], td->color[3] };
	rt->lpVtbl->CreateSolidColorBrush(rt, &def_col, NULL, &def_br);

	rt->lpVtbl->BeginDraw(rt);
	D2D1_COLOR_F clear_col = { 0, 0, 0, 0 };
	rt->lpVtbl->Clear(rt, &clear_col);
	rt->lpVtbl->SetTextAntialiasMode(rt, D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
	D2D1_MATRIX_3X2_F mat = {
		(FLOAT)td->mat[0], (FLOAT)td->mat[1],
		(FLOAT)td->mat[2], (FLOAT)td->mat[3],
		(FLOAT)(td->x - ox), (FLOAT)(td->y - oy)
	};
	rt->lpVtbl->SetTransform(rt, &mat);
	for (int i = 0; i < npl; i++) {
		D2D1_POINT_2F pt = { pl[i].x, pl[i].y };
		rt->lpVtbl->DrawTextLayout(rt, pt, pl[i].layout, def_br, D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
	}
	HRESULT hr = rt->lpVtbl->EndDraw(rt, NULL, NULL);

	uint8_t *rgba = NULL;
	if (SUCCEEDED(hr)) {
		WICRect rc = { 0, 0, w, h };
		IWICBitmapLock *lk = NULL;
		if (SUCCEEDED(IWICBitmap_Lock(wbmp, &rc, WICBitmapLockRead, &lk)) && lk) {
			UINT bsz = 0, stride = 0;
			BYTE *ptr = NULL;
			IWICBitmapLock_GetStride(lk, &stride);
			IWICBitmapLock_GetDataPointer(lk, &bsz, &ptr);
			rgba = xcalloc((size_t)w * h, 4); /* text covers little of its box: skip empty pixels */
			for (int y = 0; y < h; y++) {
				const uint8_t *src = ptr + (size_t)y * stride;
				uint8_t *dst = rgba + (size_t)y * w * 4;
				const uint32_t *s32 = (const uint32_t *)src;
				for (int x = 0; x < w; x++) {
					if (!s32[x]) continue;
					uint8_t a = src[x * 4 + 3];
					if (a == 0) continue;
					else if (a == 255) {
						dst[x * 4 + 0] = src[x * 4 + 2]; dst[x * 4 + 1] = src[x * 4 + 1];
						dst[x * 4 + 2] = src[x * 4 + 0]; dst[x * 4 + 3] = 255;
					} else {
						dst[x * 4 + 0] = (uint8_t)imin(255, (src[x * 4 + 2] * 255 + a / 2) / a);
						dst[x * 4 + 1] = (uint8_t)imin(255, (src[x * 4 + 1] * 255 + a / 2) / a);
						dst[x * 4 + 2] = (uint8_t)imin(255, (src[x * 4 + 0] * 255 + a / 2) / a);
						dst[x * 4 + 3] = a;
					}
				}
			}
			IWICBitmapLock_Release(lk);
		}
	}
	if (def_br) def_br->lpVtbl->Release(def_br);
	free_para_layouts(pl, npl, brushes, nb);
	rt->lpVtbl->Release(rt);
	IWICBitmap_Release(wbmp);
	PC_ZONE_END();
	if (!rgba) return false;
	*out_rgba = rgba; *out_w = w; *out_h = h; *out_x = ox; *out_y = oy;
	return true;
}

/* Type > Create Work Path / Convert to Shape: the layouts plat_text_rasterize draws, drawn
 * through the outline renderer (plat_text_glyphs_win32.c) instead of Direct2D. Warp Text bends
 * the outlines over the same box the rasterised pixels are bent over. */
bool plat_text_glyph_path(const TextData *td, float doc_dpi, PathData *out) {
	if (!td || !out || !td->text || !td->text[0] || !ensure_factories()) return false;
	ParaLayout *pl = NULL; int npl = 0;
	float lx0, ly0, lx1, ly1;
	if (!build_para_layouts(td, doc_dpi, NULL, &pl, &npl, NULL, NULL, &lx0, &ly0, &lx1, &ly1)) {
		free_para_layouts(pl, npl, NULL, 0);
		return false;
	}
	TextOutlineCtx k;
	memset(&k, 0, sizeof k);
	k.pd = out;
	for (int i = 0; i < 4; i++) k.m[i] = td->mat[i];
	k.ox = td->x; k.oy = td->y;
	if (td->warp_style > 0) {
		int ox = 0, oy = 0, w = 1, h = 1;
		transform_local_bounds(td, lx0, ly0, lx1, ly1, &ox, &oy, &w, &h);
		if (w > 16384) w = 16384;
		if (h > 16384) h = 16384;
		k.warped = style_warp_init(&k.warp, (WarpKind)td->warp_style, td->warp_bend, td->warp_h, td->warp_v, false,
			ox, oy, (double)ox + w, (double)oy + h);
		k.seg = fmax(0.5, fmin((double)w, (double)h) / 32.0); /* PhotoCraft StyleWarp::max_segment */
	}
	out->fill_rule = PATH_FILL_NONZERO;
	for (int i = 0; i < npl && !k.full; i++)
		pl[i].layout->lpVtbl->Draw(pl[i].layout, &k, text_outline_renderer(), pl[i].x, pl[i].y);
	free_para_layouts(pl, npl, NULL, 0);
	snprintf(out->name, sizeof out->name, "Text Outline");
	return out->nsub > 0;
}

bool plat_text_cursor_rect(const TextData *td, float doc_dpi, size_t byte_pos, float *out_x, float *out_y, float *out_h) {
	ParaLayout *pl = NULL; int npl = 0;
	if (!build_para_layouts(td, doc_dpi, NULL, &pl, &npl, NULL, NULL, NULL, NULL, NULL, NULL)) {
		free_para_layouts(pl, npl, NULL, 0); return false;
	}
	int pi = npl - 1;
	for (int i = 0; i < npl; i++) if (byte_pos >= pl[i].start && byte_pos <= pl[i].end) { pi = i; break; }
	size_t rel = byte_pos <= pl[pi].start ? 0 : (byte_pos >= pl[pi].end ? pl[pi].end - pl[pi].start : byte_pos - pl[pi].start);
	UINT32 u16 = pl[pi].map.u8_to_u16[rel];
	FLOAT cx = 0, cy = 0;
	DW_HIT_TEST_METRICS hm = { 0 };
	pl[pi].layout->lpVtbl->HitTestTextPosition(pl[pi].layout, u16, FALSE, &cx, &cy, &hm);
	*out_x = pl[pi].x + cx;
	*out_y = pl[pi].y + hm.top;
	*out_h = hm.height > 4.0f ? hm.height : pt_to_px(td->font_size, doc_dpi);
	free_para_layouts(pl, npl, NULL, 0);
	return true;
}

bool plat_text_hit_test(const TextData *td, float doc_dpi, float local_x, float local_y, size_t *out_byte_pos) {
	ParaLayout *pl = NULL; int npl = 0;
	if (!build_para_layouts(td, doc_dpi, NULL, &pl, &npl, NULL, NULL, NULL, NULL, NULL, NULL)) {
		free_para_layouts(pl, npl, NULL, 0); return false;
	}
	int pi = npl - 1;
	for (int i = 0; i < npl; i++) {
		if (local_y <= pl[i].y + pl[i].h || i == npl - 1) { pi = i; break; }
	}
	BOOL trailing = FALSE, inside = FALSE;
	DW_HIT_TEST_METRICS hm = { 0 };
	pl[pi].layout->lpVtbl->HitTestPoint(pl[pi].layout, local_x - pl[pi].x, local_y - pl[pi].y, &trailing, &inside, &hm);
	UINT32 pos16 = hm.textPosition + (trailing ? hm.length : 0);
	if (pos16 < pl[pi].map.prefix_wlen) pos16 = pl[pi].map.prefix_wlen;
	if (pos16 > pl[pi].map.wlen) pos16 = pl[pi].map.wlen;
	*out_byte_pos = pl[pi].start + pl[pi].map.u16_to_u8[pos16];
	free_para_layouts(pl, npl, NULL, 0);
	return true;
}

bool plat_text_sel_rects(const TextData *td, float doc_dpi, size_t start, size_t end, PlatTextRect *out_rects, int max_rects, int *out_count) {
	*out_count = 0;
	if (start >= end || max_rects <= 0) return true;
	ParaLayout *pl = NULL; int npl = 0;
	if (!build_para_layouts(td, doc_dpi, NULL, &pl, &npl, NULL, NULL, NULL, NULL, NULL, NULL)) {
		free_para_layouts(pl, npl, NULL, 0); return false;
	}
	for (int i = 0; i < npl && *out_count < max_rects; i++) {
		if (pl[i].end < start || pl[i].start > end) continue;
		size_t s = start > pl[i].start ? start - pl[i].start : 0;
		size_t e = end < pl[i].end ? end - pl[i].start : pl[i].end - pl[i].start;
		UINT32 u16_s = pl[i].map.u8_to_u16[s], u16_e = pl[i].map.u8_to_u16[e];
		if (u16_e <= u16_s) continue;
		DW_HIT_TEST_METRICS hms[32];
		UINT32 actual = 0;
		pl[i].layout->lpVtbl->HitTestTextRange(pl[i].layout, u16_s, u16_e - u16_s, pl[i].x, pl[i].y, hms, 32, &actual);
		for (UINT32 k = 0; k < actual && k < 32 && *out_count < max_rects; k++) {
			out_rects[(*out_count)++] = (PlatTextRect){ hms[k].left, hms[k].top, hms[k].width, hms[k].height };
		}
	}
	free_para_layouts(pl, npl, NULL, 0);
	return true;
}

bool plat_text_move_line(const TextData *td, float doc_dpi, size_t byte_pos, int dir, float *io_x, size_t *out_byte_pos) {
	ParaLayout *pl = NULL; int npl = 0;
	if (!build_para_layouts(td, doc_dpi, NULL, &pl, &npl, NULL, NULL, NULL, NULL, NULL, NULL)) {
		free_para_layouts(pl, npl, NULL, 0); return false;
	}
	int pi = npl - 1;
	for (int i = 0; i < npl; i++) if (byte_pos >= pl[i].start && byte_pos <= pl[i].end) { pi = i; break; }
	size_t rel = byte_pos <= pl[pi].start ? 0 : (byte_pos >= pl[pi].end ? pl[pi].end - pl[pi].start : byte_pos - pl[pi].start);
	UINT32 u16 = pl[pi].map.u8_to_u16[rel];
	FLOAT cx = 0, cy = 0;
	DW_HIT_TEST_METRICS hm = { 0 };
	pl[pi].layout->lpVtbl->HitTestTextPosition(pl[pi].layout, u16, FALSE, &cx, &cy, &hm);
	float target_x = (*io_x >= 0.0f) ? *io_x : (pl[pi].x + cx);
	*io_x = target_x;
	float target_y = pl[pi].y + hm.top + (dir < 0 ? -hm.height * 0.5f : hm.height * 1.5f);
	if (target_y < pl[pi].y && pi > 0) pi--;
	else if (target_y > pl[pi].y + pl[pi].h && pi + 1 < npl) pi++;
	BOOL trailing = FALSE, inside = FALSE;
	pl[pi].layout->lpVtbl->HitTestPoint(pl[pi].layout, target_x - pl[pi].x, target_y - pl[pi].y, &trailing, &inside, &hm);
	UINT32 pos16 = hm.textPosition + (trailing ? hm.length : 0);
	if (pos16 < pl[pi].map.prefix_wlen) pos16 = pl[pi].map.prefix_wlen;
	if (pos16 > pl[pi].map.wlen) pos16 = pl[pi].map.wlen;
	*out_byte_pos = pl[pi].start + pl[pi].map.u16_to_u8[pos16];
	free_para_layouts(pl, npl, NULL, 0);
	return true;
}
