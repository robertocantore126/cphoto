/* Frees documents the history drops, off the UI thread (L1). Undoing a few large edits and then
 * editing discards thousands of tiles at once: on the caller that was a 58 ms frame. */
#define PC_MEM_TAG MEM_DOC
#include "doc.h"
#include "job.h"
#include "plat.h"
#include "trace/trace.h"
#include <string.h>
#include <stdio.h>

/* Documents waiting for the worker. Fixed slots: an edit after an undo must not allocate for this. */
#define RECLAIM_SLOTS 16
static struct { volatile long used; Document doc; } g_slot[RECLAIM_SLOTS];
static volatile long g_pending;

static void reclaim_job(void *ctx, int i) {
	(void)i;
	int k = (int)(intptr_t)ctx;
	PC_ZONE_BEGIN("doc.reclaim", CAT_WORKER);
	doc_free_fields(&g_slot[k].doc);
	PC_ZONE_END();
	plat_xchg(&g_slot[k].used, 0);
	plat_dec(&g_pending);
}

/* doc_free_fields, later: the fields move out of d, which is left empty. */
void doc_free_fields_later(Document *d) {
	if (!d) return;
	job_init();
	int k = 0;
	while (k < RECLAIM_SLOTS && plat_cas(&g_slot[k].used, 1, 0) != 0) k++;
	if (k == RECLAIM_SLOTS || job_threads() <= 1) { /* no slot or no worker: here and now */
		if (k < RECLAIM_SLOTS) plat_xchg(&g_slot[k].used, 0);
		doc_free_fields(d);
		return;
	}
	g_slot[k].doc = *d;
	memset(d, 0, sizeof *d);
	plat_inc(&g_pending);
	JobDesc desc = { JOB_PRIO_PREFETCH, 1, reclaim_job, NULL, (void *)(intptr_t)k, 0, NULL };
	job_submit(&desc); /* every slot busy: it ran here */
}

/* Blocks until everything handed over is freed: before a decision made on the memory in use. */
void doc_reclaim_wait(void) {
	while (plat_cas(&g_pending, 0, 0) > 0) plat_sleep(1);
}

/* ---- Shared copy-on-write layer array ---- */

/* The slot array lives right after the header: one allocation, not two. */
LayerList *doc_layer_list_new(int cap) {
	int c = cap > 0 ? cap : 0;
	LayerList *ll = xcalloc(1, sizeof *ll + (size_t)c * sizeof *ll->items);
	ll->refs = 1;
	ll->cap = c;
	ll->items = (const Layer **)(ll + 1);
	return ll;
}

void doc_layer_list_release(LayerList *ll, int n) {
	if (!ll || plat_dec(&ll->refs) > 0) return;
	for (int i = 0; i < n; i++) layer_release((Layer *)ll->items[i]);
	xfree(ll);
}

void doc_layers_reserve(Document *d, int n) {
	if (n <= d->cap) return;
	doc_layers_detach(d);
	int c = d->cap ? d->cap * 2 : 8;
	while (c < n) c *= 2;
	LayerList *nl = doc_layer_list_new(c);
	if (d->nlayers > 0) memcpy(nl->items, d->layers, sizeof *nl->items * (size_t)d->nlayers);
	if (d->llist) doc_layer_list_release(d->llist, 0); /* the references moved to nl */
	d->llist = nl;
	d->layers = nl->items;
	d->cap = c;
}

SharedBuf *shared_buf_new(uint8_t *data, size_t len) {
	if (!data || len == 0) { xfree(data); return NULL; }
	SharedBuf *b = xmalloc(sizeof *b);
	b->refs = 1;
	b->len = len;
	b->data = data;
	return b;
}

SharedBuf *shared_buf_copy(const uint8_t *data, size_t len) {
	if (!data || len == 0) return NULL;
	uint8_t *copy = xmalloc(len);
	memcpy(copy, data, len);
	return shared_buf_new(copy, len);
}

SharedBuf *shared_buf_retain(SharedBuf *b) {
	if (b) plat_inc(&b->refs);
	return b;
}

void shared_buf_release(SharedBuf *b) {
	if (!b || plat_dec(&b->refs) > 0) return;
	xfree(b->data);
	xfree(b);
}

void smart_set_raw(SmartData *s, uint8_t *data, size_t len) {
	if (!s) { xfree(data); return; }
	shared_buf_release(s->raw_buf);
	s->raw_buf = shared_buf_new(data, len);
	s->raw = s->raw_buf ? s->raw_buf->data : NULL;
	s->raw_len = s->raw_buf ? s->raw_buf->len : 0;
}

void doc_clone_into(Document *d, const Document *s) {
	*d = *s;
	d->llist = NULL;
	d->layers = NULL;
	d->cap = 0;
	d->hot = NULL;
	d->hot_lock = 0;
	doc_kids_clone(d, s);
	if (s->llist) { /* O(1) snapshot: share the immutable layer array */
		d->llist = s->llist;
		plat_inc(&d->llist->refs);
		d->layers = s->llist->items;
		d->cap = s->llist->cap;
	} else {
		doc_layers_reserve(d, s->nlayers > 0 ? s->nlayers : 1);
		for (int i = 0; i < s->nlayers; i++) d->layers[i] = layer_retain((Layer *)s->layers[i]);
	}
	surface_clone(&d->selection, &s->selection);
	surface_clone(&d->prev_selection, &s->prev_selection);
	for (int i = 0; i < s->nchannels; i++) surface_clone(&d->channels[i].data, &s->channels[i].data);
	for (int i = 0; i < s->npaths; i++) d->paths[i] = path_retain(s->paths[i]);
	d->patterns = NULL;
	if (s->npatterns > 0) {
		d->patterns = xmalloc(sizeof *d->patterns * (size_t)s->npatterns);
		for (int i = 0; i < s->npatterns; i++) {
			d->patterns[i] = s->patterns[i];
			plat_inc(&d->patterns[i]->refs);
		}
	}
	d->icc_buf = shared_buf_retain(s->icc_buf);
	d->icc_data = d->icc_buf ? d->icc_buf->data : NULL;
	d->icc_size = d->icc_buf ? d->icc_buf->len : 0;
	d->preview = doc_preview_retain(s->preview);
}

/* A snapshot shares the array: copy the slots and retain each layer once before a slot write. */
void doc_layers_detach(Document *d) {
	if (!d || !d->llist || plat_cas(&d->llist->refs, 0, 0) <= 1) return;
	LayerList *old = d->llist;
	LayerList *nl = doc_layer_list_new(d->cap);
	for (int i = 0; i < d->nlayers; i++) nl->items[i] = layer_retain((Layer *)old->items[i]);
	d->llist = nl;
	d->layers = nl->items;
	d->cap = nl->cap;
	doc_layer_list_release(old, d->nlayers);
}

/* ---- X1: Hot layer table (64-byte SoA summary rebuilt on structure changes and patched on edits) ---- */

_Static_assert(sizeof(HotLayer) == 64, "HotLayer must be 64 bytes");

void doc_hot_free(Document *d) {
	if (!d || !d->hot) return;
	xfree(d->hot->rows);
	xfree(d->hot->id_ht);
	xfree(d->hot->dirty);
	xfree(d->hot->dlist);
	xfree(d->hot);
	d->hot = NULL;
}

void doc_kids_release(DocKidTree *k) {
	if (!k || plat_dec(&k->refs) > 0) return;
	pc_free(k->start);
	pc_free(k->list);
	pc_free(k);
}

void doc_kids_free(Document *d) {
	if (!d) return;
	DocKidTree *k = d->kids;
	d->kids = NULL;
	d->kids_lock = 0;
	doc_kids_release(k);
}

void doc_kids_clone(Document *dst, const Document *src) {
	dst->kids = NULL;
	dst->kids_lock = 0;
	if (!src) return;
	Document *ms = (Document *)src;
	while (plat_cas(&ms->kids_lock, 1, 0) != 0) {}
	if (ms->kids && ms->kids->n == src->nlayers &&
		ms->kids->topo_rev == src->topo_rev && ms->kids->parent_rev == src->parent_rev) {
		plat_inc(&ms->kids->refs);
		dst->kids = ms->kids;
	}
	plat_xchg(&ms->kids_lock, 0);
}

static int hot_find_id(const DocHotTable *h, uint64_t id) {
	if (!id || !h->id_ht) return -1;
	uint32_t s = (uint32_t)((id * 0x9E3779B97F4A7C15ULL) >> 32) & h->id_mask;
	for (;;) {
		int idx = h->id_ht[s];
		if (idx < 0) return -1;
		if (h->rows[idx].id == id) return idx;
		s = (s + 1u) & h->id_mask;
	}
}

static void hot_fill_row(HotLayer *r, const Layer *l) {
	r->id = l->id;
	r->gen = l->gen;
	r->ox = l->ox; r->oy = l->oy;
	r->tile_count = l->pixels.count;
	r->eff_opacity = l->opacity * l->fill_opacity;
	uint16_t fl = 0;
	if (l->visible) fl |= HOT_VISIBLE;
	if (l->clipped) fl |= HOT_CLIPPED;
	if (l->locks.all || l->locks.pixels || l->locks.position || l->locks.transparent) fl |= HOT_LOCKED;
	if (l->has_mask && l->mask_enabled) fl |= HOT_HAS_MASK;
	if (l->fx && l->fx->on && l->fx_stack && (l->fx_stack->next + l->fx_stack->nover > 0)) fl |= HOT_HAS_FX;
	if (l->selected) fl |= HOT_SELECTED;
	if (layer_blend_if_is_default(l)) fl |= HOT_BIF_DEF;
	r->flags = fl;
	r->kind = (uint8_t)l->kind;
	r->blend = (uint8_t)l->blend;
	r->knockout = (uint8_t)l->knockout;
}

static void hot_recompute_visibility(DocHotTable *h) {
	int n = h->nlayers;
	for (int i = 0; i < n; i++) {
		int p = h->rows[i].parent_idx, dep = 0;
		bool avis = true;
		while (p >= 0 && dep < 16) {
			if (!(h->rows[p].flags & HOT_VISIBLE)) avis = false;
			dep++;
			p = h->rows[p].parent_idx;
		}
		h->rows[i].depth = (uint8_t)dep;
		uint16_t fl = h->rows[i].flags & (uint16_t)~HOT_ANC_VIS; /* in one step, see hot_patch */
		h->rows[i].flags = avis ? (uint16_t)(fl | HOT_ANC_VIS) : fl;
	}
}

static void hot_ensure_cap(DocHotTable *h, int n) {
	if (n > h->cap) {
		int nc = h->cap < 64 ? 64 : h->cap * 2;
		while (nc < n) nc *= 2;
		xfree(h->rows); xfree(h->dirty); xfree(h->dlist);
		h->rows = xmalloc((size_t)nc * sizeof(HotLayer));
		h->dirty = xcalloc((size_t)nc, 1);
		h->dlist = xmalloc((size_t)nc * sizeof(int));
		h->cap = nc;
	}
	uint32_t hcap = 16u;
	while (hcap < (uint32_t)(n + 1) * 2u) hcap *= 2u;
	if (!h->id_ht || h->id_mask + 1u < hcap) {
		xfree(h->id_ht);
		h->id_ht = xmalloc((size_t)hcap * sizeof(int));
		h->id_mask = hcap - 1u;
	}
}

static void hot_rebuild(DocHotTable *h, const Document *d) {
	int n = d->nlayers;
	hot_ensure_cap(h, n);
	memset(h->id_ht, 0xFF, (size_t)(h->id_mask + 1u) * sizeof(int));
	memset(h->dirty, 0, (size_t)h->cap);
	h->nd = 0;
	bool has_groups = false;
	int nsel = 0;
	for (int i = 0; i < n; i++) {
		const Layer *l = d->layers[i];
		HotLayer *r = &h->rows[i];
		hot_fill_row(r, l);
		r->parent_idx = -1;
		r->depth = 0;
		if (r->flags & HOT_SELECTED) nsel++;
		if (l->kind == LAYER_GROUP || l->parent_id != 0) has_groups = true;
		uint32_t s = (uint32_t)((l->id * 0x9E3779B97F4A7C15ULL) >> 32) & h->id_mask;
		while (h->id_ht[s] >= 0) s = (s + 1u) & h->id_mask;
		h->id_ht[s] = i;
	}
	for (int i = 0; i < n; i++) {
		uint64_t pid = d->layers[i]->parent_id;
		if (pid != 0) h->rows[i].parent_idx = hot_find_id(h, pid);
	}
	h->nlayers = n;
	uint64_t sv = next_id();
	for (int i = 0; i < n; i++) h->rows[i].sub_ver = sv;
	h->nselected_flag = nsel;
	h->has_groups = has_groups;
	hot_recompute_visibility(h);
	h->rev = d->struct_rev;
	h->topo_rev = d->topo_rev;
}

/* Re-reads every row handed out by doc_layer_mut since the last settle, in O(those rows); returns
 * false when topology changed. The rows stay listed until doc_hot_settle: the caller of
 * doc_layer_mut writes the fields AFTER it returns, so a query in between would otherwise freeze
 * the old values (the struct_rev check alone cannot see a plain field write). */
static bool hot_patch(DocHotTable *h, const Document *d, bool settle) {
	if (!h->rows || !h->dirty || h->topo_rev != d->topo_rev || h->nlayers != d->nlayers) return false;
	bool vis_changed = false;
	uint64_t sv = h->nd > 0 ? next_id() : 0;
	for (int k = 0; k < h->nd; k++) {
		int i = h->dlist[k];
		if (i < 0 || i >= d->nlayers) return false;
		for (int p = i, dep = 0; p >= 0 && dep < 16; p = h->rows[p].parent_idx, dep++) h->rows[p].sub_ver = sv;
		const Layer *l = d->layers[i];
		HotLayer *r = &h->rows[i];
		int pidx = l->parent_id ? hot_find_id(h, l->parent_id) : -1;
		if (r->id != l->id || r->kind != l->kind || r->parent_idx != pidx) return false;
		bool oldvis = (r->flags & HOT_VISIBLE) != 0;
		int oldsel = (r->flags & HOT_SELECTED) != 0;
		/* Other threads read the rows meanwhile, without the lock: one written in two steps, first without HOT_ANC_VIS, was
		 * a hidden layer to them, and a group's effects were built without it. */
		HotLayer now = *r;
		hot_fill_row(&now, l);
		now.flags |= r->flags & HOT_ANC_VIS;
		if (memcmp(&now, r, sizeof now)) *r = now;
		if (oldvis != l->visible) vis_changed = true;
		h->nselected_flag += ((r->flags & HOT_SELECTED) != 0) - oldsel;
	}
	if (vis_changed) hot_recompute_visibility(h);
	if (settle) {
		for (int k = 0; k < h->nd; k++) h->dirty[h->dlist[k]] = 0;
		h->nd = 0;
	}
	h->rev = d->struct_rev;
	return true;
}

/* Called by doc_layer_mut: remember the row until the next settle. */
void doc_hot_mark(Document *d, int index) {
	if (!d || !d->hot) return;
	while (plat_cas(&d->hot_lock, 1, 0) != 0) {}
	DocHotTable *h = d->hot;
	if (h->dirty && index >= 0 && index < h->cap && !h->dirty[index]) { h->dirty[index] = 1; h->dlist[h->nd++] = index; }
	plat_xchg(&d->hot_lock, 0);
}

const DocHotTable *doc_hot_ensure(const Document *d) {
	if (!d || CPHOTO_SW(CPHOTO_NO_HOT_TABLE)) return NULL;
	Document *md = (Document *)d;
	while (plat_cas(&md->hot_lock, 1, 0) != 0) {}
	DocHotTable *h = md->hot;
	int n = d->nlayers;
	if (h && h->rev == d->struct_rev && h->nlayers == n && h->nd == 0) {
		plat_xchg(&md->hot_lock, 0);
		return h;
	}
	if (!h) { h = xcalloc(1, sizeof *h); md->hot = h; }
	if (!hot_patch(h, d, false)) hot_rebuild(h, d);
	plat_xchg(&md->hot_lock, 0);
	return h;
}

/* A point where no doc_layer_mut write can be pending (a history push, the start of a compose):
 * read the listed rows one last time and forget them, so later queries are O(1) again. */
void doc_hot_settle(const Document *d) {
	if (!d || !d->hot || d->hot->nd == 0) return;
	Document *md = (Document *)d;
	while (plat_cas(&md->hot_lock, 1, 0) != 0) {}
	DocHotTable *h = md->hot;
	if (h && h->nd > 0 && !hot_patch(h, d, true)) hot_rebuild(h, d);
	plat_xchg(&md->hot_lock, 0);
}

int doc_layer_depth(const Document *d, int idx) {
	if (!d || idx < 0 || idx >= d->nlayers) return 0;
	const DocHotTable *h = doc_hot_ensure(d);
	if (h) return (int)h->rows[idx].depth;
	int depth = 0;
	uint64_t pid = d->layers[idx]->parent_id;
	while (pid != 0 && depth < 16) {
		int p = doc_find_layer_by_id(d, pid);
		if (p < 0) break;
		depth++; pid = d->layers[p]->parent_id;
	}
	return depth;
}

bool doc_is_descendant(const Document *d, int idx, uint64_t group_id) {
	if (!d || idx < 0 || idx >= d->nlayers || group_id == 0) return false;
	const DocHotTable *h = doc_hot_ensure(d);
	if (h) {
		for (int hop = 0, p = h->rows[idx].parent_idx; hop < 16 && p >= 0; hop++, p = h->rows[p].parent_idx)
			if (h->rows[p].id == group_id) return true;
		return false;
	}
	uint64_t pid = d->layers[idx]->parent_id;
	for (int hop = 0; hop < 16 && pid != 0; hop++) {
		if (pid == group_id) return true;
		int p = doc_find_layer_by_id(d, pid);
		if (p < 0) break;
		pid = d->layers[p]->parent_id;
	}
	return false;
}

bool doc_layer_ancestors_visible(const Document *d, int idx) {
	if (!d || idx < 0 || idx >= d->nlayers) return false;
	const DocHotTable *h = doc_hot_ensure(d);
	if (h) return (h->rows[idx].flags & HOT_ANC_VIS) != 0;
	uint64_t pid = d->layers[idx]->parent_id;
	for (int hop = 0; hop < 16 && pid != 0; hop++) {
		int p = doc_find_layer_by_id(d, pid);
		if (p < 0) break;
		if (!d->layers[p]->visible) return false;
		pid = d->layers[p]->parent_id;
	}
	return true;
}

bool doc_has_groups(const Document *d) {
	if (!d) return false;
	const DocHotTable *h = doc_hot_ensure(d);
	if (h) return h->has_groups;
	for (int i = 0; i < d->nlayers; i++)
		if (d->layers[i]->kind == LAYER_GROUP || d->layers[i]->parent_id != 0) return true;
	return false;
}

/* ---- Lazy layer lifecycle and failure reporting ---- */

LayerLazy *layer_lazy_retain(LayerLazy *lz) {
	if (lz) plat_inc(&lz->refs);
	return lz;
}

void layer_lazy_release(LayerLazy *lz) {
	if (!lz || plat_dec(&lz->refs) > 0) return;
	if (lz->free_ctx && lz->ctx) lz->free_ctx(lz->ctx);
	if (lz->shared) surface_free(&lz->px);
	if (lz->shared && lz->shared_mask) surface_free(&lz->mask);
	xfree(lz);
}

static void lazy_adopt(Surface *dst, const Surface *src) {
	uint64_t v = dst->ver;
	surface_free(dst);
	surface_clone(dst, src);
	dst->ver = v + 1;
}

/* Give l (held at "loading" by the caller) the pixels another holder of its LayerLazy has loaded. */
bool layer_lazy_take(Layer *l) {
	LayerLazy *lz = l->lazy;
	if (lz->refs < 2) return false;
	plat_rw_shared(&lz->share_lock);
	bool ok = lz->shared && (lz->shared_mask || !l->has_mask);
	if (ok) lazy_adopt(&l->pixels, &lz->px);
	if (ok && l->has_mask) lazy_adopt(&l->mask, &lz->mask);
	plat_rw_shared_done(&lz->share_lock);
	return ok;
}

/* l has just loaded: leave its tiles for the other holders (history states of a renamed hidden
 * layer), or drop them for the ones a holder left first. Without this each state had its own copy. */
void layer_lazy_share(Layer *l) {
	LayerLazy *lz = l->lazy;
	if (lz->refs < 2 || layer_lazy_take(l)) return;
	plat_rw_exclusive(&lz->share_lock);
	if (!lz->shared) {
		surface_clone(&lz->px, &l->pixels);
		lz->shared_mask = l->has_mask;
		if (l->has_mask) surface_clone(&lz->mask, &l->mask);
		lz->shared = true;
	}
	plat_rw_exclusive_done(&lz->share_lock);
}

bool layer_is_pending(const Layer *l) { return l->lazy && l->lazy_state != 2; }

typedef struct { LayerLazy *in; PixMap m; bool clipped; Rect clip; LazyThen fn; void *arg; PixelFormat px_fmt, mask_fmt; float px_def[MAX_CHANNELS], mask_def[MAX_CHANNELS]; } LazyMap;

static bool lazy_map_decode(Layer *l, void *vp) {
	LazyMap *c = vp;
	Layer t = *l; /* the file's own surfaces are loaded into the copy's fields, then moved into l */
	t.lazy = c->in;
	surface_init(&t.pixels, c->px_fmt, c->px_def); /* fn may change the format */
	surface_init(&t.mask, c->mask_fmt, c->mask_def);
	bool ok = layer_lazy_take(&t) || (c->in->decode ? c->in->decode(&t, c->in->ctx) : true);
	if (ok) layer_lazy_share(&t);
	l->pixels = t.pixels;
	l->mask = t.mask;
	if (!ok) return false;
	if (c->fn) { c->fn(l, c->arg); return true; }
	const Rect *clip = c->clipped ? &c->clip : NULL;
	surface_defer_map(&l->pixels, c->m, clip);
	if (l->has_mask) surface_defer_map(&l->mask, c->m, clip);
	return true;
}
static void lazy_map_close(void *vp) { LazyMap *c = vp; if (c->in->close_handle) c->in->close_handle(c->in->ctx); }
static void lazy_map_free(void *vp) { LazyMap *c = vp; layer_lazy_release(c->in); xfree(c->arg); xfree(c); }

static LazyMap *lazy_wrap(Layer *l) {
	if (!l->lazy || plat_cas(&l->lazy_state, 1, 0) != 0) return NULL; /* held at "loading" while its loader is swapped */
	LazyMap *c = xcalloc(1, sizeof *c);
	c->in = l->lazy; /* l's reference moves into the wrapper */
	c->px_fmt = l->pixels.fmt; c->mask_fmt = l->mask.fmt;
	memcpy(c->px_def, l->pixels.def, sizeof c->px_def);
	memcpy(c->mask_def, l->mask.def, sizeof c->mask_def);
	return c;
}

static void lazy_attach(Layer *l, LazyMap *c, Rect bounds) {
	LayerLazy *lz = xcalloc(1, sizeof *lz);
	lz->refs = 1; lz->decode = lazy_map_decode; lz->close_handle = lazy_map_close; lz->free_ctx = lazy_map_free; lz->ctx = c;
	lz->has_bounds = c->in->has_bounds;
	lz->bounds = bounds;
	l->lazy = lz;
	plat_barrier();
	plat_xchg(&l->lazy_state, 0);
}

/* Any other change: fn(l, arg) runs on the layer when it is loaded. arg (xmalloc) belongs to the layer now. */
bool layer_lazy_then(Layer *l, LazyThen fn, void *arg, Rect bounds) {
	LazyMap *c = lazy_wrap(l);
	if (!c) { xfree(arg); return false; }
	c->fn = fn; c->arg = arg;
	fn(l, arg); /* the empty surfaces it shows until then take the new format; no other thread touches them yet */
	lazy_attach(l, c, bounds);
	return true;
}

bool layer_lazy_map(Layer *l, PixMap m, const Rect *clip) {
	LazyMap *c = lazy_wrap(l);
	if (!c) return false;
	c->m = m;
	if (clip) { c->clipped = true; c->clip = *clip; }
	Rect b = pixmap_moved(m, c->in->bounds);
	lazy_attach(l, c, clip ? rect_isect(b, *clip) : b);
	return true;
}

static PlatRw g_lazy_fail_lock;
static volatile long g_lazy_fail_pending;
static char g_lazy_fail_name[96];

static void lazy_note_failure(const char *name) {
	plat_rw_exclusive(&g_lazy_fail_lock);
	snprintf(g_lazy_fail_name, sizeof g_lazy_fail_name, "%s", name ? name : "layer");
	plat_xchg(&g_lazy_fail_pending, 1);
	plat_rw_exclusive_done(&g_lazy_fail_lock);
}

bool layer_lazy_take_failure(char *name, size_t cap) {
	if (!g_lazy_fail_pending || plat_cas(&g_lazy_fail_pending, 0, 1) != 1) return false;
	plat_rw_exclusive(&g_lazy_fail_lock);
	if (name && cap) snprintf(name, cap, "%s", g_lazy_fail_name);
	plat_rw_exclusive_done(&g_lazy_fail_lock);
	return true;
}

void layer_lazy_note_failure(Layer *l) {
	if (l && l->lazy && plat_cas(&l->lazy->reported, 1, 0) == 0) lazy_note_failure(l->name);
}

void layer_ensure_loaded_slow(Layer *l) {
	if (!l || !l->lazy) return;
	long st;
	while ((st = plat_cas(&l->lazy_state, 1, 0)) == 1) plat_sleep(0); /* loading, or being cloned */
	if (st != 0) return;
	LayerLazy *lz = l->lazy; /* read once claimed: layer_lazy_map swaps it */
	bool ok = layer_lazy_take(l);
	if (!ok) {
		ok = lz->decode ? lz->decode(l, lz->ctx) : true;
		if (ok) layer_lazy_share(l);
	}
	if (!ok) layer_lazy_note_failure(l);
	plat_barrier();
	plat_xchg(&l->lazy_state, ok ? 2 : 3);
}

bool layer_retry_load(Layer *l) {
	if (!l || !l->lazy) return true;
	LayerLazy *lz = l->lazy;
	if (l->lazy_state == 2) return true;
	if (l->lazy_state == 3) {
		if (lz->close_handle && lz->ctx) lz->close_handle(lz->ctx);
		plat_cas(&l->lazy_state, 0, 3);
	}
	layer_ensure_loaded_slow(l);
	return l->lazy_state == 2;
}

static DocLazyBatchFn g_lazy_batch_fn;
void doc_set_lazy_batch_fn(DocLazyBatchFn fn) { g_lazy_batch_fn = fn; }

bool doc_load_layers_batch(Layer *const *layers, int count, bool retry_failed, bool low_prio) {
	if (!layers || count <= 0) return true;
	if (g_lazy_batch_fn) return g_lazy_batch_fn(layers, count, retry_failed, low_prio);
	bool ok = true;
	for (int i = 0; i < count; i++) {
		Layer *l = layers[i];
		if (!l || !l->lazy) continue;
		if (retry_failed) ok = layer_retry_load(l) && ok;
		else { layer_ensure_loaded(l); if (l->lazy_state != 2) ok = false; }
	}
	return ok;
}

typedef struct { Layer **layers; int count; } LazyPrefetchJob;
static volatile long g_lazy_bg_busy, g_lazy_bg_stop;

static void lazy_prefetch_worker(void *vctx) {
	LazyPrefetchJob *j = (LazyPrefetchJob *)vctx;
	par_adopt_thread(PAR_OWN_PREFETCH);
	/* one layer at a time, and no lowered disk priority: an edit may wait for the one being read */
	plat_thread_set_low_priority(true);
	for (int i = 0; i < j->count && !g_lazy_bg_stop; i++) doc_load_layers_batch(&j->layers[i], 1, false, true);
	plat_thread_set_low_priority(false);
	for (int i = 0; i < j->count; i++) layer_release(j->layers[i]);
	xfree(j->layers);
	xfree(j);
	plat_xchg(&g_lazy_bg_busy, 0);
}

bool doc_has_unloaded_lazy(const Document *d) {
	for (int i = 0; d && i < d->nlayers; i++)
		if (d->layers[i] && d->layers[i]->lazy && d->layers[i]->lazy_state == 0) return true;
	return false;
}

void doc_lazy_prefetch_kick(const Document *d) {
	if (!d || !doc_has_unloaded_lazy(d) || plat_cas(&g_lazy_bg_busy, 1, 0) != 0) return;
	int n = 0;
	for (int i = 0; i < d->nlayers; i++)
		if (d->layers[i] && d->layers[i]->lazy && d->layers[i]->lazy_state == 0) n++;
	if (n == 0) { plat_xchg(&g_lazy_bg_busy, 0); return; }
	LazyPrefetchJob *j = xmalloc(sizeof *j);
	j->layers = xmalloc(sizeof(Layer *) * (size_t)n);
	j->count = 0;
	for (int i = 0; i < d->nlayers; i++) {
		if (d->layers[i] && d->layers[i]->lazy && d->layers[i]->lazy_state == 0)
			j->layers[j->count++] = layer_retain((Layer *)d->layers[i]);
	}
	if (!plat_thread_start(lazy_prefetch_worker, j, "lazy-prefetch")) {
		for (int i = 0; i < j->count; i++) layer_release(j->layers[i]);
		xfree(j->layers);
		xfree(j);
		plat_xchg(&g_lazy_bg_busy, 0);
	}
}

/* Stops the background load after the layer it is on; the others load when they are needed. */
void doc_lazy_prefetch_wait(void) {
	plat_xchg(&g_lazy_bg_stop, 1);
	while (plat_cas(&g_lazy_bg_busy, 0, 0) != 0) plat_sleep(1);
	plat_xchg(&g_lazy_bg_stop, 0);
}

void doc_detach_lazy(Document *d) {
	if (!d) return;
	doc_lazy_prefetch_wait();
	int ntodo = 0;
	for (int i = 0; i < d->nlayers; i++)
		if (d->layers[i] && d->layers[i]->lazy && d->layers[i]->lazy_state == 0) ntodo++;
	if (ntodo > 1) {
		Layer **todo = xmalloc(sizeof(Layer *) * (size_t)ntodo);
		int k = 0;
		for (int i = 0; i < d->nlayers; i++)
			if (d->layers[i] && d->layers[i]->lazy && d->layers[i]->lazy_state == 0) todo[k++] = (Layer *)d->layers[i];
		doc_load_layers_batch(todo, k, false, false);
		xfree(todo);
	}
	for (int i = 0; i < d->nlayers; i++) {
		if (!d->layers[i] || !d->layers[i]->lazy) continue;
		Layer *l = doc_layer_mut(d, i);
		if (!l || !l->lazy) continue;
		if (l->lazy_state == 3) {
			if (l->lazy->close_handle && l->lazy->ctx) l->lazy->close_handle(l->lazy->ctx);
			continue;
		}
		layer_lazy_release(l->lazy);
		l->lazy = NULL;
		l->lazy_state = 2;
	}
}
