/* Layer style operations (engine.h): live editing, toggling and rebuilding of a layer's effects. */
#define PC_MEM_TAG MEM_DOC
#include "engine.h"
#include "psd_fx.h"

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

void session_refresh_layer_fx(Session *s, Layer *l) {
	if (!s || !s->doc || !l || l->kind != LAYER_RASTER) return;
	bool has_spec = l->fx && l->fx->on && l->fx->n > 0;
	bool has_stack = l->fx_stack && (l->fx_stack->next > 0 || l->fx_stack->nover > 0);
	if (!has_spec && !has_stack) return;
	Rect old_b = layer_fx_bounds(l);
	layer_rebuild_fx(s->doc, l);
	Rect new_b = layer_fx_bounds(l);
	session_invalidate(s, rect_union(old_b, new_b));
}

static bool fx_unrecorded(const Session *s, const Layer *l) {
	const Document *h = s->hist[s->hist_pos].doc;
	for (int k = 0; h && k < h->nlayers; k++) {
		const Layer *hl = &h->layers[k];
		if (hl->id == l->id) {
			return !fx_equal(hl->fx, l->fx) || hl->blend != l->blend ||
				hl->opacity != l->opacity || hl->fill_opacity != l->fill_opacity;
		}
	}
	return true;
}

void layer_fx_set(Session *s, int i, const Fx *fx, bool commit) {
	Document *d = s ? s->doc : NULL;
	if (!d || !fx || i < 0 || i >= d->nlayers) return;
	Layer *l = &d->layers[i];
	if (l->kind != LAYER_RASTER) return;
	if (!fx_equal(l->fx, fx)) {
		if (fx->n == 0 && !fx->on) {
			if (l->fx) { xfree(l->fx); l->fx = NULL; }
			l->fx_expanded = false;
		} else {
			*layer_fx_mut(l) = *fx;
			if (l->fx->n > 0) l->fx_expanded = true;
		}
		session_refresh_layer_fx(s, l);
	}
	if (commit && fx_unrecorded(s, l)) history_push(s, "Layer Style");
}

void layer_fx_clear(Session *s, int i) {
	Document *d = s ? s->doc : NULL;
	if (!d || i < 0 || i >= d->nlayers) return;
	Layer *l = &d->layers[i];
	if (!l->fx && !l->fx_stack) return;
	Rect old_b = layer_fx_bounds(l);
	layer_fx_drop(l);
	l->fx_expanded = false;
	session_invalidate(s, old_b);
	history_push(s, "Clear Layer Style");
}

void layer_fx_toggle_all(Session *s, int i) {
	Document *d = s ? s->doc : NULL;
	if (!d || i < 0 || i >= d->nlayers) return;
	Layer *l = &d->layers[i];
	if (!l->fx || l->fx->n == 0) return;
	l->fx->on = !l->fx->on;
	session_refresh_layer_fx(s, l);
	history_push(s, l->fx->on ? "Show Layer Effects" : "Hide Layer Effects");
}

void layer_fx_toggle_one(Session *s, int i, int effect_index) {
	Document *d = s ? s->doc : NULL;
	if (!d || i < 0 || i >= d->nlayers) return;
	Layer *l = &d->layers[i];
	if (!l->fx || effect_index < 0 || effect_index >= l->fx->n) return;
	l->fx->e[effect_index].enabled = !l->fx->e[effect_index].enabled;
	if (l->fx->e[effect_index].enabled) l->fx->on = true;
	session_refresh_layer_fx(s, l);
	history_push(s, l->fx->e[effect_index].enabled ? "Show Layer Effect" : "Hide Layer Effect");
}
