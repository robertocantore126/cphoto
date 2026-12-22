/* Layer style operations (engine.h): live editing, toggling and rebuilding of a layer's effects. */
#define PC_MEM_TAG MEM_DOC
#include "engine.h"
#include "raster_defer.h"
#include "job.h"
#include "compose.h"
#include "psd_fx.h"
#include <math.h>
#include <stdio.h>

int fx_find_kind(const Fx *fx, FxKind kind) {
	if (!fx) return -1;
	for (int i = 0; i < fx->n; i++)
		if (fx->e[i].kind == kind) return i;
	return -1;
}

FxEffect *fx_ensure_kind(Fx *fx, FxKind kind) {
	if (!fx) return NULL;
	fx->on = true;
	int idx = fx_find_kind(fx, kind);
	if (idx >= 0) {
		fx->e[idx].enabled = true;
		return &fx->e[idx];
	}
	if (fx->n >= FX_MAX_EFFECTS) return NULL;
	fx->e[fx->n] = fx_effect_default(kind);
	return &fx->e[fx->n++];
}

void fx_remove_kind(Fx *fx, FxKind kind) {
	if (!fx) return;
	int idx = fx_find_kind(fx, kind);
	if (idx < 0) return;
	memmove(&fx->e[idx], &fx->e[idx + 1], (size_t)(fx->n - idx - 1) * sizeof(FxEffect));
	fx->n--;
	if (fx->n == 0) fx->on = false;
}

static bool fx_kind_supported(const Layer *l) {
	return layer_supports_fx(l);
}

static float fx_reach_of(const Fx *fx) {
	float m = 0.0f;
	for (int i = 0; i < fx->n; i++) {
		const FxEffect *e = &fx->e[i];
		if (!e->enabled) continue;
		float r = 0.0f;
		switch (e->kind) {
		case FX_DROP_SHADOW: case FX_INNER_SHADOW: r = fabsf(e->distance) + e->size; break;
		case FX_OUTER_GLOW: case FX_INNER_GLOW: case FX_STROKE: r = e->size; break;
		case FX_SATIN: r = fmaxf(e->distance, 1.0f) + e->size; break;
		case FX_BEVEL: r = e->size + e->soften; break;
		default: break;
		}
		if (isfinite(r)) m = fmaxf(m, r);
	}
	return fmin2(ceilf(m) + 2.0f, FX_REACH_MAX + 2.0f);
}

/* The effects of l built for the canvas `canvas` (in l's coordinates) would not be cut by it. */
static bool fx_fits(const Document *d, const Layer *l, Rect canvas) {
	float grow = fx_reach_of(l->fx);
	int pad = (int)ceilf(grow * 2.0f);
	Rect lim = rect_make(canvas.x0 - pad, canvas.y0 - pad, canvas.x1 + pad, canvas.y1 + pad);
	Rect r = rect_make(0, 0, 0, 0);
	if (l->kind == LAYER_GROUP) {
		r = compose_group_bounds(d, l);
	} else {
		Rect sb = surface_content_bounds(&l->pixels);
		Rect mb = (l->has_mask && l->mask_enabled) ? surface_content_bounds(&l->mask) : rect_make(0, 0, 0, 0);
		r = rect_isect(rect_is_empty(sb) ? mb : (rect_is_empty(mb) ? sb : rect_union(sb, mb)),
			rect_union(surface_tile_bounds(&l->pixels), surface_tile_bounds(&l->mask)));
	}
	if (rect_is_empty(r)) return true;
	int g = (int)ceilf(grow);
	return r.x0 - g >= lim.x0 && r.y0 - g >= lim.y0 && r.x1 + g <= lim.x1 && r.y1 + g <= lim.y1;
}

bool layer_fx_needs_rebuild_on_move(const Document *d, const Layer *l) {
	if (!d || !l || !l->fx || !l->fx->on || l->fx->n == 0 || !l->visible || l->opacity <= 0.0f) return false;
	if (!l->fx_stack || l->fx_stack->clipped || l->fx_dirty) return true;
	return !fx_fits(d, l, doc_bounds(d));
}

/* Noise and patterns are laid out from the canvas, so they look different after a move. */
static bool fx_canvas_bound(const Fx *fx) {
	for (int i = 0; i < fx->n; i++) {
		const FxEffect *e = &fx->e[i];
		if (e->enabled && (e->noise > 0.0f || e->jitter > 0.0f || e->kind == FX_PATTERN_OVERLAY ||
			(e->kind == FX_STROKE && e->fill_type == 2) || (e->kind == FX_BEVEL && e->bevel_tex))) return true;
	}
	return false;
}

/* Before the canvas becomes `area` (in today's coordinates; cut: pixels outside it are deleted): the layers whose
 * built effects only have to move. Given to session_fx_moved when the layers are in their new place. */
uint8_t *session_fx_movable(const Session *s, Rect area, bool cut) {
	const Document *d = s->doc;
	uint8_t *keep = xcalloc((size_t)imax(1, d->nlayers), 1);
	for (int i = 0; i < d->nlayers; i++) {
		const Layer *l = d->layers[i];
		if (l->kind != LAYER_RASTER || l->is_background || l->ox || l->oy || !engine_layer_has_fx(l) || layer_is_pending(l)) continue;
		if (!l->fx || !l->fx->on || !l->fx->n || !l->visible || l->opacity <= 0.0f || fx_canvas_bound(l->fx) || layer_fx_needs_rebuild_on_move(d, l)) continue;
		if (cut) {
			Rect b = surface_content_bounds(&l->pixels);
			if (b.x0 < area.x0 || b.y0 < area.y0 || b.x1 > area.x1 || b.y1 > area.y1) continue;
		}
		keep[i] = fx_fits(d, l, area);
	}
	return keep;
}

void session_fx_moved(Session *s, uint8_t *keep, int dx, int dy) {
	for (int i = 0; i < s->doc->nlayers; i++) {
		if (!keep[i] || (!dx && !dy)) continue;
		FxStack *st = layer_fx_stack_mut(doc_layer_mut(s->doc, i));
		for (int k = 0; k < st->next; k++) surface_defer_shift(&st->ext[k].pixels, dx, dy);
		for (int k = 0; k < st->nover; k++) surface_defer_shift(&st->over[k].pixels, dx, dy);
	}
	session_refresh_fx_but(s, keep);
	xfree(keep);
}

static void refresh_one_fx_only(Session *s, Layer *l);
void session_refresh_layer_fx_own(Session *s, Layer *l) { refresh_one_fx_only(s, l); }

/* Effects to build, or built ones to drop. */
bool engine_layer_has_fx(const Layer *l) {
	return fx_kind_supported(l) && ((l->fx && l->fx->on && l->fx->n > 0) ||
		(l->fx_stack && (l->fx_stack->next > 0 || l->fx_stack->nover > 0)));
}

static void refresh_one_fx_only(Session *s, Layer *l) {
	if (!s || !s->doc || !engine_layer_has_fx(l)) return;
	Rect old_b = layer_fx_bounds(l);
	char err[128] = "";
	if (l->kind == LAYER_GROUP) {
		tree_cache_inval_kind(&s->cache.tree, TREE_TILE_FULL);
		compose_fx_set_tree(&s->cache.tree);
	}
	if (!layer_rebuild_fx_err(s->doc, l, err, sizeof err) && err[0])
		snprintf(s->status, sizeof s->status, "%s", err);
	if (l->kind == LAYER_GROUP) compose_fx_set_tree(NULL);
	Rect new_b = layer_fx_bounds(l);
	Rect u = rect_isect(rect_union(old_b, new_b), doc_bounds(s->doc));
	if (!rect_is_empty(u)) {
		cache_invalidate_layer(&s->cache, s->doc, l, u);
		s->damage = rect_union(s->damage, u);
	}
}

void session_refresh_ancestor_group_fx(Session *s, uint64_t pid) {
	if (!s || !s->doc) return;
	for (int guard = 0; pid != 0 && guard < 32; guard++) {
		int gi = doc_find_layer_by_id(s->doc, pid);
		if (gi < 0) break;
		uint64_t next_pid = s->doc->layers[gi]->parent_id;
		const Layer *gc = s->doc->layers[gi];
		bool has_fx = (gc->fx && gc->fx->on && gc->fx->n > 0) ||
			(gc->fx_stack && (gc->fx_stack->next > 0 || gc->fx_stack->nover > 0));
		if (gc->kind == LAYER_GROUP && has_fx) refresh_one_fx_only(s, doc_layer_mut(s->doc, gi));
		pid = next_pid;
	}
}

/* After several layers changed at once (a transform of a group or of several layers): every group
 * with effects that holds one of them, or is one of them, rebuilt once. A group sits above its
 * layers in the stack, so going up by index rebuilds inner groups before the groups around them. */
void session_refresh_parents_fx(Session *s, const int *idx, int n) {
	if (!s || !s->doc || !idx || n <= 0) return;
	Document *d = s->doc;
	bool *mark = xcalloc((size_t)d->nlayers, sizeof(bool));
	for (int i = 0; i < n; i++) {
		if (idx[i] < 0 || idx[i] >= d->nlayers) continue;
		if (d->layers[idx[i]]->kind == LAYER_GROUP) mark[idx[i]] = true;
		uint64_t pid = d->layers[idx[i]]->parent_id;
		for (int hop = 0; hop < 32 && pid != 0; hop++) {
			int gi = doc_find_layer_by_id(d, pid);
			if (gi < 0 || mark[gi]) break;
			mark[gi] = true;
			pid = d->layers[gi]->parent_id;
		}
	}
	for (int gi = 0; gi < d->nlayers; gi++) {
		const Layer *gc = d->layers[gi];
		if (!mark[gi] || gc->kind != LAYER_GROUP) continue;
		bool has_fx = (gc->fx && gc->fx->on && gc->fx->n > 0) ||
			(gc->fx_stack && (gc->fx_stack->next > 0 || gc->fx_stack->nover > 0));
		if (has_fx) refresh_one_fx_only(s, doc_layer_mut(d, gi));
	}
	xfree(mark);
}

void session_refresh_all_fx(Session *s) { session_refresh_fx_but(s, NULL); }

/* keep (may be NULL): layers whose built effects are still right. */
void session_refresh_fx_but(Session *s, const uint8_t *keep) {
	if (!s || !s->doc) return;
	Document *d = s->doc;
	Layer **v = xmalloc(sizeof(Layer *) * (size_t)imax(1, d->nlayers));
	Rect *old_b = xmalloc(sizeof(Rect) * (size_t)imax(1, d->nlayers));
	int n = 0;
	for (int i = 0; i < d->nlayers; i++) {
		const Layer *l = d->layers[i];
		if (l->kind == LAYER_GROUP || !engine_layer_has_fx(l) || (keep && keep[i])) continue;
		if (!l->visible || l->opacity <= 0.0f || !doc_layer_ancestors_visible(d, i)) {
			refresh_one_fx_only(s, doc_layer_meta_mut(d, i)); /* only marks it: its pixels need not be loaded */
			continue;
		}
		old_b[n] = layer_fx_bounds(l);
		v[n++] = doc_layer_mut(d, i);
	}
	char (*errs)[128] = xcalloc((size_t)imax(1, n), sizeof *errs);
	layers_rebuild_fx_par(d, v, n, errs);
	for (int i = 0; i < n; i++) {
		if (errs[i][0]) snprintf(s->status, sizeof s->status, "%s", errs[i]);
		Rect u = rect_isect(rect_union(old_b[i], layer_fx_bounds(v[i])), doc_bounds(d));
		if (rect_is_empty(u)) continue;
		cache_invalidate_layer(&s->cache, d, v[i], u);
		s->damage = rect_union(s->damage, u);
	}
	xfree(errs);
	xfree(old_b);
	xfree(v);
	/* a group's effects follow what its layers show, so the groups come after them */
	tree_cache_inval_kind(&s->cache.tree, TREE_TILE_FULL);
	compose_fx_set_tree(&s->cache.tree);
	for (int i = 0; i < d->nlayers; i++)
		if (d->layers[i]->kind == LAYER_GROUP && engine_layer_has_fx(d->layers[i])) refresh_one_fx_only(s, doc_layer_mut(d, i));
	compose_fx_set_tree(NULL);
}

void session_refresh_layer_fx(Session *s, Layer *l) {
	if (!s || !s->doc || !l) return;
	uint64_t pid = l->parent_id;
	refresh_one_fx_only(s, l);
	session_refresh_ancestor_group_fx(s, pid);
}

static bool fx_unrecorded(const Session *s, const Layer *l) {
	const Document *h = &s->hist[s->hist_pos].doc;
	for (int k = 0; h && k < h->nlayers; k++) {
		const Layer *hl = h->layers[k];
		if (hl->id == l->id) {
			return !fx_equal(hl->fx, l->fx) || hl->blend != l->blend ||
				hl->opacity != l->opacity || hl->fill_opacity != l->fill_opacity;
		}
	}
	return true;
}

void layer_fx_set(Session *s, int i, const Fx *fx, bool commit) {
	Document *d = s ? s->doc : NULL;
	if (!d || !fx || i < 0 || i >= d->nlayers || !doc_layer_can(d, i, LOCK_ACT_STYLE, false)) return;
	Layer *l = doc_layer_mut(d, i);
	if (!fx_kind_supported(l)) return;
	engine_bake_offset(d, l); /* FX planes are built in layer-local space */
	if (!fx_equal(l->fx, fx)) {
		if (fx->n == 0 && !fx->on) {
			fx_release(l->fx); l->fx = NULL;
			l->fx_expanded = false;
		} else {
			layer_fx_assign(l, fx);
			if (l->fx->n > 0) l->fx_expanded = true;
		}
		session_refresh_layer_fx(s, l);
	}
	if (commit && fx_unrecorded(s, l)) history_push(s, "Layer Style");
}

void layer_fx_clear(Session *s, int i) {
	Document *d = s ? s->doc : NULL;
	if (!d || i < 0 || i >= d->nlayers || !doc_layer_can(d, i, LOCK_ACT_STYLE, false)) return;
	Layer *l = doc_layer_mut(d, i);
	if (!l->fx && !l->fx_stack) return;
	Rect old_b = layer_fx_bounds(l);
	uint64_t pid = l->parent_id;
	layer_fx_drop(l);
	l->fx_expanded = false;
	session_invalidate(s, old_b);
	session_refresh_ancestor_group_fx(s, pid);
	history_push(s, "Clear Layer Style");
}

void layer_fx_toggle_all(Session *s, int i) {
	Document *d = s ? s->doc : NULL;
	if (!d || i < 0 || i >= d->nlayers || !doc_layer_can(d, i, LOCK_ACT_STYLE, false)) return;
	Layer *l = doc_layer_mut(d, i);
	if (!l->fx || l->fx->n == 0) return;
	Fx *fx = layer_fx_mut(l);
	fx->on = !fx->on;
	session_refresh_layer_fx(s, l);
	history_push(s, fx->on ? "Show Layer Effects" : "Hide Layer Effects");
}

void layer_fx_toggle_one(Session *s, int i, int effect_index) {
	Document *d = s ? s->doc : NULL;
	if (!d || i < 0 || i >= d->nlayers || !doc_layer_can(d, i, LOCK_ACT_STYLE, false)) return;
	Layer *l = doc_layer_mut(d, i);
	if (!l->fx || effect_index < 0 || effect_index >= l->fx->n) return;
	Fx *fx = layer_fx_mut(l);
	fx->e[effect_index].enabled = !fx->e[effect_index].enabled;
	if (fx->e[effect_index].enabled) fx->on = true;
	session_refresh_layer_fx(s, l);
	history_push(s, fx->e[effect_index].enabled ? "Show Layer Effect" : "Hide Layer Effect");
}

static void fx_pat_add(DocPattern *arr, int *n, const Document *d, const char *pid) {
	if (!pid[0] || *n >= FX_CLIP_PATS) return;
	for (int m = 0; m < *n; m++)
		if (!strcmp(arr[m].id, pid)) return;
	const DocPattern *p = doc_pattern_find(d, pid);
	if (!p || !p->rgba || p->w <= 0 || p->h <= 0) return;
	DocPattern *dst = &arr[(*n)++];
	*dst = *p;
	dst->refs = 0;
	size_t nb = (size_t)p->w * (size_t)p->h * 4;
	dst->rgba = xmalloc(nb);
	memcpy(dst->rgba, p->rgba, nb);
}

/* Copies of the document patterns fx paints (pattern overlay, stroke, bevel texture), kept with a
 * clipboard so a paste into another document can add them; fx NULL only empties arr. */
void fx_pats_keep(const Document *d, const Fx *fx, DocPattern *arr, int *n) {
	for (int k = 0; k < *n; k++) xfree(arr[k].rgba);
	memset(arr, 0, sizeof(DocPattern) * FX_CLIP_PATS);
	*n = 0;
	if (!d || !fx) return;
	for (int k = 0; k < fx->n; k++) {
		fx_pat_add(arr, n, d, fx->e[k].pat_id);
		fx_pat_add(arr, n, d, fx->e[k].tex_id);
	}
}

/* Adds to d the kept patterns it lacks. */
void fx_pats_give(Document *d, const DocPattern *arr, int n) {
	for (int k = 0; k < n; k++) {
		const DocPattern *cp = &arr[k];
		if (!cp->id[0] || !cp->rgba || doc_pattern_find(d, cp->id)) continue;
		size_t nb = (size_t)cp->w * (size_t)cp->h * 4;
		uint8_t *copy = xmalloc(nb);
		memcpy(copy, cp->rgba, nb);
		doc_pattern_add(d, cp->id, cp->name, cp->w, cp->h, copy); /* takes copy, success or not */
	}
}

bool layer_fx_copy(Session *s, int i) {
	Document *d = s ? s->doc : NULL;
	if (!d || i < 0 || i >= d->nlayers) return false;
	const Layer *l = d->layers[i];
	if (!l->fx || l->fx->n <= 0) return false;
	s->clip_fx = *l->fx;
	s->has_clip_fx = true;
	fx_pats_keep(d, l->fx, s->clip_fx_pats, &s->n_clip_fx_pats);
	return true;
}

bool layer_fx_paste(Session *s, int i) {
	Document *d = s ? s->doc : NULL;
	if (!d || i < 0 || i >= d->nlayers || !s->has_clip_fx || !doc_layer_can(d, i, LOCK_ACT_STYLE, false)) return false;
	Layer *l = doc_layer_mut(d, i);
	if (!fx_kind_supported(l)) return false;
	fx_pats_give(d, s->clip_fx_pats, s->n_clip_fx_pats);
	layer_fx_assign(l, &s->clip_fx);
	if (l->fx->n > 0) l->fx_expanded = true;
	session_refresh_layer_fx(s, l);
	history_push(s, "Paste Layer Style");
	return true;
}

static float fclamp_fx(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

bool layer_fx_scale(Session *s, int i, float factor) {
	Document *d = s ? s->doc : NULL;
	if (!d || i < 0 || i >= d->nlayers || factor <= 0.0f) return false;
	Layer *l = doc_layer_mut(d, i);
	if (!l->fx || l->fx->n <= 0) return false;
	float f = fclamp_fx(factor, 0.01f, 10.0f);
	Fx *fx = layer_fx_mut(l);
	for (int k = 0; k < fx->n; k++) {
		FxEffect *e = &fx->e[k];
		e->size = fclamp_fx(e->size * f, 0.0f, 250.0f);
		e->distance = fclamp_fx(e->distance * f, 0.0f, 30000.0f);
		e->soften = fclamp_fx(e->soften * f, 0.0f, 250.0f);
	}
	session_refresh_layer_fx(s, l);
	history_push(s, "Scale Effects");
	return true;
}

bool layer_fx_create_layers(Session *s, int i) {
	Document *d = s ? s->doc : NULL;
	if (!d || i < 0 || i >= d->nlayers) return false;
	Layer *l = doc_layer_mut(d, i);
	if (!fx_kind_supported(l) || !l->fx || l->fx->n <= 0) return false;
	if (!l->fx->on) l->fx->on = true;
	if (!l->fx_stack || l->fx_stack->next + l->fx_stack->nover == 0) layer_rebuild_fx(d, l);
	if (!l->fx_stack || l->fx_stack->next + l->fx_stack->nover == 0) return false;
	Rect old_b = layer_fx_bounds(l);
	uint64_t pid = l->parent_id;
	float lop = l->opacity;
	char base[96];
	snprintf(base, sizeof base, "%s", l->name);
	FxStack *st = l->fx_stack;
	l->fx_stack = NULL;
	fx_release(l->fx); l->fx = NULL;
	l->fx_expanded = false;
	bool was_active = (d->active == i);
	int cur = i;
	for (int k = 0; k < st->next; k++) {
		char nm[96];
		snprintf(nm, sizeof nm, "%s's Drop Effect", base);
		Layer nl;
		layer_init(&nl, d, nm);
		nl.pixels = st->ext[k].pixels;
		memset(&st->ext[k].pixels, 0, sizeof st->ext[k].pixels);
		nl.blend = st->ext[k].blend;
		nl.opacity = fclamp_fx(st->ext[k].opacity * lop, 0.0f, 1.0f);
		nl.parent_id = pid;
		int pos = doc_insert_layer(d, cur, &nl);
		cur = pos + 1;
	}
	for (int k = 0; k < st->nover; k++) {
		char nm[96];
		snprintf(nm, sizeof nm, "%s's Overlay Effect", base);
		Layer nl;
		layer_init(&nl, d, nm);
		nl.pixels = st->over[k].pixels;
		memset(&st->over[k].pixels, 0, sizeof st->over[k].pixels);
		nl.blend = st->over[k].blend;
		nl.opacity = fclamp_fx(st->over[k].opacity * lop, 0.0f, 1.0f);
		nl.parent_id = pid;
		nl.clipped = true;
		doc_insert_layer(d, cur + 1 + k, &nl);
	}
	if (was_active) d->active = cur;
	fx_stack_free(st);
	xfree(st);
	session_invalidate(s, old_b);
	history_push(s, "Create Layers");
	return true;
}

void doc_fx_hide_all(Session *s, bool hide) {
	Document *d = s ? s->doc : NULL;
	if (!d) return;
	bool any = false;
	for (int i = 0; i < d->nlayers; i++) {
		Layer *l = doc_layer_mut(d, i);
		if (!l->fx || l->fx->n <= 0 || l->fx->on == !hide) continue;
		layer_fx_mut(l)->on = !hide;
		session_refresh_layer_fx(s, l);
		any = true;
	}
	if (any) history_push(s, hide ? "Hide All Effects" : "Show All Effects");
}

void doc_set_global_light(Session *s, float angle, float altitude, bool commit) {
	Document *d = s ? s->doc : NULL;
	if (!d) return;
	float alt = fclamp_fx(altitude, 0.0f, 90.0f);
	bool ch = d->global_light_angle != angle || d->global_light_altitude != alt;
	d->global_light_angle = angle;
	d->global_light_altitude = alt;
	if (ch) {
		for (int i = 0; i < d->nlayers; i++) {
			Layer *l = doc_layer_mut(d, i);
			if (!l->fx || !l->fx->on) continue;
			bool uses = false;
			for (int k = 0; k < l->fx->n && !uses; k++)
				uses = l->fx->e[k].enabled && l->fx->e[k].use_global_light;
			if (uses) session_refresh_layer_fx(s, l);
		}
	}
	if (commit) history_push(s, "Global Light");
}

/* ---- T5.2: Background ancestor group FX rebuild after Move (CPHOTO_MOVE_SYNC_GROUP_FX) ---- */
typedef struct {
	Document snap;
	uint64_t doc_id, group_ids[32], fps[32];
	const FxStack *stack0[32]; /* the group's effect when the job started */
	int ngroups;
	volatile long done;
} GroupFxBgJob;

/* Everything the group's effect reads: the group itself (its FX settings, mask, place), its
 * descendants, and the document's Global Light. Without the group, an edit to its own FX while the
 * job ran was overwritten by the job's result. */
static uint64_t gfx_desc_fp(const Document *d, uint64_t gid) {
	uint64_t h = 0xCBF29CE484222325ULL;
	uint32_t gla, glz; memcpy(&gla, &d->global_light_angle, 4); memcpy(&glz, &d->global_light_altitude, 4);
	h = (h ^ (((uint64_t)gla << 32) | glz)) * 0x100000001b3ULL;
	for (int i = 0; i < d->nlayers; i++) {
		const Layer *l = d->layers[i];
		if (l->id != gid && !doc_is_descendant(d, i, gid)) continue;
		uint32_t op; memcpy(&op, &l->opacity, 4);
		h = (h ^ l->id) * 0x100000001b3ULL;
		h = (h ^ (uint64_t)l->gen * 0x9E3779B97F4A7C15ULL) * 0x100000001b3ULL;
		h = (h ^ l->pixels.ver * 0xBF58476D1CE4E5B9ULL) * 0x100000001b3ULL;
		h = (h ^ (l->mask.ver * 0x94D049BB133111EBULL) ^ (uint64_t)(uintptr_t)l->fx) * 0x100000001b3ULL;
		h = (h ^ (((uint64_t)(uint32_t)l->ox << 32) | (uint32_t)l->oy) ^ ((uint64_t)op << 1) ^ (uint64_t)l->visible) * 0x100000001b3ULL;
	}
	return h | 1ULL;
}

static GroupFxBgJob *g_gfx_bg;
bool engine_group_fx_bg_running(void) { return g_gfx_bg != NULL; }

static void gfx_bg_worker(void *ctx, int i) {
	(void)i;
	GroupFxBgJob *j = (GroupFxBgJob *)ctx;
	for (int k = 0; k < j->ngroups; k++) {
		int gi = doc_find_layer_by_id(&j->snap, j->group_ids[k]);
		if (gi >= 0) layer_rebuild_fx(&j->snap, doc_layer_mut(&j->snap, gi));
	}
	plat_xchg(&j->done, 1);
}

void engine_group_fx_bg_poll(Session *s) {
	if (!g_gfx_bg || plat_cas(&g_gfx_bg->done, 0, 0) == 0) return;
	GroupFxBgJob *j = g_gfx_bg;
	g_gfx_bg = NULL;
	if (s && s->doc && s->doc->id == j->doc_id) {
		for (int k = 0; k < j->ngroups; k++) {
			int si = doc_find_layer_by_id(&j->snap, j->group_ids[k]);
			int di = doc_find_layer_by_id(s->doc, j->group_ids[k]);
			if (si < 0 || di < 0) continue;
			if (gfx_desc_fp(s->doc, j->group_ids[k]) != j->fps[k]) { /* out of date: drop it */
				/* still the effect from before the Move: it needs the rebuild this job was for. Anything
				 * else (Undo restored one, an edit rebuilt it) is that state's own and stays clean. */
				if (s->doc->layers[di]->fx_stack == j->stack0[k]) doc_layer_mut(s->doc, di)->fx_dirty = true;
				continue;
			}
			Layer *dst = doc_layer_mut(s->doc, di);
			const Layer *src = j->snap.layers[si];
			Rect old_b = layer_fx_bounds(dst);
			fx_stack_release(dst->fx_stack);
			dst->fx_stack = src->fx_stack;
			if (dst->fx_stack) plat_inc(&dst->fx_stack->refs);
			dst->fx_dirty = false;
			session_invalidate(s, rect_isect(rect_union(old_b, layer_fx_bounds(dst)), doc_bounds(s->doc)));
			/* R6/T5.2: Move pushes its history state after this job starts, so reconcile the
			 * current state whenever its descendants are still the ones this job was made for. */
			if (s->hist_pos >= 0 && s->hist_pos < s->nhist) {
				Document *h = &s->hist[s->hist_pos].doc;
				int hi = doc_find_layer_by_id(h, j->group_ids[k]);
				if (hi >= 0 && gfx_desc_fp(h, j->group_ids[k]) == j->fps[k]) {
					Layer *hl = doc_layer_mut(h, hi);
					fx_stack_release(hl->fx_stack);
					hl->fx_stack = src->fx_stack;
					if (hl->fx_stack) plat_inc(&hl->fx_stack->refs);
					hl->fx_dirty = false;
				}
			}
		}
	}
	doc_free_fields_later(&j->snap);
	xfree(j);
}

void engine_group_fx_bg_wait(Session *s) {
	while (g_gfx_bg) {
		if (plat_cas(&g_gfx_bg->done, 0, 0) != 0) { engine_group_fx_bg_poll(s); break; }
		plat_sleep(1);
	}
}

void session_refresh_ancestor_group_fx_bg(Session *s, uint64_t pid) {
	if (!s || !s->doc || !pid) return;
	if (!CPHOTO_SW(CPHOTO_MOVE_BG_GROUP_FX)) { session_refresh_ancestor_group_fx(s, pid); return; }
	uint64_t gids[32]; int ng = 0;
	for (int guard = 0; pid != 0 && guard < 32; guard++) {
		int gi = doc_find_layer_by_id(s->doc, pid);
		if (gi < 0) break;
		const Layer *gc = s->doc->layers[gi];
		bool has_fx = (gc->fx && gc->fx->on && gc->fx->n > 0) ||
			(gc->fx_stack && (gc->fx_stack->next > 0 || gc->fx_stack->nover > 0));
		if (gc->kind == LAYER_GROUP && has_fx) gids[ng++] = gc->id;
		pid = gc->parent_id;
	}
	if (ng == 0) return;
	engine_group_fx_bg_wait(s);
	GroupFxBgJob *j = xcalloc(1, sizeof *j);
	doc_clone_into(&j->snap, s->doc);
	j->doc_id = s->doc->id;
	memcpy(j->group_ids, gids, (size_t)ng * sizeof(uint64_t));
	for (int k = 0; k < ng; k++) { j->fps[k] = gfx_desc_fp(s->doc, gids[k]); int gi = doc_find_layer_by_id(s->doc, gids[k]); j->stack0[k] = gi >= 0 ? s->doc->layers[gi]->fx_stack : NULL; }
	j->ngroups = ng;
	g_gfx_bg = j;
	JobDesc desc = { JOB_PRIO_COMMIT, 1, gfx_bg_worker, NULL, j, 0, NULL };
	JobHandle h = job_submit(&desc);
	if (h.seq == 0 && plat_cas(&j->done, 0, 0) == 0) gfx_bg_worker(j, 0);
}
