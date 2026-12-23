/* PaintTool SAI 1.2.5's colour-mixing brushes (Brush, Watercolor, Marker), ported from Lossy
 * Layers' src/core/sai/engine.ts, which transcribes the sai.exe trace in Lossy's
 * docs/sai/SAI-FINDINGS.md (sections 2b, 2f). Addresses in the comments are sai.exe's.
 *
 * The engine works on a premultiplied float RGBA region (0..1) that the caller gathers around
 * each dab. Every dab reads the pixels under it, picks a colour, and writes them back:
 * - Sample: the plain mean of the premultiplied pixels under the dab (0x4756d0); Keep Opacity
 *   divides by the painted pixels only.
 * - Dilution: blends the pick between "straight colour at full alpha" and "the canvas's own
 *   colour and alpha" by 1-(1-dilution)^2.
 * - Blending: moves the pick toward the brush colour by (1-blending)^2 * pressure; Watercolor
 *   biases this by the canvas alpha.
 * - Persistence: drags the previous dab's colour along.
 * - Stamp: Brush lerps toward the dab colour (0x475820); Watercolor lerps toward a box blur of
 *   the canvas moved toward the dab colour (0x475cc0); Marker only raises alpha (0x475fe0).
 * - Mask: the round tip is a flat core plus a ((1+cos pi t)/2)^2 ramp; an edge-map form is a
 *   linear cone minus the canvas-anchored bitmap; the texture is subtracted, canvas-anchored.
 *
 * Simplifications (also in the findings): colour is mixed every dab, where SAI batches N dabs by
 * Quality; arithmetic is float; the per-dab density is solved as 1-(1-density)^(1/N). */
#ifndef PC_PAINT_SAI_H
#define PC_PAINT_SAI_H

#include "doc.h"

typedef enum { SAI_BRUSH, SAI_WATER, SAI_MARKER, SAI_KIND_COUNT } SaiKind;

/* A greyscale bitmap (SAI's blotmap/brushtex BMPs), 0..1, row-major, tiled over the canvas. */
typedef struct { int w, h; float *data; } SaiGray;

typedef struct {
	SaiKind kind;
	bool multiply;          /* drawing mode: Normal or Multiply */
	float size;             /* diameter in pixels */
	float min_size;         /* 0..1 of the size at zero pressure */
	float density;          /* 0..1 */
	float min_density;      /* 0..1 of the density at zero pressure */
	float max_density_prs;  /* 0..1: the pressure that reaches full density */
	int edge;               /* the four tip buttons, 0 = softest */
	float hardness;         /* 0..1, "Edge Hardness" */
	const SaiGray *form;    /* NULL: the round tip */
	float form_strength;
	const SaiGray *texture;
	float texture_strength;
	float blending, dilution, persistence;
	bool keep_opacity;
	float smoothing;        /* Watercolor only: below this pressure the brush only blurs */
	bool pressure_size, pressure_density, pressure_blend;
	float color[3];         /* straight RGB, 0..1 */
} SaiParams;

void sai_defaults(SaiParams *p, SaiKind kind);

/* The pixels a dab works on: premultiplied RGBA floats over a rectangle (document space). */
typedef struct { int x, y, w, h; float *data; } SaiRegion;

typedef struct {
	SaiParams p;
	float prev[4];
	bool has_prev;
	int dabs;
	float keep, dilute, persist_base;
	double carry;
	bool has_last;
	double lx, ly;
	float lp;
	/* scratch, grown as needed and kept for the stroke */
	float *mask; size_t mask_cap;
	float *blur; size_t blur_cap;
} SaiStroke;

void sai_stroke_begin(SaiStroke *st, const SaiParams *p);
void sai_stroke_end(SaiStroke *st);
/* Pressure-scaled dab diameter, including the soft ramp SAI adds outside the nominal size. */
float sai_diameter(const SaiStroke *st, float pressure);
/* Everything the dab at (x, y) reads or writes, blur border included. */
Rect sai_dab_reach(const SaiStroke *st, double x, double y, float pressure);
/* Walks from the last point to (x, y), calling dab() at SAI's spacing; the first call places one
 * dab at the point. */
typedef void (*SaiDabFn)(void *user, double x, double y, float pressure);
void sai_stroke_walk(SaiStroke *st, double x, double y, float pressure, SaiDabFn dab, void *user);
/* One dab on r, which must hold sai_dab_reach(); returns the rect it changed (empty: none). */
Rect sai_stroke_dab(SaiStroke *st, double cx, double cy, float pressure, SaiRegion *r);
/* Only the dab's coverage (tip x per-dab density, form and texture applied) over *box, inside
 * clip; NULL when it covers nothing. The buffer is the stroke's scratch, valid until the next call. */
const float *sai_stroke_mask(SaiStroke *st, double cx, double cy, float pressure, Rect clip, Rect *box);

#endif
