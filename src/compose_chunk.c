/* Adaptive time-sliced chunk controller (L3, inspired by GIMP's GimpChunkIterator).
 * Maintains a 3-sample sliding window of measured throughput (units/ms) and scales
 * batch sizes up or down (capped at 2x growth per step, matching MAX_AREA_RATIO)
 * so both light gigapixel docs and heavy deep-stack docs hit their frame budget. */
#define PC_MEM_TAG MEM_CACHE
#include "compose.h"
#include "plat.h"
#include "trace/trace.h"

void chunk_ctrl_init(CompChunkCtrl *cc, int init_batch, int min_batch, int max_batch) {
	if (!cc) return;
	memset(cc, 0, sizeof *cc);
	cc->min_batch = imax(1, min_batch);
	cc->max_batch = imax(cc->min_batch, max_batch);
	cc->cur_batch = iclamp(init_batch, cc->min_batch, cc->max_batch);
}

int chunk_ctrl_batch(const CompChunkCtrl *cc, double target_ms) {
	if (!cc) return 1;
	int lo = imax(1, cc->min_batch), hi = imax(lo, cc->max_batch);
	int cur = iclamp(cc->cur_batch > 0 ? cc->cur_batch : lo, lo, hi);
	if (cc->hist_n <= 0 || target_ms <= 0.0) return cur;
	double sum = 0.0;
	for (int i = 0; i < cc->hist_n; i++) sum += cc->rate_hist[i];
	double avg_rate = sum / (double)cc->hist_n;
	int want = (int)(avg_rate * target_ms + 0.5);
	if (want < lo) want = lo;
	if (want > hi) want = hi;
	if (want > cur * 2) want = cur * 2;
	return iclamp(want, lo, hi);
}

void chunk_ctrl_record(CompChunkCtrl *cc, int units, double elapsed_ms) {
	if (!cc || units <= 0) return;
	double ms = elapsed_ms > 0.05 ? elapsed_ms : 0.05;
	cc->rate_hist[cc->hist_i] = (double)units / ms;
	cc->hist_i = (cc->hist_i + 1) % COMP_CHUNK_HIST;
	if (cc->hist_n < COMP_CHUNK_HIST) cc->hist_n++;
	cc->cur_batch = iclamp(units, imax(1, cc->min_batch), imax(1, cc->max_batch));
}

/* ---- Shared CSR child index for CPU compositor (T4: keyed on topo_rev + parent_rev) ---- */
static _Thread_local DocKidTree t_kids;

static void kids_build(DocKidTree *k, const Document *d) {
	int n = d->nlayers;
	PC_ZONE_BEGIN("compose.kids", CAT_WORKER);
	if (n + 2 > k->cap) {
		int nc = (n + 2) < 64 ? 64 : (n + 2) * 2;
		pc_free(k->start); pc_free(k->list);
		k->start = (int *)pc_alloc((size_t)nc * sizeof(int), MEM_CACHE);
		k->list = (int *)pc_alloc((size_t)nc * sizeof(int), MEM_CACHE);
		k->cap = nc;
	}
	memset(k->start, 0, ((size_t)n + 2) * sizeof(int));
	uint32_t hcap = 16u;
	while (hcap < (uint32_t)(n + 1) * 2u) hcap *= 2u;
	typedef struct { uint64_t id; int pslot; } KidMap;
	KidMap *ht = (KidMap *)pc_calloc(hcap, sizeof(KidMap), MEM_SCRATCH);
	for (int i = 0; i < n; i++) {
		uint64_t id = d->layers[i]->id;
		uint32_t h = (uint32_t)((id * 0x9E3779B97F4A7C15ULL) >> 32) & (hcap - 1);
		while (ht[h].id != 0) h = (h + 1) & (hcap - 1);
		ht[h] = (KidMap){ id, i + 1 };
	}
	int *pslot = (int *)pc_alloc((size_t)n * sizeof(int), MEM_SCRATCH);
	for (int i = 0; i < n; i++) {
		uint64_t pid = d->layers[i]->parent_id; int p = 0;
		if (pid != 0) {
			uint32_t h = (uint32_t)((pid * 0x9E3779B97F4A7C15ULL) >> 32) & (hcap - 1); p = -1;
			while (ht[h].id != 0) { if (ht[h].id == pid) { p = ht[h].pslot; break; } h = (h + 1) & (hcap - 1); }
		}
		pslot[i] = p;
		if (p >= 0) k->start[p + 1]++;
	}
	pc_free(ht);
	for (int p = 0; p <= n; p++) k->start[p + 1] += k->start[p];
	int *fill = (int *)pc_alloc(((size_t)n + 1) * sizeof(int), MEM_SCRATCH);
	memcpy(fill, k->start, ((size_t)n + 1) * sizeof(int));
	for (int i = 0; i < n; i++) if (pslot[i] >= 0) k->list[fill[pslot[i]]++] = i;
	pc_free(fill); pc_free(pslot);
	k->doc_id = d->id; k->struct_rev = d->struct_rev;
	k->topo_rev = d->topo_rev; k->parent_rev = d->parent_rev;
	k->n = n;
	PC_ZONE_END();
}

static const DocKidTree *kids_active(const Document *d) {
	if (!d || d->nlayers <= 32) return NULL;
	if (cphoto_env_opt_in("CPHOTO_KIDS_STRUCT_REV"))
		return t_kids.n == d->nlayers ? &t_kids : NULL;
	const DocKidTree *k = d->kids;
	return (k && k->n == d->nlayers) ? k : NULL;
}

void compose_kids_ensure(const Document *d) {
	int n = d ? d->nlayers : 0;
	if (cphoto_env_opt_in("CPHOTO_KIDS_STRUCT_REV")) {
		if (n <= 32) { t_kids.n = 0; return; }
		if (d->struct_rev != 0 && d->id == t_kids.doc_id && d->struct_rev == t_kids.struct_rev && t_kids.n == n) return;
		kids_build(&t_kids, d);
		return;
	}
	if (n <= 32) return;
	Document *md = (Document *)d;
	while (plat_cas(&md->kids_lock, 1, 0) != 0) {}
	DocKidTree *k = md->kids;
	if (!k || k->n != n || k->topo_rev != d->topo_rev || k->parent_rev != d->parent_rev) {
		DocKidTree *nk = (DocKidTree *)pc_calloc(1, sizeof *nk, MEM_CACHE);
		nk->refs = 1;
		kids_build(nk, d);
		md->kids = nk;
		doc_kids_release(k);
	}
	plat_xchg(&md->kids_lock, 0);
}

bool compose_kids_get(const Document *d, uint64_t parent_id, const int **out_list, int *out_k0, int *out_k1) {
	const DocKidTree *k = kids_active(d);
	if (!k) return false;
	int pslot = 0;
	if (parent_id != 0) {
		int gi = doc_find_layer_by_id(d, parent_id);
		if (gi < 0) return false;
		pslot = gi + 1;
	}
	*out_list = k->list; *out_k0 = k->start[pslot]; *out_k1 = k->start[pslot + 1];
	return true;
}

static bool surf_touches_rect(const Surface *s, Rect r) {
	if (s->def[pf_channels(s->fmt) - 1] > 0) return true;
	if (s->count == 0) return false;
	for (int ty = tile_of(r.y0); ty <= tile_of(r.y1 - 1); ty++)
		for (int tx = tile_of(r.x0); tx <= tile_of(r.x1 - 1); tx++)
			if (surface_has_tile(s, tx, ty)) return true;
	return false;
}

static bool group_touches_rec(const Document *d, const DocKidTree *k, int group_li, Rect r, int shift, int depth) {
	if (depth > 16 || k->n != d->nlayers) return true;
	int k0 = k->start[group_li + 1], k1 = k->start[group_li + 2];
	for (int ki = k0; ki < k1; ki++) {
		int ci = k->list[ki];
		const Layer *c = d->layers[ci];
		if (!c->visible) continue;
		bool fx = c->fx && c->fx->on && c->opacity > 0.0f && c->fx_stack && (c->fx_stack->next + c->fx_stack->nover > 0);
		if (c->kind == LAYER_GROUP) {
			if (fx || group_touches_rec(d, k, ci, r, shift, depth + 1)) return true;
			continue;
		}
		if (c->kind != LAYER_RASTER || fx) return true;
		Rect lr = rect_make((r.x0 << shift) - c->ox, (r.y0 << shift) - c->oy, (r.x1 << shift) - c->ox, (r.y1 << shift) - c->oy);
		if (c->lazy && c->lazy->state != 2) {
			if (!c->lazy->has_bounds || !rect_is_empty(rect_isect(c->lazy->bounds, lr))) return true;
			continue;
		}
		if (surf_touches_rect(&c->pixels, lr)) return true;
	}
	return false;
}

bool compose_group_touches(const Document *d, int group_li, Rect r, int shift) {
	const DocKidTree *k = kids_active(d);
	if (!k || group_li < 0 || group_li >= d->nlayers) return true;
	return group_touches_rec(d, k, group_li, r, shift, 0);
}
