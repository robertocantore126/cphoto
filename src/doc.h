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

typedef struct {
	bool transparent; /* Lock transparent pixels */
	bool pixels;      /* Lock image pixels */
	bool position;    /* Lock position */
	bool all;
} Locks;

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
	Surface pixels;
	Surface mask;       /* layer mask: Gray U8 coverage in the layer's own pixel space, 1 = shown */
	bool has_mask;
	bool mask_enabled;
	int ox, oy;         /* Move Tool drag in progress: pixels are shown shifted by (ox, oy) and
	                     * translated for real on release. 0 at every other time. */
} Layer;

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

Layer *doc_active(Document *d);
int doc_insert_layer(Document *d, int index, const Layer *l); /* takes ownership of l's contents */
void doc_remove_layer(Document *d, int index);
void doc_move_layer(Document *d, int from, int to);
void doc_unique_layer_name(const Document *d, const char *base, char *out, size_t cap);

bool layer_pixels_locked(const Layer *l);
bool layer_alpha_locked(const Layer *l);

#endif
