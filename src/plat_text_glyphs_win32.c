/* Glyph outlines for Type > Create Work Path and Type > Convert to Shape (L6, GDI).
 *
 * GetGlyphOutlineW with GGO_NATIVE returns the font's own TrueType contours: a TTPOLYGONHEADER per
 * contour followed by TTPOLYCURVE line, quadratic or cubic runs. They are turned into the path
 * anchors ops_vector.c already rasterises, so the result is real geometry, not a trace of pixels. */
#define PC_MEM_TAG MEM_UI
#include "plat_dwrite_win32.h"
#include <windows.h>
#include <math.h>
#include <string.h>

typedef struct {
	PathData *pd;
	float pen_x, pen_y;   /* the glyph origin inside the text's own space */
	double m[4];          /* TextData.mat */
	double ox, oy;        /* TextData.x, TextData.y */
	float ascent;
	bool full;
} OutlineSink;

/* A point in the text's space, then through the layer's matrix into document space. */
static void place(const OutlineSink *k, float x, float y, float *dx, float *dy) {
	/* GDI y grows down like ours, so only the baseline offset is added */
	float lx = k->pen_x + x, ly = k->ascent + y;
	*dx = (float)(k->ox + k->m[0] * lx + k->m[2] * ly);
	*dy = (float)(k->oy + k->m[1] * lx + k->m[3] * ly);
}

static bool sink_start(OutlineSink *k) {
	if (k->pd->nsub >= PATH_MAX_SUBPATHS) { k->full = true; return false; }
	PathSubpath *sp = &k->pd->subs[k->pd->nsub++];
	sp->n = 0;
	sp->closed = true;
	return true;
}

static void sink_anchor(OutlineSink *k, float x, float y, bool has_in, float ix, float iy, bool has_out, float ox2, float oy2) {
	PathSubpath *sp = &k->pd->subs[k->pd->nsub - 1];
	if (sp->n >= PATH_MAX_ANCHORS) { k->full = true; return; }
	float px, py, ixx, iyy, oxx, oyy;
	place(k, x, y, &px, &py);
	place(k, ix, iy, &ixx, &iyy);
	place(k, ox2, oy2, &oxx, &oyy);
	PathAnchor *an = &sp->pts[sp->n++];
	an->ax = px; an->ay = py;
	an->ix = ixx; an->iy = iyy; an->has_in = has_in;
	an->ox = oxx; an->oy = oyy; an->has_out = has_out;
	an->smooth = has_in && has_out;
}

/* Sets the previous anchor's outgoing handle and adds the segment's end anchor. */
static void sink_cubic(OutlineSink *k, float c1x, float c1y, float c2x, float c2y, float ex, float ey) {
	PathSubpath *sp = &k->pd->subs[k->pd->nsub - 1];
	if (sp->n > 0) {
		float ox, oy;
		place(k, c1x, c1y, &ox, &oy);
		sp->pts[sp->n - 1].ox = ox; sp->pts[sp->n - 1].oy = oy;
		sp->pts[sp->n - 1].has_out = true;
	}
	sink_anchor(k, ex, ey, true, c2x, c2y, false, ex, ey);
}

/* One TTPOLYGONHEADER's curves. Points are 16.16 (FIXED) device units from the glyph origin. */
static void parse_contour(OutlineSink *k, const TTPOLYGONHEADER *ph) {
	const BYTE *p = (const BYTE *)ph;
	const BYTE *end = p + ph->cb;
	float sx = ph->pfxStart.x.value + ph->pfxStart.x.fract / 65536.0f;
	float sy = ph->pfxStart.y.value + ph->pfxStart.y.fract / 65536.0f;
	if (!sink_start(k)) return;
	sink_anchor(k, sx, sy, false, sx, sy, false, sx, sy);
	float cx = sx, cy = sy;   /* the current on-curve point */
	p += sizeof(TTPOLYGONHEADER);
	while (p + sizeof(TTPOLYCURVE) <= end) {
		const TTPOLYCURVE *cv = (const TTPOLYCURVE *)p;
		int count = (int)cv->cpfx;
		const POINTFX *pt = cv->apfx;
		if (cv->wType == TT_PRIM_LINE) {
			for (int i = 0; i < count; i++) {
				float x = pt[i].x.value + pt[i].x.fract / 65536.0f;
				float y = pt[i].y.value + pt[i].y.fract / 65536.0f;
				sink_anchor(k, x, y, false, x, y, false, x, y);
				cx = x; cy = y;
			}
		} else if (cv->wType == TT_PRIM_QSPLINE) {
			for (int i = 0; i + 1 < count; i++) {
				float qx = pt[i].x.value + pt[i].x.fract / 65536.0f;
				float qy = pt[i].y.value + pt[i].y.fract / 65536.0f;
				/* the next control point's midpoint is where the curve lands, but the last
				 * point of the run is itself on-curve */
				float ex, ey;
				if (i + 1 == count - 1) {
					ex = pt[i + 1].x.value + pt[i + 1].x.fract / 65536.0f;
					ey = pt[i + 1].y.value + pt[i + 1].y.fract / 65536.0f;
				} else {
					float nx = pt[i + 1].x.value + pt[i + 1].x.fract / 65536.0f;
					float ny = pt[i + 1].y.value + pt[i + 1].y.fract / 65536.0f;
					ex = (qx + nx) * 0.5f; ey = (qy + ny) * 0.5f;
				}
				float c1x = cx + 2.0f / 3.0f * (qx - cx), c1y = cy + 2.0f / 3.0f * (qy - cy);
				float c2x = ex + 2.0f / 3.0f * (qx - ex), c2y = ey + 2.0f / 3.0f * (qy - ey);
				sink_cubic(k, c1x, c1y, c2x, c2y, ex, ey);
				cx = ex; cy = ey;
			}
		} else if (cv->wType == TT_PRIM_CSPLINE) {
			for (int i = 0; i + 2 < count; i += 3) {
				float c2x = pt[i].x.value + pt[i].x.fract / 65536.0f;
				float c2y = pt[i].y.value + pt[i].y.fract / 65536.0f;
				float c3x = pt[i + 1].x.value + pt[i + 1].x.fract / 65536.0f;
				float c3y = pt[i + 1].y.value + pt[i + 1].y.fract / 65536.0f;
				float ex = pt[i + 2].x.value + pt[i + 2].x.fract / 65536.0f;
				float ey = pt[i + 2].y.value + pt[i + 2].y.fract / 65536.0f;
				sink_cubic(k, c2x, c2y, c3x, c3y, ex, ey);
				cx = ex; cy = ey;
			}
		}
		p += sizeof(TTPOLYCURVE) + (size_t)(count > 0 ? count - 1 : 0) * sizeof(POINTFX);
	}
	/* the contour is closed: its outgoing end meets the start again */
	PathSubpath *sp = &k->pd->subs[k->pd->nsub - 1];
	if (sp->n > 1) {
		sp->pts[sp->n - 1].ox = sx; sp->pts[sp->n - 1].oy = sy;
		sp->pts[sp->n - 1].has_out = false;
	}
}

bool plat_text_glyph_path(const TextData *td, float doc_dpi, PathData *out) {
	if (!td || !out || !td->text || !td->text[0]) return false;
	int wlen = MultiByteToWideChar(CP_UTF8, 0, td->text, -1, NULL, 0);
	if (wlen <= 1) return false;
	wchar_t *wtxt = xmalloc((size_t)wlen * sizeof(wchar_t));
	MultiByteToWideChar(CP_UTF8, 0, td->text, -1, wtxt, wlen);
	float px = (td->font_size > 0.0f ? td->font_size : 48.0f) * (doc_dpi > 0.0f ? doc_dpi : 72.0f) / 72.0f;
	HDC screen = GetDC(NULL);
	HDC dc = CreateCompatibleDC(screen); /* a bare CreateCompatibleDC(NULL) is monochrome: no outlines */
	bool ok = false;
	if (dc) {
		SetMapMode(dc, MM_TEXT);
		SetBkMode(dc, TRANSPARENT);
		wchar_t fam[64] = L"Segoe UI";
		if (td->font_family[0]) MultiByteToWideChar(CP_UTF8, 0, td->font_family, -1, fam, 64);
		HFONT font = CreateFontW(-lroundf(px), 0, 0, 0, td->bold ? FW_BOLD : FW_NORMAL,
			td->italic ? TRUE : FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_TT_ONLY_PRECIS,
			CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, fam);
		HGDIOBJ old = font ? SelectObject(dc, font) : NULL;
		if (font && old) {
			OutlineSink k;
			memset(&k, 0, sizeof k);
			k.pd = out;
			/* 1 pt = 1 px here (the size above already carries the dpi), so the first baseline
			 * sits about 0.8 em under the layout's top edge */
			k.ascent = px * 0.8f;
			k.m[0] = td->mat[0]; k.m[1] = td->mat[1]; k.m[2] = td->mat[2]; k.m[3] = td->mat[3];
			k.ox = td->x; k.oy = td->y;
			MAT2 mat;
			memset(&mat, 0, sizeof mat);
			mat.eM11.value = 1; mat.eM22.value = 1;
			float pen = 0.0f;
			for (int i = 0; i + 1 <= wlen && wtxt[i]; i++) {
				if (wtxt[i] == L'\n') { pen = 0.0f; continue; }   /* paragraph breaks: leave the rest */
				WORD gi = 0;
				if (!GetGlyphIndicesW(dc, &wtxt[i], 1, &gi, GGI_MARK_NONEXISTING_GLYPHS)) continue;
				if (gi == 0xFFFF) continue;
				GLYPHMETRICS gm;
				memset(&gm, 0, sizeof gm);
				DWORD need = GetGlyphOutlineW(dc, gi, GGO_NATIVE | GGO_GLYPH_INDEX, &gm, 0, NULL, &mat);
				if (need != GDI_ERROR && need > 0) {
					BYTE *buf = xmalloc(need);
					if (GetGlyphOutlineW(dc, gi, GGO_NATIVE | GGO_GLYPH_INDEX, &gm, need, buf, &mat) == need) {
						k.pen_x = pen;
						k.pen_y = 0.0f;
						const BYTE *p = buf;
						while (p + sizeof(TTPOLYGONHEADER) <= buf + need) {
							const TTPOLYGONHEADER *ph = (const TTPOLYGONHEADER *)p;
							if (ph->dwType != TT_POLYGON_TYPE || ph->cb <= sizeof(TTPOLYGONHEADER)) break;
							if (k.full) break;
							parse_contour(&k, ph);
							p += ph->cb;
						}
					}
					xfree(buf);
				}
				pen += (float)gm.gmCellIncX;
				if (k.full) break;
			}
			snprintf(out->name, sizeof out->name, "Text Outline");
			ok = out->nsub > 0;
			SelectObject(dc, old);
		}
		if (font) DeleteObject(font);
		DeleteDC(dc);
	}
	if (screen) ReleaseDC(NULL, screen);
	xfree(wtxt);
	return ok;
}
