/* Refcounted CoW Layer Edit Recipe chain (L1, doc_recipe).
 * Records non-destructive layer edits (Invert, Adjust/Levels, Gaussian Blur, Free Transform,
 * Solid Fill) over an immutable CoW base Surface so the GPU compositor evaluates only visible
 * view tiles at the current zoom, while exact full-res pixels materialize on demand. */
#ifndef PC_DOC_RECIPE_H
#define PC_DOC_RECIPE_H

#include "base.h"
#include "color.h"
#include "raster.h"
#include "adjust.h"
#include <stdint.h>
#include <stdbool.h>

#define RECIPE_MAX_NODES 8

typedef struct Layer Layer;
typedef struct LayerRecipe LayerRecipe;

typedef enum {
	RECIPE_INVERT = 0,
	RECIPE_ADJUST = 1,        /* Levels, B/C, Exposure, Curves, Hue/Sat, Vibrance, etc. */
	RECIPE_GAUSSIAN_BLUR = 2, /* Separable Gaussian blur (radius in doc pixels) */
	RECIPE_TRANSFORM = 3,     /* Homography warp (inv[9], m[9], front, interp, src_bb, dst_bb) */
	RECIPE_FILL = 4           /* Solid color fill (rgba, opacity, blend, preserve_alpha) */
} RecipeKind;

typedef struct {
	RecipeKind kind;
	bool enabled;
	Rect area;                /* affected doc rect (dst_bb for transform) */
	Adjust adj;               /* RECIPE_ADJUST */
	float radius;             /* RECIPE_GAUSSIAN_BLUR */
	Rect dom;                 /* RECIPE_GAUSSIAN_BLUR clamp domain */
	double m[9], inv[9];      /* RECIPE_TRANSFORM */
	float front;              /* RECIPE_TRANSFORM */
	int interp;               /* RECIPE_TRANSFORM (InterpMode) */
	Rect src_bb;              /* RECIPE_TRANSFORM source bbox */
	float fill_rgba[4];       /* RECIPE_FILL */
	float fill_opacity;       /* RECIPE_FILL */
	BlendMode fill_blend;     /* RECIPE_FILL */
	bool preserve_alpha;      /* RECIPE_FILL */
} RecipeNode;

struct LayerRecipe {
	volatile long refs;
	Surface base;             /* CoW snapshot of original pixels before the recipe chain */
	RecipeNode nodes[RECIPE_MAX_NODES];
	int count;
	uint64_t hash;            /* deterministic fingerprint of base.ver + active nodes */
	Rect bounds;              /* output bounding rect after applying all active nodes */
};

LayerRecipe *layer_recipe_retain(LayerRecipe *r);
void layer_recipe_release(LayerRecipe *r);

/* True when layer l is eligible to hold a GPU-evaluated recipe chain (RGBA8 raster, no offset). */
bool layer_recipe_eligible(const Layer *l);

/* Appends node to l->recipe (creating it from l->pixels if needed). Returns node index, or -1 if full. */
int layer_recipe_append(Layer *l, const RecipeNode *node);

/* Updates node at idx in-place (CoW), recomputing bounds and hash. Enables live slider/earlier-node editing. */
bool layer_recipe_update(Layer *l, int idx, const RecipeNode *node);
bool layer_recipe_set_enabled(Layer *l, int idx, bool enabled);

/* Clears l->recipe without modifying l->pixels. */
void layer_recipe_clear(Layer *l);

/* Deterministic fingerprint (0 when l has no recipe). */
uint64_t layer_recipe_hash(const Layer *l);

/* Number of active nodes (0 when no recipe). */
int layer_recipe_count(const Layer *l);

/* Output bounding rect of r (empty if r is NULL). */
Rect layer_recipe_bounds(const LayerRecipe *r);

#endif
