/* Document model (port of the parts of photocraft-doc this build uses): a bottom-to-top layer
 * list, per-layer blend/opacity/fill/locks/clipping, and the selection as a grayscale coverage
 * surface. Pure data; a snapshot (doc_clone) shares every tile. */
#ifndef PC_DOC_H
#define PC_DOC_H

#include "raster.h"
#include "adjust.h"

/* LayerContent kinds of photocraft-doc. Raster and Adjustment are implemented in this port; the
 * rest of the enum is kept so the model does not assume "a layer is a pixel buffer". */
typedef enum { LAYER_RASTER, LAYER_GROUP, LAYER_ADJUSTMENT, LAYER_FILL, LAYER_TEXT, LAYER_SHAPE, LAYER_SMART } LayerKind;
typedef enum { FILL_SOLID = 0, FILL_GRADIENT = 1, FILL_PATTERN = 2 } FillKind;

typedef struct {
	bool transparent; /* Lock transparent pixels */
	bool pixels;      /* Lock image pixels */
	bool position;    /* Lock position */
	bool all;
} Locks;

/* Layer styles (Photoshop lfx2 / lrFX and the Layer Style dialog). */
typedef enum {
	FX_DROP_SHADOW, FX_INNER_SHADOW, FX_OUTER_GLOW, FX_INNER_GLOW,
	FX_COLOR_OVERLAY, FX_GRADIENT_OVERLAY, FX_PATTERN_OVERLAY, FX_STROKE, FX_SATIN, FX_BEVEL,
	FX_KIND_COUNT
} FxKind;

typedef enum { FX_STROKE_OUTSIDE, FX_STROKE_INSIDE, FX_STROKE_CENTER } FxStrokePos;
typedef enum { FX_BEVEL_INNER, FX_BEVEL_OUTER, FX_BEVEL_EMBOSS, FX_BEVEL_PILLOW } FxBevelStyle;
typedef enum { FX_TECH_SMOOTH, FX_TECH_CHISEL_HARD, FX_TECH_CHISEL_SOFT } FxBevelTech;
typedef enum { FX_GRAD_LINEAR, FX_GRAD_RADIAL, FX_GRAD_ANGLE, FX_GRAD_REFLECTED, FX_GRAD_DIAMOND } FxGradStyle;

#define FX_MAX_EFFECTS 16
#define FX_MAX_STOPS 8
#define FX_MAX_POINTS 16
#define FX_MAX_LAYERS 20
#define SMART_MAX_FILTERS 8
#define SMART_PARAM_BYTES 384

typedef struct {
	int n; float in[FX_MAX_POINTS], out[FX_MAX_POINTS];
} FxContour;

typedef struct {
	int kind;           /* FilterKind */
	bool enabled;
	float opacity;      /* 0..1 */
	BlendMode blend;
	char name[48];
	uint8_t params[SMART_PARAM_BYTES]; /* FilterExParams raw bytes */
} SmartFilterEntry;

typedef struct {
	volatile long refs;
	Surface source;     /* original un-transformed, un-filtered source pixels in (0..src_w, 0..src_h) */
	int src_w, src_h;
	double quad[4][2];  /* TL, TR, BR, BL in document pixel coords */
	int n_filters;
	SmartFilterEntry filters[SMART_MAX_FILTERS];
	bool filters_enabled;
	bool filters_expanded;
	Surface filter_mask;
	bool has_filter_mask;
	bool filter_mask_enabled;
	uint8_t *raw;
	size_t raw_len;
	char ext[16];
} SmartData;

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
	bool enabled;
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
	float depth;        /* 0..10: Photoshop's depth / 100 */
	float soften, altitude;
	float hi_rgb[3], sh_rgb[3];
	int hi_blend, sh_blend;
	float hi_opacity, sh_opacity;
	FxContour gloss;
	bool use_global_light;
	int fill_type;      /* stroke: 0 = Color, 1 = Gradient, 2 = Pattern */
	int pat_kind;
	float pat_scale, pat_angle;
	bool bevel_tex;
	int tex_pat;
	float tex_scale, tex_depth;
	bool tex_invert;
} FxEffect;

typedef struct {
	bool on;            /* the master "Layer Effects" switch */
	int n;
	FxEffect e[FX_MAX_EFFECTS];
} Fx;

typedef struct {
	Surface pixels;
	BlendMode blend;
	float opacity;      /* the effect's own opacity (0..1); multiplied by layer->opacity at compose time */
} FxPlane;

typedef struct {
	FxPlane ext[FX_MAX_LAYERS];
	int next;
	FxPlane over[FX_MAX_LAYERS];
	int nover;
} FxStack;

typedef struct Layer {
	uint64_t id;
	char name[96];
	bool visible;
	Locks locks;
	BlendMode blend;
	float opacity;      /* applies to content and effects */
	float fill_opacity; /* applies to content only */
	bool clipped;       /* clipping mask onto the layer below */
	bool is_background;
	LayerKind kind;
	Adjust adjust;      /* LAYER_ADJUSTMENT: what the layer does to the stack below it */
	FillKind fill_kind; /* LAYER_FILL (FX10): 0=Solid Color, 1=Gradient, 2=Pattern */
	float fill_rgb[4];
	FxGradient fill_grad;
	int fill_pat_kind;
	float fill_pat_scale, fill_pat_angle;
	float fill_pat_fg[4], fill_pat_bg[4];
	Fx *fx;             /* layer style parameters (NULL when the layer has no style) */
	bool fx_expanded;   /* whether the layer's Effects sub-rows are expanded in the Layers panel */
	FxStack *fx_stack;  /* prebuilt effect surfaces behind/over the layer's pixels (NULL when none) */
	SmartData *smart;   /* EN4: refcounted CoW Smart Object data (NULL unless LAYER_SMART) */
	Surface pixels;
	Surface mask;       /* layer mask: Gray U8 coverage in the layer's own pixel space, 1 = shown */
	bool has_mask;
	bool mask_enabled;
	uint64_t parent_id; /* 0 = top level, else id of enclosing LAYER_GROUP */
	bool expanded;      /* LAYER_GROUP: expanded in Layers panel */
	int knockout;       /* 0 = None, 1 = Shallow, 2 = Deep */
	bool blend_interior;
	bool blend_clipped;
	bool trans_shapes;
	bool mask_hides_fx;
	uint8_t blend_if[4][8]; /* [Gray,R,G,B][this b0,b1,w0,w1, under b0,b1,w0,w1] */
	int ox, oy;         /* Move Tool drag in progress: pixels are shown shifted by (ox, oy) and
	                     * translated for real on release. 0 at every other time. */
} Layer;

#define MAX_ALPHA_CHANNELS 16

typedef struct {
	char name[96];
	bool visible;
	float color[4];
	Surface data; /* Gray U8 */
} AlphaChannel;

typedef struct Document {
	uint64_t id;
	char name[260];
	wchar_t path[520];
	int w, h;
	float dpi;
	ColorMode mode;
	SampleType depth;
	Layer *layers; /* bottom-to-top */
	int nlayers, cap;
	int active;
	bool has_selection;
	Surface selection; /* Gray U8, 0 outside */
	bool has_prev_selection;
	Surface prev_selection;
	AlphaChannel channels[MAX_ALPHA_CHANNELS];
	int nchannels;
	float global_light_angle;
	float global_light_altitude;
} Document;

uint64_t next_id(void);
PixelFormat doc_layer_format(const Document *d);
Rect doc_bounds(const Document *d);

Document *doc_new(int w, int h, ColorMode mode, SampleType depth, const float background_rgba[4], const char *name);
Document *doc_clone(const Document *d);  /* snapshot: shares all tiles */
void doc_free(Document *d);

void layer_init(Layer *l, const Document *d, const char *name);
void layer_free(Layer *l);
void layer_clone(Layer *dst, const Layer *src);
void fx_stack_free(FxStack *st);
void fx_stack_clone(FxStack *dst, const FxStack *src);
Fx *layer_fx_mut(Layer *l);
FxStack *layer_fx_stack_mut(Layer *l);
void layer_fx_drop(Layer *l);
SmartData *smart_retain(SmartData *s);
void smart_release(SmartData *s);
SmartData *layer_smart_mut(Layer *l);
bool doc_layer_init_smart(const Document *d, Layer *l);
Rect layer_fx_bounds(const Layer *l);
Rect layer_tile_bounds(const Layer *l);
bool fx_equal(const Fx *a, const Fx *b);

Layer *doc_active(Document *d);
int doc_insert_layer(Document *d, int index, const Layer *l); /* takes ownership of l's contents */
void doc_remove_layer(Document *d, int index);
void doc_move_layer(Document *d, int from, int to);
void doc_unique_layer_name(const Document *d, const char *base, char *out, size_t cap);

bool layer_pixels_locked(const Layer *l);
bool layer_alpha_locked(const Layer *l);

int doc_add_channel(Document *d, const char *name, const Surface *src);
void doc_remove_channel(Document *d, int idx);

int doc_find_layer_by_id(const Document *d, uint64_t id);
int doc_layer_depth(const Document *d, int idx);
bool doc_is_descendant(const Document *d, int idx, uint64_t group_id);
bool doc_layer_ancestors_visible(const Document *d, int idx);
bool doc_has_groups(const Document *d);
bool layer_blend_if_is_default(const Layer *l);

#endif
