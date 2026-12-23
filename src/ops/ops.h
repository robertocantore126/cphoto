/* Pixel and selection operations (the photocraft-algo / engine pieces the essential tools need).
 * Every function edits the document in place and returns the damaged rect; the engine records
 * history around them. */
#ifndef PC_OPS_H
#define PC_OPS_H

#include "doc.h"

void ops_set_interrupt(Interrupt it);
Interrupt ops_get_interrupt(void);

typedef enum { SEL_NEW, SEL_ADD, SEL_SUB, SEL_INTERSECT } SelOp;

/* Shape coverage over r into mask (rect_w*rect_h floats). */
typedef void (*ShapeFn)(void *ctx, Rect r, float *mask);

Rect sel_apply_shape(Document *d, Rect shape_bounds, ShapeFn fn, void *ctx, SelOp op);
Rect sel_rect(Document *d, Rect r, SelOp op);
Rect sel_ellipse(Document *d, Rect r, SelOp op, bool aa);
Rect sel_polygon(Document *d, const float *xy, int n, SelOp op, bool aa);
Rect sel_all(Document *d);
Rect sel_none(Document *d);
Rect sel_invert(Document *d);
Rect sel_bounds(const Document *d);
void sel_normalize(Document *d); /* drops an empty selection */

/* Paint rgba into the selection (or everywhere) with mode/opacity. */
typedef void (*RowFn)(void *ctx, int x0, int y, int n, float *px, const float *cov);
void ops_map_pixels(Document *d, Layer *l, Rect r, RowFn fn, void *ctx);
/* The same for a large area without waiting (ops_later.c). ctx is copied; free_ctx (may be NULL) releases what the
 * copy owns. inside: nothing changes where the layer is clear. */
void ops_map_pixels_later(Document *d, Layer *l, Rect r, RowFn fn, const void *ctx, size_t size, void (*free_ctx)(void *), bool inside);
Rect op_fill(Document *d, Layer *l, const float rgba[4], BlendMode mode, float opacity, bool preserve_alpha);
/* Clear selected pixels (to transparent, or to bg on a Background layer). */
Rect op_clear(Document *d, Layer *l, const float bg[4]);

typedef struct {
	float tolerance;   /* 0..255 */
	bool contiguous;
	bool antialias;
	bool all_layers;
	BlendMode mode;
	float opacity;
} BucketOptions;
Rect op_bucket(Document *d, Layer *l, int x, int y, const float rgba[4], const BucketOptions *o);

typedef enum { GRAD_LINEAR, GRAD_RADIAL, GRAD_ANGLE, GRAD_REFLECTED, GRAD_DIAMOND } GradientType;
typedef struct {
	GradientType type;
	bool reverse;
	bool dither;
	BlendMode mode;
	float opacity;
	bool transparency;
	int preset; /* 0=FG->BG, 1=FG->Transparent, 2=Black->White, 3=Spectrum, 4=Sunset, 5=Ocean */
	bool non_destructive;
	bool has_custom;
	FxGradient custom;
} GradientOptions;
void op_gradient_eval_preset(int preset, bool transparency, bool reverse, float t, const float fg[4], const float bg[4], float out[4]);
Rect op_gradient(Document *d, Layer *l, float x0, float y0, float x1, float y1, const float fg[4], const float bg[4], const GradientOptions *o);

/* Move tool: target = pre with the selected pixels (or the whole layer) moved by (dx, dy). */
Rect op_move(Surface *target, const Surface *pre, const Surface *sel_pre, int dx, int dy, Rect doc);

/* Pixel colour as straight RGBA, from the layer or the composite. */
void op_sample(const Document *d, const Layer *l, int x, int y, bool all_layers, float rgba[4]);
/* Region read as 8-bit straight RGBA (rect_w * rect_h * 4 bytes) from the layer or composite. */
void op_read_source_region_u8(const Document *d, const Layer *l, Rect r, bool all_layers, uint8_t *out);

/* ---------------- EN9: Resampling & Projective Warp ---------------- */

typedef enum {
	RESAMPLE_NEAREST,
	RESAMPLE_BILINEAR,
	RESAMPLE_BICUBIC,
	RESAMPLE_BICUBIC_SMOOTHER,
	RESAMPLE_BICUBIC_SHARPER,
	RESAMPLE_BICUBIC_AUTOMATIC,
	RESAMPLE_LANCZOS,
	RESAMPLE_PRESERVE_DETAILS,
	RESAMPLE_COUNT
} ResampleMode;

const char *resample_name(ResampleMode m);
Rect op_scaled_rect(Rect r, double sx, double sy);
void op_resize_surface(Surface *dst, const Surface *src, double sx, double sy, ResampleMode mode);
/* s itself, resized in its canvas; the last pass is computed tile by tile when something reads it. */
void op_resize_surface_deferred(Surface *s, double sx, double sy, ResampleMode mode, const Rect *canvas); /* canvas: may be NULL */
void op_resize_surface_in_canvas(Surface *dst, const Surface *src, double sx, double sy, ResampleMode mode, Rect canvas);

typedef enum { INTERP_NEAREST, INTERP_BILINEAR, INTERP_BICUBIC, INTERP_COUNT } InterpMode;
typedef struct { double m[9]; } Homography;

Homography homography_identity(void);
bool homography_is_identity(const Homography *h);
void homography_apply(const Homography *h, double x, double y, double *ox, double *oy);
double homography_w(const Homography *h, double x, double y);
Homography homography_mul(const Homography *a, const Homography *b);
bool homography_inverse(const Homography *h, Homography *out);
bool homography_rect_to_quad(const double r[4], const double quad[4][2], Homography *out);
bool homography_quad_to_rect(const double quad[4][2], double w, double h, Homography *out);
double homography_local_scale(const Homography *h, double x, double y);

bool warp_convex_quad(const double q[4][2]);
bool warp_convex_quad_any_winding(const double q[4][2]);
void warp_quad_size(const double q[4][2], double *ow, double *oh);
void warp_quad_free_size(const double q[4][2], double cx, double cy, double *ow, double *oh);
bool warp_output_bounds(Rect src_rect, const Homography *h, Rect *out);
bool warp_output_clipped(Rect src_rect, const Homography *h);

/* Warp Text presets (ops_warp.c), Photoshop's list in its order; NONE = 0 so a zeroed
 * TextData is unwarped. */
typedef enum {
	WARP_NONE = 0, WARP_ARC, WARP_ARC_LOWER, WARP_ARC_UPPER, WARP_ARCH, WARP_BULGE,
	WARP_SHELL_LOWER, WARP_SHELL_UPPER, WARP_FLAG, WARP_WAVE, WARP_FISH,
	WARP_RISE, WARP_FISHEYE, WARP_INFLATE, WARP_SQUEEZE, WARP_TWIST
} WarpKind;

/* Maps normalized (u, v) in [-1, 1] through the preset: Photoshop's Style plus Bend and the
 * horizontal / vertical distortion. */
void ops_warp_eval_preset(WarpKind kind, float bend, float h_dist, float v_dist, float u, float v, float *out_u, float *out_v);

/* ops_warp_style.c: Warp Text's styles as one Bezier patch over a box (PhotoCraft geom/warp.rs
 * StyleWarp). bend / distortions in -1..1. */
typedef struct { double g[4][4][2]; double ox, oy, sw, sh; } StyleWarp;
bool style_warp_init(StyleWarp *w, WarpKind style, double bend, double h_dist, double v_dist, bool vertical,
	double x0, double y0, double x1, double y1);
void style_warp_apply(const StyleWarp *w, double x, double y, double *ox, double *oy);
bool style_warp_invert(const StyleWarp *w, double x, double y, double *sx, double *sy, double uv[3]); /* uv: warm start, NULL ok */
void style_warp_bounds(const StyleWarp *w, double *x0, double *y0, double *x1, double *y1);

/* ops_puppet*.c: PhotoCraft ARAP Puppet Warp (puppet.rs) and 4x4 Bezier Mesh Warp. */
typedef enum { PUPPET_RIGID = 0, PUPPET_NORMAL = 1, PUPPET_DISTORT = 2 } PuppetMode;
typedef enum { PUPPET_DENSITY_FEWER = 0, PUPPET_DENSITY_NORMAL = 1, PUPPET_DENSITY_MORE = 2 } PuppetDensity;

typedef struct {
	double src_x, src_y;
	double dst_x, dst_y;
	bool has_rotate;
	double rotate_deg; /* degrees, fixed local rotation when has_rotate is true */
	int depth;         /* overlap draw order: higher draws on top */
} PuppetPin;

typedef struct {
	const PuppetPin *pins;
	int npins;
	PuppetMode mode;
	PuppetDensity density;
	double expansion;  /* -200..200 px, default 2.0 */
} PuppetWarpParams;

typedef struct {
	double (*verts)[2];
	int nverts;
	int (*tris)[3];
	int ntris;
	double spacing;
} PuppetMesh;

typedef struct PuppetSession PuppetSession;

PuppetMesh op_puppet_build_mesh(const Surface *src, Rect bounds, PuppetDensity density, double expansion);
void op_puppet_mesh_free(PuppetMesh *m);
bool op_puppet_warp_surface(const Surface *src, Rect bounds, const PuppetWarpParams *p, InterpMode interp,
	const Surface *mask, Surface *out_px, Surface *out_mask);
bool op_puppet_warp_with_mesh(const Surface *src, Rect bounds, const PuppetMesh *mesh,
	const double (*deformed)[2], InterpMode interp, Surface *out_px);
bool op_puppet_deform(const Surface *src, Rect bounds, const PuppetWarpParams *p, int iterations,
	PuppetMesh *out_mesh, double (**out_v)[2], int **out_order, double *out_energies);
Rect op_puppet_warp_layer(Document *d, Layer *l, const PuppetWarpParams *p, InterpMode interp);

/* Interactive Puppet Warp session: builds mesh once, solves ARAP warm-started on every pin move. */
PuppetSession *op_puppet_session_new(const Surface *src, Rect bounds, PuppetDensity density, double expansion);
void op_puppet_session_free(PuppetSession *ps);
const PuppetMesh *op_puppet_session_mesh(const PuppetSession *ps);
const double (*op_puppet_session_deformed(const PuppetSession *ps))[2];
const int *op_puppet_session_order(const PuppetSession *ps);
bool op_puppet_session_solve(PuppetSession *ps, const PuppetPin *pins, int npins, PuppetMode mode, int iterations);
void op_puppet_session_preview(const PuppetSession *ps, const float *src, int sw, int sh, double sx0, double sy0,
	float *dst, int dw, int dh, double dx0, double dy0, double scale);

void op_mesh_warp_preset_grid(WarpKind kind, float bend, float h_dist, float v_dist, Rect box, float cp[16][2]);
void op_mesh_warp_eval(const float cp[16][2], float u, float v, float *ox, float *oy);
void op_mesh_warp_buf(const float *src, int sw, int sh, float sx0, float sy0,
	float *dst, int dw, int dh, float dx0, float dy0, float scale, const float cp[16][2]);
Rect op_mesh_warp_layer(Document *d, Layer *l, const float cp[16][2]);

/* ops_mag_lasso.c: Magnetic Lasso multi-channel edge snapping and Livewire shortest-path trace. */
void op_mag_lasso_snap(const Document *d, const Layer *l, double x, double y,
	float width, float contrast, double *ox, double *oy);
int op_mag_lasso_trace(const Document *d, const Layer *l, double x0, double y0, double x1, double y1,
	float width, float contrast, float *out_xy, int max_pts);

/* dst must be uninitialised or freed. clip == NULL skips clipping. */
void op_warp_surface(Surface *dst, const Surface *src, Rect src_rect, const Homography *h, InterpMode interp);
/* The same for all of src's content, computed tile by tile when something reads it: always on the CPU, so a value can differ
 * from the GPU's by a rounding. Nothing of src that still waits is computed for it. */
void op_warp_surface_deferred(Surface *dst, const Surface *src, const Homography *h, InterpMode interp);
/* A mask: its default stays outside. And a plane that is only shown until the right one is built: nearest pixel. */
void op_warp_mask_deferred(Surface *s, const Homography *h, InterpMode interp);
void op_warp_plane_quick(Surface *s, const Homography *h);
void op_warp_surface_clipped(Surface *dst, const Surface *src, Rect src_rect, const Homography *h, InterpMode interp, Rect clip);
void op_warp_surface_clipped_for_crop(Surface *dst, const Surface *src, Rect src_rect, const Homography *h, InterpMode interp, Rect clip);
void op_warp_surface_clipped_for_crop_in_canvas(Surface *dst, const Surface *src, Rect src_rect, const Homography *h, InterpMode interp, Rect clip, Rect canvas);

typedef struct {
	double points[4][2];
	double planes[4][3];
	Rect bounds;
	double lo[2], hi[2];
	double inverse_area;
	bool axis_aligned;
	size_t samples;
} CropBilinearPlan;

int op_crop_bilinear_plan(const Homography *inv, int x, int y, Rect src, CropBilinearPlan *plan);
bool op_crop_bilinear_sample(const CropBilinearPlan *plan, const Surface *src, Rect foot, const float *px,
	bool dense, int n, int a, double acc[MAX_CHANNELS]);

typedef enum {
	PAT_CHECKER = 0,
	PAT_DIAGONAL_STRIPES,
	PAT_DOTS,
	PAT_CROSSHATCH,
	PAT_BRICK,
	PAT_HEX_GRID,
	PAT_CUSTOM,
	PAT_COUNT
} PatternKind;

typedef struct {
	int w, h;
	uint8_t *rgba;
} PatternTile;

void op_pattern_generate(PatternKind kind, const PatternTile *custom, const float fg[4], const float bg[4], PatternTile *out);
void op_pattern_builtin_tile(PatternKind kind, const float fg[4], const float bg[4], uint8_t *rgba_2048, int *out_w, int *out_h);
void op_pattern_sample(const PatternTile *pat, float u, float v, float out[4]);
bool op_define_pattern(const Document *d, const Layer *l, Rect area, PatternTile *out);
void pattern_tile_free(PatternTile *t);
Rect op_fill_pattern(Document *d, Layer *l, const PatternTile *pat, float scale, float angle_deg, BlendMode mode, float opacity, bool preserve_alpha);

#define FX_GRAD_LUT_N 512
typedef struct { float rgba[FX_GRAD_LUT_N][4]; } FxGradLut;

void op_gradient_sample(const FxGradient *g, float t, float rgba[4]);
void op_gradient_lut_build(const FxGradient *g, FxGradLut *lut);
static inline void op_gradient_lut_sample(const FxGradLut *lut, float t, float rgba[4]) {
	float x = t > 0.0f ? (t < 1.0f ? t : 1.0f) * (float)(FX_GRAD_LUT_N - 1) : 0.0f; /* no number: 0 */
	int i = (int)x, j = i + 1 < FX_GRAD_LUT_N ? i + 1 : i;
	float f = x - (float)i;
	const float *a = lut->rgba[i], *b = lut->rgba[j];
	rgba[0] = a[0] + (b[0] - a[0]) * f;
	rgba[1] = a[1] + (b[1] - a[1]) * f;
	rgba[2] = a[2] + (b[2] - a[2]) * f;
	rgba[3] = a[3] + (b[3] - a[3]) * f;
}
float op_gradient_t(const FxGradient *g, float x, float y, Rect bounds);
void op_gradient_init_preset(FxGradient *g, int preset, const float fg[4], const float bg[4]);
void op_gradient_ensure_vec(FxGradient *g, Rect bounds);
int op_gradient_add_color_stop(FxGradient *g, float pos, const float rgb[3]);
int op_gradient_del_color_stop(FxGradient *g, int idx);
int op_gradient_add_alpha_stop(FxGradient *g, float pos, float alpha);
int op_gradient_del_alpha_stop(FxGradient *g, int idx);
int op_gradient_sort_color_stops(FxGradient *g, int track_idx);
int op_gradient_sort_alpha_stops(FxGradient *g, int track_idx);
void op_gradient_resolve_fg_bg(FxGradient *g, const float fg[3], const float bg[3]);

/* Destructive tone / color adjustments (ops_tone.c, FX9). */
typedef struct {
	float shadow_amount, shadow_tone, shadow_radius;
	float highlight_amount, highlight_tone, highlight_radius;
	float color, midtone, black_clip, white_clip;
} ShadowsHighlightsParams;

typedef struct {
	float radius, strength, gamma, exposure, detail;
	float shadow, highlight, vibrance, saturation;
} HdrToningParams;

typedef struct {
	float luminance, intensity, fade;
	bool neutralize;
	int source_layer; /* -1 = none (self), else layer index */
	bool use_sel_source, use_sel_target;
} MatchColorParams;

typedef struct {
	float color[3];
	float fuzziness;
	float hue, saturation, lightness;
	bool localized;
	float range, pick_x, pick_y;
} ReplaceColorParams;

ShadowsHighlightsParams op_shadows_highlights_default(void);
HdrToningParams op_hdr_toning_default(void);
MatchColorParams op_match_color_default(void);
ReplaceColorParams op_replace_color_default(void);

Rect op_shadows_highlights(Document *d, Layer *l, const ShadowsHighlightsParams *p);
Rect op_hdr_toning(Document *d, const HdrToningParams *p);
Rect op_match_color(Document *d, Layer *l, const MatchColorParams *p);
Rect op_replace_color(Document *d, Layer *l, const ReplaceColorParams *p);
Rect op_equalize(Document *d, Layer *l);

/* ops_color_grade.c: Copy Color Grade, Lab transfer, Match Palette, and Lab CDF Histogram Match. */
#define COLOR_GRADE_PALETTE_MAX 12
typedef enum { COLOR_MATCH_LAB_STATS = 0, COLOR_MATCH_PALETTE = 1, COLOR_MATCH_HISTOGRAM = 2 } ColorMatchMode;
typedef struct {
	bool valid;
	char source_name[96];
	double mean[3], std[3];
	float cdf[3][256];
	float palette_lab[COLOR_GRADE_PALETTE_MAX][3];
	float palette_rgb[COLOR_GRADE_PALETTE_MAX][3];
	int npalette;
} ColorGrade;

bool op_color_grade_extract_buf(const float *rgba, const float *mask, size_t n, const char *name, ColorGrade *out);
bool op_color_grade_extract_layer(const Document *d, const Layer *l, bool use_selection, ColorGrade *out);
Rect op_color_grade_apply(Document *d, Layer *l, const ColorGrade *grade, ColorMatchMode mode,
	float luminance, float intensity, float fade, float palette_smooth, bool neutralize);

typedef struct {
	float tolerance;
	bool anti_aliased;
	bool contiguous;
	bool all_layers;
} WandOptions;

/* The closed shape around a point, on all layers (ops_area.c). mask (grey, to be freed) and bounds: only when closed. */
typedef enum { AREA_OPEN, AREA_CLOSED, AREA_TOO_BIG } AreaFound;
typedef struct { float tolerance; int gap; bool soft; } AreaOptions; /* gap: px a line may be broken; soft: go under its edge */
AreaFound op_closed_area(const Document *d, const Layer *l, int x, int y, const AreaOptions *o, Surface *mask, Rect *bounds);
Rect op_magic_wand(Document *d, const Layer *l, int sx, int sy, const WandOptions *o, SelOp op);

void edt_2d(float *d, int w, int h);
Rect op_select_expand(Document *d, float radius);
Rect op_select_contract(Document *d, float radius, bool canvas_bounds);
Rect op_select_border(Document *d, float width);
Rect op_select_smooth(Document *d, float radius);
Rect op_select_feather(Document *d, float radius, bool canvas_bounds);
Rect op_select_grow(Document *d, const Layer *l, float tolerance, bool all_layers);
Rect op_select_similar(Document *d, const Layer *l, float tolerance, bool all_layers);

typedef enum {
	CR_SAMPLED = 0,
	CR_REDS, CR_YELLOWS, CR_GREENS, CR_CYANS, CR_BLUES, CR_MAGENTAS,
	CR_HIGHLIGHTS, CR_MIDTONES, CR_SHADOWS,
	CR_OUT_OF_GAMUT, CR_SKIN_TONES
} ColorRangeKind;

#define CR_MAX_SAMPLES 16

typedef struct {
	float rgb[3];
	float x, y;
} ColorRangeSample;

typedef struct {
	ColorRangeKind kind;
	float sampled_rgb[3];
	float fuzziness;
	bool localized;
	float range;
	bool invert;
	ColorRangeSample samples[CR_MAX_SAMPLES];
	int nsamples;
	/* Photoshop's model (ported from PhotoCraft, ops_select.c): the sampled colours span a box in
	 * CIE Lab D50 (L 0..100, a/b about -128..127); inside it a pixel is fully selected, outside it
	 * fades over Fuzziness. The dialog keeps the box (Shift grows it, Alt reshapes it with
	 * op_color_range_subtract); without one it is the samples' min/max. */
	bool has_box;
	float box_lo[3], box_hi[3];
	bool prepared; /* op_color_range_prepare filled sample_lab (and the box when !has_box) */
	float sample_lab[CR_MAX_SAMPLES][3];
} ColorRangeOptions;

void op_color_range_lab(const float rgb[3], float lab[3]);
void op_color_range_prepare(ColorRangeOptions *o);
void op_color_range_subtract(float lo[3], float hi[3], const float lab[3], float fuzziness);
float op_color_range_coverage(const float lab[3], const float lo[3], const float hi[3], float fuzziness); /* 8-bit Lab grid */
float op_color_range_pixel(const uint8_t p[4], float px, float py, int w, int h, const ColorRangeOptions *o);
Rect op_color_range(Document *d, const Layer *l, const ColorRangeOptions *o, SelOp op);
Rect sel_work_rect(const Document *d, int pad); /* the selection and pad pixels around it, inside the canvas */
Rect op_stroke_selection(Document *d, Layer *l, float width, int position, const float rgba[4], BlendMode mode, float opacity, bool preserve_alpha);
Rect op_quick_select(Document *d, const Layer *l, const float *pts, int npts, float size, bool all_layers, SelOp op);

typedef struct {
	float radius;          /* 0..64 px */
	bool smart_radius;
	float smooth;          /* 0..100 */
	float feather;         /* 0..250 px */
	float contrast;        /* 0..100 */
	float shift_edge;      /* -100..100 */
	bool decontaminate;
	float decontam_amount; /* 0..100 */
} RefineParams;

void ops_refine_mask(const uint8_t *guide_rgba, float *alpha, int w, int h, const RefineParams *p);
void ops_decontaminate_rgba(uint8_t *rgba, const float *alpha, int w, int h, float amount_pct);
void ops_ai_refine_edge(const float *rgb3, const float *logits, const uint8_t *bin,
	float *out_mask, int w, int h, int rx0, int ry0, int rx1, int ry1, int radius);

/* ops_stack.c: Smart Object stack modes over N aligned RGBA float images, in menu order. */
typedef enum {
	STACK_MEAN = 0, STACK_MEDIAN, STACK_MIN, STACK_MAX, STACK_RANGE,
	STACK_SUM, STACK_VARIANCE, STACK_STDDEV, STACK_ENTROPY, STACK_SKEWNESS, STACK_KURTOSIS
} StackModeKind;
void ops_stack_mode_rgba(const float *const *inputs, int n_inputs, size_t npixels, StackModeKind kind, float *out);

/* ops_boundary.c: sparse tiled boundary extraction for marching ants (GIMP gimpboundary idea). */
typedef struct { int32_t x0, y0, x1, y1; } BoundarySeg;
typedef struct { BoundarySeg *segs; int n, cap; } BoundaryList;
void boundary_free(BoundaryList *b);
void op_extract_mask_boundary(const Surface *mask, Rect clip, uint8_t thresh, BoundaryList *out);

#endif
