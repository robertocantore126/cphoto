/* Layer group hierarchy operations (EN1) and FX6 rasterization commands. */
#define PC_MEM_TAG MEM_DOC
#include "engine.h"
#include "compose.h"
#include "psd_fx.h"
#include <stdio.h>
#include <string.h>

int doc_group_span(const Document *d, int idx) {
	if (!d || idx < 0 || idx >= d->nlayers || d->layers[idx].kind != LAYER_GROUP) return idx;
	uint64_t gid = d->layers[idx].id;
	int lo = idx;
	while (lo > 0 && doc_is_descendant(d, lo - 1, gid)) lo--;
	return lo;
}

static bool group_has_doc_scope_fx_or_adj(const Document *d, int lo, int hi) {
	for (int k = lo; k <= hi; k++) {
		const Layer *l = &d->layers[k];
		if (l->kind == LAYER_ADJUSTMENT || (l->kind == LAYER_FILL && cphoto_env_on("CPHOTO_FILL_LAYERS")) || l->pixels.def[3] > 0.0f) return true;
	}
	return false;
}

static Rect group_union_bounds(const Document *d, int lo, int hi) {
	if (group_has_doc_scope_fx_or_adj(d, lo, hi)) return doc_bounds(d);
	Rect r = rect_make(0, 0, 0, 0);
	for (int k = lo; k <= hi; k++) {
		const Layer *l = &d->layers[k];
		if (l->kind == LAYER_GROUP) continue;
		r = rect_union(r, layer_tile_bounds(l));
		r = rect_union(r, layer_fx_bounds(l));
	}
	return rect_isect(r, doc_bounds(d));
}

int layer_new_group(Session *s, const char *name, BlendMode blend, float opacity, bool from_active) {
	if (!s || !s->doc || !cphoto_env_on("CPHOTO_GROUPS")) return -1;
	Document *d = s->doc;
	char nm[96];
	if (name && name[0]) snprintf(nm, sizeof nm, "%s", name);
	else doc_unique_layer_name(d, "Group", nm, sizeof nm);
	float op = opacity < 0.0f ? 0.0f : (opacity > 1.0f ? 1.0f : opacity);
	if (from_active) {
		int act = d->active;
		if (act < 0 || act >= d->nlayers || d->layers[act].is_background) return -1;
		int lo = doc_group_span(d, act);
		uint64_t pid = d->layers[act].parent_id;
		Layer g;
		layer_init(&g, d, nm);
		g.kind = LAYER_GROUP;
		g.blend = blend;
		g.opacity = op;
		g.expanded = true;
		g.parent_id = pid;
		for (int k = lo; k <= act; k++)
			if (d->layers[k].parent_id == pid) d->layers[k].parent_id = g.id;
		d->active = doc_insert_layer(d, act + 1, &g);
		for (int k = lo; k <= d->active; k++) session_invalidate_layer(s, &d->layers[k]);
		history_push(s, "Group Layers");
		return d->active;
	}
	int act = d->active;
	uint64_t pid = (act >= 0 && act < d->nlayers) ? d->layers[act].parent_id : 0;
	int ins = (act >= 0 && act < d->nlayers) ? act + 1 : d->nlayers;
	Layer g;
	layer_init(&g, d, nm);
	g.kind = LAYER_GROUP;
	g.blend = blend;
	g.opacity = op;
	g.expanded = true;
	g.parent_id = pid;
	d->active = doc_insert_layer(d, ins, &g);
	history_push(s, "New Group");
	return d->active;
}

bool layer_ungroup(Session *s, int idx) {
	if (!s || !s->doc || !cphoto_env_on("CPHOTO_GROUPS")) return false;
	Document *d = s->doc;
	if (idx < 0 || idx >= d->nlayers || d->layers[idx].kind != LAYER_GROUP) return false;
	if (d->nlayers <= 1) return false;
	const Layer *grp = &d->layers[idx];
	uint64_t gid = grp->id, pid = grp->parent_id;
	bool full = grp->has_mask || (grp->fx && grp->fx->on && grp->fx->n > 0) ||
		grp->opacity < 1.0f || grp->blend != BLEND_PASS_THROUGH || !layer_blend_if_is_default(grp);
	if (full) session_invalidate(s, doc_bounds(d));
	else session_invalidate_layer(s, grp);
	for (int k = 0; k < idx; k++)
		if (d->layers[k].parent_id == gid) d->layers[k].parent_id = pid;
	doc_remove_layer(d, idx);
	d->active = iclamp(idx - 1, 0, d->nlayers - 1);
	history_push(s, "Ungroup Layers");
	return true;
}

bool layer_merge_group(Session *s, int idx) {
	if (!s || !s->doc || !cphoto_env_on("CPHOTO_GROUPS")) return false;
	Document *d = s->doc;
	if (idx < 0 || idx >= d->nlayers || d->layers[idx].kind != LAYER_GROUP) return false;
	int lo = doc_group_span(d, idx), cnt = idx - lo + 1;
	BlendMode orig_b = d->layers[idx].blend;
	Layer nl;
	layer_init(&nl, d, d->layers[idx].name);
	nl.parent_id = d->layers[idx].parent_id;
	nl.visible = d->layers[idx].visible;
	nl.blend = (orig_b == BLEND_PASS_THROUGH) ? BLEND_NORMAL : orig_b;
	nl.opacity = 1.0f;
	if (lo < idx) {
		Rect r = group_union_bounds(d, lo, idx);
		if (!rect_is_empty(r)) {
			Layer *tl = xcalloc((size_t)cnt, sizeof(Layer));
			memcpy(tl, &d->layers[lo], (size_t)cnt * sizeof(Layer));
			tl[cnt - 1].parent_id = 0;
			tl[cnt - 1].visible = true;
			tl[cnt - 1].blend = BLEND_NORMAL;
			Document tmp = *d;
			tmp.layers = tl;
			tmp.nlayers = cnt;
			for (int by = r.y0; by < r.y1; by += TILE_SIZE) {
				Rect b = rect_make(r.x0, by, r.x1, imin(by + TILE_SIZE, r.y1));
				size_t n = (size_t)rect_w(b) * rect_h(b);
				float *buf = xmalloc(n * 4 * sizeof(float));
				compose_region(&tmp, b, buf);
				surface_write_rgba_region(&nl.pixels, b, buf);
				xfree(buf);
			}
			xfree(tl);
		}
	}
	for (int k = idx; k >= lo; k--) doc_remove_layer(d, k);
	d->active = doc_insert_layer(d, lo, &nl);
	session_invalidate(s, doc_bounds(d));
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
	if (!d || idx < 0 || idx >= d->nlayers || !cphoto_env_on("CPHOTO_FX_CMDS")) return false;
	Layer *l = &d->layers[idx];
	if (l->kind != LAYER_RASTER || !l->fx || l->fx->n <= 0) return false;
	if (l->fx->on && (!l->fx_stack || l->fx_stack->next + l->fx_stack->nover == 0))
		layer_rebuild_fx(d, l);
	Rect r = rect_isect(rect_union(layer_tile_bounds(l), layer_fx_bounds(l)), doc_bounds(d));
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
		Document tmp = *d;
		tmp.layers = &one;
		tmp.nlayers = 1;
		for (int by = r.y0; by < r.y1; by += TILE_SIZE) {
			Rect b = rect_make(r.x0, by, r.x1, imin(by + TILE_SIZE, r.y1));
			size_t n = (size_t)rect_w(b) * rect_h(b);
			float *buf = xmalloc(n * 4 * sizeof(float));
			compose_region(&tmp, b, buf);
			surface_write_rgba_region(&ns, b, buf);
			xfree(buf);
		}
		surface_free(&l->pixels);
		l->pixels = ns;
	} else {
		surface_free(&ns);
	}
	l->fill_opacity = 1.0f;
	layer_fx_drop(l);
	l->fx_expanded = false;
	session_invalidate(s, r);
	history_push(s, "Rasterize Layer Style");
	return true;
}

bool layer_group_duplicate(Session *s, int idx) {
	if (!s || !s->doc || !cphoto_env_on("CPHOTO_GROUPS")) return false;
	Document *d = s->doc;
	if (idx < 0 || idx >= d->nlayers || d->layers[idx].kind != LAYER_GROUP) return false;
	int lo = doc_group_span(d, idx), cnt = idx - lo + 1;
	uint64_t *old_ids = xmalloc((size_t)cnt * sizeof(uint64_t));
	uint64_t *new_ids = xmalloc((size_t)cnt * sizeof(uint64_t));
	for (int k = 0; k < cnt; k++) {
		old_ids[k] = d->layers[lo + k].id;
		new_ids[k] = next_id();
	}
	for (int k = 0; k < cnt; k++) {
		Layer cp;
		layer_clone(&cp, &d->layers[lo + k]);
		cp.id = new_ids[k];
		cp.is_background = false;
		memset(&cp.locks, 0, sizeof cp.locks);
		for (int m = 0; m < cnt; m++)
			if (cp.parent_id == old_ids[m]) { cp.parent_id = new_ids[m]; break; }
		if (k == cnt - 1) snprintf(cp.name, sizeof cp.name, "%.85s copy", d->layers[idx].name);
		doc_insert_layer(d, idx + 1 + k, &cp);
	}
	xfree(old_ids);
	xfree(new_ids);
	d->active = idx + cnt;
	for (int k = idx + 1; k <= idx + cnt; k++) session_invalidate_layer(s, &d->layers[k]);
	history_push(s, "Duplicate Group");
	return true;
}

bool layer_group_delete(Session *s, int idx) {
	if (!s || !s->doc || !cphoto_env_on("CPHOTO_GROUPS")) return false;
	Document *d = s->doc;
	if (idx < 0 || idx >= d->nlayers || d->layers[idx].kind != LAYER_GROUP) return false;
	int lo = doc_group_span(d, idx), cnt = idx - lo + 1;
	if (d->nlayers - cnt < 1) return false;
	session_invalidate(s, doc_bounds(d));
	for (int k = idx; k >= lo; k--) doc_remove_layer(d, k);
	d->active = iclamp(lo - 1, 0, d->nlayers - 1);
	history_push(s, "Delete Group");
	return true;
}

bool layer_group_reorder(Session *s, int from, int to) {
	if (!s || !s->doc || !cphoto_env_on("CPHOTO_GROUPS")) return false;
	Document *d = s->doc;
	if (from < 0 || from >= d->nlayers || d->layers[from].kind != LAYER_GROUP) return false;
	int lo = doc_group_span(d, from), cnt = from - lo + 1;
	int min_i = d->layers[0].is_background ? 1 : 0;
	to = iclamp(to, min_i, d->nlayers - 1);
	if (to >= lo && to < from) to = lo - 1;
	if (to < min_i || (to >= lo && to <= from)) return false;
	if (to > from && to < d->nlayers - 1 && d->layers[to].kind != LAYER_GROUP && d->layers[to + 1].parent_id != 0) {
		while (to < d->nlayers - 1 && d->layers[to].parent_id != 0 && d->layers[to + 1].kind != LAYER_GROUP) to++;
		if (d->layers[to + 1].kind == LAYER_GROUP) to++;
	}
	if (to < lo && d->layers[to].kind == LAYER_GROUP) to = doc_group_span(d, to);
	Layer *blk = xmalloc((size_t)cnt * sizeof(Layer));
	memcpy(blk, &d->layers[lo], (size_t)cnt * sizeof(Layer));
	if (to > from) {
		int shift = to - from;
		memmove(&d->layers[lo], &d->layers[from + 1], (size_t)shift * sizeof(Layer));
		memcpy(&d->layers[lo + shift], blk, (size_t)cnt * sizeof(Layer));
		d->active = lo + shift + cnt - 1;
	} else {
		int shift = lo - to;
		memmove(&d->layers[to + cnt], &d->layers[to], (size_t)shift * sizeof(Layer));
		memcpy(&d->layers[to], blk, (size_t)cnt * sizeof(Layer));
		d->active = to + cnt - 1;
	}
	xfree(blk);
	session_invalidate(s, doc_bounds(d));
	history_push(s, "Layer Order");
	return true;
}
