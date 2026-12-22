/* Shared by the files on groups and the selection of layers. */
#ifndef PC_ENGINE_GROUP_H
#define PC_ENGINE_GROUP_H

#include "engine.h"

static inline bool layer_has_any_lock(const Layer *l) { return l->is_background || l->locks.all || l->locks.position || l->locks.pixels || l->locks.transparent; }
static inline bool layer_is_unmasked_solid_fill(const Layer *l) { return l->kind == LAYER_FILL && l->fill_kind == FILL_SOLID && (!l->has_mask || !l->mask_enabled || l->mask.def[0] > 0.5f / 255.0f); }

void multi_take(Document *d);
void multi_make_active(Session *s, int i);

#endif
