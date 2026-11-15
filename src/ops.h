/* Pixel and selection operations (the photocraft-algo / engine pieces the essential tools need).
 * Every function edits the document in place and returns the damaged rect; the engine records
 * history around them. */
#ifndef PC_OPS_H
#define PC_OPS_H

#include "doc.h"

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
} GradientOptions;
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
void warp_quad_size(const double q[4][2], double *ow, double *oh);
void warp_quad_free_size(const double q[4][2], double cx, double cy, double *ow, double *oh);
bool warp_output_bounds(Rect src_rect, const Homography *h, Rect *out);
bool warp_output_clipped(Rect src_rect, const Homography *h);

/* dst must be uninitialised or freed. clip == NULL skips clipping. */
void op_warp_surface(Surface *dst, const Surface *src, Rect src_rect, const Homography *h, InterpMode interp);
void op_warp_surface_clipped(Surface *dst, const Surface *src, Rect src_rect, const Homography *h, InterpMode interp, Rect clip);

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
bool op_define_pattern(const Document *d, const Layer *l, Rect area, PatternTile *out);
void pattern_tile_free(PatternTile *t);
Rect op_fill_pattern(Document *d, Layer *l, const PatternTile *pat, float scale, float angle_deg, BlendMode mode, float opacity, bool preserve_alpha);

typedef struct {
	float tolerance;
	bool anti_aliased;
	bool contiguous;
	bool all_layers;
} WandOptions;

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

typedef struct {
	ColorRangeKind kind;
	float sampled_rgb[3];
	float fuzziness;
	bool localized;
	float range;
	bool invert;
} ColorRangeOptions;

Rect op_color_range(Document *d, const Layer *l, const ColorRangeOptions *o, SelOp op);
Rect op_stroke_selection(Document *d, Layer *l, float width, int position, const float rgba[4], BlendMode mode, float opacity, bool preserve_alpha);

#endif
