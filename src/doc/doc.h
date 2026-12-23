/* Document model (port of the parts of photocraft-doc this build uses): a bottom-to-top layer
 * list, per-layer blend/opacity/fill/locks/clipping, and the selection as a grayscale coverage
 * surface. Pure data; a snapshot (doc_clone) shares every tile. */
#ifndef PC_DOC_H
#define PC_DOC_H

#include "raster_defer.h"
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
typedef enum { FX_BEVEL_INNER, FX_BEVEL_OUTER, FX_BEVEL_EMBOSS, FX_BEVEL_PILLOW, FX_BEVEL_STROKE } FxBevelStyle;
typedef enum { FX_TECH_SMOOTH, FX_TECH_CHISEL_HARD, FX_TECH_CHISEL_SOFT } FxBevelTech;
typedef enum { FX_GRAD_LINEAR, FX_GRAD_RADIAL, FX_GRAD_ANGLE, FX_GRAD_REFLECTED, FX_GRAD_DIAMOND, FX_GRAD_SHAPE_BURST } FxGradStyle;

#define FX_MAX_EFFECTS 16
#define FX_MAX_STOPS 8
#define FX_MAX_POINTS 16
#define FX_MAX_LAYERS 20
#define FX_PAT_ID 48        /* a pattern's Photoshop id (a UUID) and its NUL */
#define SMART_MAX_FILTERS 8

/* A pattern stored with the document (PSD Patt block): straight RGBA8, shared by every snapshot
 * of the document (refs), never edited in place. Effects find it by id (FxEffect.pat_id). */
typedef struct {
	volatile long refs;
	char id[FX_PAT_ID];
	char name[64];
	int w, h;
	uint8_t *rgba;
} DocPattern;
#define SMART_PARAM_BYTES 384
#define SMART_RAW_MAX (1024LL << 20)

typedef struct {
	int n;
	float in[FX_MAX_POINTS], out[FX_MAX_POINTS];
	uint8_t corner[FX_MAX_POINTS]; /* 1 = sharp corner (PSD Cnty=false) */
	char name[32];                 /* preset name, e.g. "Gaussian", "Ring" */
} FxContour;

typedef struct {
	int kind;           /* FilterKind */
	bool enabled;
	float opacity;      /* 0..1 */
	BlendMode blend;
	char name[48];
	bool has_region;    /* optional crop region for this filter (GIMP filter_area) */
	Rect region;
	bool has_mask;      /* optional per-filter grayscale mask (GIMP GimpDrawableFilterMask) */
	bool mask_enabled;
	Surface mask;
	uint8_t params[SMART_PARAM_BYTES]; /* FilterExParams raw bytes */
} SmartFilterEntry;

typedef struct {
	volatile long refs;
	size_t len;
	uint8_t *data;
} SharedBuf;

typedef struct {
	volatile long refs;
	Surface source;     /* original un-transformed, un-filtered source pixels in (0..src_w, 0..src_h) */
	int src_w, src_h;
	double quad[4][2];  /* TL, TR, BR, BL in document pixel coords */
	int n_filters;
	SmartFilterEntry filters[SMART_MAX_FILTERS];
	bool filters_enabled;
	bool filters_expanded;
	bool filters_clipped; /* runtime: last build clipped at canvas edge or used a full-canvas filter */
	Surface filter_mask;
	bool has_filter_mask;
	bool filter_mask_enabled;
	SharedBuf *raw_buf;
	uint8_t *raw;
	size_t raw_len;
	char ext[16];
	int stack_mode;       /* .pcc 20: Layer > Smart Objects > Stack Mode, 0 = None, 1..11 the menu order */
	wchar_t link[260];    /* .pcc 20: Place Linked's file (empty = embedded) */
	uint64_t link_mtime;  /* runtime: the file time the pixels were last read at */
} SmartData;

typedef enum {
	GRAD_METHOD_CLASSIC = 0,
	GRAD_METHOD_PERCEPTUAL = 1,
	GRAD_METHOD_LINEAR = 2
} GradMethod;

enum { GRAD_STOP_USER = 0, GRAD_STOP_FG = 1, GRAD_STOP_BG = 2 };

typedef struct {
	int nc, na;
	float cat[FX_MAX_STOPS], crgb[FX_MAX_STOPS][3];
	float aat[FX_MAX_STOPS], aalpha[FX_MAX_STOPS];
	float cmid[FX_MAX_STOPS]; /* 0.05..0.95, Photoshop's range (0 -> default 0.50) between color stop i and i+1 */
	float amid[FX_MAX_STOPS]; /* 0.05..0.95, Photoshop's range (0 -> default 0.50) between opacity stop i and i+1 */
	uint8_t ckind[FX_MAX_STOPS]; /* GRAD_STOP_USER / FG / BG */
	int style;
	int method;               /* GradMethod: 0=Classic sRGB, 1=Perceptual/Oklab, 2=Linear */
	float smoothness;         /* 0.0..1.0 global smoothness curve */
	float angle, scale;
	bool reverse, align;
	bool dither;
	bool has_vec;             /* true when driven by explicit doc-space start->end vector */
	float x0, y0, x1, y1;
} FxGradient;

#define PATH_MAX_ANCHORS 192 /* a glyph contour runs 20-40 anchors: Type > Create Work Path needs room */
#define PATH_MAX_SUBPATHS 48
#define DOC_MAX_PATHS 16

typedef struct {
	float ax, ay;
	float ix, iy;
	float ox, oy;
	bool has_in, has_out, smooth;
} PathAnchor;

/* How a subpath folds into the ones before it (PhotoCraft doc/src/vector.rs PathOp). JOIN = 0 is
 * part of the previous shape component (filled together with it), so a zeroed path is one
 * component filled even-odd: exactly how every path drew before .pcc 20. The first subpath
 * always acts as COMBINE (vector.rs Path::effective_op). */
typedef enum { PATH_OP_JOIN = 0, PATH_OP_COMBINE, PATH_OP_SUBTRACT, PATH_OP_INTERSECT, PATH_OP_EXCLUDE } PathOp;
typedef enum { PATH_FILL_EVEN_ODD = 0, PATH_FILL_NONZERO } PathFillRule;

typedef struct {
	int n;
	PathAnchor pts[PATH_MAX_ANCHORS];
	bool closed;
	uint8_t op; /* PathOp */
} PathSubpath;

/* Large (about 260 KB): always on the heap, never a local. */
typedef struct {
	volatile long refs;
	char name[64];
	uint8_t fill_rule; /* PathFillRule */
	int nsub;
	PathSubpath subs[PATH_MAX_SUBPATHS];
} PathData;

typedef struct {
	uint32_t start, end; /* UTF-8 byte offsets into TextData.text */
	char font_family[64];
	float font_size;     /* pt */
	bool bold, italic, underline, strikethrough;
	float tracking;      /* 1/1000 em */
	float color[4];
} TextRun;

typedef struct {
	uint32_t start, end; /* UTF-8 byte offsets of paragraph (excluding '\n') */
	int align;           /* 0=Left, 1=Center, 2=Right */
	float space_before;  /* pt */
	float space_after;   /* pt */
	float leading;       /* 1.2 default multiplier */
	uint8_t bullet_level;/* 0=none, 1..4=indent level */
} TextPara;

typedef struct {
	volatile long refs;
	char *text;          /* heap UTF-8 plain text (NUL-terminated, never NULL after init) */
	size_t text_len, text_cap;
	TextRun *runs;
	int nruns, cap_runs;
	TextPara *paras;
	int nparas, cap_paras;
	char font_family[64];
	float font_size;
	bool bold, italic, underline, strikethrough;
	int align;          /* 0=Left, 1=Center, 2=Right */
	float tracking;     /* 0 default */
	float leading;      /* 1.2 default */
	float color[4];
	double x, y;
	float wrap_width;   /* 0=point text (auto width), >0=box wrap width in doc px */
	bool vertical;
	/* Warp Text: 0 = none, else the WarpKind in ops.h plus one (ops_warp.c presets). The text stays
	 * editable; layer_text_rebuild warps the rasterised glyphs. */
	int warp_style;
	float warp_bend, warp_h, warp_v;
	double mat[4];      /* 2x2 linear transform [a, b, c, d] around (x, y); identity {1,0,0,1} */
	bool has_persp;     /* true when projective warp persp[9] is active over rasterized text */
	double persp[9];
} TextData;

typedef enum {
	SHAPE_RECT, SHAPE_ELLIPSE, SHAPE_TRIANGLE, SHAPE_POLYGON, SHAPE_STAR, SHAPE_LINE, SHAPE_CUSTOM,
	SHAPE_FLOWER, SHAPE_RING, SHAPE_SPIRAL, SHAPE_WAVE /* sides: petals, unused, turns, waves; inner_ratio: how deep, the hole, where it starts, unused */
} ShapeKind;
#define SHAPE_IS_OPEN(k) ((k) == SHAPE_LINE || (k) == SHAPE_SPIRAL || (k) == SHAPE_WAVE)
#define VEC_MAX_ITEMS 256 /* shapes in one Vector layer */

typedef struct ShapeData {
	volatile long refs;
	ShapeKind kind;
	float x, y, w, h;
	int sides;
	float corner_r;
	float inner_ratio;
	int fill_kind;      /* 0=None, 1=Solid, 2=Gradient */
	float fill_rgb[4];
	FxGradient fill_grad;
	int stroke_kind;    /* 0=None, 1=Solid, 2=Gradient (stroke_grad) */
	float stroke_rgb[4];
	float stroke_width;
	int stroke_align;   /* 0=Center, 1=Inside, 2=Outside */
	float line_x0, line_y0, line_x1, line_y1;
	PathData *custom_path;
	uint64_t whole_ver; /* version of the layer's pixels that hold all of the shape, also past the canvas; 0: unknown. Not saved. */
	/* from here on saved on their own, only where they are used (io_shape.c) */
	float rot;          /* radians, around the middle of x, y, w, h */
	bool stroke_along;  /* the outline's gradient follows the line instead of crossing the shape */
	FxGradient stroke_grad;
	/* A Vector layer: the shapes over this one, each with its own fill and outline. They have none themselves. */
	struct ShapeData **more;
	int nmore;
} ShapeData;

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
	/* A pattern from the document's store (PSD import), by id; "" paints pat_kind / tex_pat's
	 * built-in tile instead. Link with Layer tiles from the effects reference point, else from the
	 * canvas origin; the phase offsets that origin (photocraft-compose pattern.rs Placement). */
	char pat_id[FX_PAT_ID];
	bool pat_link;
	float pat_phase[2];
	char tex_id[FX_PAT_ID];
	bool tex_link;
	float tex_phase[2];
	bool knocks_out;    /* Drop Shadow: Layer Knocks Out Drop Shadow (PSD layerConceals) */
	bool anti_alias;    /* Shadow / Glow / Satin: Anti-aliased contour (PSD AntA) */
} FxEffect;

typedef struct {
	volatile long refs;
	bool on;            /* the master "Layer Effects" switch */
	int n;
	FxEffect e[FX_MAX_EFFECTS];
	bool has_ref;       /* PSD fxrp: where linked patterns tile from; else the layer's top-left */
	double ref[2];
} Fx;

typedef struct {
	Surface pixels;
	BlendMode blend;
	float opacity;      /* the effect's own opacity (0..1); multiplied by layer->opacity at compose time */
	bool shades_composite; /* Emboss / Pillow Emboss: shades the composited layer, in and out of its shape */
	bool is_solid;      /* pixels holds 1-channel PF_GRAY8 coverage; colour is solid_rgb */
	bool no_pixels;     /* Color Overlay on Normal layer: no tiles allocated, uses solid_rgb over shape */
	bool in_interior_group; /* Overlays, Satin, Inner Glow (affected by blend_interior + fill) */
	float solid_rgb[3];
} FxPlane;

typedef struct {
	volatile long refs;
	FxPlane ext[FX_MAX_LAYERS];
	int next;
	FxPlane over[FX_MAX_LAYERS];
	int nover;
	bool stale;   /* runtime: shown until the background has built the right ones (engine_fx_later.h) */
	bool clipped; /* runtime: built planes clipped at canvas+margin or used canvas-anchored pattern/gradient */
} FxStack;

typedef struct Layer Layer;
typedef struct LayerLazy {
	volatile long refs;
	volatile long reported;
	bool (*decode)(Layer *l, void *ctx);
	void (*close_handle)(void *ctx);
	void (*free_ctx)(void *ctx);
	void *ctx;
	Rect bounds;
	bool has_bounds;
	PlatRw share_lock;
	Surface px, mask;   /* what the first of several holders loaded (layer_lazy_share) */
	bool shared, shared_mask;
} LayerLazy;

typedef enum {
	LCOLOR_NONE = 0, LCOLOR_RED, LCOLOR_ORANGE, LCOLOR_YELLOW,
	LCOLOR_GREEN, LCOLOR_BLUE, LCOLOR_VIOLET, LCOLOR_GRAY, LCOLOR_COUNT
} LayerColorTag;

typedef struct {
	bool active;
	double m[9], inv[9];
	float front;
	int interp;
	Rect src_bb, dst_bb;
	uint64_t rev;
} LayerXf;

typedef struct LayerRecipe LayerRecipe;

struct Layer {
	volatile long refs;
	uint64_t id;
	uint64_t gen;       /* C0: bumped on init, doc_layer_mut, and doc_insert_layer */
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
	bool fill_pat_link; /* pattern fill: Link With Layer */
	float fill_inv[9];  /* fill content: document -> fill-space homography */
	Fx *fx;             /* layer style parameters (NULL when the layer has no style) */
	bool fx_expanded;   /* whether the layer's Effects sub-rows are expanded in the Layers panel */
	bool fx_dirty;      /* true when FX rebuild was deferred because layer was hidden or 0% opacity */
	bool smart_dirty;   /* true when Smart Object rebuild was deferred while hidden or 0% opacity */
	bool fx_skipped;    /* true when FX build was skipped (e.g. >1 GB working buffer cap) */
	FxStack *fx_stack;  /* prebuilt effect surfaces behind/over the layer's pixels (NULL when none) */
	SmartData *smart;   /* EN4: refcounted CoW Smart Object data (NULL unless LAYER_SMART) */
	TextData *text;     /* TO7: refcounted CoW Type data (NULL unless LAYER_TEXT) */
	ShapeData *shape;   /* TO8: refcounted CoW Shape data (NULL unless LAYER_SHAPE) */
	Surface pixels;
	Surface mask;       /* layer mask: Gray U8 coverage in the layer's own pixel space, 1 = shown */
	bool has_mask;
	bool mask_enabled;
	uint64_t parent_id; /* 0 = top level, else id of enclosing LAYER_GROUP */
	bool expanded;      /* LAYER_GROUP: expanded in Layers panel */
	bool selected;      /* one of several selected layers; read through layer_is_selected (engine_group.c) */
	uint8_t color_tag;  /* LayerColorTag: visual color label in the Layers panel */
	int knockout;       /* 0 = None, 1 = Shallow, 2 = Deep */
	bool blend_interior;
	bool blend_clipped;
	bool trans_shapes;
	bool mask_hides_fx;
	uint8_t blend_if[4][8]; /* [Gray,R,G,B][this b0,b1,w0,w1, under b0,b1,w0,w1] */
	int ox, oy;         /* Move Tool drag in progress: pixels are shown shifted by (ox, oy) and
	                     * translated for real on release. 0 at every other time. */
	LayerXf xf;         /* S2: live homography transform (active while dragging or baking) */
	LayerLazy *lazy;    /* Step 6: lazy PSB backing store decode (NULL when eager or decoded) */
	volatile long lazy_state; /* 0 = unloaded, 1 = loading, 2 = loaded, 3 = failed */
	LayerRecipe *volatile recipe; /* how the card can draw the last commands before their pixels are computed (doc_recipe.h) */
	volatile long approx_shown;   /* the view was drawn from something else than the real pixels */
};

/* True when a fill layer's content follows its layer mask (Gradient: Align With Layer,
 * Pattern: Link With Layer). Solid Color content is uniform, so it never needs geometry. */
static inline bool layer_fill_content_linked(const Layer *l) {
	if (!l || l->kind != LAYER_FILL || l->fill_kind == FILL_SOLID) return false;
	return l->fill_kind == FILL_GRADIENT ? l->fill_grad.align : l->fill_pat_link;
}

LayerLazy *layer_lazy_retain(LayerLazy *lz);
void layer_lazy_release(LayerLazy *lz);
void layer_ensure_loaded_slow(Layer *l);
bool layer_retry_load(Layer *l);
void layer_lazy_note_failure(Layer *l);
bool layer_lazy_take(Layer *l);
void layer_lazy_share(Layer *l);
bool layer_is_pending(const Layer *l); /* its pixels are still only in the file */
/* Flip or quarter-turn a pending layer without loading it: it is loaded, then moved, when first read.
 * False: it is not pending any more (or its file could not be read): move its pixels instead. */
bool layer_lazy_map(Layer *l, PixMap m, const Rect *clip);
typedef void (*LazyThen)(Layer *l, void *arg);
bool layer_lazy_then(Layer *l, LazyThen fn, void *arg, Rect bounds); /* doc_reclaim.c */
bool layer_lazy_take_failure(char *name, size_t cap);
typedef bool (*DocLazyBatchFn)(Layer *const *layers, int count, bool retry_failed, bool low_prio);
void doc_set_lazy_batch_fn(DocLazyBatchFn fn);
bool doc_load_layers_batch(Layer *const *layers, int count, bool retry_failed, bool low_prio);
static inline void layer_ensure_loaded(const Layer *l) {
	if (l && l->lazy && l->lazy_state != 2 && l->lazy_state != 3) layer_ensure_loaded_slow((Layer *)l);
}

#define MAX_ALPHA_CHANNELS 16

typedef struct {
	char name[96];
	bool visible;
	float color[4];
	Surface data; /* Gray U8 */
} AlphaChannel;

typedef struct {
	volatile long refs;
	int w, h;
	uint8_t *rgba; /* premultiplied RGBA8 flattened preview */
} DocPreview;

DocPreview *doc_preview_retain(DocPreview *p);
void doc_preview_release(DocPreview *p);

enum {
	HOT_VISIBLE = 1u << 0, HOT_CLIPPED = 1u << 1, HOT_LOCKED = 1u << 2, HOT_HAS_MASK = 1u << 3,
	HOT_HAS_FX = 1u << 4, HOT_SELECTED = 1u << 5, HOT_ANC_VIS = 1u << 6, HOT_BIF_DEF = 1u << 7
};

typedef struct {
	uint64_t id;          /*  0 */
	uint64_t gen;         /*  8 */
	int32_t parent_idx;   /* 16: parent index in d->layers, or -1 */
	int32_t ox, oy;       /* 20, 24 */
	int32_t tile_count;   /* 28 */
	float eff_opacity;    /* 32: opacity * fill_opacity */
	uint16_t flags;       /* 36: HOT_* */
	uint8_t kind;         /* 38: LayerKind */
	uint8_t blend;        /* 39: BlendMode */
	uint8_t depth;        /* 40: group nesting depth */
	uint8_t knockout;     /* 41 */
	uint8_t pad[2];       /* 42..43 */
	int32_t pad1;         /* 44..47 */
	uint64_t sub_ver;     /* 48..55: subtree content version (bumped on self or descendant mutation) */
	int32_t pad2[2];      /* 56..63: 64 bytes total */
} HotLayer;

typedef struct DocHotTable {
	HotLayer *rows;
	int *id_ht;
	uint8_t *dirty;   /* rows handed out by doc_layer_mut since the last settle (dedupe for dlist) */
	int *dlist, nd;   /* those rows: re-read on every query until doc_hot_settle */
	uint32_t id_mask;
	int nlayers, cap, nselected_flag;
	bool has_groups;
	uint64_t rev, topo_rev;
} DocHotTable;

typedef struct DocKidTree {
	volatile long refs;
	uint64_t doc_id, topo_rev, parent_rev, struct_rev;
	int n, cap;
	int *start, *list;
} DocKidTree;

/* Refcounted copy-on-write layer array shared by document snapshots. Each list owns one
 * reference to every layer in it; d->layers points at items and stays in sync. */
typedef struct LayerList {
	volatile long refs;
	int cap;
	const Layer **items;
} LayerList;

typedef struct Document {
	uint64_t id;
	char name[260];
	wchar_t path[520];
	int w, h;
	float dpi;
	ColorMode mode;
	SampleType depth;
	const Layer **layers; /* bottom-to-top, refcounted CoW; equals llist->items */
	LayerList *llist;     /* shared layer array; NULL only in stack copies without one */
	int nlayers, cap;
	uint64_t struct_rev;  /* P0.5: bumped on insert, remove, move, and layer mutation */
	uint64_t topo_rev;    /* bumped on insert, remove, move and direct layer-array changes */
	uint64_t parent_rev;  /* T4: bumped whenever any layer's parent_id changes */
	DocHotTable *hot;     /* X1: lazy 64-byte SoA hot layer table patched on property edits */
	volatile long hot_lock;
	DocKidTree *kids;     /* T4: shared CSR child index keyed on (topo_rev, parent_rev) */
	volatile long kids_lock;
	int active;
	/* The id of the active layer the Layer.selected flags were set with: when anything makes another
	 * layer active, the flags no longer count and the selection is the active layer alone. */
	uint64_t multi_owner;
	bool has_selection;
	Surface selection; /* Gray U8, 0 outside */
	bool has_prev_selection;
	Surface prev_selection;
	AlphaChannel channels[MAX_ALPHA_CHANNELS];
	int nchannels;
	PathData *paths[DOC_MAX_PATHS];
	int npaths, active_path;
	float global_light_angle;
	float global_light_altitude;
	DocPattern **patterns; /* shared with snapshots: doc_clone retains, doc_free releases */
	int npatterns;
	SharedBuf *icc_buf;
	uint8_t *icc_data;
	size_t icc_size;
	char icc_name[64];
	DocPreview *preview;
} Document;

uint64_t next_id(void);
PixelFormat doc_layer_format(const Document *d);
Rect doc_bounds(const Document *d);

Document *doc_new(int w, int h, ColorMode mode, SampleType depth, const float background_rgba[4], const char *name);
Document *doc_clone(const Document *d);  /* snapshot: shares all tiles */
void doc_clone_into(Document *dst, const Document *src);
void doc_free_fields(Document *d);
void doc_free_fields_later(Document *d); /* doc_reclaim.c: on a worker */
LayerList *doc_layer_list_new(int cap); /* doc_reclaim.c: CoW layer array */
void doc_layer_list_release(LayerList *ll, int n);
void doc_layers_detach(Document *d); /* make the layer array private before mutating a slot */
void doc_layers_reserve(Document *d, int n); /* doc_reclaim.c */
void doc_partition_layers_to_slot(Document *d, const bool *in, int slot, uint64_t target_pid);
void doc_reclaim_wait(void);
/* The pattern store: add takes ownership of rgba (w*h*4) and returns false when it is full or the
 * id is already there (the earlier one stays); find returns NULL for an unknown id. */
bool doc_pattern_add(Document *d, const char *id, const char *name, int w, int h, uint8_t *rgba);
const DocPattern *doc_pattern_find(const Document *d, const char *id);
void doc_set_icc(Document *d, const uint8_t *data, size_t len, const char *name);
void doc_detach_lazy(Document *d);
bool doc_has_unloaded_lazy(const Document *d);
void doc_lazy_prefetch_kick(const Document *d);
void doc_lazy_prefetch_wait(void);
void doc_free(Document *d);

void layer_init(Layer *l, const Document *d, const char *name);
void layer_free(Layer *l);
void layer_clone(Layer *dst, const Layer *src);
Layer *layer_retain(Layer *l);
void layer_release(Layer *l);
Layer *layer_clone_new(const Layer *src);
Layer *doc_layer_mut(Document *d, int index);
Layer *doc_layer_meta_mut(Document *d, int index);
Layer *doc_active_mut(Document *d);
void fx_stack_free(FxStack *st);
void fx_stack_clone(FxStack *dst, const FxStack *src);
static inline bool layer_supports_fx(const Layer *l) {
	return l && (l->kind == LAYER_RASTER || l->kind == LAYER_SMART ||
		l->kind == LAYER_TEXT || l->kind == LAYER_SHAPE || l->kind == LAYER_GROUP);
}
Fx *layer_fx_mut(Layer *l);
void layer_fx_assign(Layer *l, const Fx *src);
FxStack *layer_fx_stack_mut(Layer *l);
void layer_fx_drop(Layer *l);
void fx_release(Fx *fx);
void fx_stack_release(FxStack *st);
SharedBuf *shared_buf_new(uint8_t *data, size_t len); /* takes ownership of data */
SharedBuf *shared_buf_copy(const uint8_t *data, size_t len);
SharedBuf *shared_buf_retain(SharedBuf *b);
void shared_buf_release(SharedBuf *b);
SmartData *smart_retain(SmartData *s);
void smart_release(SmartData *s);
void smart_set_raw(SmartData *s, uint8_t *data, size_t len);
void smart_copy_filters(SmartData *dst, const SmartData *src);
SmartData *layer_smart_mut(Layer *l);
bool doc_layer_init_smart(const Document *d, Layer *l);
TextData *text_retain(TextData *t);
void text_release(TextData *t);
TextData *layer_text_mut(Layer *l);
ShapeData *shape_retain(ShapeData *s);
void shape_release(ShapeData *s);
ShapeData *layer_shape_mut(Layer *l);
/* The shapes of a Vector layer, 0 at the bottom (doc_shape.c). */
void shape_copy(ShapeData *dst, const ShapeData *src);   /* dst holds a shape already; one all zeros is fine */
static inline int shape_count(const ShapeData *s) { return s ? s->nmore + 1 : 0; }
static inline const ShapeData *shape_item(const ShapeData *s, int i) { return i ? s->more[i - 1] : s; }
int shape_to_list(const ShapeData *root, ShapeData **out);       /* VEC_MAX_ITEMS places; each with a reference */
ShapeData *shape_from_list(ShapeData *const *v, int n);          /* the list keeps its own references */
ShapeData *shape_own(ShapeData **p);                             /* makes *p unique, to write */
void shape_list_free(ShapeData **v, int n);
bool shape_same(const ShapeData *a, const ShapeData *b);         /* drawn the same; without the shapes over it */
PathData *path_retain(PathData *p);
void path_release(PathData *p);
PathData *doc_path_mut(Document *d, int idx);
Rect layer_fx_bounds(const Layer *l);
Rect layer_tile_bounds(const Layer *l);
bool fx_equal(const Fx *a, const Fx *b);

const Layer *doc_active(const Document *d);
int doc_insert_layer(Document *d, int index, const Layer *l); /* takes ownership of l's contents */
void doc_remove_layer(Document *d, int index);
void doc_keep_layers(Document *d, int lo, int hi); /* removes every layer outside lo..hi */
void doc_move_layer(Document *d, int from, int to);
void doc_unique_layer_name(const Document *d, const char *base, char *out, size_t cap);

typedef enum {
	LOCK_ACT_PAINT,
	LOCK_ACT_MOVE,
	LOCK_ACT_TRANSFORM,
	LOCK_ACT_STYLE,
	LOCK_ACT_DELETE,
} LayerLockAction;

bool doc_layer_can(const Document *d, int idx, LayerLockAction act, bool on_mask);
bool doc_layer_alpha_locked(const Document *d, int idx);
bool doc_ptr_can(const Document *d, const Layer *l, LayerLockAction act);
bool doc_ptr_alpha_locked(const Document *d, const Layer *l);
int doc_insert_above_active(Document *d, Layer *l); /* sets parent_id and preserves group span */

int doc_add_channel(Document *d, const char *name, const Surface *src);
void doc_remove_channel(Document *d, int idx);

int doc_find_layer_by_id(const Document *d, uint64_t id);
int doc_layer_depth(const Document *d, int idx);
bool doc_is_descendant(const Document *d, int idx, uint64_t group_id);
bool doc_layer_ancestors_visible(const Document *d, int idx);
bool doc_has_groups(const Document *d);
bool layer_blend_if_is_default(const Layer *l);
const DocHotTable *doc_hot_ensure(const Document *d); /* X1: O(1) cache-line layer table */
void doc_hot_free(Document *d);
void doc_hot_mark(Document *d, int index);  /* doc_layer_mut: the row's fields are about to change */
void doc_hot_settle(const Document *d);     /* no doc_layer_mut write pending: forget marked rows */
void doc_kids_clone(Document *dst, const Document *src);
void doc_kids_release(DocKidTree *k);
void doc_kids_free(Document *d);
static inline void doc_set_parent(Document *d, int index, uint64_t pid) {
	Layer *l = doc_layer_meta_mut(d, index);
	if (l && l->parent_id != pid) { l->parent_id = pid; d->parent_rev = next_id(); }
}
void doc_struct_changed(Document *d); /* direct layer-array moves/replacements: bump both revisions */

#endif
