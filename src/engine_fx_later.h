/* Layer effects built after the command that asked for them returned (engine_fx_later.c).
 * A command on the whole canvas moves the built effects along with their layers and marks them stale
 * (FxStack.stale); a job builds the right ones, and they replace the stale ones wherever the layer is
 * still the one they were built from: in the document, its history states and its snapshots. */
#ifndef PC_ENGINE_FX_LATER_H
#define PC_ENGINE_FX_LATER_H

#include "engine.h"
#include "raster_defer.h"

/* In a window that polls: marks the effects stale and returns true. keep (may be NULL): layers whose effects are right. */
bool session_fx_later(Session *s, const uint8_t *keep);
/* The groups around a layer that moved: later in a window that polls, else at once. */
void session_refresh_ancestor_group_fx_later(Session *s, uint64_t pid);
/* One layer's, now shown as they are; at once when there is nothing to show or no window that polls. */
void session_fx_later_one(Session *s, int i);
/* True: building l's effects would take longer than a frame, so they come later. l belongs to s->doc. */
bool session_fx_later_big(Session *s, Layer *l);
/* A layer that belongs to no session yet, in a window that polls: its built effects through h, marked stale. */
void layer_fx_carry_warp(Layer *l, const Homography *h);
/* What to show meanwhile: the built effects put through the change their layers go through. Only in a window that polls. */
void session_fx_carry_map(Session *s, PixMap m, const Rect *clip);
void session_fx_carry_warp(Session *s, const Homography *h);

bool session_fx_later_poll(Session *s); /* true: effects were put in, draw again */
bool session_fx_later_pending(void);
/* The document now shown may hold stale effects (Undo, Redo, a snapshot). */
void session_fx_later_kick(void);
/* session_fx_settle (engine.h) for a copy of the session's document. */
void doc_fx_settle(Document *d);
/* Settle only the layers in idx[0..n-1] (or [lo..hi] / visible layers) instead of the whole document. */
void session_fx_settle_layers(Session *s, const int *idx, int n);
void session_fx_settle_range(Session *s, int lo, int hi);
void session_fx_settle_visible(Session *s);

#endif
