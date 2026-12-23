#define PC_MEM_TAG MEM_DOC
#include "engine.h"
#include "engine_smart.h"
#include "engine_fx_later.h"
#include "engine_move_commit.h"
#include "engine_defer.h"
#include "raster_defer.h"
#include "doc_recipe.h"
#include "ops_vector.h"
#include "io.h"
#include <stdio.h>
#include <wchar.h>
#include "plat.h"
#include "trace/trace.h"

static inline void status(Session *s, const char *fmt, const char *arg) { session_status(s, fmt, arg); }
#define edit_begin session_edit_begin
#define edit_end session_edit_end
#define can_edit_pixels session_can_edit_pixels
static inline bool can_edit_pixels_ex(Session *s, const char *tool, bool new_ok) {
	return new_ok ? session_can_edit_pixels(s, tool) : session_can_edit_existing_pixels(s, tool);
}

/* ---------------- colours ---------------- */

void swap_colors(Session *s) {
	float t[4];
	memcpy(t, s->fg, sizeof t);
	memcpy(s->fg, s->bg, sizeof t);
	memcpy(s->bg, t, sizeof t);
}

void default_colors(Session *s) {
	float b[4] = { 0, 0, 0, 1 }, w[4] = { 1, 1, 1, 1 };
	memcpy(s->fg, b, sizeof b);
	memcpy(s->bg, w, sizeof w);
}

/* ---------------- layer panel operations ---------------- */


void layer_set_visible(Session *s, int i, bool v) {
	cache_async_wait(&s->cache);
	if (!s->doc || i < 0 || i >= s->doc->nlayers || s->doc->layers[i]->visible == v) return;
	uint64_t gid = s->doc->layers[i]->id;
	bool is_group = s->doc->layers[i]->kind == LAYER_GROUP;
	Layer *l = doc_layer_meta_mut(s->doc, i);
	l->visible = v;
	session_invalidate_layer(s, l);
	if (v && is_group) {
		Layer **todo = NULL; int ntodo = 0, cap = 0;
		for (int k = 0; k < s->doc->nlayers; k++) {
			const Layer *ck = s->doc->layers[k];
			if (k != i && doc_is_descendant(s->doc, k, gid) && ck->lazy && ck->lazy_state == 0 &&
				ck->visible && ck->opacity > 0.0f && doc_layer_ancestors_visible(s->doc, k)) {
				if (ntodo == cap) { cap = cap ? cap * 2 : 16; todo = xrealloc(todo, sizeof(Layer *) * (size_t)cap); }
				todo[ntodo++] = (Layer *)ck;
			}
		}
		if (ntodo > 1) doc_load_layers_batch(todo, ntodo, false, false);
		xfree(todo);
		for (int k = 0; k < s->doc->nlayers; k++) {
			const Layer *ck = s->doc->layers[k];
			if (k != i && doc_is_descendant(s->doc, k, gid) && (ck->fx_dirty || ck->smart_dirty) &&
				ck->visible && ck->opacity > 0.0f && doc_layer_ancestors_visible(s->doc, k)) {
				Layer *mk = doc_layer_mut(s->doc, k);
				if (mk->smart_dirty) { smart_rebuild_layer(s->doc, mk); session_invalidate_layer(s, mk); }
				if (mk->fx_dirty) session_refresh_layer_fx(s, mk);
			}
		}
		l = doc_layer_meta_mut(s->doc, i);
	}
	if (v && l->opacity > 0.0f && l->smart_dirty) { smart_rebuild_layer(s->doc, l); session_invalidate_layer(s, l); }
	if (v && l->opacity > 0.0f && l->fx_dirty) session_refresh_layer_fx(s, l);
	else session_refresh_ancestor_group_fx(s, l->parent_id);
	history_push(s, v ? "Show Layer" : "Hide Layer");
}

/* The layer as the current history state holds it (NULL when it is not there): a commit pushes a
 * step only when the value differs from it. Comparing with the value before the call would drop the
 * commit that ends a slider drag, whose live updates (commit false) already set the value. */
static const Layer *hist_layer(const Session *s, uint64_t id) {
	if (s->hist_pos < 0 || s->hist_pos >= s->nhist) return NULL;
	const Document *h = &s->hist[s->hist_pos].doc;
	int k = doc_find_layer_by_id(h, id);
	return k >= 0 ? h->layers[k] : NULL;
}

void layer_set_opacity(Session *s, int i, float o, bool commit) {
	cache_async_wait(&s->cache);
	if (!s->doc || i < 0 || i >= s->doc->nlayers || !doc_layer_can(s->doc, i, LOCK_ACT_STYLE, false)) return;
	o = fclamp(o, 0, 1);
	/* a slider drag (commit false) leaves a parent group's effects as they were: rebuilding them
	 * from the whole group costs ~250 ms per tick on a 40-layer group; the release rebuilds them */
	bool grp_done = false;
	if (s->doc->layers[i]->opacity != o) {
		Layer *l = doc_layer_meta_mut(s->doc, i);
		l->opacity = o;
		session_invalidate_layer(s, l);
		if (l->visible && o > 0.0f && l->smart_dirty) { smart_rebuild_layer(s->doc, l); session_invalidate_layer(s, l); }
		if (l->visible && o > 0.0f && l->fx_dirty) { session_refresh_layer_fx(s, l); grp_done = true; }
		else if (commit) { session_refresh_ancestor_group_fx(s, l->parent_id); grp_done = true; }
	}
	const Layer *was = commit ? hist_layer(s, s->doc->layers[i]->id) : NULL;
	if (commit && (!was || was->opacity != s->doc->layers[i]->opacity)) {
		if (!grp_done) session_refresh_ancestor_group_fx(s, s->doc->layers[i]->parent_id);
		history_push(s, "Layer Opacity");
	}
}

void layer_set_fill(Session *s, int i, float o, bool commit) {
	cache_async_wait(&s->cache);
	if (!s->doc || i < 0 || i >= s->doc->nlayers || !doc_layer_can(s->doc, i, LOCK_ACT_STYLE, false)) return;
	o = fclamp(o, 0, 1);
	bool grp_done = false; /* as in layer_set_opacity */
	if (s->doc->layers[i]->fill_opacity != o) {
		Layer *l = doc_layer_meta_mut(s->doc, i);
		l->fill_opacity = o;
		session_invalidate_layer(s, l);
		/* Drop Shadow / Outer Glow knockout and Outside Stroke planes depend on Fill;
		 * defer full FX rebuild during live slider drags (commit == false) as in layer_set_opacity */
		if (commit && l->fx && l->fx->on && l->fx->n > 0) { session_refresh_layer_fx(s, l); grp_done = true; }
		else if (l->visible && o > 0.0f && l->fx_dirty) { session_refresh_layer_fx(s, l); grp_done = true; }
		else if (commit) { session_refresh_ancestor_group_fx(s, l->parent_id); grp_done = true; }
	}
	const Layer *was = commit ? hist_layer(s, s->doc->layers[i]->id) : NULL;
	if (commit && (!was || was->fill_opacity != s->doc->layers[i]->fill_opacity)) {
		if (!grp_done) session_refresh_ancestor_group_fx(s, s->doc->layers[i]->parent_id);
		history_push(s, "Fill Opacity");
	}
}

void layer_set_blend(Session *s, int i, BlendMode m) {
	cache_async_wait(&s->cache);
	if (!s->doc || i < 0 || i >= s->doc->nlayers || s->doc->layers[i]->blend == m || !doc_layer_can(s->doc, i, LOCK_ACT_STYLE, false)) return;
	Layer *l = doc_layer_meta_mut(s->doc, i);
	l->blend = m;
	session_invalidate_layer(s, l);
	if (l->fx && l->fx->on) session_refresh_layer_fx(s, l);
	else session_refresh_ancestor_group_fx(s, l->parent_id);
	history_push(s, "Blending Change");
}

void layer_select(Session *s, int i) {
	if (!s->doc || i < 0 || i >= s->doc->nlayers) return;
	if (s->doc->active != i) s->mask_edit = false; /* a new layer starts on its pixels */
	s->doc->active = i;
	s->doc->multi_owner = 0; /* one layer selected again */
}

void layer_rename(Session *s, int i, const char *name) {
	if (!s->doc || i < 0 || i >= s->doc->nlayers || !name[0] || strcmp(s->doc->layers[i]->name, name) == 0 ||
		!doc_layer_can(s->doc, i, LOCK_ACT_STYLE, false)) return;
	snprintf(doc_layer_meta_mut(s->doc, i)->name, sizeof s->doc->layers[i]->name, "%s", name);
	history_push(s, "Rename Layer");
}

void layer_reorder(Session *s, int from, int to) {
	Document *d = s->doc;
	if (!d || from == to || from < 0 || from >= d->nlayers) return;
	if (d->layers[from]->kind == LAYER_GROUP) {
		layer_group_reorder(s, from, to);
		return;
	}
	to = iclamp(to, 0, d->nlayers - 1);
	if (d->layers[to]->is_background || !doc_layer_can(d, from, LOCK_ACT_DELETE, false)) return;
	int above_orig = (to > from) ? (to + 1) : to;
	if (above_orig < d->nlayers) {
		const Layer *ab = d->layers[above_orig];
		uint64_t tpid = (ab->kind == LAYER_GROUP && ab->expanded) ? ab->id : ab->parent_id;
		int pg = tpid ? doc_find_layer_by_id(d, tpid) : -1;
		if (pg >= 0 && !doc_layer_can(d, pg, LOCK_ACT_STYLE, false)) {
			snprintf(s->status, sizeof s->status, "Cannot move into a locked group");
			return;
		}
	}
	uint64_t old_pid = d->layers[from]->parent_id;
	for (int i = imin(from, to); i <= imax(from, to); i++) session_invalidate_layer(s, d->layers[i]);
	doc_move_layer(d, from, to);
	d->active = to;
	{ /* joins or leaves a group by where it landed */
		d->active = layer_settle_parent(d, to);
		session_invalidate_layer(s, d->layers[d->active]);
	}
	session_refresh_ancestor_group_fx(s, old_pid);
	if (d->layers[d->active]->parent_id != old_pid)
		session_refresh_ancestor_group_fx(s, d->layers[d->active]->parent_id);
	history_push(s, "Layer Order");
}

/* ---------------- layer masks ---------------- */

/* A mask changes what the layer shows anywhere in the document, not only where its tiles are. */
static void mask_invalidate(Session *s) { session_invalidate(s, doc_bounds(s->doc)); }

void engine_mask_drop(Layer *l) {
	if (!l->has_mask) return;
	surface_free(&l->mask);
	float shown[1] = { 1.0f };
	surface_init(&l->mask, pf_make(MODE_GRAYSCALE, SAMPLE_U8, false), shown);
	l->has_mask = false;
	l->mask_enabled = false;
}

void layer_add_mask(Session *s, bool hide_all) {
	Document *d = s->doc;
	Layer *l = d ? doc_active_mut(d) : NULL;
	if (!l || l->has_mask || !doc_layer_can(d, d->active, LOCK_ACT_STYLE, false)) return;
	engine_bake_offset(d, l); /* the selection below is in document coordinates */
	l->has_mask = true;
	l->mask_enabled = true;
	/* what the mask reads where it has no tile: hidden, outside the document too, or shown */
	float def[1] = { d->has_selection || hide_all ? 0.0f : 1.0f };
	surface_free(&l->mask);
	surface_init(&l->mask, pf_make(MODE_GRAYSCALE, SAMPLE_U8, false), def);
	if (d->has_selection) engine_mask_from(&l->mask, &d->selection, sel_bounds(d), MASK_FROM_GRAY);
	s->mask_edit = true;
	session_refresh_layer_fx(s, l);
	mask_invalidate(s);
	history_push(s, "Add Layer Mask");
}

void layer_delete_mask(Session *s) {
	Layer *l = s->doc ? doc_active_mut(s->doc) : NULL;
	if (!l || !l->has_mask || !doc_layer_can(s->doc, s->doc->active, LOCK_ACT_STYLE, false)) return;
	engine_mask_drop(l);
	s->mask_edit = false;
	session_refresh_layer_fx(s, l);
	mask_invalidate(s);
	history_push(s, "Delete Layer Mask");
}

void layer_apply_mask(Session *s) {
	Document *d = s->doc;
	Layer *l = d ? doc_active_mut(d) : NULL;
	if (!l || !l->has_mask || !doc_layer_can(d, d->active, LOCK_ACT_PAINT, false)) return;
	engine_bake_offset(d, l); /* the mask is read in document coordinates */
	Rect r = rect_isect(surface_tile_bounds(&l->pixels), doc_bounds(d));
	if (!rect_is_empty(r) && l->kind == LAYER_RASTER) {
		size_t n = (size_t)rect_w(r) * rect_h(r);
		float *buf = xmalloc(n * 4 * sizeof(float));
		float *cov = xmalloc(n * sizeof(float));
		surface_read_rgba_region(&l->pixels, r, buf);
		surface_read_mask_region(&l->mask, r, cov);
		for (size_t i = 0; i < n; i++) buf[i * 4 + 3] *= cov[i];
		surface_write_rgba_region(&l->pixels, r, buf);
		xfree(buf);
		xfree(cov);
	}
	engine_mask_drop(l);
	s->mask_edit = false;
	session_refresh_layer_fx(s, l);
	mask_invalidate(s);
	history_push(s, "Apply Layer Mask");
}

void layer_toggle_mask(Session *s) {
	Layer *l = s->doc ? doc_active_mut(s->doc) : NULL;
	if (!l || !l->has_mask || !doc_layer_can(s->doc, s->doc->active, LOCK_ACT_STYLE, false)) return;
	l->mask_enabled = !l->mask_enabled;
	session_refresh_layer_fx(s, l);
	mask_invalidate(s);
	history_push(s, l->mask_enabled ? "Enable Layer Mask" : "Disable Layer Mask");
}

/* An adjustment layer edits the stack below it: no pixels, so the whole canvas can change. */
void layer_new_adjustment(Session *s, AdjustKind kind) {
	Adjust a = adjust_default(kind);
	layer_new_adjustment_with(s, &a);
}

/* A new adjustment layer holding a above the active layer, as one history step. */
void layer_new_adjustment_with(Session *s, const Adjust *a) {
	Document *d = s->doc;
	if (!d || !a || a->kind == ADJ_NONE) return;
	Layer l;
	layer_init(&l, d, adjust_name(a->kind));
	l.kind = LAYER_ADJUSTMENT;
	l.adjust = *a;
	adj_lut_prepare(&l.adjust);
	d->active = doc_insert_above_active(d, &l);
	session_invalidate(s, doc_bounds(d));
	history_push(s, "New Adjustment Layer");
}

/* Whether layer l's parameters differ from the last history state: a slider applies every value
 * live without committing, so by the release the layer already holds the final value and only
 * the history knows where the edit started. */
static bool adjust_unrecorded(const Session *s, const Layer *l) {
	const Document *h = &s->hist[s->hist_pos].doc;
	for (int k = 0; h && k < h->nlayers; k++)
		if (h->layers[k]->id == l->id) return !adjust_equal(&h->layers[k]->adjust, &l->adjust);
	return true;
}

void layer_adjust_set(Session *s, int i, const Adjust *a, bool commit) {
	Document *d = s->doc;
	if (!d || i < 0 || i >= d->nlayers || !doc_layer_can(d, i, LOCK_ACT_STYLE, false)) return;
	Layer *l = doc_layer_mut(d, i);
	if (l->kind != LAYER_ADJUSTMENT) return;
	if (!adjust_equal(&l->adjust, a)) {
		l->adjust = *a;
		adj_lut_prepare(&l->adjust);
		session_invalidate(s, doc_bounds(d));
	}
	if (commit && adjust_unrecorded(s, l)) {
		char label[64];
		snprintf(label, sizeof label, "Modify %s Layer", adjust_name(l->adjust.kind)); /* Photoshop's entry */
		history_push(s, label);
	}
}

void layer_toggle_lock(Session *s, int i, int which) {
	if (!s->doc || i < 0 || i >= s->doc->nlayers) return;
	const Layer *cl = s->doc->layers[i];
	if (cl->is_background) return;
	if (cl->kind == LAYER_GROUP && (which == 0 || which == 1)) return;
	if (which != 3 && cl->locks.all) return;
	Locks *k = &doc_layer_meta_mut(s->doc, i)->locks;
	bool *f = which == 0 ? &k->transparent : which == 1 ? &k->pixels : which == 2 ? &k->position : &k->all;
	*f = !*f;
	history_push(s, "Lock Layer");
}

void layer_unlock_all(Session *s, int i) {
	if (!s || !s->doc || i < 0 || i >= s->doc->nlayers) return;
	Document *d = s->doc;
	Layer *l = doc_layer_mut(d, i);
	if (l->is_background) {
		l->is_background = false;
		memset(&l->locks, 0, sizeof l->locks);
		snprintf(l->name, sizeof l->name, "Layer 0");
		if (!l->pixels.fmt.alpha) {
			Surface conv;
			surface_convert_format(&conv, &l->pixels, pf_make(d->mode, d->depth, true));
			surface_free(&l->pixels);
			l->pixels = conv;
		}
		history_push(s, "Layer From Background");
		return;
	}
	if (!l->locks.all && !l->locks.pixels && !l->locks.position && !l->locks.transparent) return;
	memset(&l->locks, 0, sizeof l->locks);
	history_push(s, "Unlock Layer");
}

