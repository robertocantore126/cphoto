/* What a layer's last commands were, for the graphics card (compose_gpu_recipe.c).
 * The layer's own pixels are always right: a command leaves them as deferred tiles (raster_defer.h) that
 * are computed one by one. Zoomed out, a view needs all of them at once, and the card can make the small
 * picture it shows straight from the pixels before the commands. A recipe says how, and is used only
 * until the real tiles are there.
 * It names the pixels it leads to (out_ver): anything else that writes the layer makes it void by itself. */
#ifndef PC_DOC_RECIPE_H
#define PC_DOC_RECIPE_H

#include "base.h"
#include "color.h"
#include "raster.h"
#include "adjust.h"
#include <stdint.h>
#include <stdbool.h>

#define RECIPE_MAX_NODES 8
#define RECIPE_MIN_TILES 64 /* a smaller layer is computed whole in a few ms */

typedef struct Layer Layer;
typedef struct LayerRecipe LayerRecipe;

typedef enum {
	RECIPE_INVERT = 0,
	RECIPE_ADJUST = 1,        /* what a colour table can do: Levels, Curves, Hue/Saturation, ... */
	RECIPE_GAUSSIAN_BLUR = 2, /* radius in layer pixels, edges held at dom */
	RECIPE_TRANSFORM = 3,
	RECIPE_FILL = 4,          /* one colour */
	RECIPE_BOX_BLUR = 5,      /* single-pass separable box blur, radius in layer pixels */
	RECIPE_MOTION_BLUR = 6,   /* directional blur (angle, distance) */
	RECIPE_UNSHARP_MASK = 7,  /* radius, amount (%), threshold (levels) */
	RECIPE_SURFACE_BLUR = 8,  /* edge-preserving bilateral blur (radius, threshold) */
	RECIPE_RADIAL_BLUR = 9,   /* spin/zoom radial blur (amount, mode, quality, cx, cy) */
	RECIPE_DISTORT = 10,      /* Twirl/Pinch/Spherize/Ripple/Polar/Shear/Wave/ZigZag/self-Displace */
	RECIPE_LIQUIFY = 11,      /* inverse-displacement grid (gw x gh float2) */
	RECIPE_CAMERA_RAW = 12    /* 10-slider Camera Raw adjustment */
} RecipeKind;

typedef struct {
	RecipeKind kind;
	Rect area;                /* the layer pixels it changes */
	Adjust adj;               /* RECIPE_ADJUST */
	float radius;             /* blur / unsharp radius */
	float amount, threshold;  /* unsharp / surface / radial params */
	float cx, cy;             /* radial / distort center (0..1) */
	int mode, quality;        /* radial / distort mode and quality */
	int sub_kind;             /* RECIPE_DISTORT: 0=twirl,1=pinch,2=spherize,3=ripple,4=polar,5=shear,6=wave,7=zigzag,8=self-displace */
	int waves, edge;          /* RECIPE_DISTORT: Wave/ZigZag count, edge mode */
	unsigned seed;            /* RECIPE_DISTORT: Wave seed */
	float wl_min, wl_max;     /* RECIPE_DISTORT: Wave wavelength range */
	float amp_min, amp_max;   /* RECIPE_DISTORT: Wave amplitude range */
	float dx, dy;             /* RECIPE_DISTORT: self-Displace scale */
	bool stretch;             /* RECIPE_DISTORT: self-Displace stretch */
	float shear_y[5];         /* RECIPE_DISTORT: Shear control points */
	float *disp;              /* RECIPE_LIQUIFY: owned copy of gw*gh*2 displacements */
	int disp_gw, disp_gh;
	float disp_cell;
	float raw[10];            /* RECIPE_CAMERA_RAW: temp,tint,exp,contrast,hi,sh,wh,bl,vib,sat */
	float angle, distance;    /* RECIPE_MOTION_BLUR */
	Rect dom;                 /* blur domain */
	double inv[9];            /* RECIPE_TRANSFORM: result to source */
	float front;              /* RECIPE_TRANSFORM: the sign of w on the side that shows */
	int interp;               /* RECIPE_TRANSFORM (InterpMode) */
	Rect src_bb;              /* RECIPE_TRANSFORM: the source pixels */
	float fill_rgba[4];       /* RECIPE_FILL */
	float fill_opacity;       /* RECIPE_FILL */
	BlendMode fill_blend;     /* RECIPE_FILL */
	bool preserve_alpha;      /* RECIPE_FILL */
} RecipeNode;

struct LayerRecipe {
	volatile long refs;
	Surface base;             /* the layer before the first of the nodes */
	RecipeNode nodes[RECIPE_MAX_NODES];
	int count;
	uint64_t hash;            /* of base.ver and the nodes; 0 without nodes */
	uint64_t out_ver;         /* the version of the pixels the nodes lead to */
	volatile long done;       /* those pixels are all computed: seen once, true for good */
	bool brief;               /* a fill: any one tile is quick, thousands of small copies are not. Also used when nothing else waits, for the first picture only */
};

/* A command: draft before it changes l->pixels (NULL: not a case for a recipe), then note with what it did,
 * or with NULL to throw the draft away. Any thread that may write the layer. */
LayerRecipe *layer_recipe_draft(const Layer *l);
void layer_recipe_note(Layer *l, LayerRecipe *draft, const RecipeNode *node);

LayerRecipe *layer_recipe_retain(LayerRecipe *r);
void layer_recipe_release(LayerRecipe *r);

/* The recipe to draw l with, held for the caller, or NULL: none, void, or no longer needed. */
LayerRecipe *layer_recipe_hold(const Layer *l);
/* The same for a copy of the layer: whatever recipe it has. */
LayerRecipe *layer_recipe_share(const Layer *l);

/* Some of l's pixels are still to be computed, by more than a read of its tiles would cost. */
bool layer_pixels_wait(const Layer *l);
/* The view showed l otherwise than from its real pixels. */
void layer_recipe_shown(const Layer *l);
/* UI thread: true when a view was drawn that way and layer li's real pixels are now there: draw it again.
 * Lets go of the recipe and the old pixels it holds. */
bool layer_recipe_settle(const Layer *l);
/* How often layer_recipe_shown was called or a recipe noted: nothing to settle while it stays the same. */
int64_t layer_recipe_events(void);

#endif
