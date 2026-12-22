/* The end of a Move (engine_move_commit.c). */
#ifndef PC_ENGINE_MOVE_COMMIT_H
#define PC_ENGINE_MOVE_COMMIT_H

#include "engine.h"

bool move_retain_offset(const Layer *l); /* it may keep l->ox, l->oy after the drag */
/* The layers idx[0..n) of the session's document take the place they are shown at; returns how many keep their offset instead. */
int layers_commit_move(Session *s, const int *idx, int n);

#endif
