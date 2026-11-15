/* The PSD/PSB writer's parts (psd_save.c: records, groups, channels; psd_save_adj.c: adjustment
 * blocks; psd_save_fx.c: the lfx2 effects block). Internal to the writer. */
#ifndef PC_PSD_SAVE_H
#define PC_PSD_SAVE_H

#include "psd.h"
#include "psd_descw.h"

/* The patterns a save writes into the global Patt block: the document's own ones that an effect
 * uses, and cphoto's built-in tiles an effect paints with, each under a cphoto id. */
#define SAVE_MAX_BUILTIN 32
typedef struct {
	const Document *d;
	char used[256][FX_PAT_ID];
	int nused;
	struct { char id[FX_PAT_ID]; int kind; float fg[3], bg[3]; } builtin[SAVE_MAX_BUILTIN];
	int nbuiltin;
} SavePatterns;

void save_pattern_use(SavePatterns *sp, const char *id);
const char *save_pattern_builtin(SavePatterns *sp, int kind, const float fg[3], const float bg[3]);

/* The adjustment block(s) of an adjustment layer; false when Photoshop has no such layer. */
bool psd_save_adjust(PsdW *x, const Adjust *a);
/* The lfx2 (and fxrp) blocks of a layer with effects. */
void psd_save_fx(PsdW *x, const Layer *l, const Document *d, SavePatterns *sp);

#endif
