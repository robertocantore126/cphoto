/* The end of a Move: the layers' shown offset becomes their place.
 * No pixel is copied. The moved tiles are deferred copies of the ones the history keeps anyway
 * (surface_defer_move), so letting go of thousands of layers makes no memory traffic: written out on
 * release, a move of 5,000 layers kept the window waiting for minutes once memory was full. */
#define PC_MEM_TAG MEM_TILE
#include "engine.h"
#include "engine_fx_later.h"
#include "engine_move_commit.h"
#include "compose.h"
#include "ops_vector.h"
#include "psd_fx.h"
#include "job.h"

/* A plain raster layer keeps its Move offset: compose, picking, copying and saving all read it, and
 * every pixel command bakes it first. Layers with effects, smart data or a live transform are given
 * their new place on release, because their planes and caches are built in layer-local space. */
bool move_retain_offset(const Layer *l) {
	if (!CPHOTO_SW(CPHOTO_LIVE_MOVE) || !l || l->kind != LAYER_RASTER || l->is_background) return false;
	return !l->fx && !l->fx_stack && !l->lazy && !l->xf.active;
}

typedef struct { Layer *l; int dx, dy; Rect old_b; bool redraw, fx; } Moved;

/* The layer's own data; safe on any thread for a layer nothing else shares. */
static void take_place(const Document *d, Moved *m) {
	Layer *l = m->l;
	int dx = m->dx = l->ox, dy = m->dy = l->oy;
	m->old_b = layer_tile_bounds(l);
	uint64_t ver = l->pixels.ver;
	surface_defer_move(&l->pixels, dx, dy);
	if (l->has_mask) surface_defer_move(&l->mask, dx, dy); /* the mask travels with the layer it masks */
	layer_fill_translate(l, dx, dy);
	if (l->kind == LAYER_SMART) layer_smart_offset(l, dx, dy);
	else if (l->kind == LAYER_TEXT && l->text) text_translate(layer_text_mut(l), (double)dx, (double)dy);
	else if (l->kind == LAYER_SHAPE && l->shape) shape_translate(layer_shape_mut(l), (float)dx, (float)dy);
	if (l->fx && l->fx->has_ref) { Fx *fx = layer_fx_mut(l); fx->ref[0] += dx; fx->ref[1] += dy; }
	l->ox = l->oy = 0;
	if (l->kind == LAYER_SHAPE && l->shape) m->redraw = layer_shape_after_move(d, l, dx, dy, ver);
	if (l->fx_stack) {
		FxStack *st = layer_fx_stack_mut(l);
		for (int k = 0; k < st->next; k++) surface_defer_move(&st->ext[k].pixels, dx, dy);
		for (int k = 0; k < st->nover; k++) surface_defer_move(&st->over[k].pixels, dx, dy);
	}
}

/* What needs the session: one at a time, on the thread of the edit. */
static void settle_place(Session *s, Moved *m) {
	Document *d = s->doc;
	Layer *l = m->l;
	if (l->kind == LAYER_FILL) session_invalidate_layer(s, l); /* keeps no offset: its fill geometry is baked */
	if (l->kind == LAYER_SMART) m->redraw = layer_smart_after_move(d, l);
	bool redraw = m->redraw;
	if (m->redraw ? l->fx != NULL : layer_fx_needs_rebuild_on_move(d, l)) {
		if (s->sv.polls && l->fx->on && l->fx->n) { /* the moved ones are shown until these are built */
			layer_fx_stack_mut(l)->stale = true;
			l->fx_dirty = false;
			session_fx_later_kick();
		} else {
			if (l->kind == LAYER_GROUP) {
				tree_cache_inval_node_kind(&s->cache.tree, l->id, TREE_TILE_FULL);
				compose_fx_set_tree(&s->cache.tree);
			}
			layer_rebuild_fx(d, l);
			if (l->kind == LAYER_GROUP) compose_fx_set_tree(NULL);
			redraw = true;
		}
	}
	if (!redraw) return; /* the composite already shows the layer here */
	Rect u = rect_isect(rect_union(m->old_b, layer_tile_bounds(l)), doc_bounds(d));
	if (rect_is_empty(u)) return;
	cache_invalidate_layer(&s->cache, d, l, u);
	s->damage = rect_union(s->damage, u);
}

void layer_commit_offset(Session *s, Layer *l) {
	if (!l->ox && !l->oy) return;
	Moved m = { .l = l };
	take_place(s->doc, &m);
	settle_place(s, &m);
}

typedef struct { const Document *d; Moved *v; } PlaceJob;
static void place_worker(void *ctx, int i) { const PlaceJob *j = ctx; take_place(j->d, &j->v[i]); }

int layers_commit_move(Session *s, const int *idx, int n) {
	Document *d = s->doc;
	Moved *v = xcalloc((size_t)imax(1, n), sizeof *v);
	int nv = 0, kept = 0;
	for (int k = 0; k < n; k++) {
		const Layer *l = d->layers[idx[k]];
		if (move_retain_offset(l)) { kept++; continue; }
		if (l->ox || l->oy) v[nv++].l = doc_layer_mut(d, idx[k]);
	}
	PlaceJob j = { d, v };
	par_for(nv, place_worker, &j);
	for (int k = 0; k < nv; k++) settle_place(s, &v[k]);
	xfree(v);
	return kept;
}
