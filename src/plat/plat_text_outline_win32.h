/* Type > Create Work Path / Convert to Shape: an IDWriteTextRenderer that turns the glyph runs a
 * DirectWrite layout draws into path anchors (plat_text_glyphs_win32.c). plat_dwrite_win32.c
 * builds the same layouts the rasteriser draws and passes a TextOutlineCtx as the drawing
 * context, so wrapping, runs, bullets, vertical text and warp all match the pixels. */
#pragma once
#include "doc_text.h"
#include "ops.h"

typedef struct {
	PathData *pd;
	double m[4], ox, oy;   /* TextData.mat and TextData.x / y: layout space -> document */
	StyleWarp warp;        /* Warp Text over the rasterised box, when warped */
	bool warped;
	double seg;            /* longest segment sent through the warp unsplit (px) */
	bool full;             /* PATH_MAX_SUBPATHS / PATH_MAX_ANCHORS reached */
	double big_area;       /* signed area of the largest glyph contour (decorations follow its winding) */
} TextOutlineCtx;

/* The renderer (a static COM object: AddRef / Release do nothing). */
void *text_outline_renderer(void);
