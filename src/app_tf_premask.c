/* Free Transform preview of the layers that keep their kind during a transform: adjustment and
 * group layers and Solid Color/Unlinked fills move only their mask, while a linked Gradient or
 * Pattern fill moves its content too (fill_inv, engine_transform_layer.c). They stay live, with
 * the mask warped and the fill matrix composed for each step, so the preview shows what Enter
 * applies. */
#define PC_MEM_TAG MEM_UI
#include "app.h"

typedef struct { int idx; uint64_t id; Surface saved; Rect last; bool fill_content; float saved_fill[9]; } TfmLayer;
static struct { TfmLayer *l; int n; uint64_t doc_id; } g_m;

static bool tfm_managed(const Layer *l) {
	if (l->kind == LAYER_ADJUSTMENT || l->kind == LAYER_GROUP) return l->has_mask;
	return l->kind == LAYER_FILL && (l->has_mask || layer_fill_content_linked(l));
}

static Rect tfm_doc_rect(const Layer *l, const Surface *m) {
	Rect cb = surface_content_bounds(m);
	return rect_is_empty(cb) ? cb : rect_make(cb.x0 + l->ox, cb.y0 + l->oy, cb.x1 + l->ox, cb.y1 + l->oy);
}

static Layer *tfm_layer(Document *d, const TfmLayer *t) {
	if (!d || d->id != g_m.doc_id) return NULL;
	if (t->idx >= 0 && t->idx < d->nlayers && d->layers[t->idx]->id == t->id) return doc_layer_mut(d, t->idx);
	int i = doc_find_layer_by_id(d, t->id);
	return i >= 0 ? doc_layer_mut(d, i) : NULL;
}

/* Takes the managed layers out of idx (keep gets the rest, its count returned) and holds their
 * masks and fill geometry. */
int tfm_begin(Document *d, const int *idx, int n, int *keep) {
	g_m.l = xcalloc((size_t)(n > 0 ? n : 1), sizeof *g_m.l);
	g_m.n = 0;
	g_m.doc_id = d->id;
	int k = 0;
	for (int i = 0; i < n; i++) {
		if (!tfm_managed(d->layers[idx[i]])) { keep[k++] = idx[i]; continue; }
		Layer *l = doc_layer_mut(d, idx[i]);
		TfmLayer *t = &g_m.l[g_m.n++];
		t->idx = idx[i];
		t->id = l->id;
		t->saved = l->mask;
		surface_clone(&l->mask, &t->saved);
		t->last = tfm_doc_rect(l, &t->saved);
		t->fill_content = l->kind == LAYER_FILL && layer_fill_content_linked(l);
		if (t->fill_content) memcpy(t->saved_fill, l->fill_inv, sizeof t->saved_fill);
	}
	return k;
}

static void tfm_fill_step(Layer *l, const float saved[9], const Homography *h) {
	Homography cur = { { saved[0], saved[1], saved[2], saved[3], saved[4], saved[5], saved[6], saved[7], saved[8] } }, inv;
	if (!homography_inverse(h, &inv)) return;
	Homography r = homography_mul(&cur, &inv);
	for (int i = 0; i < 9; i++) l->fill_inv[i] = (float)r.m[i];
}

void tfm_update(Session *s, const Homography *h) {
	Document *d = s->doc;
	for (int i = 0; i < g_m.n; i++) {
		TfmLayer *t = &g_m.l[i];
		Layer *l = tfm_layer(d, t);
		if (!l) continue;
		if (t->fill_content) {
			tfm_fill_step(l, t->saved_fill, h);
			session_invalidate(s, doc_bounds(d));
		}
		if (!l->has_mask) continue;
		Surface w;
		engine_warp_mask_fast(&t->saved, h, l->ox, l->oy, doc_bounds(d), &w);
		surface_free(&l->mask);
		l->mask = w;
		Rect nb = tfm_doc_rect(l, &w); /* outside the old and the new content both masks are the default */
		if (!t->fill_content) session_invalidate(s, rect_isect(rect_union(t->last, nb), doc_bounds(d)));
		t->last = nb;
	}
}

void tfm_end(Session *s) {
	Document *d = s ? s->doc : NULL;
	for (int i = 0; i < g_m.n; i++) {
		TfmLayer *t = &g_m.l[i];
		Layer *l = tfm_layer(d, t);
		if (!l) { surface_free(&t->saved); continue; } /* the document went: it freed the preview mask */
		Rect r = rect_union(t->last, tfm_doc_rect(l, &t->saved));
		surface_free(&l->mask);
		l->mask = t->saved;
		if (t->fill_content) {
			memcpy(l->fill_inv, t->saved_fill, sizeof l->fill_inv);
			session_invalidate(s, doc_bounds(d));
		} else session_invalidate(s, rect_isect(r, doc_bounds(d)));
	}
	xfree(g_m.l);
	g_m.l = NULL;
	g_m.n = 0;
}

/* The commit reads the layers as they were: their own masks and fill geometry in, the preview's
 * out (and back). */
void tfm_swap_saved(Document *d) {
	for (int i = 0; i < g_m.n; i++) {
		Layer *l = tfm_layer(d, &g_m.l[i]);
		if (!l) continue;
		Surface m = l->mask; l->mask = g_m.l[i].saved; g_m.l[i].saved = m;
		if (g_m.l[i].fill_content) {
			float fm[9];
			memcpy(fm, l->fill_inv, sizeof fm);
			memcpy(l->fill_inv, g_m.l[i].saved_fill, sizeof fm);
			memcpy(g_m.l[i].saved_fill, fm, sizeof fm);
		}
	}
}

int tfm_indices(int *out) {
	for (int i = 0; i < g_m.n; i++) out[i] = g_m.l[i].idx;
	return g_m.n;
}

void tfm_range(int *lo, int *hi) {
	for (int i = 0; i < g_m.n; i++) {
		if (g_m.l[i].idx < *lo) *lo = g_m.l[i].idx;
		if (g_m.l[i].idx > *hi) *hi = g_m.l[i].idx;
	}
}
