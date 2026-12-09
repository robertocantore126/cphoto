/* Filters: Gaussian Blur, Box Blur, Unsharp Mask and Add Noise on straight RGBA samples (port of
 * photocraft-algo blur.rs, sharpen/exact.rs and noise.rs). No Session here, like paint.h and
 * ops.h: the caller hands the buffer and the rectangle it wants. */
#ifndef PC_FILTERS_H
#define PC_FILTERS_H

#include "base.h"

typedef enum {
	FILTER_GAUSSIAN_BLUR, FILTER_BOX_BLUR, FILTER_UNSHARP_MASK, FILTER_ADD_NOISE,
	/* FX8 Blur */
	FILTER_AVERAGE, FILTER_BLUR, FILTER_BLUR_MORE, FILTER_MOTION_BLUR, FILTER_RADIAL_BLUR,
	FILTER_SURFACE_BLUR, FILTER_LENS_BLUR, FILTER_SHAPE_BLUR, FILTER_SMART_BLUR,
	/* FX8 Sharpen */
	FILTER_SHARPEN, FILTER_SHARPEN_MORE, FILTER_SHARPEN_EDGES, FILTER_SMART_SHARPEN,
	/* FX8 Noise */
	FILTER_DESPECKLE, FILTER_MEDIAN, FILTER_DUST_SCRATCHES, FILTER_REDUCE_NOISE,
	/* FX8 Pixelate */
	FILTER_MOSAIC, FILTER_CRYSTALLIZE, FILTER_POINTILLIZE, FILTER_COLOR_HALFTONE,
	FILTER_MEZZOTINT, FILTER_FACET, FILTER_FRAGMENT,
	/* FX8 Distort */
	FILTER_DISPLACE, FILTER_PINCH, FILTER_POLAR, FILTER_RIPPLE, FILTER_SHEAR,
	FILTER_SPHERIZE, FILTER_TWIRL, FILTER_WAVE, FILTER_ZIGZAG,
	/* FX8 Render */
	FILTER_CLOUDS, FILTER_DIFF_CLOUDS, FILTER_FIBERS, FILTER_LENS_FLARE,
	/* FX8 Stylize */
	FILTER_EMBOSS, FILTER_FIND_EDGES, FILTER_SOLARIZE,
	/* FX8 Other */
	FILTER_HIGH_PASS, FILTER_MINIMUM, FILTER_MAXIMUM, FILTER_OFFSET, FILTER_CUSTOM,
	/* F4 Photo & Gallery */
	FILTER_CAMERA_RAW, FILTER_LENS_CORRECTION,
	FILTER_FIELD_BLUR, FILTER_IRIS_BLUR, FILTER_TILT_SHIFT, FILTER_PATH_BLUR, FILTER_SPIN_BLUR,
	FILTER_OIL_PAINT, FILTER_DIFFUSE, FILTER_EXTRUDE, FILTER_TILES, FILTER_TRACE_CONTOUR, FILTER_WIND,
	FILTER_LIGHTING_EFFECTS, FILTER_HSB_HSL,
	/* Video (PhotoCraft video.rs); appended so stored kinds keep their numbers */
	FILTER_DEINTERLACE, FILTER_NTSC,
	FILTER_GALLERY,
	FILTER_VKEI, /* Stylize > Visual Kei Poster (filters_vkei.c) */
	FILTER_KIND_COUNT
} FilterKind;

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

/* F4 photo filters (filters_photo.c), reachable from the Filter menu as filter.cameraRaw,
 * filter.lensCorrection, filter.stylize.wind and filter.other.hsbHsl. Camera Raw takes its ten
 * values in order: temp, tint, exposure, contrast, highlights, shadows, whites, blacks,
 * vibrance, saturation (0 = unchanged; exposure in stops, the rest in Photoshop's slider units). */
void filter_camera_raw10(const float *in, float *out, int w, int h, const float v[10]);
void filter_lens_correction_rgba(const float *in, float *out, int w, int h, float distort, float vignette);
void filter_stylize_wind_rgba(const float *in, float *out, int w, int h, int strength, bool from_right);
void filter_hsb_hsl_rgba(const float *in, float *out, int w, int h, bool to_hsl);

/* How far outside the rectangle a filter reads (its kernel's radius), or 0. */
int filter_halo(const FilterParams *p);

/* Reads (rx, ry, rw, rh) and everything the kernel needs around it from in, writes the rectangle
 * to out. Both buffers are w x h; the samples outside the rectangle are scratch. */
void filter_apply(const FilterParams *p, const FilterPass *f);

/* Extended parameters & helpers for FX8 (CPHOTO_FILTERS_EX). Kept separate from FilterParams
 * so legacy callers using FilterParams initializers remain unaffected. */
typedef struct {
	FilterParams base;
	float angle, distance, cell, dx, dy;
	float cx, cy;
	float scale, offset;
	float wl_min, wl_max, amp_min, amp_max;
	float noise, sharpen, color_denoise, curvature;
	int mode, quality, edge, waves, blades, lens, preserve, mezzo;
	bool stretch, invert, jpeg;
	float kernel[25];
	float shear_y[5];
	float fg[4], bg[4];
	const float *map_rgba;
	int map_w, map_h;
	/* M4.2-M4.4 (filters_m45.c): the sliders that have no home among the older fields. */
	float m45[8];
	int i45[4];
} FilterExParams;

const char *filter_ex_name(FilterKind k);
int filter_ex_halo(const FilterExParams *p);
bool filter_ex_needs_full(FilterKind k);
bool filter_ex_has_dialog(FilterKind k);
void filter_ex_defaults(FilterKind k, FilterExParams *p);
void filter_ex_apply(const FilterExParams *p, const FilterPass *f, int bw, int bh, int bx0, int by0);
void filter_distort_apply(const FilterExParams *p, const FilterPass *f, int bw, int bh, int bx0, int by0);
void filter_vkei_apply(const FilterExParams *p, const FilterPass *f);
int filter_vkei_halo(const FilterExParams *p);
void filter_set_par_override(int mode); /* H2 test hook: -1=env, 0=serial, 1=parallel */

/* M4.2-M4.4 + M5 (filters_m45.c). Every one changes the pixels. */
void filter_oil_paint_rgba(const float *in, float *out, int w, int h, float stylization,
	float cleanliness, float scale, float bristle, float angle_deg, float shine);
void filter_diffuse_rgba(const float *in, float *out, int w, int h, int mode, float radius, float angle_deg);
void filter_extrude_rgba(const float *in, float *out, int w, int h, float size, int type, int depth,
	bool solid, bool mask);
void filter_tiles_rgba(const float *in, float *out, int w, int h, float size, int max_offset,
	int fill_mode, bool fill_blank, const float fg[4], const float bg[4]);
void filter_trace_contour_rgba(const float *in, float *out, int w, int h, int level, int lower, int upper);
void filter_blur_gallery_rgba(const float *in, float *out, int w, int h, int kind, float amount,
	float cx, float cy, float rx, float ry, float angle_deg, float feather);
void filter_lighting_effects_rgba(const float *in, float *out, int w, int h, int kind,
	const float rgb[3], float intensity, float cx, float cy, float radius, float ambient);
int filter_inpaint_mask(const float *in, float *out, int w, int h, const uint8_t *mask, int sweeps);

/* M4 controls (gui_dlg_m45.c): draws this kind's parameter rows; false when it is not one of
 * them. The note says in one line when the operation is an approximation. */
bool gui_m45_controls(void *app, Rect c, int *y, FilterExParams *p);
const char *gui_m45_note(FilterKind k);

/* G3: runs a neighbourhood filter on the GPU (plat_gpu_filter, CPHOTO_GPU_FILTERS) over the whole
 * pass buffer when it is worth it: at least 1 Mpx, at most 64 Mpx, and cpu_taps (the CPU's work
 * per pixel) at least GPU_FILTER_MIN_TAPS. False = not taken (CPU path runs). kind is a
 * PlatGpuFilterKind; k / r are the CPU's own taps for the Gaussian kinds. */
#define GPU_FILTER_MIN_TAPS 24
bool filter_gpu_try(int kind, const FilterPass *f, int r, const float *k, float p1, float p2, int cpu_taps);
long filter_gpu_taken(void);           /* how many filter passes ran on the GPU (gate) */
void filter_gpu_set_override(int mode); /* test hook: -1 = size/work rule, 0 = never, 1 = always */
bool filter_par_enabled(void);
void filter_par_rows(int h, void (*fn)(void *ctx, int y0, int y1), void *ctx);

/* Liquify displacement field (FX8, filters_liquify.c). */
typedef enum {
	LIQ_FORWARD_WARP = 0, LIQ_RECONSTRUCT, LIQ_SMOOTH, LIQ_TWIRL_CW, LIQ_TWIRL_CCW,
	LIQ_PUCKER, LIQ_BLOAT, LIQ_PUSH_LEFT, LIQ_FREEZE, LIQ_THAW, LIQ_TOOL_COUNT
} LiqTool;

typedef struct {
	int bx0, by0, bw, bh;
	int gw, gh;
	double cell;
	float *d;       /* gw * gh * 2 (dx, dy) */
	float *freeze;  /* gw * gh (0..1) */
} LiqField;

bool liq_field_init(LiqField *lf, int bx0, int by0, int bw, int bh);
void liq_field_free(LiqField *lf);
void liq_field_dab(LiqField *lf, LiqTool tool, double cx, double cy, double dx, double dy,
                   float size, float density, float pressure, float rate);
void liq_field_stroke_seg(LiqField *lf, LiqTool tool, double x0, double y0, double x1, double y1,
                          float size, float density, float pressure, float rate, double *carry);
void liq_field_reconstruct_all(LiqField *lf, float amount01);
void liq_field_freeze_op(LiqField *lf, int op); /* 0 thaw all, 1 freeze all, 2 invert */
void liq_field_render_proxy(const LiqField *lf, const float *src, int sw, int sh,
                            float *dst, int dw, int dh, bool show_mesh, bool show_mask);
void filter_liquify_apply(const LiqField *lf, const FilterPass *f);

#endif
