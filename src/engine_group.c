/* Layer group hierarchy operations (EN1) and FX6 rasterization commands. */
#define PC_MEM_TAG MEM_DOC
#include "engine.h"
#include "compose.h"
#include "ops_vector.h"
#include "psd_fx.h"
#include <stdio.h>
#include <string.h>

int doc_group_span(const Document *d, int idx) {
	if (!d || idx < 0 || idx >= d->nlayers || d->layers[idx]->kind != LAYER_GROUP) return idx;
	uint64_t gid = d->layers[idx]->id;
	int lo = idx;
	while (lo > 0 && doc_is_descendant(d, lo - 1, gid)) lo--;
	return lo;
}

static bool group_has_doc_scope_fx_or_adj(const Document *d, int lo, int hi) {
	for (int k = lo; k <= hi; k++) {
		const Layer *l = d->layers[k];
		if (l->kind == LAYER_ADJUSTMENT || (l->kind == LAYER_FILL) || l->pixels.def[3] > 0.0f) return true;
	}
	return false;
}

static Rect group_union_bounds(const Document *d, int lo, int hi) {
	if (group_has_doc_scope_fx_or_adj(d, lo, hi)) return doc_bounds(d);
	Rect r = rect_make(0, 0, 0, 0);
	for (int k = lo; k <= hi; k++) {
		const Layer *l = d->layers[k];
		if (l->kind == LAYER_GROUP) continue;
		r = rect_union(r, layer_tile_bounds(l));
		r = rect_union(r, layer_fx_bounds(l));
	}
	return rect_isect(r, doc_bounds(d));
}

int layer_new_group(Session *s, const char *name, BlendMode blend, float opacity, bool from_active) {
	if (!s || !s->doc) return -1;
	Document *d = s->doc;
	char nm[96];
	if (name && name[0]) snprintf(nm, sizeof nm, "%s", name);
	else doc_unique_layer_name(d, "Group", nm, sizeof nm);
	float op = opacity < 0.0f ? 0.0f : (opacity > 1.0f ? 1.0f : opacity);
	if (from_active) {
		int act = d->active;
		if (act < 0 || act >= d->nlayers || !doc_layer_can(d, act, LOCK_ACT_DELETE, false)) return -1;
		uint64_t pid = d->layers[act]->parent_id;
		int lo = doc_group_span(d, act);
		Layer g;
		layer_init(&g, d, nm);
		g.kind = LAYER_GROUP;
		g.blend = blend;
		g.opacity = op;
		g.expanded = true;
		g.parent_id = pid;
		for (int k = lo; k <= act; k++)
			if (d->layers[k]->parent_id == pid) doc_set_parent(d, k, g.id);
		d->active = doc_insert_layer(d, act + 1, &g);
		for (int k = lo; k <= d->active; k++) session_invalidate_layer(s, d->layers[k]);
		session_refresh_ancestor_group_fx(s, pid);
		history_push(s, "Group Layers");
		return d->active;
	}
	Layer g;
	layer_init(&g, d, nm);
	g.kind = LAYER_GROUP;
	g.blend = blend;
	g.opacity = op;
	g.expanded = true;
	d->active = doc_insert_above_active(d, &g);
	history_push(s, "New Group");
	return d->active;
}

bool layer_ungroup(Session *s, int idx) {
	if (!s || !s->doc) return false;
	Document *d = s->doc;
	if (idx < 0 || idx >= d->nlayers || d->layers[idx]->kind != LAYER_GROUP) return false;
	if (d->nlayers <= 1 || !doc_layer_can(d, idx, LOCK_ACT_STYLE, false)) return false;
	const Layer *grp = d->layers[idx];
	uint64_t gid = grp->id, pid = grp->parent_id;
	bool full = grp->has_mask || (grp->fx && grp->fx->on && grp->fx->n > 0) ||
		grp->opacity < 1.0f || grp->blend != BLEND_PASS_THROUGH || !layer_blend_if_is_default(grp);
	if (full) session_invalidate(s, doc_bounds(d));
	else session_invalidate_layer(s, grp);
	for (int k = 0; k < idx; k++)
		if (d->layers[k]->parent_id == gid) doc_set_parent(d, k, pid);
	doc_remove_layer(d, idx);
	d->active = iclamp(idx - 1, 0, d->nlayers - 1);
	session_refresh_ancestor_group_fx(s, pid);
	history_push(s, "Ungroup Layers");
	return true;
}

bool layer_merge_group(Session *s, int idx) {
	if (!s || !s->doc) return false;
	Document *d = s->doc;
	if (idx < 0 || idx >= d->nlayers || d->layers[idx]->kind != LAYER_GROUP) return false;
	if (!doc_layer_can(d, idx, LOCK_ACT_DELETE, false)) {
		snprintf(s->status, sizeof s->status, "Group or a layer inside it is locked");
		return false;
	}
	int lo = doc_group_span(d, idx), cnt = idx - lo + 1;
	BlendMode orig_b = d->layers[idx]->blend;
	Layer nl;
	layer_init(&nl, d, d->layers[idx]->name);
	nl.parent_id = d->layers[idx]->parent_id;
	nl.visible = d->layers[idx]->visible;
	nl.clipped = d->layers[idx]->clipped;
	nl.blend = (orig_b == BLEND_PASS_THROUGH) ? BLEND_NORMAL : orig_b;
	nl.opacity = 1.0f;
	if (lo < idx) {
		Rect r = group_union_bounds(d, lo, idx);
		if (!rect_is_empty(r)) {
			const Layer **tl = xmalloc((size_t)cnt * sizeof(const Layer *));
			for (int k = 0; k < cnt - 1; k++) tl[k] = d->layers[lo + k];
			Layer top = *d->layers[idx];
			top.parent_id = 0;
			top.visible = true;
			top.blend = BLEND_NORMAL;
			tl[cnt - 1] = &top;
			Document tmp = *d; /* a copy owns neither the kid tree nor the hot table: compose builds its own */
			tmp.layers = tl; tmp.kids = NULL; tmp.kids_lock = 0; tmp.hot = NULL; tmp.hot_lock = 0;
			tmp.nlayers = cnt;
			for (int by = r.y0; by < r.y1; by += TILE_SIZE) {
				Rect b = rect_make(r.x0, by, r.x1, imin(by + TILE_SIZE, r.y1));
				size_t n = (size_t)rect_w(b) * rect_h(b);
				float *buf = xmalloc(n * 4 * sizeof(float));
				compose_region(&tmp, b, buf);
				surface_write_rgba_region(&nl.pixels, b, buf);
				xfree(buf);
			}
			xfree(tl); doc_kids_free(&tmp); doc_hot_free(&tmp);
		}
	}
	for (int k = idx; k >= lo; k--) doc_remove_layer(d, k);
	d->active = doc_insert_layer(d, lo, &nl);
	session_invalidate(s, doc_bounds(d));
	session_refresh_ancestor_group_fx(s, nl.parent_id);
	history_push(s, "Merge Group");
	return true;
}

static void init_default_blend_if(uint8_t bi[4][8]) {
	for (int c = 0; c < 4; c++) {
		bi[c][0] = 0; bi[c][1] = 0; bi[c][2] = 255; bi[c][3] = 255;
		bi[c][4] = 0; bi[c][5] = 0; bi[c][6] = 255; bi[c][7] = 255;
	}
}

bool layer_rasterize_style(Session *s, int idx) {
	Document *d = s ? s->doc : NULL;
	if (!d || idx < 0 || idx >= d->nlayers) return false;
	Layer *l = doc_layer_mut(d, idx);
	bool ok_kind = l->kind == LAYER_RASTER || l->kind == LAYER_SMART || l->kind == LAYER_TEXT || l->kind == LAYER_SHAPE;
	if (!ok_kind || !l->fx || l->fx->n <= 0) return false;
	if (l->fx->on && (!l->fx_stack || l->fx_stack->next + l->fx_stack->nover == 0))
		layer_rebuild_fx(d, l);
	Rect r = rect_isect(rect_union(layer_tile_bounds(l), layer_fx_bounds(l)), doc_bounds(d));
	uint64_t pid = l->parent_id;
	Surface ns;
	surface_init(&ns, l->pixels.fmt, l->pixels.def);
	if (!rect_is_empty(r) && l->fx->on) {
		Layer one = *l;
		one.parent_id = 0;
		one.clipped = false;
		one.has_mask = false;
		one.blend = BLEND_NORMAL;
		one.opacity = 1.0f;
		one.visible = true;
		init_default_blend_if(one.blend_if);
		const Layer *onep = &one;
		Document tmp = *d;
		tmp.layers = &onep; tmp.kids = NULL; tmp.kids_lock = 0; tmp.hot = NULL; tmp.hot_lock = 0;
		tmp.nlayers = 1;
		for (int by = r.y0; by < r.y1; by += TILE_SIZE) {
			Rect b = rect_make(r.x0, by, r.x1, imin(by + TILE_SIZE, r.y1));
			size_t n = (size_t)rect_w(b) * rect_h(b);
			float *buf = xmalloc(n * 4 * sizeof(float));
			compose_region(&tmp, b, buf);
			surface_write_rgba_region(&ns, b, buf);
			xfree(buf);
		} doc_hot_free(&tmp);
		surface_free(&l->pixels);
		l->pixels = ns;
	} else {
		surface_free(&ns);
	}
	l->fill_opacity = 1.0f;
	layer_fx_drop(l);
	l->fx_expanded = false;
	session_invalidate(s, r);
	session_refresh_ancestor_group_fx(s, pid);
	history_push(s, "Rasterize Layer Style");
	return true;
}

bool layer_group_duplicate(Session *s, int idx) {
	if (!s || !s->doc) return false;
	Document *d = s->doc;
	if (idx < 0 || idx >= d->nlayers || d->layers[idx]->kind != LAYER_GROUP) return false;
	int lo = doc_group_span(d, idx), cnt = idx - lo + 1;
	int ins_base = idx + 1;
	uint64_t out_pid = d->layers[idx]->parent_id;
	while (out_pid != 0) {
		int pg = doc_find_layer_by_id(d, out_pid);
		if (pg < 0 || doc_layer_can(d, pg, LOCK_ACT_STYLE, false)) break;
		ins_base = pg + 1;
		out_pid = d->layers[pg]->parent_id;
	}
	uint64_t *old_ids = xmalloc((size_t)cnt * sizeof(uint64_t));
	uint64_t *new_ids = xmalloc((size_t)cnt * sizeof(uint64_t));
	for (int k = 0; k < cnt; k++) {
		old_ids[k] = d->layers[lo + k]->id;
		new_ids[k] = next_id();
	}
	for (int k = 0; k < cnt; k++) {
		Layer cp;
		layer_clone(&cp, d->layers[lo + k]);
		cp.id = new_ids[k];
		cp.is_background = false;
		memset(&cp.locks, 0, sizeof cp.locks);
		bool remapped = false;
		for (int m = 0; m < cnt; m++)
			if (cp.parent_id == old_ids[m]) { cp.parent_id = new_ids[m]; remapped = true; break; }
		if (!remapped && k == cnt - 1) cp.parent_id = out_pid;
		if (k == cnt - 1) snprintf(cp.name, sizeof cp.name, "%.85s copy", d->layers[idx]->name);
		doc_insert_layer(d, ins_base + k, &cp);
	}
	xfree(old_ids);
	xfree(new_ids);
	d->active = ins_base + cnt - 1;
	for (int k = ins_base; k < ins_base + cnt; k++) session_invalidate_layer(s, d->layers[k]);
	session_refresh_ancestor_group_fx(s, out_pid);
	history_push(s, "Duplicate Group");
	return true;
}

bool layer_group_delete(Session *s, int idx) {
	if (!s || !s->doc) return false;
	Document *d = s->doc;
	if (idx < 0 || idx >= d->nlayers || d->layers[idx]->kind != LAYER_GROUP) return false;
	if (!doc_layer_can(d, idx, LOCK_ACT_DELETE, false)) {
		snprintf(s->status, sizeof s->status, "Group or a layer inside it is locked");
		return false;
	}
	int lo = doc_group_span(d, idx), cnt = idx - lo + 1;
	if (d->nlayers - cnt < 1) return false;
	uint64_t pid = d->layers[idx]->parent_id;
	session_invalidate(s, doc_bounds(d));
	for (int k = idx; k >= lo; k--) doc_remove_layer(d, k);
	d->active = iclamp(lo - 1, 0, d->nlayers - 1);
	session_refresh_ancestor_group_fx(s, pid);
	history_push(s, "Delete Group");
	return true;
}

static void resolve_drop_slot(const Document *d, const bool *skip, int min_i, int *slot_io, uint64_t *pid_out) {
	int n = d->nlayers, slot = iclamp(*slot_io, min_i, n);
	int ref = slot;
	while (ref < n && skip && skip[ref]) ref++;
	uint64_t pid = 0;
	if (ref < n) {
		int top_col = -1;
		uint64_t p = d->layers[ref]->parent_id;
		for (int guard = 0; p != 0 && guard < 32; guard++) {
			int pg = doc_find_layer_by_id(d, p);
			if (pg < 0) break;
			if (!d->layers[pg]->expanded) top_col = pg;
			p = d->layers[pg]->parent_id;
		}
		if (top_col >= 0) {
			int span_lo = doc_group_span(d, top_col);
			if (slot > span_lo) slot = iclamp(span_lo, min_i, n);
			pid = d->layers[top_col]->parent_id;
		} else if (d->layers[ref]->kind == LAYER_GROUP && d->layers[ref]->expanded) {
			pid = d->layers[ref]->id;
		} else {
			pid = d->layers[ref]->parent_id;
		}
	}
	*slot_io = slot;
	*pid_out = pid;
}

static void partition_layers_to_slot(Document *d, const bool *in, int slot, uint64_t target_pid) {
	int n = d->nlayers;
	const Layer **tmp = xmalloc(sizeof(const Layer *) * (size_t)n);
	int o = 0;
	for (int k = 0; k < slot; k++) if (!in[k]) tmp[o++] = d->layers[k];
	int moved_start = o;
	for (int k = 0; k < n; k++) if (in[k]) tmp[o++] = d->layers[k];
	int moved_end = o;
	for (int k = slot; k < n; k++) if (!in[k]) tmp[o++] = d->layers[k];
	memcpy(d->layers, tmp, sizeof(const Layer *) * (size_t)n);
	xfree(tmp); doc_struct_changed(d);
	for (int k = moved_start; k < moved_end; k++) {
		uint64_t lp = d->layers[k]->parent_id;
		bool internal = false;
		for (int j = moved_start; j < moved_end; j++)
			if (d->layers[j]->id == lp) { internal = true; break; }
		if (!internal && lp != target_pid) doc_set_parent(d, k, target_pid);
	}
}

bool layer_group_reorder(Session *s, int from, int to) {
	if (!s || !s->doc) return false;
	Document *d = s->doc;
	if (from < 0 || from >= d->nlayers || d->layers[from]->kind != LAYER_GROUP) return false;
	if (!doc_layer_can(d, from, LOCK_ACT_DELETE, false)) {
		snprintf(s->status, sizeof s->status, "Group or a layer inside it is locked");
		return false;
	}
	int lo = doc_group_span(d, from), n = d->nlayers;
	int min_i = d->layers[0]->is_background ? 1 : 0;
	to = iclamp(to, min_i, n - 1);
	if (to >= lo && to <= from) return false;
	int slot = (to > from) ? (to + 1) : to;
	if (slot > lo && slot <= from) return false;
	bool *in = xcalloc((size_t)n, 1);
	for (int k = lo; k <= from; k++) in[k] = true;
	uint64_t new_pid = 0;
	resolve_drop_slot(d, in, min_i, &slot, &new_pid);
	int pg = new_pid ? doc_find_layer_by_id(d, new_pid) : -1;
	if (pg >= 0 && !doc_layer_can(d, pg, LOCK_ACT_STYLE, false)) {
		xfree(in);
		snprintf(s->status, sizeof s->status, "Cannot move into a locked group");
		return false;
	}
	uint64_t gid = d->layers[from]->id, old_pid = d->layers[from]->parent_id;
	partition_layers_to_slot(d, in, slot, new_pid);
	xfree(in);
	d->active = iclamp(doc_find_layer_by_id(d, gid), 0, n - 1);
	session_invalidate(s, doc_bounds(d));
	session_refresh_ancestor_group_fx(s, old_pid);
	if (new_pid != old_pid) session_refresh_ancestor_group_fx(s, new_pid);
	history_push(s, "Layer Order");
	return true;
}

bool layer_move_into_group(Session *s, int from, int group_idx) {
	if (!s || !s->doc) return false;
	Document *d = s->doc;
	if (from < 0 || from >= d->nlayers || group_idx < 0 || group_idx >= d->nlayers) return false;
	if (d->layers[group_idx]->kind != LAYER_GROUP || from == group_idx || d->layers[from]->is_background) return false;
	if (!doc_layer_can(d, from, LOCK_ACT_DELETE, false) || !doc_layer_can(d, group_idx, LOCK_ACT_STYLE, false)) {
		snprintf(s->status, sizeof s->status, "Layer or target group is locked");
		return false;
	}
	if (d->layers[from]->kind == LAYER_GROUP && doc_is_descendant(d, group_idx, d->layers[from]->id)) return false;
	int lo = (d->layers[from]->kind == LAYER_GROUP) ? doc_group_span(d, from) : from;
	bool *in = xcalloc((size_t)d->nlayers, 1);
	for (int k = lo; k <= from; k++) in[k] = true;
	uint64_t active_id = d->layers[from]->id, gid = d->layers[group_idx]->id;
	uint64_t old_pid = d->layers[from]->parent_id;
	partition_layers_to_slot(d, in, group_idx, gid);
	xfree(in);
	int na = doc_find_layer_by_id(d, active_id);
	if (na >= 0) d->active = na;
	session_invalidate(s, doc_bounds(d));
	session_refresh_ancestor_group_fx(s, old_pid);
	if (gid != old_pid) session_refresh_ancestor_group_fx(s, gid);
	history_push(s, "Layer Order");
	return true;
}

/* ---- Move tool ---- */

static void translate_surface(Surface *sf, int dx, int dy) {
	Surface moved;
	surface_translated(&moved, sf, dx, dy);
	surface_free(sf);
	*sf = moved;
}

void layer_commit_offset(Session *s, Layer *l) {
	int dx = l->ox, dy = l->oy;
	if (!dx && !dy) return;
	Rect old_b = layer_tile_bounds(l);
	translate_surface(&l->pixels, dx, dy);
	if (l->has_mask) translate_surface(&l->mask, dx, dy); /* the mask travels with the layer it masks */
	if (l->kind == LAYER_SMART) layer_smart_offset(l, dx, dy);
	if (l->kind == LAYER_TEXT && l->text) text_translate(layer_text_mut(l), (double)dx, (double)dy);
	if (l->kind == LAYER_SHAPE && l->shape) shape_translate(layer_shape_mut(l), (float)dx, (float)dy);
	if (l->fx && l->fx->has_ref) { Fx *fx = layer_fx_mut(l); fx->ref[0] += dx; fx->ref[1] += dy; }
	l->ox = l->oy = 0;
	layer_commit_offset_after(s, l, dx, dy, old_b);
}
void layer_commit_offset_after(Session *s, Layer *l, int dx, int dy, Rect old_b) { /* content already moved (also the parallel Move commit) */
	if (l->kind == LAYER_FILL) session_invalidate_layer(s, l); /* keeps no offset: its content is back in place */
	bool sm_rebuilt = false;
	if (l->kind == LAYER_SMART) sm_rebuilt = layer_smart_after_move(s->doc, l);
	else if (l->kind == LAYER_SHAPE && l->shape) sm_rebuilt = layer_shape_after_move(s->doc, l, dx, dy);
	bool fx_rebuilt = false;
	if (sm_rebuilt || layer_fx_needs_rebuild_on_move(s->doc, l)) {
		if (l->kind == LAYER_GROUP) {
			tree_cache_inval_node_kind(&s->cache.tree, l->id, TREE_TILE_FULL);
			compose_fx_set_tree(&s->cache.tree);
		}
		layer_rebuild_fx(s->doc, l);
		if (l->kind == LAYER_GROUP) compose_fx_set_tree(NULL);
		fx_rebuilt = true;
	} else if (l->fx_stack) {
		FxStack *st = layer_fx_stack_mut(l);
		for (int k = 0; k < st->next; k++) translate_surface(&st->ext[k].pixels, dx, dy);
		for (int k = 0; k < st->nover; k++) translate_surface(&st->over[k].pixels, dx, dy);
	}
	if (sm_rebuilt || fx_rebuilt) {
		Rect u = rect_isect(rect_union(old_b, layer_tile_bounds(l)), doc_bounds(s->doc));
		if (!rect_is_empty(u)) {
			cache_invalidate_layer(&s->cache, s->doc, l, u);
			s->damage = rect_union(s->damage, u);
		}
	}
}

/* Move > Auto-Select: the topmost layer showing a pixel at (px, py). Hidden layers, fully locked
 * ones, and anything inside a hidden or fully locked group are clicked through (Rob's rule: the
 * Layers panel is the only way into a locked layer); the layer mask counts. -1: none. */
static inline bool layer_has_any_lock(const Layer *l) { return l->is_background || l->locks.all || l->locks.position || l->locks.pixels || l->locks.transparent; }
static inline bool layer_is_unmasked_solid_fill(const Layer *l) { return l->kind == LAYER_FILL && l->fill_kind == FILL_SOLID && (!l->has_mask || !l->mask_enabled || l->mask.def[0] > 0.5f / 255.0f); }

int layer_pick_at(const Document *d, int px, int py) {
	if (!d || px < 0 || py < 0 || px >= d->w || py >= d->h) return -1;
	for (int i = d->nlayers - 1; i >= 0; i--) {
		const Layer *l = d->layers[i];
		if (!l->visible || layer_has_any_lock(l) || layer_is_unmasked_solid_fill(l) || !doc_layer_can(d, i, LOCK_ACT_MOVE, false) || !doc_layer_can(d, i, LOCK_ACT_STYLE, false) || l->opacity <= 0.0f || l->kind == LAYER_GROUP || l->kind == LAYER_ADJUSTMENT) continue;
		bool through = false;
		uint64_t pid = l->parent_id;
		for (int guard = 0; pid != 0 && guard < 32 && !through; guard++) {
			int g = doc_find_layer_by_id(d, pid);
			if (g < 0) break;
			const Layer *gl = d->layers[g];
			through = !gl->visible || layer_has_any_lock(gl) || gl->opacity <= 0.0f ||
				(gl->has_mask && gl->mask_enabled && surface_sample0(&gl->mask, px - gl->ox, py - gl->oy) <= 0.5f / 255.0f);
			pid = gl->parent_id;
		}
		if (through) continue;
		float al = 1.0f;
		if (l->kind != LAYER_FILL) {
			float c[4];
			surface_read_rgba(&l->pixels, px - l->ox, py - l->oy, c);
			al = c[3];
		}
		if (l->has_mask && l->mask_enabled) al *= surface_sample0(&l->mask, px - l->ox, py - l->oy);
		if (al > 0.5f / 255.0f) return i;
	}
	return -1;
}

/* ---- several selected layers (PhotoCraft selected_layers) ---- */

static bool multi_live(const Document *d) {
	return d->multi_owner != 0 && d->active >= 0 && d->active < d->nlayers && d->layers[d->active]->id == d->multi_owner;
}

bool layer_is_selected(const Document *d, int i) {
	if (!d || i < 0 || i >= d->nlayers) return false;
	return i == d->active || (multi_live(d) && d->layers[i]->selected);
}

int layer_selected_count(const Document *d) {
	if (!d || d->nlayers <= 0) return 0; else if (!multi_live(d)) return 1;
	const DocHotTable *h = doc_hot_ensure(d); if (h) return h->nselected_flag;
	int n = 0; for (int i = 0; i < d->nlayers; i++) n += layer_is_selected(d, i); return n;
}

/* Make the flags say what is selected now (the active layer alone if they had lapsed). */
static void multi_take(Document *d) {
	if (!multi_live(d)) {
		for (int k = 0; k < d->nlayers; k++)
			if (d->layers[k]->selected) doc_layer_mut(d, k)->selected = false;
		if (!d->layers[d->active]->selected) doc_layer_mut(d, d->active)->selected = true;
	}
	d->multi_owner = d->layers[d->active]->id;
}

static void multi_make_active(Session *s, int i) {
	Document *d = s->doc;
	if (d->active != i) s->mask_edit = false;
	d->active = i;
	if (!d->layers[i]->selected) doc_layer_mut(d, i)->selected = true;
	d->multi_owner = d->layers[i]->id;
}

void layer_select_toggle(Session *s, int i) {
	Document *d = s ? s->doc : NULL;
	if (!d || i < 0 || i >= d->nlayers) return;
	multi_take(d);
	if (!d->layers[i]->selected) { multi_make_active(s, i); return; }
	if (layer_selected_count(d) <= 1) return; /* one layer stays selected */
	doc_layer_mut(d, i)->selected = false;
	if (i != d->active) return;
	for (int k = d->nlayers - 1; k >= 0; k--)
		if (d->layers[k]->selected) { multi_make_active(s, k); return; }
}

void layer_select_range(Session *s, int i) {
	Document *d = s ? s->doc : NULL;
	if (!d || i < 0 || i >= d->nlayers) return;
	int a = d->active;
	for (int k = 0; k < d->nlayers; k++) {
		bool sel = k >= imin(a, i) && k <= imax(a, i);
		if (d->layers[k]->selected != sel) doc_layer_mut(d, k)->selected = sel;
	}
	multi_make_active(s, i);
}

void layer_select_keep(Session *s, int i) {
	Document *d = s ? s->doc : NULL;
	if (!d || i < 0 || i >= d->nlayers) return;
	if (layer_selected_count(d) > 1 && layer_is_selected(d, i)) { multi_take(d); multi_make_active(s, i); }
	else layer_select(s, i);
}

static bool layer_ancestors_pickable(const Document *d, const Layer *l) {
	uint64_t pid = l->parent_id;
	for (int guard = 0; pid != 0 && guard < 32; guard++) {
		int g = doc_find_layer_by_id(d, pid);
		if (g < 0) break;
		const Layer *gl = d->layers[g];
		if (!gl->visible || layer_has_any_lock(gl) || gl->opacity <= 0.0f) return false;
		pid = gl->parent_id;
	}
	return true;
}

static Rect layer_pick_bounds(const Document *d, const Layer *l) {
	Rect b;
	if (l->kind == LAYER_FILL) {
		b = doc_bounds(d);
	} else {
		b = surface_content_bounds(&l->pixels);
		if (rect_is_empty(b)) return b;
		b = rect_make(b.x0 + l->ox, b.y0 + l->oy, b.x1 + l->ox, b.y1 + l->oy);
	}
	if (l->has_mask && l->mask_enabled && l->mask.def[0] <= 0.5f / 255.0f) {
		Rect mb = surface_content_bounds(&l->mask);
		if (rect_is_empty(mb)) return mb;
		mb = rect_make(mb.x0 + l->ox, mb.y0 + l->oy, mb.x1 + l->ox, mb.y1 + l->oy);
		b = rect_isect(b, mb);
	}
	return b;
}

/* whole: only layers with every pixel inside the box (a group: every pickable layer in it). */
int layer_select_in_rect(Session *s, Rect box, bool add, bool pick_group, bool whole) {
	Document *d = s ? s->doc : NULL;
	if (!d || rect_is_empty(box)) return 0;
	uint8_t *hit = xcalloc((size_t)d->nlayers, 1); /* 1 taken, 2 reaches outside the box */
	int nhit = 0, top = -1;
	for (int i = 0; i < d->nlayers; i++) {
		const Layer *l = d->layers[i];
		if (!l->visible || l->opacity <= 0.0f || l->kind == LAYER_GROUP || l->kind == LAYER_ADJUSTMENT || layer_is_unmasked_solid_fill(l)) continue;
		if (layer_has_any_lock(l) || !doc_layer_can(d, i, LOCK_ACT_MOVE, false) || !doc_layer_can(d, i, LOCK_ACT_STYLE, false)) continue;
		if (!layer_ancestors_pickable(d, l)) continue;
		int target = i;
		if (pick_group) {
			for (int guard = 0; guard < 32 && d->layers[target]->parent_id != 0; guard++) {
				int g = doc_find_layer_by_id(d, d->layers[target]->parent_id);
				if (g < 0) break;
				target = g;
			}
			if (layer_has_any_lock(d->layers[target]) || !doc_layer_can(d, target, LOCK_ACT_MOVE, false)) continue;
		}
		if (hit[target] == 2 || (hit[target] && !whole)) continue;
		if (!whole && l->kind != LAYER_FILL && rect_is_empty(rect_isect(layer_tile_bounds(l), box))) continue;
		Rect b = layer_pick_bounds(d, l), in = rect_isect(b, box);
		if (rect_is_empty(b) || (!whole && rect_is_empty(in))) continue;
		hit[target] = whole && memcmp(&in, &b, sizeof b) ? 2 : 1;
	}
	for (int k = 0; k < d->nlayers; k++) if (hit[k] == 1) { nhit++; top = k; }
	if (nhit > 0) {
		if (add) multi_take(d);
		else for (int k = 0; k < d->nlayers; k++)
			if (d->layers[k]->selected) doc_layer_mut(d, k)->selected = false;
		for (int k = 0; k < d->nlayers; k++)
			if (hit[k] == 1 && !d->layers[k]->selected) doc_layer_mut(d, k)->selected = true;
		multi_make_active(s, top);
	}
	xfree(hit);
	return nhit;
}

/* What a Move drag or a multi-layer command acts on: the selected layers and everything inside a
 * selected group. */
bool layer_in_move_set(const Document *d, int k) {
	if (layer_is_selected(d, k)) return true;
	uint64_t pid = d->layers[k]->parent_id;
	for (int guard = 0; pid != 0 && guard < 32; guard++) {
		int g = doc_find_layer_by_id(d, pid);
		if (g < 0) return false;
		if (layer_is_selected(d, g)) return true;
		pid = d->layers[g]->parent_id;
	}
	return false;
}

Rect move_set_bounds(const Document *d, const int *idx, int n) {
	Rect r = rect_make(0, 0, 0, 0);
	for (int i = 0; i < n; i++) {
		const Layer *l = d->layers[idx[i]];
		if (l->kind == LAYER_GROUP) {
			if (l->has_mask) r = rect_union(r, surface_tile_bounds(&l->mask));
			r = rect_union(r, layer_fx_bounds(l));
			continue;
		}
		if (l->kind == LAYER_ADJUSTMENT || l->kind == LAYER_FILL || l->pixels.def[3] > 0.0f) return doc_bounds(d);
		r = rect_union(r, layer_tile_bounds(l));
		r = rect_union(r, layer_fx_bounds(l));
	}
	return rect_isect(r, doc_bounds(d));
}

static void refresh_all_group_fx(Session *s) {
	Document *d = s ? s->doc : NULL;
	if (!d) return;
	for (int i = 0; i < d->nlayers; i++) {
		Layer *l = doc_layer_mut(d, i);
		if (l->kind != LAYER_GROUP) continue;
		bool has_fx = (l->fx && l->fx->on && l->fx->n > 0) ||
			(l->fx_stack && (l->fx_stack->next > 0 || l->fx_stack->nover > 0));
		if (has_fx) session_refresh_layer_fx(s, l);
	}
}

int layer_delete_selected(Session *s) {
	Document *d = s ? s->doc : NULL;
	if (!d || layer_selected_count(d) < 2) return 0;
	bool *gone = xcalloc((size_t)d->nlayers, 1);
	int cnt = 0, lowest = d->nlayers;
	for (int k = 0; k < d->nlayers; k++) {
		if (!layer_in_move_set(d, k) || d->layers[k]->is_background) continue;
		if (!doc_layer_can(d, k, LOCK_ACT_STYLE, false)) {
			xfree(gone);
			snprintf(s->status, sizeof s->status, "A selected layer is locked: cannot delete");
			return 0;
		}
		gone[k] = true; cnt++; lowest = imin(lowest, k);
	}
	if (cnt == 0 || cnt >= d->nlayers) { xfree(gone); return 0; } /* one layer has to stay */
	session_invalidate(s, doc_bounds(d));
	for (int k = d->nlayers - 1; k >= 0; k--) if (gone[k]) doc_remove_layer(d, k);
	xfree(gone);
	d->multi_owner = 0;
	d->active = iclamp(lowest - 1, 0, d->nlayers - 1);
	refresh_all_group_fx(s);
	history_push(s, "Delete Layers");
	return cnt;
}

/* Ctrl+G with several layers selected: they (and the contents of selected groups) are gathered,
 * in their order, where the topmost of them was, under one new group there. */
int layer_group_selected(Session *s) {
	Document *d = s ? s->doc : NULL;
	if (!d || layer_selected_count(d) < 2) return -1;
	int n = d->nlayers, top = -1, ns = 0;
	bool *in = xcalloc((size_t)n, 1);
	for (int k = 0; k < n; k++) {
		if (!layer_in_move_set(d, k) || d->layers[k]->is_background) continue;
		if (!doc_layer_can(d, k, LOCK_ACT_STYLE, false)) {
			xfree(in);
			snprintf(s->status, sizeof s->status, "Cannot group locked layers");
			return -1;
		}
		in[k] = true; top = k; ns++;
	}
	if (ns < 1) { xfree(in); return -1; }
	uint64_t pid = d->layers[top]->parent_id;
	while (pid != 0) { /* the group goes where the topmost one is, among its own siblings */
		int p = doc_find_layer_by_id(d, pid);
		if (p < 0 || !in[p]) break;
		pid = d->layers[p]->parent_id;
	}
	const Layer **tmp = xmalloc(sizeof(const Layer *) * (size_t)n);
	int o = 0;
	for (int k = 0; k < n; k++) {
		if (k == top) for (int j = 0; j < n; j++) if (in[j]) tmp[o++] = d->layers[j];
		if (!in[k]) tmp[o++] = d->layers[k];
	}
	memcpy(d->layers, tmp, sizeof(const Layer *) * (size_t)n);
	xfree(tmp); doc_struct_changed(d);
	int last = ns - 1; /* the gathered run starts after the layers that were under the topmost one */
	for (int k = 0; k < top; k++) if (!in[k]) last++;
	Layer g;
	char nm[96];
	doc_unique_layer_name(d, "Group", nm, sizeof nm);
	layer_init(&g, d, nm);
	g.kind = LAYER_GROUP;
	g.blend = BLEND_PASS_THROUGH;
	g.opacity = 1.0f;
	g.expanded = true;
	g.parent_id = pid;
	for (int k = last - ns + 1; k <= last; k++) {
		uint64_t lp = d->layers[k]->parent_id;
		bool root = true;
		for (int j = last - ns + 1; j <= last; j++) if (d->layers[j]->id == lp) root = false;
		if (root) doc_set_parent(d, k, g.id);
	}
	xfree(in);
	d->multi_owner = 0;
	d->active = doc_insert_layer(d, last + 1, &g);
	session_invalidate(s, doc_bounds(d));
	refresh_all_group_fx(s);
	history_push(s, "Group Layers");
	return d->active;
}

int layer_settle_parent(Document *d, int i) {
	if (i < 0 || i >= d->nlayers) return i;
	if (i + 1 >= d->nlayers) {
		if (d->layers[i]->parent_id != 0) doc_set_parent(d, i, 0);
		return i;
	}
	const Layer *above = d->layers[i + 1];
	if (above->kind == LAYER_GROUP && above->expanded) {
		if (d->layers[i]->parent_id != above->id) doc_set_parent(d, i, above->id);
		return i;
	}
	if (above->kind == LAYER_GROUP) { /* a closed group: its contents are under it, so go below them */
		uint64_t gid = above->id, pid = above->parent_id;
		int lo = i;
		while (lo > 0 && doc_is_descendant(d, lo - 1, gid)) lo--;
		if (d->layers[i]->parent_id != pid) doc_set_parent(d, i, pid);
		if (lo < i) { doc_move_layer(d, i, lo); i = lo; }
		return i;
	}
	if (d->layers[i]->parent_id != above->parent_id) doc_set_parent(d, i, above->parent_id);
	return i;
}

void layer_reorder_selected(Session *s, int slot) {
	Document *d = s ? s->doc : NULL;
	if (!d || d->nlayers < 2) return;
	int n = d->nlayers, cnt = 0, single = -1;
	bool *in = xcalloc((size_t)n, 1);
	for (int k = 0; k < n; k++) {
		if (!layer_in_move_set(d, k) || d->layers[k]->is_background) continue;
		if (!doc_layer_can(d, k, LOCK_ACT_STYLE, false)) {
			xfree(in);
			snprintf(s->status, sizeof s->status, "A selected layer is locked: cannot reorder");
			return;
		}
		in[k] = true; single = k; cnt++;
	}
	if (cnt == 0) { xfree(in); return; }
	if (cnt == 1) {
		xfree(in);
		int to = slot > single ? slot - 1 : slot;
		layer_reorder(s, single, to);
		return;
	}
	int min_i = d->layers[0]->is_background ? 1 : 0;
	slot = iclamp(slot, min_i, n);
	uint64_t active_id = (d->active >= 0 && d->active < n) ? d->layers[d->active]->id : 0;
	uint64_t target_pid = 0;
	resolve_drop_slot(d, in, min_i, &slot, &target_pid);
	int pg = target_pid ? doc_find_layer_by_id(d, target_pid) : -1;
	if (pg >= 0 && !doc_layer_can(d, pg, LOCK_ACT_STYLE, false)) {
		xfree(in);
		snprintf(s->status, sizeof s->status, "Cannot move into a locked group");
		return;
	}
	partition_layers_to_slot(d, in, slot, target_pid);
	xfree(in);
	for (int k = 0; k < n; k++) if (d->layers[k]->id == active_id) { d->active = k; break; }
	session_invalidate(s, doc_bounds(d));
	refresh_all_group_fx(s);
	history_push(s, "Layer Order");
}

void layer_move_selected_into_group(Session *s, int group_idx) {
	Document *d = s ? s->doc : NULL;
	if (!d || d->nlayers < 2 || group_idx < 0 || group_idx >= d->nlayers) return;
	if (d->layers[group_idx]->kind != LAYER_GROUP || !doc_layer_can(d, group_idx, LOCK_ACT_STYLE, false)) {
		snprintf(s->status, sizeof s->status, "Target group is locked");
		return;
	}
	int n = d->nlayers, cnt = 0;
	bool *in = xcalloc((size_t)n, 1);
	for (int k = 0; k < n; k++) {
		if (!layer_in_move_set(d, k) || d->layers[k]->is_background) continue;
		if (!doc_layer_can(d, k, LOCK_ACT_STYLE, false)) {
			xfree(in);
			snprintf(s->status, sizeof s->status, "A selected layer is locked: cannot move");
			return;
		}
		in[k] = true; cnt++;
	}
	if (cnt == 0 || in[group_idx]) { xfree(in); return; }
	uint64_t active_id = (d->active >= 0 && d->active < n) ? d->layers[d->active]->id : 0;
	partition_layers_to_slot(d, in, group_idx, d->layers[group_idx]->id);
	xfree(in);
	for (int k = 0; k < n; k++) if (d->layers[k]->id == active_id) { d->active = k; break; }
	session_invalidate(s, doc_bounds(d));
	refresh_all_group_fx(s);
	history_push(s, "Layer Order");
}
