/* Selecting the layers a rectangle touches, or holds completely. */
#define PC_MEM_TAG MEM_DOC
#include "engine.h"
#include "engine_group.h"
#include "compose.h"
#include "job.h"
#include "trace/trace.h"
#include <string.h>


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

static bool rect_in_rect(Rect inner, Rect outer) {
	return inner.x0 >= outer.x0 && inner.y0 >= outer.y0 && inner.x1 <= outer.x1 && inner.y1 <= outer.y1;
}

static uint32_t sel_id_find(const uint64_t *ht_id, const int *ht_idx, uint32_t mask, uint64_t id) {
	uint32_t h = (uint32_t)((id * 0x9E3779B97F4A7C15ULL) >> 32) & mask;
	while (ht_id[h] && ht_id[h] != id) h = (h + 1u) & mask;
	return ht_id[h] == id ? (uint32_t)ht_idx[h] : UINT32_MAX;
}

/* A pixel that shows inside box, by the small copies alone: false when they show none or are not there. One of theirs stands
 * for a square of pixels, so only squares that are all inside say something. */
static bool mini_shows(const Layer *l, Rect box) {
	const Surface *s = &l->pixels;
	if (s->fmt.mode != MODE_RGB || s->fmt.sample != SAMPLE_U8 || !s->fmt.alpha) return false;
	for (int i = 0; i < s->cap; i++) {
		const Tile *t = s->slots[i].t;
		const uint8_t *m = t ? t->mini : NULL;
		if (!m) continue;
		Rect tr = tile_rect(s->slots[i].x, s->slots[i].y);
		int ox = tr.x0 + l->ox, oy = tr.y0 + l->oy;
		int x0 = imax(0, (box.x0 - ox + MINI_STEP - 1) / MINI_STEP), x1 = imin(MINI, (box.x1 - ox) / MINI_STEP);
		int y0 = imax(0, (box.y0 - oy + MINI_STEP - 1) / MINI_STEP), y1 = imin(MINI, (box.y1 - oy) / MINI_STEP);
		if (box.x1 <= ox || box.y1 <= oy) continue;
		for (int y = y0; y < y1; y++) for (int x = x0; x < x1; x++) if (m[(y * MINI + x) * 4 + 3]) return true;
	}
	return false;
}

/* A pixel that shows outside box, by the small copies alone. */
static bool mini_shows_outside(const Layer *l, Rect tb, Rect box) {
	return mini_shows(l, rect_make(tb.x0, tb.y0, tb.x1, box.y0)) || mini_shows(l, rect_make(tb.x0, box.y1, tb.x1, tb.y1)) ||
		mini_shows(l, rect_make(tb.x0, tb.y0, box.x0, tb.y1)) || mini_shows(l, rect_make(box.x1, tb.y0, tb.x1, tb.y1));
}

static bool mask_cuts(const Layer *l) { return l->has_mask && l->mask_enabled && l->mask.def[0] <= 0.5f / 255.0f; }

typedef struct { const Document *d; const int *v; uint8_t *seen; Rect box; bool whole; } SeenJob;
static void seen_worker(void *ctx, int i) {
	const SeenJob *j = ctx;
	const Layer *l = j->d->layers[j->v[i]];
	Rect tb = layer_tile_bounds(l);
	bool cut = mask_cuts(l), apart = rect_is_empty(rect_isect(tb, j->box));
	if (!cut && j->whole && (apart || rect_in_rect(tb, j->box))) j->seen[j->v[i]] = mini_shows(l, tb) || !rect_is_empty(surface_content_bounds(&l->pixels));
	else if (!cut && !j->whole && mini_shows(l, j->box)) j->seen[j->v[i]] = 1;
	else if (!cut && j->whole && mini_shows_outside(l, tb, j->box)) j->seen[j->v[i]] = 2;
	else if (!apart || j->whole) (void)layer_pick_bounds(j->d, l);
}

/* On every core, what the box decides on: 1 for a layer that shows a pixel in it (whole: one anywhere, asked for the
 * layers fully inside or outside; 2 for one across the edge that shows a pixel outside), else its bounds are found and remembered with the surface. */
static uint8_t *layers_seen(const Document *d, Rect box, bool whole, bool in_groups) {
	uint8_t *seen = xcalloc((size_t)imax(1, d->nlayers), 1);
	int n = 0, *v = xmalloc((size_t)imax(1, d->nlayers) * sizeof(int));
	for (int i = 0; i < d->nlayers; i++) {
		const Layer *l = d->layers[i];
		if (!l->visible || l->kind == LAYER_GROUP || l->kind == LAYER_ADJUSTMENT || l->kind == LAYER_FILL || !l->pixels.count) continue;
		if (!l->pixels.fmt.alpha || l->pixels.def[3] > 0.0f) continue;
		/* a layer outside only matters to the group it is in */
		if ((whole && in_groups) || !rect_is_empty(rect_isect(layer_tile_bounds(l), box))) v[n++] = i;
	}
	SeenJob j = { d, v, seen, box, whole };
	par_for(n, seen_worker, &j);
	xfree(v);
	return seen;
}

/* whole: only layers with every pixel inside the box (a group: every pickable layer in it). */
int layer_select_in_rect(Session *s, Rect box, bool add, bool pick_group, bool whole) {
	Document *d = s ? s->doc : NULL;
	if (!d || rect_is_empty(box)) return 0;
	PC_ZONE_BEGIN("select.in_rect", CAT_UI);
	doc_hot_settle(d);
	uint8_t *seen = layers_seen(d, box, whole, pick_group);
	int n = d->nlayers;
	uint32_t cap = 16u;
	while (cap < (uint32_t)(n + 1) * 2u) cap *= 2u;
	uint64_t *ht_id = xcalloc(cap, sizeof(uint64_t));
	int *ht_idx = xmalloc((size_t)cap * sizeof(int));
	for (int i = 0; i < n; i++) {
		uint64_t id = d->layers[i]->id;
		uint32_t h = (uint32_t)((id * 0x9E3779B97F4A7C15ULL) >> 32) & (cap - 1u);
		while (ht_id[h]) h = (h + 1u) & (cap - 1u);
		ht_id[h] = id; ht_idx[h] = i;
	}
	int *parent = xmalloc((size_t)imax(1, n) * sizeof(int));
	for (int i = 0; i < n; i++) {
		uint64_t pid = d->layers[i]->parent_id;
		uint32_t p = pid ? sel_id_find(ht_id, ht_idx, cap - 1u, pid) : UINT32_MAX;
		parent[i] = p == UINT32_MAX ? -1 : (int)p;
	}
	xfree(ht_id); xfree(ht_idx);

	uint8_t *hit = xcalloc((size_t)imax(1, n), 1); /* 1 taken, 2 reaches outside the box */
	int nhit = 0, top = -1;
	for (int i = 0; i < n; i++) {
		const Layer *l = d->layers[i];
		if (!l->visible || l->opacity <= 0.0f || l->kind == LAYER_GROUP || l->kind == LAYER_ADJUSTMENT || layer_is_unmasked_solid_fill(l)) continue;
		if (layer_has_any_lock(l) || !doc_layer_can(d, i, LOCK_ACT_MOVE, false) || !doc_layer_can(d, i, LOCK_ACT_STYLE, false)) continue;
		bool ok = true;
		int target = i;
		for (int p = parent[i], guard = 0; p >= 0 && guard < 32; p = parent[p], guard++) {
			const Layer *gl = d->layers[p];
			if (!gl->visible || layer_has_any_lock(gl) || gl->opacity <= 0.0f) { ok = false; break; }
			if (pick_group) target = p;
		}
		if (!ok) continue;
		if (pick_group && target != i && (layer_has_any_lock(d->layers[target]) || !doc_layer_can(d, target, LOCK_ACT_MOVE, false))) continue;
		if (hit[target] == 2 || (hit[target] && !whole)) continue;
		if (l->kind != LAYER_FILL) {
			if (l->pixels.count == 0 && l->pixels.fmt.alpha && l->pixels.def[3] <= 0.0f) continue;
			if (l->pixels.fmt.alpha && l->pixels.def[3] <= 0.0f) {
				Rect tb = layer_tile_bounds(l);
				if (rect_is_empty(tb)) continue;
				if (!whole && rect_is_empty(rect_isect(tb, box))) continue;
				if (!whole && seen[i]) { hit[target] = 1; continue; }
				if (whole && !mask_cuts(l)) {
					if (seen[i] == 2) { hit[target] = 2; continue; }
					if (rect_in_rect(tb, box)) {
						if (seen[i]) hit[target] = 1;
						continue;
					}
					if (rect_is_empty(rect_isect(tb, box))) {
						if (seen[i]) hit[target] = 2;
						continue;
					}
				}
			}
		}
		Rect b = layer_pick_bounds(d, l), in = rect_isect(b, box);
		if (rect_is_empty(b) || (!whole && rect_is_empty(in))) continue;
		hit[target] = whole && memcmp(&in, &b, sizeof b) ? 2 : 1;
	}
	for (int k = 0; k < n; k++) if (hit[k] == 1) { nhit++; top = k; }
	if (nhit > 0) {
		if (add) multi_take(d);
		else for (int k = 0; k < n; k++)
			if (d->layers[k]->selected) doc_layer_meta_mut(d, k)->selected = false;
		for (int k = 0; k < n; k++)
			if (hit[k] == 1 && !d->layers[k]->selected) doc_layer_meta_mut(d, k)->selected = true;
		multi_make_active(s, top);
	}
	xfree(parent);
	xfree(hit);
	xfree(seen);
	PC_ZONE_NOTE("%d of %d layers", nhit, n);
	PC_ZONE_END();
	return nhit;
}
