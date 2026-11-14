/* Filters: Gaussian Blur, Box Blur, Unsharp Mask and Add Noise on straight RGBA samples (port of
 * photocraft-algo blur.rs, sharpen/exact.rs and noise.rs). No Session here, like paint.h and
 * ops.h: the caller hands the buffer and the rectangle it wants. */
#ifndef PC_FILTERS_H
#define PC_FILTERS_H

#include "base.h"

typedef enum { FILTER_GAUSSIAN_BLUR, FILTER_BOX_BLUR, FILTER_UNSHARP_MASK, FILTER_ADD_NOISE } FilterKind;

/* The dialog's parameters, in Photoshop's units (crates/engine/src/filters.rs): radius in pixels,
 * amount in percent, threshold in levels. */
typedef struct {
	FilterKind kind;
	float radius;    /* the blurs' radius, Unsharp Mask's radius */
	float amount;    /* Unsharp Mask and Add Noise amount, percent */
	float threshold; /* Unsharp Mask threshold, levels */
	bool gaussian;   /* Add Noise: Gaussian instead of uniform */
	bool mono;       /* Add Noise: one sample for the three channels */
	unsigned seed;   /* Add Noise: the same seed gives the same noise */
} FilterParams;

/* A buffer of w x h straight RGBA samples and the part of it to write: (rx, ry, rw, rh) inside the
 * buffer, whose own top-left pixel is at (x0, y0) in the document. */
typedef struct {
	const float *in;
	float *out;
	int w, h, x0, y0, rx, ry, rw, rh;
} FilterPass;

const char *filter_name(FilterKind k);

/* How far outside the rectangle a filter reads (its kernel's radius), or 0. */
int filter_halo(const FilterParams *p);

/* Reads (rx, ry, rw, rh) and everything the kernel needs around it from in, writes the rectangle
 * to out. Both buffers are w x h; the samples outside the rectangle are scratch. */
void filter_apply(const FilterParams *p, const FilterPass *f);

#endif
