/* Photoshop layer effects (layer styles) read from a layer's `lfx2` / `lmfx` block (the descriptor
 * keys are the ones documented by psd-tools and ag-psd; the formulas are PhotoCraft's,
 * crates/io/src/effects_map.rs and crates/compose/src/effects) or from its legacy `lrFX` block.
 *
 * cphoto has no layer-style editor yet, so an effect is not a property of the document model: at
 * import each effect becomes a pixel layer of its own, placed under or over the layer it belongs
 * to, with the effect's blend mode and opacity (photoshop-order.c describes the stack). The
 * composite is then the engine's ordinary one, and the layers panel shows what was read. */
#ifndef PC_PSD_FX_H
#define PC_PSD_FX_H

#include "doc.h"
#include "psd.h"

typedef enum {
	FX_DROP_SHADOW, FX_INNER_SHADOW, FX_OUTER_GLOW, FX_INNER_GLOW,
	FX_COLOR_OVERLAY, FX_GRADIENT_OVERLAY, FX_STROKE, FX_SATIN, FX_BEVEL
} FxKind;

typedef enum { FX_STROKE_OUTSIDE, FX_STROKE_INSIDE, FX_STROKE_CENTER } FxStrokePos;
typedef enum { FX_BEVEL_INNER, FX_BEVEL_OUTER, FX_BEVEL_EMBOSS, FX_BEVEL_PILLOW } FxBevelStyle;
typedef enum { FX_TECH_SMOOTH, FX_TECH_CHISEL_HARD, FX_TECH_CHISEL_SOFT } FxBevelTech;
typedef enum { FX_GRAD_LINEAR, FX_GRAD_RADIAL, FX_GRAD_ANGLE, FX_GRAD_REFLECTED, FX_GRAD_DIAMOND } FxGradStyle;

#define FX_MAX_EFFECTS 8
#define FX_MAX_STOPS 8
#define FX_MAX_POINTS 16

typedef struct { int n; float in[FX_MAX_POINTS], out[FX_MAX_POINTS]; } FxContour;

typedef struct {
	int nc, na;
	float cat[FX_MAX_STOPS], crgb[FX_MAX_STOPS][3];
	float aat[FX_MAX_STOPS], aalpha[FX_MAX_STOPS];
	int style;
	float angle, scale;
	bool reverse, align;
} FxGradient;

typedef struct {
	FxKind kind;
	int blend;          /* BlendMode */
	float opacity;      /* 0..1 */
	float rgb[3];
	float angle, distance, spread, size, range, noise, jitter; /* px, and 0..1 for spread/range/noise */
	FxContour contour;
	bool from_center;   /* inner glow: source is the centre */
	int stroke_pos;
	bool invert;        /* satin */
	bool precise;       /* glow technique: Precise rather than Softer */
	bool has_grad;
	FxGradient grad;
	int bevel_style, tech;
	bool bevel_up;
	float depth;        /* 0..1: Photoshop's depth / 100 */
	float soften, altitude;
	float hi_rgb[3], sh_rgb[3];
	int hi_blend, sh_blend;
	float hi_opacity, sh_opacity;
	FxContour gloss;
} FxEffect;

typedef struct {
	bool on;            /* the master "Layer Effects" switch */
	int n;
	FxEffect e[FX_MAX_EFFECTS];
} Fx;

typedef struct {
	int applied;        /* effects turned into layers */
	int skipped;        /* effects cphoto cannot reproduce */
	char why[3][48];    /* distinct reasons, most frequent first */
	int why_n[3];
} FxStats;

/* Reads one layer's effects; false when the layer has none cphoto can show (fx is then empty). */
bool psd_fx_parse(const PsdLayer *pl, Fx *fx, FxStats *st);
/* The same for a layer whose only effects are a legacy `lrFX` block (Photoshop 5), which stores
 * the same six effects as fixed binary records instead of a descriptor. */
bool psd_fx_parse_legacy(const uint8_t *d, uint32_t len, Fx *fx, FxStats *st);
/* Counts one effect (or one failure) that this build cannot reproduce, with its reason. */
int fx_skipped_add(FxStats *st, const char *why);

/* The layers an effect stack becomes. `ext` goes below the layer, `over` above it; both are
 * bottom to top, and the caller inserts them itself (doc_insert_layer takes ownership). */
#define FX_MAX_LAYERS 20
typedef struct {
	Layer ext[FX_MAX_LAYERS];
	int next;
	Layer over[FX_MAX_LAYERS];
	int nover;
} FxStack;

bool psd_fx_build(const Layer *src, const Fx *fx, const Document *d, FxStack *st, FxStats *stats, char *err, size_t cap);
void psd_fx_stack_free(FxStack *st);

#endif
