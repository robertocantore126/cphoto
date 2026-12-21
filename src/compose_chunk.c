/* Adaptive time-sliced chunk controller (L3, inspired by GIMP's GimpChunkIterator).
 * Maintains a 3-sample sliding window of measured throughput (units/ms) and scales
 * batch sizes up or down (capped at 2x growth per step, matching MAX_AREA_RATIO)
 * so both light gigapixel docs and heavy deep-stack docs hit their frame budget. */
#define PC_MEM_TAG MEM_CACHE
#include "compose.h"
#include "job.h"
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

void compose_kids_swap(DocKidTree *k) { DocKidTree t = t_kids; t_kids = *k; *k = t; }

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
	if (CPHOTO_SW(CPHOTO_KIDS_STRUCT_REV))
		return t_kids.n == d->nlayers ? &t_kids : NULL;
	const DocKidTree *k = d->kids;
	return (k && k->n == d->nlayers && k->topo_rev == d->topo_rev && k->parent_rev == d->parent_rev) ? k : NULL; /* same count, new order: stale */
}

void compose_kids_ensure(const Document *d) {
	int n = d ? d->nlayers : 0;
	if (CPHOTO_SW(CPHOTO_KIDS_STRUCT_REV)) {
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

bool compose_kids_ref(const Document *d, uint64_t parent_id, const DocKidTree **out_k, const int **out_list, int *out_k0, int *out_k1) {
	const DocKidTree *k = kids_active(d);
	if (!k) return false;
	int pslot = 0;
	if (parent_id != 0) {
		int gi = doc_find_layer_by_id(d, parent_id);
		if (gi < 0) return false;
		pslot = gi + 1;
	}
	if (out_k) {
		if (k == d->kids) { plat_inc(&((DocKidTree *)k)->refs); *out_k = k; }
		else *out_k = NULL; /* thread-local tree: never swapped by another thread */
	}
	*out_list = k->list; *out_k0 = k->start[pslot]; *out_k1 = k->start[pslot + 1];
	return true;
}

void compose_kids_unref(const DocKidTree *k) {
	if (k) doc_kids_release((DocKidTree *)k);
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
		if (c->lazy && c->lazy_state != 2) {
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

/* S2 later: CPU bilinear sampling through Layer.xf homography. */
void compose_sample_xf_rgba(const Layer *l, Rect r, int shift, float *out) {
	int w = rect_w(r), h = rect_h(r), step = 1 << shift;
	memset(out, 0, (size_t)w * h * 4u * sizeof(float));
	if (!l || !l->xf.active || w <= 0 || h <= 0) return;
	const double *m = l->xf.inv;
	double front = (double)l->xf.front;
	Rect sb = rect_is_empty(l->xf.src_bb) ? surface_content_bounds(&l->pixels) : l->xf.src_bb;
	if (rect_is_empty(sb)) return;
	int sw = sb.x1 - sb.x0;
	size_t amark = job_arena_mark();
	float *rows = (float *)job_arena_alloc((size_t)imax(1, sw) * 2u * 4u * sizeof(float));
	bool rows_heap = rows == NULL; /* P6.1: per-worker arena, fall back to the heap when it is full */
	if (rows_heap) rows = (float *)pc_alloc((size_t)imax(1, sw) * 2u * 4u * sizeof(float), MEM_SCRATCH);
	int cache_y0 = INT_MIN;
	for (int y = 0; y < h; y++) {
		double dy = (double)((r.y0 + y) * step) + 0.5;
		for (int x = 0; x < w; x++) {
			double dx = (double)((r.x0 + x) * step) + 0.5;
			double ww = m[6] * dx + m[7] * dy + m[8];
			if (front * ww <= 1e-9 || fabs(ww) <= 1e-12) continue;
			double u = (m[0] * dx + m[1] * dy + m[2]) / ww - (double)l->ox - 0.5;
			double v = (m[3] * dx + m[4] * dy + m[5]) / ww - (double)l->oy - 0.5;
			int x0 = (int)floor(u), y0 = (int)floor(v);
			if (x0 + 1 < sb.x0 || y0 + 1 < sb.y0 || x0 >= sb.x1 || y0 >= sb.y1) continue;
			if (y0 != cache_y0) {
				memset(rows, 0, (size_t)sw * 2u * 4u * sizeof(float));
				Rect rr0 = rect_isect(sb, rect_make(sb.x0, y0, sb.x1, y0 + 1));
				if (!rect_is_empty(rr0)) surface_read_rgba_region(&l->pixels, rr0, rows);
				Rect rr1 = rect_isect(sb, rect_make(sb.x0, y0 + 1, sb.x1, y0 + 2));
				if (!rect_is_empty(rr1)) surface_read_rgba_region(&l->pixels, rr1, rows + (size_t)sw * 4u);
				cache_y0 = y0;
			}
			float fx = (float)(u - x0), fy = (float)(v - y0);
			int ix = x0 - sb.x0;
			float p[16] = { 0 };
			for (int j = 0; j < 2; j++) for (int k = 0; k < 2; k++) {
				int cx = ix + k;
				if (cx < 0 || cx >= sw) continue;
				memcpy(p + (j * 2 + k) * 4, rows + ((size_t)j * sw + cx) * 4u, 4u * sizeof(float));
			}
			float ws[4] = { (1 - fx) * (1 - fy), fx * (1 - fy), (1 - fx) * fy, fx * fy };
			float a = 0, rr = 0, gg = 0, bb = 0;
			for (int k = 0; k < 4; k++) {
				float wa = ws[k] * p[k * 4 + 3];
				rr += p[k * 4 + 0] * wa; gg += p[k * 4 + 1] * wa; bb += p[k * 4 + 2] * wa; a += wa;
			}
			float *o = out + ((size_t)y * w + x) * 4u;
			if (a > 1e-6f) { o[0] = rr / a; o[1] = gg / a; o[2] = bb / a; o[3] = a; }
		}
	}
	if (rows_heap) pc_free(rows); else job_arena_reset(amark);
}

/* S2: live Layer.xf on a group, CPU path. Isolate the group over the source band each output
 * band reads, sample it through the homography, then apply the group's own finish. */
bool compose_group_xf_cpu(const Document *d, const Layer *l, Rect r, float *out,
	const float *ks, const float *kd, bool masked, float *cov, bool clipped, float *base_alpha, bool *base_loaded) {
	int w = rect_w(r), h = rect_h(r), shift = compose_shift(), step = 1 << shift;
	size_t n = (size_t)w * h;
	if (!d || !l || w <= 0 || h <= 0 || !l->xf.active || !compose_nest_room()) return false;
	const double *m = l->xf.inv;
	double front = (double)l->xf.front;
	Rect sb = rect_is_empty(l->xf.src_bb) ? doc_bounds(d) : rect_isect(l->xf.src_bb, doc_bounds(d));
	float *xf = (float *)pc_alloc(n * 4u * sizeof(float), MEM_SCRATCH);
	memset(xf, 0, n * 4u * sizeof(float));
	enum { XF_BAND = 32 };
	for (int by = 0; by < h && !rect_is_empty(sb); by += XF_BAND) {
		int by1 = imin(h, by + XF_BAND);
		double x0 = (double)r.x0 * step, x1 = (double)r.x1 * step;
		double y0 = (double)(r.y0 + by) * step, y1 = (double)(r.y0 + by1) * step;
		double cxs[4] = { x0, x1, x1, x0 }, cys[4] = { y0, y0, y1, y1 };
		double minu = 1e30, minv = 1e30, maxu = -1e30, maxv = -1e30;
		int nv = 0;
		for (int c = 0; c < 4; c++) {
			double ww = m[6] * cxs[c] + m[7] * cys[c] + m[8];
			if (front * ww <= 1e-9 || fabs(ww) <= 1e-12) continue;
			double u = (m[0] * cxs[c] + m[1] * cys[c] + m[2]) / ww, v = (m[3] * cxs[c] + m[4] * cys[c] + m[5]) / ww;
			minu = fmin(minu, u); maxu = fmax(maxu, u); minv = fmin(minv, v); maxv = fmax(maxv, v); nv++;
		}
		if (!nv) continue;
		Rect srcr = rect_isect(rect_make((int)floor(minu) - 3, (int)floor(minv) - 3, (int)ceil(maxu) + 3, (int)ceil(maxv) + 3), sb);
		if (rect_is_empty(srcr)) continue;
		int sw = rect_w(srcr), sh = rect_h(srcr);
		float *sx = (float *)pc_alloc((size_t)sw * (size_t)sh * 4u * sizeof(float), MEM_SCRATCH);
		ComposeNest nest;
		compose_nest_begin(&nest);
		compose_set_band_ctx(NULL, -1, -1, 0, 0, false);
		compose_group_tile_isolated(d, l, srcr, sx);
		compose_set_band_ctx(NULL, -1, -1, shift, 0, false);
		compose_nest_end(&nest);
		for (int y = by; y < by1; y++) {
			double dy = (double)((r.y0 + y) * step) + 0.5;
			for (int x = 0; x < w; x++) {
				double dx = (double)((r.x0 + x) * step) + 0.5;
				double ww = m[6] * dx + m[7] * dy + m[8];
				if (front * ww <= 1e-9 || fabs(ww) <= 1e-12) continue;
				double u = (m[0] * dx + m[1] * dy + m[2]) / ww - 0.5 - srcr.x0;
				double v = (m[3] * dx + m[4] * dy + m[5]) / ww - 0.5 - srcr.y0;
				int ix = (int)floor(u), iy = (int)floor(v);
				if (ix + 1 < 0 || iy + 1 < 0 || ix >= sw || iy >= sh) continue;
				float fx = (float)(u - ix), fy = (float)(v - iy), p[16] = { 0 };
				for (int j = 0; j < 2; j++) for (int k = 0; k < 2; k++) {
					int cx = ix + k, cy = iy + j;
					if (cx >= 0 && cx < sw && cy >= 0 && cy < sh) memcpy(p + (j * 2 + k) * 4, sx + ((size_t)cy * sw + cx) * 4u, 4u * sizeof(float));
				}
				float ws[4] = { (1 - fx) * (1 - fy), fx * (1 - fy), (1 - fx) * fy, fx * fy };
				float a = 0, cr = 0, cg = 0, cb = 0;
				for (int k = 0; k < 4; k++) { float wa = ws[k] * p[k * 4 + 3]; cr += p[k * 4] * wa; cg += p[k * 4 + 1] * wa; cb += p[k * 4 + 2] * wa; a += wa; }
				float *o = xf + ((size_t)y * w + x) * 4u;
				if (a > 1e-6f) { o[0] = cr / a; o[1] = cg / a; o[2] = cb / a; o[3] = a; }
			}
		}
		pc_free(sx);
	}
	bool has_fx = l->fx && l->fx->on && l->opacity > 0.0f && l->fx_stack && (l->fx_stack->next + l->fx_stack->nover > 0);
	if (has_fx) compose_group_apply_fx(l, r, w, h, shift, out, xf, ks, kd, masked, cov, clipped, base_alpha, base_loaded);
	else compose_source_finish_buf(l, w, h, r, out, xf, ks, kd, masked, cov, clipped, base_alpha, base_loaded, l->opacity * l->fill_opacity, NULL);
	pc_free(xf);
	return true;
}
