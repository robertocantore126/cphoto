/* Glyph outlines for Type > Create Work Path and Type > Convert to Shape (L6), from DirectWrite.
 *
 * plat_dwrite_win32.c lays the text out exactly as plat_text_rasterize does and calls
 * IDWriteTextLayout::Draw with this renderer. Each glyph run goes through
 * IDWriteFontFace::GetGlyphRunOutline into a geometry sink whose figures become path anchors;
 * underlines and strikethroughs become rectangles. Points are then mapped through the layer's
 * matrix and, for warped text, through Warp Text's patch (segments split first so straight
 * edges bend). Both COM objects are hand-written vtables: the SDK's dwrite.h is C++ only. */
#define PC_MEM_TAG MEM_UI
#define COBJMACROS
#include <windows.h>
#include "plat_text_outline_win32.h"
#include <math.h>
#include <string.h>

/* --- the parts of dwrite.h / d2d1.h this file needs, as C --- */
typedef struct { FLOAT x, y; } OPt;
typedef struct { OPt p1, p2, p3; } OBez;
typedef struct { FLOAT m11, m12, m21, m22, dx, dy; } OMatrix;
typedef struct OFontFace OFontFace;
typedef struct {
	OFontFace *fontFace;
	FLOAT fontEmSize;
	UINT32 glyphCount;
	const UINT16 *glyphIndices;
	const FLOAT *glyphAdvances;
	const void *glyphOffsets;
	BOOL isSideways;
	UINT32 bidiLevel;
} OGlyphRun;
typedef struct { FLOAT width, thickness, offset; } ODecoration; /* DWRITE_UNDERLINE / STRIKETHROUGH head */

typedef struct OSink OSink;
typedef struct {
	HRESULT(STDMETHODCALLTYPE *QueryInterface)(OSink *, REFIID, void **);
	ULONG(STDMETHODCALLTYPE *AddRef)(OSink *);
	ULONG(STDMETHODCALLTYPE *Release)(OSink *);
	void(STDMETHODCALLTYPE *SetFillMode)(OSink *, int);
	void(STDMETHODCALLTYPE *SetSegmentFlags)(OSink *, int);
	void(STDMETHODCALLTYPE *BeginFigure)(OSink *, OPt, int);
	void(STDMETHODCALLTYPE *AddLines)(OSink *, const OPt *, UINT32);
	void(STDMETHODCALLTYPE *AddBeziers)(OSink *, const OBez *, UINT32);
	void(STDMETHODCALLTYPE *EndFigure)(OSink *, int);
	HRESULT(STDMETHODCALLTYPE *Close)(OSink *);
} OSinkVtbl;
struct OSink {
	const OSinkVtbl *lpVtbl;
	TextOutlineCtx *k;
	double bx, by;       /* the run's baseline origin (layout space) */
	int angle;           /* DWRITE_GLYPH_ORIENTATION_ANGLE: the run turns angle * 90 degrees clockwise */
	double cx, cy;       /* current point, run space */
	double sx, sy;       /* the figure's start, run space */
	bool open;
};

typedef struct {
	HRESULT(STDMETHODCALLTYPE *QueryInterface)(OFontFace *, REFIID, void **);
	ULONG(STDMETHODCALLTYPE *AddRef)(OFontFace *);
	ULONG(STDMETHODCALLTYPE *Release)(OFontFace *);
	void *GetType, *GetFiles, *GetIndex, *GetSimulations, *IsSymbolFont, *GetMetrics, *GetGlyphCount;
	void *GetDesignGlyphMetrics, *GetGlyphIndices, *TryGetFontTable, *ReleaseFontTable;
	HRESULT(STDMETHODCALLTYPE *GetGlyphRunOutline)(OFontFace *, FLOAT, const UINT16 *, const FLOAT *, const void *,
		UINT32, BOOL, BOOL, OSink *);
} OFontFaceVtbl;
struct OFontFace { const OFontFaceVtbl *lpVtbl; };

/* --- anchors --- */

/* A run-space point into the document: turned round the baseline origin by the run's
 * orientation (vertical text), then through the layer's matrix and the warp. */
static void to_doc(const OSink *s, double x, double y, double *dx, double *dy) {
	double rx = x, ry = y;
	switch (s->angle & 3) {
	case 1: rx = -y; ry = x; break;
	case 2: rx = -x; ry = -y; break;
	case 3: rx = y; ry = -x; break;
	default: break;
	}
	double lx = s->bx + rx, ly = s->by + ry;
	const TextOutlineCtx *k = s->k;
	double px = k->ox + k->m[0] * lx + k->m[2] * ly, py = k->oy + k->m[1] * lx + k->m[3] * ly;
	if (k->warped) style_warp_apply(&k->warp, px, py, &px, &py);
	*dx = px; *dy = py;
}

static PathSubpath *cur_sub(TextOutlineCtx *k) {
	return k->pd->nsub > 0 ? &k->pd->subs[k->pd->nsub - 1] : NULL;
}

/* Appends an anchor at run-space p; with c1 / c2 the segment into it is a cubic. */
static void add_anchor(OSink *s, double px, double py, const double *c1, const double *c2) {
	TextOutlineCtx *k = s->k;
	PathSubpath *sp = cur_sub(k);
	if (!sp || !s->open) return;
	if (sp->n >= PATH_MAX_ANCHORS) { k->full = true; return; }
	double ax, ay;
	to_doc(s, px, py, &ax, &ay);
	PathAnchor *an = &sp->pts[sp->n];
	memset(an, 0, sizeof *an);
	an->ax = (float)ax; an->ay = (float)ay;
	an->ix = an->ox = an->ax; an->iy = an->oy = an->ay;
	if (c1 && c2 && sp->n > 0) {
		double hx, hy;
		to_doc(s, c1[0], c1[1], &hx, &hy);
		PathAnchor *pv = &sp->pts[sp->n - 1];
		pv->ox = (float)hx; pv->oy = (float)hy; pv->has_out = true;
		pv->smooth = pv->has_in;
		to_doc(s, c2[0], c2[1], &hx, &hy);
		an->ix = (float)hx; an->iy = (float)hy; an->has_in = true;
	}
	sp->n++;
	s->cx = px; s->cy = py;
}

/* How many pieces a segment of run-space length len is split into before warping. */
static int pieces(const OSink *s, double len) {
	if (!s->k->warped || s->k->seg <= 0.0) return 1;
	double scale = fmax(fabs(s->k->m[0]) + fabs(s->k->m[1]), fabs(s->k->m[2]) + fabs(s->k->m[3]));
	int n = (int)ceil(len * scale / s->k->seg);
	return n < 1 ? 1 : n > 8 ? 8 : n;
}

static void add_line(OSink *s, double x, double y) {
	int n = pieces(s, hypot(x - s->cx, y - s->cy));
	double x0 = s->cx, y0 = s->cy;
	for (int i = 1; i <= n; i++) add_anchor(s, x0 + (x - x0) * i / n, y0 + (y - y0) * i / n, NULL, NULL);
}

static double bez(double a, double b, double c, double d, double t) {
	double u = 1.0 - t;
	return u * u * u * a + 3.0 * u * u * t * b + 3.0 * u * t * t * c + t * t * t * d;
}

static double bez_d(double a, double b, double c, double d, double t) {
	double u = 1.0 - t;
	return 3.0 * u * u * (b - a) + 6.0 * u * t * (c - b) + 3.0 * t * t * (d - c);
}

static void add_cubic(OSink *s, const double p1[2], const double p2[2], const double p3[2]) {
	double p0[2] = { s->cx, s->cy };
	double len = hypot(p1[0] - p0[0], p1[1] - p0[1]) + hypot(p2[0] - p1[0], p2[1] - p1[1]) + hypot(p3[0] - p2[0], p3[1] - p2[1]);
	int n = pieces(s, len);
	for (int i = 0; i < n; i++) {  /* the piece over [t0, t1] by its own control points */
		double t0 = (double)i / n, t1 = (double)(i + 1) / n, q[4][2];
		for (int c = 0; c < 2; c++) {
			q[0][c] = bez(p0[c], p1[c], p2[c], p3[c], t0);
			q[3][c] = bez(p0[c], p1[c], p2[c], p3[c], t1);
			q[1][c] = q[0][c] + bez_d(p0[c], p1[c], p2[c], p3[c], t0) * (t1 - t0) / 3.0;
			q[2][c] = q[3][c] - bez_d(p0[c], p1[c], p2[c], p3[c], t1) * (t1 - t0) / 3.0;
		}
		add_anchor(s, q[3][0], q[3][1], q[1], q[2]);
	}
}

static double sub_area(const PathSubpath *sp) {
	double a = 0.0;
	for (int i = 0; i < sp->n; i++) {
		const PathAnchor *p = &sp->pts[i], *q = &sp->pts[(i + 1) % sp->n];
		a += (double)p->ax * q->ay - (double)q->ax * p->ay;
	}
	return a * 0.5;
}

/* --- the geometry sink --- */

static HRESULT STDMETHODCALLTYPE sk_qi(OSink *s, REFIID r, void **o) { (void)s; (void)r; *o = NULL; return E_NOINTERFACE; }
static ULONG STDMETHODCALLTYPE sk_ref(OSink *s) { (void)s; return 1; }
static void STDMETHODCALLTYPE sk_fill(OSink *s, int mode) { s->k->pd->fill_rule = mode == 1 ? PATH_FILL_NONZERO : PATH_FILL_EVEN_ODD; }
static void STDMETHODCALLTYPE sk_flags(OSink *s, int f) { (void)s; (void)f; }

static void STDMETHODCALLTYPE sk_begin(OSink *s, OPt p, int how) {
	(void)how;
	TextOutlineCtx *k = s->k;
	s->open = false;
	if (k->full) return;
	if (k->pd->nsub >= PATH_MAX_SUBPATHS) { k->full = true; return; }
	PathSubpath *sp = &k->pd->subs[k->pd->nsub++];
	memset(sp, 0, sizeof *sp);
	sp->closed = true;
	sp->op = PATH_OP_JOIN;
	s->open = true;
	s->sx = p.x; s->sy = p.y;
	add_anchor(s, p.x, p.y, NULL, NULL);
}

static void STDMETHODCALLTYPE sk_lines(OSink *s, const OPt *p, UINT32 n) {
	for (UINT32 i = 0; i < n && s->open; i++) add_line(s, p[i].x, p[i].y);
}

static void STDMETHODCALLTYPE sk_beziers(OSink *s, const OBez *b, UINT32 n) {
	for (UINT32 i = 0; i < n && s->open; i++) {
		double p1[2] = { b[i].p1.x, b[i].p1.y }, p2[2] = { b[i].p2.x, b[i].p2.y }, p3[2] = { b[i].p3.x, b[i].p3.y };
		add_cubic(s, p1, p2, p3);
	}
}

/* A closed figure that ends on its start drops the duplicate and hands its in-handle over. */
static void STDMETHODCALLTYPE sk_end(OSink *s, int end) {
	TextOutlineCtx *k = s->k;
	PathSubpath *sp = cur_sub(k);
	if (!s->open || !sp) return;
	if (end == 1 && k->warped && hypot(s->cx - s->sx, s->cy - s->sy) > 1e-3) add_line(s, s->sx, s->sy); /* bend the closing edge too */
	s->open = false;
	sp->closed = end == 1;
	if (sp->n > 1) {
		PathAnchor *f = &sp->pts[0], *l = &sp->pts[sp->n - 1];
		if (fabsf(f->ax - l->ax) < 1e-3f && fabsf(f->ay - l->ay) < 1e-3f) {
			f->ix = l->ix; f->iy = l->iy; f->has_in = l->has_in;
			f->smooth = f->has_in && f->has_out;
			sp->n--;
		}
	}
	if (sp->n < 2) { k->pd->nsub--; return; }
	double a = sub_area(sp);
	if (fabs(a) > fabs(k->big_area)) k->big_area = a;
}

static HRESULT STDMETHODCALLTYPE sk_close(OSink *s) { (void)s; return S_OK; }

static const OSinkVtbl SINK_VTBL = { sk_qi, sk_ref, sk_ref, sk_fill, sk_flags, sk_begin, sk_lines, sk_beziers, sk_end, sk_close };

/* --- the text renderer --- */

typedef struct ORend ORend;
typedef struct {
	HRESULT(STDMETHODCALLTYPE *QueryInterface)(ORend *, REFIID, void **);
	ULONG(STDMETHODCALLTYPE *AddRef)(ORend *);
	ULONG(STDMETHODCALLTYPE *Release)(ORend *);
	HRESULT(STDMETHODCALLTYPE *IsPixelSnappingDisabled)(ORend *, void *, BOOL *);
	HRESULT(STDMETHODCALLTYPE *GetCurrentTransform)(ORend *, void *, OMatrix *);
	HRESULT(STDMETHODCALLTYPE *GetPixelsPerDip)(ORend *, void *, FLOAT *);
	HRESULT(STDMETHODCALLTYPE *DrawGlyphRun)(ORend *, void *, FLOAT, FLOAT, int, const OGlyphRun *, const void *, IUnknown *);
	HRESULT(STDMETHODCALLTYPE *DrawUnderline)(ORend *, void *, FLOAT, FLOAT, const ODecoration *, IUnknown *);
	HRESULT(STDMETHODCALLTYPE *DrawStrikethrough)(ORend *, void *, FLOAT, FLOAT, const ODecoration *, IUnknown *);
	HRESULT(STDMETHODCALLTYPE *DrawInlineObject)(ORend *, void *, FLOAT, FLOAT, IUnknown *, BOOL, BOOL, IUnknown *);
	/* IDWriteTextRenderer1: the same with the run's orientation angle (vertical text) */
	HRESULT(STDMETHODCALLTYPE *DrawGlyphRun1)(ORend *, void *, FLOAT, FLOAT, int, int, const OGlyphRun *, const void *, IUnknown *);
	HRESULT(STDMETHODCALLTYPE *DrawUnderline1)(ORend *, void *, FLOAT, FLOAT, int, const ODecoration *, IUnknown *);
	HRESULT(STDMETHODCALLTYPE *DrawStrikethrough1)(ORend *, void *, FLOAT, FLOAT, int, const ODecoration *, IUnknown *);
	HRESULT(STDMETHODCALLTYPE *DrawInlineObject1)(ORend *, void *, FLOAT, FLOAT, int, IUnknown *, BOOL, BOOL, IUnknown *);
} ORendVtbl;
struct ORend { const ORendVtbl *lpVtbl; };

static const GUID IID_Unknown_ = { 0x00000000, 0x0000, 0x0000, { 0xc0, 0, 0, 0, 0, 0, 0, 0x46 } };
static const GUID IID_PixelSnapping = { 0xeaf3a2da, 0xecf4, 0x4d24, { 0xb6, 0x44, 0xb3, 0x4f, 0x68, 0x42, 0x02, 0x4b } };
static const GUID IID_TextRenderer = { 0xef8a8135, 0x5cc6, 0x45fe, { 0x88, 0x25, 0xc5, 0xa0, 0x72, 0x4e, 0xb8, 0x19 } };
static const GUID IID_TextRenderer1 = { 0xd3e0e934, 0x22a0, 0x427e, { 0xaa, 0xe4, 0x7d, 0x95, 0x74, 0xb5, 0x9d, 0xb1 } };

static HRESULT STDMETHODCALLTYPE r_qi(ORend *r, REFIID id, void **o) {
	if (IsEqualGUID(id, &IID_Unknown_) || IsEqualGUID(id, &IID_PixelSnapping) || IsEqualGUID(id, &IID_TextRenderer) ||
		IsEqualGUID(id, &IID_TextRenderer1)) {
		*o = r;
		return S_OK;
	}
	*o = NULL;
	return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE r_ref(ORend *r) { (void)r; return 1; }
/* Snapping on, with the layer's matrix as the device transform: DirectWrite then rounds the
 * baselines to whole document pixels exactly as Direct2D does when it rasterises the text. */
static HRESULT STDMETHODCALLTYPE r_snap(ORend *r, void *c, BOOL *o) { (void)r; (void)c; *o = FALSE; return S_OK; }
static HRESULT STDMETHODCALLTYPE r_xf(ORend *r, void *c, OMatrix *m) {
	(void)r;
	const TextOutlineCtx *k = c;
	OMatrix t = { (FLOAT)k->m[0], (FLOAT)k->m[1], (FLOAT)k->m[2], (FLOAT)k->m[3], (FLOAT)k->ox, (FLOAT)k->oy };
	*m = t;
	return S_OK;
}
static HRESULT STDMETHODCALLTYPE r_ppd(ORend *r, void *c, FLOAT *o) { (void)r; (void)c; *o = 1.0f; return S_OK; }

static HRESULT glyphs(void *ctx, FLOAT x, FLOAT y, int angle, const OGlyphRun *g) {
	TextOutlineCtx *k = ctx;
	if (!k || k->full || !g || !g->fontFace || g->glyphCount == 0) return S_OK;
	OSink s = { &SINK_VTBL, k, x, y, angle, 0, 0, 0, 0, false };
	g->fontFace->lpVtbl->GetGlyphRunOutline(g->fontFace, g->fontEmSize, g->glyphIndices, g->glyphAdvances,
		g->glyphOffsets, g->glyphCount, g->isSideways, (g->bidiLevel & 1) != 0, &s);
	return S_OK;
}

/* Underline / strikethrough: a rectangle wound like the largest glyph contour so non-zero
 * filling adds it to the glyphs it crosses. */
static HRESULT deco(void *ctx, FLOAT x, FLOAT y, int angle, const ODecoration *d) {
	TextOutlineCtx *k = ctx;
	if (!k || k->full || !d || d->width <= 0.0f || d->thickness <= 0.0f) return S_OK;
	OSink s = { &SINK_VTBL, k, x, y, angle, 0, 0, 0, 0, false };
	double y0 = d->offset, y1 = d->offset + d->thickness, w = d->width;
	double xs[3] = { w, w, 0 }, ys[3] = { y0, y1, y1 };
	int before = k->pd->nsub;
	sk_begin(&s, (OPt){ 0, (FLOAT)y0 }, 0);
	for (int i = 0; i < 3; i++) add_line(&s, xs[i], ys[i]);
	sk_end(&s, 1);
	if (k->pd->nsub > before && k->big_area != 0.0) {
		PathSubpath *sp = cur_sub(k);
		if ((sub_area(sp) > 0.0) != (k->big_area > 0.0))
			for (int i = 0, j = sp->n - 1; i < j; i++, j--) { PathAnchor t = sp->pts[i]; sp->pts[i] = sp->pts[j]; sp->pts[j] = t; }
	}
	return S_OK;
}

static HRESULT STDMETHODCALLTYPE r_glyphs(ORend *r, void *c, FLOAT x, FLOAT y, int mode, const OGlyphRun *g, const void *d, IUnknown *fx) {
	(void)r; (void)mode; (void)d; (void)fx;
	return glyphs(c, x, y, g && g->isSideways ? 1 : 0, g);
}
static HRESULT STDMETHODCALLTYPE r_glyphs1(ORend *r, void *c, FLOAT x, FLOAT y, int angle, int mode, const OGlyphRun *g,
	const void *d, IUnknown *fx) {
	(void)r; (void)mode; (void)d; (void)fx;
	return glyphs(c, x, y, angle, g);
}
static HRESULT STDMETHODCALLTYPE r_deco(ORend *r, void *c, FLOAT x, FLOAT y, const ODecoration *d, IUnknown *fx) {
	(void)r; (void)fx;
	return deco(c, x, y, 0, d);
}
static HRESULT STDMETHODCALLTYPE r_deco1(ORend *r, void *c, FLOAT x, FLOAT y, int angle, const ODecoration *d, IUnknown *fx) {
	(void)r; (void)fx;
	return deco(c, x, y, angle, d);
}
static HRESULT STDMETHODCALLTYPE r_inline(ORend *r, void *c, FLOAT x, FLOAT y, IUnknown *o, BOOL a, BOOL b, IUnknown *fx) {
	(void)r; (void)c; (void)x; (void)y; (void)o; (void)a; (void)b; (void)fx;
	return S_OK;
}
static HRESULT STDMETHODCALLTYPE r_inline1(ORend *r, void *c, FLOAT x, FLOAT y, int angle, IUnknown *o, BOOL a, BOOL b, IUnknown *fx) {
	(void)angle;
	return r_inline(r, c, x, y, o, a, b, fx);
}

static const ORendVtbl REND_VTBL = { r_qi, r_ref, r_ref, r_snap, r_xf, r_ppd, r_glyphs, r_deco, r_deco, r_inline,
	r_glyphs1, r_deco1, r_deco1, r_inline1 };
static ORend g_rend = { &REND_VTBL };

void *text_outline_renderer(void) {
	return &g_rend;
}
