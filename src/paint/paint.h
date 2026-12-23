/* Brush engine (port of the round-tip core of photocraft-paint).
 *
 * Dabs composite with "build-up up to stroke opacity" semantics: within one stroke, coverage
 * accumulates with flow towards each dab's opacity ceiling (c <- c + v*(ceil - c)), and the stroke
 * composites once at the stroke opacity over the layer as it was before the stroke. */
#ifndef PC_PAINT_H
#define PC_PAINT_H

#include "doc.h"

typedef enum { ERASE_CLASSIC = 0, ERASE_FEATHER = 1, ERASE_BLEND = 2 } EraserKind;
typedef enum { BLEND_TONE_SHADOWS = 0, BLEND_TONE_HIGHLIGHTS = 1, BLEND_TONE_OFF = 2 } BlendEraseTone;

typedef struct {
	float size;      /* diameter in pixels */
	float hardness;  /* 0 soft .. 1 hard */
	float spacing;   /* fraction of the diameter */
	float opacity;   /* stroke ceiling */
	float flow;      /* per-dab build-up */
	bool pressure_size;
	bool pressure_opacity;
	float color[4];  /* straight RGBA */
	bool erase;
	bool aliased;    /* Pencil: coverage 0 or 1 on the pixel grid */
	BlendMode mode;
	float angle;       /* brush tip angle in degrees */
	float roundness;   /* 0.01..1.0 (0 treated as 1.0) */
	float size_jitter; /* 0..1 */
	float angle_jitter;/* 0..1 */
	float opacity_jitter; /* 0..1 */
	float flow_jitter;    /* 0..1 */
	bool pressure_flow;
	bool tilt_angle;
	bool rot_angle;
	float scatter;     /* 0..10 diameters */
	float smoothing;   /* 0..1 EMA pull-string */
	uint8_t eraser_kind;   /* EraserKind: 0 classic, 1 feather, 2 blend */
	uint8_t blend_tone;    /* BlendEraseTone: 0 shadows first, 1 highlights first, 2 off */
	float feather;         /* Feather Eraser: px each side (0..2500) */
	float breakup;         /* Feather Eraser: cloud noise on fade band (0..100%) */
	float blend_softness;  /* Blend Eraser: luminance transition softness (2..100%) */
	float blend_grain;     /* Blend Eraser: per-pixel threshold jitter (0..100%) */
} BrushSettings;

void brush_default(BrushSettings *b);

typedef struct { double x, y; float pressure; double time; float tilt_x, tilt_y, rotation; } StrokePoint;

void tip_shape(float radius, float hardness, float *core, float *shoulder);
float tip_coverage(float d, float radius, float hardness);
void grid_center(double x, double y, float diameter, float *cx, float *cy);

typedef enum { SYM_NONE = 0, SYM_MIRROR_X = 1, SYM_MIRROR_Y = 2, SYM_MIRROR_XY = 3, SYM_MANDALA = 4 } SymmetryMode;

typedef struct {
	SymmetryMode mode;
	double cx, cy;
	int mandala_n;          /* 2..16 sectors */
	bool mandala_reflect;   /* kaleidoscope mirror within each sector */
} SymmetryConfig;

int paint_symmetry_points(const SymmetryConfig *sym, double x, double y, float rot,
                          double *out_x, double *out_y, float *out_rot, int cap);

#define COV_TILE 64

typedef struct {
	BrushSettings b;
	Surface pre;          /* the layer before the stroke (shares tiles) */
	const Surface *sel;   /* selection coverage, or NULL */
	bool lock_alpha;
	bool erase_to_color;  /* Background layer: the eraser paints the background colour */
	float erase_color[4];
	Rect clip;            /* document bounds */
	int ctw, cth;
	float **cov;          /* COV_TILE^2 tiles over clip, lazily allocated */
	struct CovSlab *slabs; /* of the Feather Eraser's sweep; a tile's others are with its state (late) */
	struct StrokeLate *late; /* the dabs so far and how far each tile has them (paint_late.c) */
	bool mini;           /* cov, clip and what is blended are the small copies: one pixel in 4 x 4 */
	Rect bounds;          /* everything painted so far */
	StrokePoint last, prev_pt;
	bool has_last, has_prev;
	double carry;         /* path distance to the next dab */
	int ndabs;
	bool mask_mode;       /* the target is a layer mask: grayscale ink, no selection, no blend mode */
	double smooth_x, smooth_y;
	float smooth_pr;
	bool has_smooth;
	SymmetryConfig sym;
	Rect view; int step;  /* stroke_set_view; step 0: paint everything at once */
} StrokeRenderer;

void stroke_set_symmetry(StrokeRenderer *s, SymmetryConfig sym);

void stroke_begin(StrokeRenderer *s, const BrushSettings *b, const Surface *layer, const Surface *sel, Rect clip, bool lock_alpha);
/* A stroke into a layer mask: the brush colour's luminance is the ink (black hides, white reveals),
 * the eraser reveals, and there is no selection or blend mode (Photoshop's mask painting). */
void stroke_begin_mask(StrokeRenderer *s, const BrushSettings *b, const Surface *mask, const Surface *sel, Rect clip);
/* Adds a pointer sample, places the dabs it reaches, and repaints target from pre + coverage over
 * the damaged rect, which it returns. */
Rect stroke_add(StrokeRenderer *s, StrokePoint p, Surface *target);
void stroke_end(StrokeRenderer *s);
/* What the screen shows: view in canvas pixels (empty: everything), one pixel of it in step x step, 1 when the picture
 * needs them all. A big brush then paints these tiles at once; the others are computed when read, or by defer_fill. */
void stroke_set_view(StrokeRenderer *s, Rect view, int step);
/* Tiles were left to be computed; *minis: some of them were shown from small copies. Ask before stroke_end. */
bool stroke_left_tiles(const StrokeRenderer *s, bool *minis);

/* Retouch & Poisson kernels (src/paint_retouch.c) */
typedef enum { TONE_SHADOWS = 0, TONE_MIDTONES = 1, TONE_HIGHLIGHTS = 2 } ToneRange;

void poisson_solve_membrane(int w, int h, const uint8_t *unknown, float *v);
void poisson_seamless_clone(int w, int h, int ch, const float *src, const float *dst, const uint8_t *mask, float *out);
void poisson_membrane_fill(int w, int h, int ch, const float *img, const uint8_t *hole, float *out);

void retouch_dodge_burn(const float c[3], float e, ToneRange range, bool burn, bool protect_tones, float out[3]);
void retouch_sponge(const float c[3], float amount, bool saturate, bool vibrance, float out[3]);
void retouch_local_blur(const float *data, int w, int h, int x0, int y0, int x1, int y1, float sigma, float *out);
void retouch_local_sharpen(const float *data, int w, int h, int x0, int y0, int x1, int y1, float amount, bool protect_detail, float *out);

float paint_dab_reach(float diameter, float hardness);
float paint_dab_coverage(float dx, float dy, float diameter, float hardness, float roundness, float cos_a, float sin_a, bool ellip);
void paint_mix_premul(float *dst, const float *src, float k);

/* Fotox erasers (src/paint_erasers.c) */
float *paint_cov_tile(StrokeRenderer *s, int tx, int ty, bool create);
float paint_fotox_noise(int x, int y, uint32_t seed);
float paint_feather_tip(float d, float core_r, float soft_w, float eff_r, float eff_hard);
float paint_feather_reach(float core_d, float feather);
float paint_feather_erased(float k, float breakup_pct, float feather_px, int x, int y);
float paint_blend_erased(float k, float luma, uint8_t tone, float softness_pct, float grain_pct, int x, int y);
float paint_eraser_eval(const BrushSettings *b, float k, const float *rgb, float mask_v, bool is_mask, int x, int y);
Rect paint_feather_sweep_segment(StrokeRenderer *s, StrokePoint a, StrokePoint b);

#endif
