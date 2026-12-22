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

#define FX_REACH_MAX 512.0f

typedef struct {
	int applied;        /* effects turned into planes */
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

FxEffect fx_effect_default(FxKind kind);
const char *fx_kind_label(FxKind kind);

bool psd_fx_build(const Layer *src, const Fx *fx, const Document *d, FxStack *st, FxStats *stats, char *err, size_t cap);
void psd_fx_stack_free(FxStack *st);
void layer_rebuild_fx(const Document *d, Layer *l);
/* The same for several layers (no groups) at once; errs (may be NULL) gets each one's message. */
void layers_rebuild_fx_par(const Document *d, Layer *const *layers, int n, char (*errs)[128]);
/* Stops between two layers once *stop is set. */
void layers_rebuild_fx_until(const Document *d, Layer *const *layers, int n, char (*errs)[128], const volatile long *stop);
bool layer_rebuild_fx_err(const Document *d, Layer *l, char *err, size_t cap);

#endif
