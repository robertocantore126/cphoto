/* Invalidation by set of tiles: the composite tiles a
 * change can affect are marked one by one, never as the rectangle that contains them all. Two
 * strokes in opposite corners dirty their own tiles, not the whole document between them. */
#define PC_MEM_TAG MEM_DOC
#include "engine.h"
#include "doc_recipe.h"
#include "compose_gpu_vtile.h"
#include "trace/trace.h"

static void mark_for_layer(Session *s, const Layer *l, Rect r) {
	r = rect_isect(r, doc_bounds(s->doc));
	if (rect_is_empty(r)) return;
	cache_invalidate_layer(&s->cache, s->doc, l, r);
	s->damage = rect_union(s->damage, r);
}

/* One stored tile of a layer surface, shown at the layer's offset: 1 to 4 composite tiles. */
static void mark_tile(Session *s, const Layer *l, int tx, int ty) {
	Rect r = tile_rect(tx, ty);
	mark_for_layer(s, l, rect_make(r.x0 + l->ox, r.y0 + l->oy, r.x1 + l->ox, r.y1 + l->oy));
}

static void mark_surface(Session *s, const Layer *l, const Surface *sf) {
	for (int k = 0; k < sf->cap; k++) if (sf->slots[k].t) mark_tile(s, l, sf->slots[k].x, sf->slots[k].y);
}

/* A layer whose effect is not bounded by its tiles: an adjustment edits everything below it, and a
 * pixel layer with a non-transparent default pixel covers the whole plane. */
static bool unbounded(const Layer *l) {
	return l->kind == LAYER_ADJUSTMENT || (l->kind == LAYER_FILL) ||
		l->pixels.def[pf_channels(l->pixels.fmt) - 1] > 0;
}

/* Where a moved layer or set shows; all of the canvas when it covers it (a fill has no edge to shift). */
Rect move_shown_rect(const Session *s, int dx, int dy) {
	Rect b = doc_bounds(s->doc), m = s->move_src;
	return memcmp(&m, &b, sizeof b) == 0 ? b : rect_make(m.x0 + dx, m.y0 + dy, m.x1 + dx, m.y1 + dy);
}

void session_invalidate_layer(Session *s, const Layer *l) {
	if (!s->doc) return;
	if (s->doc->preview) { doc_preview_release(s->doc->preview); s->doc->preview = NULL; }
	if (l->kind == LAYER_GROUP) {
		for (int i = 0; i < s->doc->nlayers; i++)
			if (s->doc->layers[i]->parent_id == l->id) session_invalidate_layer(s, s->doc->layers[i]);
		if (!unbounded(l)) mark_surface(s, l, &l->mask);
		if (l->fx_stack) {
			for (int k = 0; k < l->fx_stack->next; k++) mark_surface(s, l, &l->fx_stack->ext[k].pixels);
			for (int k = 0; k < l->fx_stack->nover; k++) mark_surface(s, l, &l->fx_stack->over[k].pixels);
		}
		return;
	}
	if (unbounded(l)) { mark_for_layer(s, l, doc_bounds(s->doc)); return; }
	if (l->lazy && l->lazy_state != 2) {
		mark_for_layer(s, l, l->lazy->has_bounds ? l->lazy->bounds : doc_bounds(s->doc));
		return;
	}
	mark_surface(s, l, &l->pixels);
	if (l->fx_stack) {
		for (int k = 0; k < l->fx_stack->next; k++) mark_surface(s, l, &l->fx_stack->ext[k].pixels);
		for (int k = 0; k < l->fx_stack->nover; k++) mark_surface(s, l, &l->fx_stack->over[k].pixels);
	}
	/* a mask only shows through the layer's pixels: its tiles beyond them change nothing */
}

/* Tiles that are not the same object in the two surfaces: shared tiles are equal by construction. */
static void mark_diff(Session *s, const Layer *l, const Surface *x, const Surface *y) {
	if (x->slots == y->slots) return;
	for (int k = 0; k < x->cap; k++)
		if (x->slots[k].t && !surface_tile_shared(x, y, x->slots[k].x, x->slots[k].y)) mark_tile(s, l, x->slots[k].x, x->slots[k].y);
	for (int k = 0; k < y->cap; k++)
		if (y->slots[k].t && !surface_tile_shared(x, y, y->slots[k].x, y->slots[k].y)) mark_tile(s, l, y->slots[k].x, y->slots[k].y);
}

/* Every field the composite reads (RULES 5.5), apart from the pixels and the mask. */
static bool same_props(const Layer *x, const Layer *y) {
	return x->visible == y->visible && x->blend == y->blend && x->opacity == y->opacity &&
		x->fill_opacity == y->fill_opacity && x->clipped == y->clipped && x->ox == y->ox && x->oy == y->oy &&
		x->kind == y->kind && x->parent_id == y->parent_id && x->knockout == y->knockout &&
		x->blend_interior == y->blend_interior && x->blend_clipped == y->blend_clipped &&
		x->trans_shapes == y->trans_shapes && x->mask_hides_fx == y->mask_hides_fx &&
		memcmp(x->blend_if, y->blend_if, sizeof x->blend_if) == 0 &&
		adjust_equal(&x->adjust, &y->adjust) && fx_equal(x->fx, y->fx) &&
		x->has_mask == y->has_mask && x->mask_enabled == y->mask_enabled &&
		memcmp(x->pixels.def, y->pixels.def, sizeof x->pixels.def) == 0 &&
		memcmp(x->mask.def, y->mask.def, sizeof x->mask.def) == 0 &&
		(x->kind != LAYER_FILL || (x->fill_kind == y->fill_kind &&
			memcmp(x->fill_rgb, y->fill_rgb, sizeof x->fill_rgb) == 0 &&
			memcmp(&x->fill_grad, &y->fill_grad, sizeof x->fill_grad) == 0 &&
			x->fill_pat_kind == y->fill_pat_kind && x->fill_pat_scale == y->fill_pat_scale &&
			x->fill_pat_angle == y->fill_pat_angle && x->fill_pat_link == y->fill_pat_link &&
			memcmp(x->fill_pat_fg, y->fill_pat_fg, sizeof x->fill_pat_fg) == 0 &&
			memcmp(x->fill_pat_bg, y->fill_pat_bg, sizeof x->fill_pat_bg) == 0 &&
			memcmp(x->fill_inv, y->fill_inv, sizeof x->fill_inv) == 0));
}

/* Id of the layer a clipped layer clips to (the nearest unclipped one below), 0 for none. */
static uint64_t clip_base(const Document *d, int i) {
	if (!d->layers[i]->clipped) return 0;
	for (int j = i - 1; j >= 0; j--) if (!d->layers[j]->clipped) return d->layers[j]->id;
	return 0;
}

static int find_id(const Document *d, uint64_t id, int hint) {
	if (hint >= 0 && hint < d->nlayers && d->layers[hint]->id == id) return hint;
	for (int i = 0; i < d->nlayers; i++) if (d->layers[i]->id == id) return i;
	return -1;
}

/* Marks the composite tiles where two snapshots of the document can differ (undo, redo, a jump in
 * the history). Layers are matched by id, so adding, deleting or reordering one layer marks that
 * layer's tiles (and those of the layers it changed places with), not every layer's. */
void session_invalidate_diff(Session *s, const Document *a, const Document *b) {
	PC_ZONE_BEGIN("history.diff", CAT_CPU);
	if (s->doc && s->doc->preview) { doc_preview_release(s->doc->preview); s->doc->preview = NULL; }
	/* a index -> rank among common layers: on the stack up to 1024 layers, else a buffer kept
	 * between calls (history runs on one thread), so an undo allocates nothing */
	int small[1024];
	static int *big;
	static int bigcap;
	int *rank = small;
	if (a->nlayers > 1024) {
		if (bigcap < a->nlayers) {
			xfree(big);
			bigcap = a->nlayers + 1024;
			big = xmalloc(sizeof(int) * (size_t)bigcap);
		}
		rank = big;
	}
	int common = 0;
	for (int i = 0; i < a->nlayers; i++) rank[i] = find_id(b, a->layers[i]->id, i) >= 0 ? common++ : -1;
	int seen = 0;
	for (int j = 0; j < b->nlayers; j++) {
		const Layer *y = b->layers[j];
		int i = find_id(a, y->id, j);
		if (i < 0) { session_invalidate_layer(s, y); continue; } /* added */
		const Layer *x = a->layers[i];
		bool moved = rank[i] != seen++;
		if (moved || (x != y && !same_props(x, y)) || ((x->clipped || y->clipped) && clip_base(a, i) != clip_base(b, j))) {
			session_invalidate_layer(s, x);
			session_invalidate_layer(s, y);
			continue;
		}
		if (x == y || !x->visible) continue; /* shared CoW layer or hidden in both */
		mark_diff(s, y, &x->pixels, &y->pixels);
		if (x->has_mask) mark_diff(s, y, &x->mask, &y->mask);
		int xext = x->fx_stack ? x->fx_stack->next : 0, yext = y->fx_stack ? y->fx_stack->next : 0;
		for (int k = 0; k < imax(xext, yext); k++) {
			const Surface *sx = k < xext ? &x->fx_stack->ext[k].pixels : NULL;
			const Surface *sy = k < yext ? &y->fx_stack->ext[k].pixels : NULL;
			if (sx && sy) mark_diff(s, y, sx, sy);
			else if (sx) mark_surface(s, x, sx);
			else if (sy) mark_surface(s, y, sy);
		}
		int xov = x->fx_stack ? x->fx_stack->nover : 0, yov = y->fx_stack ? y->fx_stack->nover : 0;
		for (int k = 0; k < imax(xov, yov); k++) {
			const Surface *sx = k < xov ? &x->fx_stack->over[k].pixels : NULL;
			const Surface *sy = k < yov ? &y->fx_stack->over[k].pixels : NULL;
			if (sx && sy) mark_diff(s, y, sx, sy);
			else if (sx) mark_surface(s, x, sx);
			else if (sy) mark_surface(s, y, sy);
		}
	}
	for (int i = 0; i < a->nlayers; i++) if (rank[i] < 0) session_invalidate_layer(s, a->layers[i]); /* deleted */
	PC_ZONE_END();
}

static int64_t g_px_seen;
static uint64_t g_px_doc_id, g_px_rev;
static uint32_t g_px_serial;
static const Session *g_px_s;
static bool g_px_open; /* a layer still waits */

static bool px_same_state(const Session *s) {
	return s == g_px_s && s->doc->id == g_px_doc_id && s->doc->struct_rev == g_px_rev && s->edit_serial == g_px_serial;
}

bool session_pixels_pending(const Session *s) {
	if (!s || !s->doc) return false;
	return g_px_open || layer_recipe_events() != g_px_seen || !px_same_state(s);
}

bool session_pixels_poll(Session *s) {
	if (!s || !s->doc) return false;
	int64_t ev = layer_recipe_events();
	if (px_same_state(s) && ev == g_px_seen && !g_px_open) return false;
	g_px_s = s; g_px_doc_id = s->doc->id; g_px_rev = s->doc->struct_rev; g_px_serial = s->edit_serial;
	g_px_seen = ev;
	g_px_open = false;
	bool any = false;
	for (int i = 0; i < s->doc->nlayers; i++) {
		const Layer *l = s->doc->layers[i];
		if (!l->recipe && !l->approx_shown) continue;
		if (layer_recipe_settle(l)) { if (any || !compose_gpu_vtile_close_taken()) session_invalidate_layer(s, l); else session_invalidate(s, doc_bounds(s->doc)); any = true; }
		else if (l->recipe || l->approx_shown) g_px_open = true;
	}
	return any;
}
