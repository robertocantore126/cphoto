/* Which layers Free Transform's preview (app_tf_preview.c) shows as one picture instead of one each.
 *
 * One picture is right only when nothing in it blends with what is under it. From 64 layers on it used to be taken
 * always: a Multiply layer looked like a Normal one until the transform was applied (tests/test_canvas_frames_transform.c).
 * The card draws hundreds of single layers as fast, so now only what it cannot show sharp is put together anyway. */
#define PC_MEM_TAG MEM_UI
#include "app.h"

/* Do the layers fit in textures of tex_max a side, with scale texels per document pixel? */
bool tfp_all_sharp(const Document *d, const int *idx, int n, int tex_max, double scale) {
	for (int i = 0; i < n; i++) {
		const Layer *l = d->layers[idx[i]];
		if (l->kind == LAYER_GROUP) continue;
		Rect b = surface_bounds_seen(&l->pixels);
		if (imax(rect_w(b), rect_h(b)) * fmin(scale, 1.0) > tex_max) return false;
	}
	return true;
}

static bool tfp_is_set_hole(const Layer *m) {
	if (!m->has_mask && (m->kind == LAYER_GROUP || m->kind == LAYER_ADJUSTMENT || m->kind == LAYER_FILL)) return true;
	Rect cb = (m->kind == LAYER_ADJUSTMENT || m->kind == LAYER_FILL || m->kind == LAYER_GROUP)
		? (m->has_mask ? surface_bounds_seen(&m->mask) : rect_make(0, 0, 0, 0))
		: surface_bounds_seen(&m->pixels);
	if (rect_is_empty(cb) && m->has_mask) cb = surface_bounds_seen(&m->mask);
	return rect_is_empty(cb);
}

/* T1.1: Check if the transform set is safe to flatten into one texture. any: take it also where that shows wrong colors.
 * Note: transform_set omits unmasked groups/adjustments/fills and empty layers from idx[], so
 * a selected group's enclosing LAYER_GROUP may sit above hi and those layers appear as holes. */
bool tfp_can_flatten(const Document *d, const int *idx, int n, bool any, int *out_rep, int *out_grp, int *out_lo, int *out_hi) {
	if (!d || !idx || n <= 1) return false;
	uint8_t *in = xcalloc((size_t)d->nlayers, 1);
	int lo = d->nlayers, hi = -1;
	for (int i = 0; i < n; i++) {
		int k = idx[i];
		if (k < 0 || k >= d->nlayers) { xfree(in); return false; }
		in[k] = 1; lo = imin(lo, k); hi = imax(hi, k);
		if (!any && d->layers[k]->knockout != 0) { xfree(in); return false; }
	}
	/* Case 1: one enclosing group (either hi itself, or an unmasked ancestor above hi) + all its leaves. */
	int g_hi = -1;
	if (d->layers[hi]->kind == LAYER_GROUP) g_hi = hi;
	else {
		for (int k = hi + 1; k < d->nlayers; k++) {
			if (d->layers[k]->kind == LAYER_GROUP && doc_is_descendant(d, idx[0], d->layers[k]->id)) { g_hi = k; break; }
		}
	}
	if (g_hi >= 0) {
		const Layer *top = d->layers[g_hi];
		bool ok = true;
		for (int k = g_hi + 1; k < d->nlayers; k++) {
			if (!d->layers[k]->clipped) break;
			if (!in[k]) { ok = false; break; }
		}
		for (int i = 0; i < n && ok; i++)
			if (idx[i] != g_hi && !doc_is_descendant(d, idx[i], top->id)) ok = false;
		for (int k = 0; k < g_hi && ok; k++)
			if (!in[k] && !tfp_is_set_hole(d->layers[k]) && doc_is_descendant(d, k, top->id)) ok = false;
		if (ok && top->blend == BLEND_PASS_THROUGH && !any) {
			for (int i = 0; i < n && ok; i++) {
				const Layer *cl = d->layers[idx[i]];
				if (idx[i] == g_hi || !cl->visible) continue;
				if (cl->kind == LAYER_ADJUSTMENT || (cl->kind != LAYER_GROUP && cl->blend != BLEND_NORMAL)) ok = false;
			}
		}
		if (ok) { xfree(in); *out_rep = hi; *out_grp = g_hi; *out_lo = lo; *out_hi = g_hi; return true; }
	}
	/* Case 2: contiguous run [lo..hi], or whatever it is. */
	if (any) { xfree(in); *out_rep = hi; *out_grp = -1; *out_lo = lo; *out_hi = hi; return true; }
	for (int k = hi + 1; k < d->nlayers; k++) {
		if (!d->layers[k]->clipped) break;
		if (!in[k]) { xfree(in); return false; }
	}
	bool ok = !d->layers[lo]->clipped && (hi - lo + 1 == n) && d->layers[hi]->opacity >= 1.0f;
	for (int k = lo; k <= hi && ok; k++) {
		const Layer *l = d->layers[k];
		if (!in[k] || l->parent_id != 0 || l->kind == LAYER_GROUP || l->kind == LAYER_ADJUSTMENT ||
		    l->blend != BLEND_NORMAL || (l->has_mask && l->mask_enabled) || l->fill_opacity < 1.0f) ok = false;
	}
	xfree(in);
	if (ok) { *out_rep = hi; *out_grp = -1; *out_lo = lo; *out_hi = hi; return true; }
	return false;
}
