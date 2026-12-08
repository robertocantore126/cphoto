/* Cutout stages 1, 2 & 5: tone banding, border-length region merge, and exact scan fill. */
#define PC_MEM_TAG MEM_SCRATCH
#include "filters_gallery_int.h"
#include "trace/trace.h"

static inline uint32_t uf_find(uint32_t *parent, uint32_t i) {
	while (parent[i] != i) {
		uint32_t p = parent[i];
		parent[i] = parent[p];
		i = p;
	}
	return i;
}

static uint32_t cutout_min_area(float simplicity) {
	static const float AREA[11] = {
		25.0f, 25.0f, 25.0f, 50.0f, 100.0f, 400.0f, 1500.0f, 5000.0f, 10000.0f, 16000.0f, 30000.0f
	};
	float s = fg_clamp(simplicity, 0.0f, 10.0f);
	int i = (int)floorf(s); if (i > 9) i = 9;
	return (uint32_t)roundf(AREA[i] + (AREA[i + 1] - AREA[i]) * (s - (float)i));
}

static void cutout_components(const uint8_t *labels, size_t w, size_t h, uint32_t *comp, size_t *out_n) {
	size_t pcap = 256, plen = 0;
	uint32_t *parent = xmalloc(pcap * sizeof(uint32_t));
	for (size_t y = 0; y < h; y++) {
		for (size_t x = 0; x < w; x++) {
			size_t i = y * w + x;
			bool has_up = y > 0 && labels[i - w] == labels[i];
			bool has_left = x > 0 && labels[i - 1u] == labels[i];
			if (has_up && has_left) {
				uint32_t ra = uf_find(parent, comp[i - w]), rb = uf_find(parent, comp[i - 1u]);
				uint32_t lo = ra < rb ? ra : rb, hi = ra < rb ? rb : ra;
				parent[hi] = lo;
				comp[i] = lo;
			} else if (has_up) {
				comp[i] = comp[i - w];
			} else if (has_left) {
				comp[i] = comp[i - 1u];
			} else {
				if (plen == pcap) { pcap *= 2; parent = xrealloc(parent, pcap * sizeof(uint32_t)); }
				parent[plen] = (uint32_t)plen;
				comp[i] = (uint32_t)plen++;
			}
		}
	}
	uint32_t *index = xmalloc(plen * sizeof(uint32_t));
	for (size_t i = 0; i < plen; i++) index[i] = UINT32_MAX;
	uint32_t n = 0;
	size_t total = w * h;
	for (size_t i = 0; i < total; i++) {
		uint32_t root = uf_find(parent, comp[i]);
		if (index[root] == UINT32_MAX) index[root] = n++;
		comp[i] = index[root];
	}
	xfree(index); xfree(parent);
	*out_n = n;
}

typedef struct { uint64_t key; uint32_t len; } BorderKV;
typedef struct { uint32_t id, len; } Nbr;
typedef struct { Nbr *items; uint32_t len, cap; } NbrVec;
typedef struct { uint32_t area, id; } HeapItem;

static void nbr_push(NbrVec *v, uint32_t id, uint32_t len) {
	if (v->len == v->cap) {
		v->cap = v->cap ? v->cap * 2u : 8u;
		v->items = xrealloc(v->items, (size_t)v->cap * sizeof(Nbr));
	}
	v->items[v->len++] = (Nbr){ id, len };
}

static int cmp_border_kv(const void *a, const void *b) {
	uint64_t ka = ((const BorderKV *)a)->key, kb = ((const BorderKV *)b)->key;
	return (ka > kb) - (ka < kb);
}

static int cmp_nbr(const void *a, const void *b) {
	const Nbr *na = (const Nbr *)a, *nb = (const Nbr *)b;
	if (na->id != nb->id) return (na->id > nb->id) - (na->id < nb->id);
	return (na->len > nb->len) - (na->len < nb->len);
}

static void hash_inc(BorderKV **tab, size_t *cap, size_t *count, uint64_t key) {
	if ((*count + 1u) * 10u >= *cap * 7u) {
		size_t ncap = *cap * 2u;
		BorderKV *ntab = xmalloc(ncap * sizeof(BorderKV));
		for (size_t i = 0; i < ncap; i++) ntab[i].key = UINT64_MAX;
		for (size_t i = 0; i < *cap; i++) {
			if ((*tab)[i].key == UINT64_MAX) continue;
			uint64_t h = (*tab)[i].key * 0x517cc1b727220a95ULL;
			size_t idx = (size_t)((h ^ (h >> 32)) & (ncap - 1u));
			while (ntab[idx].key != UINT64_MAX) idx = (idx + 1u) & (ncap - 1u);
			ntab[idx] = (*tab)[i];
		}
		xfree(*tab); *tab = ntab; *cap = ncap;
	}
	uint64_t h = key * 0x517cc1b727220a95ULL;
	size_t idx = (size_t)((h ^ (h >> 32)) & (*cap - 1u));
	while ((*tab)[idx].key != UINT64_MAX) {
		if ((*tab)[idx].key == key) { (*tab)[idx].len++; return; }
		idx = (idx + 1u) & (*cap - 1u);
	}
	(*tab)[idx].key = key; (*tab)[idx].len = 1u; (*count)++;
}

static void build_adjacency(const uint32_t *comp, size_t n, size_t w, size_t h, NbrVec *adj) {
	size_t hcap = 1024, hcnt = 0;
	while (hcap < n * 4u) hcap *= 2u;
	BorderKV *htab = xmalloc(hcap * sizeof(BorderKV));
	for (size_t i = 0; i < hcap; i++) htab[i].key = UINT64_MAX;
	for (size_t y = 0; y < h; y++) {
		for (size_t x = 0; x < w; x++) {
			uint32_t a = comp[y * w + x];
			if (x + 1u < w) {
				uint32_t b = comp[y * w + x + 1u];
				if (a != b) hash_inc(&htab, &hcap, &hcnt, ((uint64_t)(a < b ? a : b) << 32) | (a < b ? b : a));
			}
			if (y + 1u < h) {
				uint32_t b = comp[(y + 1u) * w + x];
				if (a != b) hash_inc(&htab, &hcap, &hcnt, ((uint64_t)(a < b ? a : b) << 32) | (a < b ? b : a));
			}
		}
	}
	BorderKV *pairs = xmalloc((hcnt ? hcnt : 1u) * sizeof(BorderKV));
	size_t p = 0;
	for (size_t i = 0; i < hcap; i++) if (htab[i].key != UINT64_MAX) pairs[p++] = htab[i];
	xfree(htab);
	qsort(pairs, p, sizeof(BorderKV), cmp_border_kv);
	for (size_t i = 0; i < p; i++) {
		uint32_t a = (uint32_t)(pairs[i].key >> 32), b = (uint32_t)pairs[i].key;
		nbr_push(&adj[a], b, pairs[i].len);
		nbr_push(&adj[b], a, pairs[i].len);
	}
	xfree(pairs);
}

static inline bool heap_lt(HeapItem a, HeapItem b) {
	return a.area != b.area ? a.area < b.area : a.id < b.id;
}

static void heap_push(HeapItem **hp, size_t *len, size_t *cap, HeapItem it) {
	if (*len == *cap) { *cap = *cap ? *cap * 2u : 256u; *hp = xrealloc(*hp, *cap * sizeof(HeapItem)); }
	size_t i = (*len)++;
	(*hp)[i] = it;
	while (i > 0) {
		size_t p = (i - 1u) / 2u;
		if (!heap_lt((*hp)[i], (*hp)[p])) break;
		HeapItem tmp = (*hp)[p]; (*hp)[p] = (*hp)[i]; (*hp)[i] = tmp;
		i = p;
	}
}

static HeapItem heap_pop(HeapItem *hp, size_t *len) {
	HeapItem top = hp[0];
	hp[0] = hp[--(*len)];
	size_t i = 0;
	for (;;) {
		size_t l = 2u * i + 1u, r = l + 1u, m = i;
		if (l < *len && heap_lt(hp[l], hp[m])) m = l;
		if (r < *len && heap_lt(hp[r], hp[m])) m = r;
		if (m == i) break;
		HeapItem tmp = hp[m]; hp[m] = hp[i]; hp[i] = tmp;
		i = m;
	}
	return top;
}

static void merge_regions(const uint32_t *comp, size_t n, const float *c, size_t w, size_t h,
                          float simplicity, uint32_t *reg, float **out_colours, size_t *out_n) {
	uint32_t *area = xcalloc(n, sizeof(uint32_t));
	double *sum = xcalloc(n * 3u, sizeof(double));
	size_t npix = w * h;
	for (size_t p = 0; p < npix; p++) {
		uint32_t k = comp[p];
		area[k]++;
		sum[k * 3u + 0] += (double)c[p * 3u + 0];
		sum[k * 3u + 1] += (double)c[p * 3u + 1];
		sum[k * 3u + 2] += (double)c[p * 3u + 2];
	}
	NbrVec *adj = xcalloc(n, sizeof(NbrVec));
	build_adjacency(comp, n, w, h, adj);
	uint32_t min_area = cutout_min_area(simplicity);
	uint32_t *parent = xmalloc(n * sizeof(uint32_t));
	HeapItem *heap = NULL; size_t hlen = 0, hcap = 0;
	for (size_t i = 0; i < n; i++) {
		parent[i] = (uint32_t)i;
		if (area[i] < min_area) heap_push(&heap, &hlen, &hcap, (HeapItem){ area[i], (uint32_t)i });
	}
	while (hlen > 0) {
		HeapItem it = heap_pop(heap, &hlen);
		uint32_t id = it.id;
		if (uf_find(parent, id) != id || area[id] != it.area || it.area >= min_area) continue;
		NbrVec v = adj[id];
		adj[id] = (NbrVec){0};
		uint32_t klen = 0;
		for (uint32_t j = 0; j < v.len; j++) {
			uint32_t nk = uf_find(parent, v.items[j].id);
			if (nk != id) v.items[klen++] = (Nbr){ nk, v.items[j].len };
		}
		if (klen == 0) { v.len = 0; adj[id] = v; continue; }
		qsort(v.items, klen, sizeof(Nbr), cmp_nbr);
		uint32_t u = 0;
		for (uint32_t j = 0; j < klen; j++) {
			if (u > 0 && v.items[u - 1u].id == v.items[j].id) v.items[u - 1u].len += v.items[j].len;
			else v.items[u++] = v.items[j];
		}
		uint32_t t = v.items[0].id, best_l = v.items[0].len;
		for (uint32_t j = 1; j < u; j++) {
			if (v.items[j].len > best_l || (v.items[j].len == best_l && v.items[j].id < t)) {
				t = v.items[j].id; best_l = v.items[j].len;
			}
		}
		parent[id] = t; area[t] += area[id];
		sum[t * 3u + 0] += sum[id * 3u + 0]; sum[t * 3u + 1] += sum[id * 3u + 1]; sum[t * 3u + 2] += sum[id * 3u + 2];
		for (uint32_t j = 0; j < u; j++) if (v.items[j].id != t) nbr_push(&adj[t], v.items[j].id, v.items[j].len);
		xfree(v.items);
		if (area[t] < min_area) heap_push(&heap, &hlen, &hcap, (HeapItem){ area[t], t });
	}
	uint32_t *index = xmalloc(n * sizeof(uint32_t));
	for (size_t i = 0; i < n; i++) index[i] = UINT32_MAX;
	float *cols = xmalloc(n * 3u * sizeof(float));
	uint32_t nc = 0;
	for (size_t p = 0; p < npix; p++) {
		uint32_t root = uf_find(parent, comp[p]);
		if (index[root] == UINT32_MAX) {
			index[root] = nc;
			double a = (double)(area[root] > 0 ? area[root] : 1u);
			cols[nc * 3u + 0] = (float)(sum[root * 3u + 0] / a);
			cols[nc * 3u + 1] = (float)(sum[root * 3u + 1] / a);
			cols[nc * 3u + 2] = (float)(sum[root * 3u + 2] / a);
			nc++;
		}
		reg[p] = index[root];
	}
	for (size_t i = 0; i < n; i++) xfree(adj[i].items);
	xfree(adj); xfree(heap); xfree(parent); xfree(index); xfree(area); xfree(sum);
	*out_colours = cols; *out_n = nc;
}

static void line_seg(float *acc, size_t stride, size_t h, CutoutPt p0, CutoutPt p1) {
	if (p0.y == p1.y) return;
	float dir = p0.y < p1.y ? 1.0f : -1.0f;
	if (p0.y > p1.y) { CutoutPt tmp = p0; p0 = p1; p1 = tmp; }
	float dxdy = (p1.x - p0.x) / (p1.y - p0.y);
	float x = p0.x, ystart = p0.y > 0.0f ? p0.y : 0.0f;
	if (p0.y < 0.0f) x -= p0.y * dxdy;
	float yend = p1.y < (float)h ? p1.y : (float)h;
	if (ystart >= yend) return;
	float max_x = (float)(stride - 1u);
	size_t y0i = (size_t)ystart, y1i = (size_t)ceilf(yend);
	if (y1i > h) y1i = h;
	for (size_t y = y0i; y < y1i; y++) {
		size_t ls = y * stride;
		float yb = (float)(y + 1u) < p1.y ? (float)(y + 1u) : p1.y;
		float ya = (float)y > p0.y ? (float)y : p0.y;
		float dy = yb - ya, xnext = x + dxdy * dy, d = dy * dir;
		float x0 = x < xnext ? x : xnext, x1 = x < xnext ? xnext : x;
		x0 = fg_clamp(x0, 0.0f, max_x - 1.0f); x1 = fg_clamp(x1, 0.0f, max_x - 1.0f);
		float x0f = floorf(x0), x1c = ceilf(x1);
		size_t x0i = (size_t)x0f, x1i = (size_t)x1c;
		if (x1i <= x0i + 1u) {
			float xmf = 0.5f * (x0 + x1) - x0f;
			acc[ls + x0i] += d - d * xmf; acc[ls + x0i + 1u] += d * xmf;
		} else {
			float sx = 1.0f / (x1 - x0), x0r = x0 - x0f, x1r = x1 - x1c + 1.0f;
			float a0 = 0.5f * sx * (1.0f - x0r) * (1.0f - x0r), am = 0.5f * sx * x1r * x1r;
			acc[ls + x0i] += d * a0;
			if (x1i == x0i + 2u) {
				acc[ls + x0i + 1u] += d * (1.0f - a0 - am);
			} else {
				float a1 = sx * (1.5f - x0r);
				acc[ls + x0i + 1u] += d * (a1 - a0);
				for (size_t xi = x0i + 2u; xi + 1u < x1i; xi++) acc[ls + xi] += d * sx;
				float a2 = a1 + (float)(x1i - x0i - 3u) * sx;
				acc[ls + x1i - 1u] += d * (1.0f - a2 - am);
			}
			acc[ls + x1i] += d * am;
		}
		x = xnext;
	}
}

static void line_clipped(float *acc, size_t stride, size_t h, CutoutPt a, CutoutPt b) {
	if (!isfinite(a.x) || !isfinite(a.y) || !isfinite(b.x) || !isfinite(b.y) || a.y == b.y) return;
	float wf = (float)(stride - 2u), buf[4] = { 0.0f, 1.0f, 0.0f, 0.0f };
	int n = 2;
	float dx = b.x - a.x;
	if (fabsf(dx) > 1e-12f) {
		float xs[2] = { 0.0f, wf };
		for (int k = 0; k < 2; k++) {
			float t = (xs[k] - a.x) / dx;
			if (t > 0.0f && t < 1.0f) buf[n++] = t;
		}
	}
	for (int i = 1; i < n; i++) {
		float v = buf[i]; int j = i;
		while (j > 0 && buf[j - 1] > v) { buf[j] = buf[j - 1]; j--; }
		buf[j] = v;
	}
	for (int i = 0; i + 1 < n; i++) {
		float t0 = buf[i], t1 = buf[i + 1];
		CutoutPt p = { a.x + dx * t0, a.y + (b.y - a.y) * t0 };
		CutoutPt q = { a.x + dx * t1, a.y + (b.y - a.y) * t1 };
		float mx = 0.5f * (p.x + q.x);
		if (mx >= wf) continue;
		if (mx < 0.0f) line_seg(acc, stride, h, (CutoutPt){0.0f, p.y}, (CutoutPt){0.0f, q.y});
		else line_seg(acc, stride, h, (CutoutPt){fg_clamp(p.x, 0.0f, wf), p.y}, (CutoutPt){fg_clamp(q.x, 0.0f, wf), q.y});
	}
}

static void cutout_render(const CutoutChain *chains, size_t n_chains, const float *colours, size_t n_reg,
                          FgWin *win) {
	size_t w = (size_t)win->w, h = (size_t)win->h, npix = w * h, stride = w + 2u;
	float *bbox = xmalloc(n_reg * 4u * sizeof(float));
	uint32_t *ecnt = xcalloc(n_reg, sizeof(uint32_t));
	for (size_t r = 0; r < n_reg; r++) {
		bbox[r * 4u + 0] = 1e30f; bbox[r * 4u + 1] = 1e30f;
		bbox[r * 4u + 2] = -1e30f; bbox[r * 4u + 3] = -1e30f;
	}
	for (size_t k = 0; k < n_chains; k++) {
		uint32_t sides[2] = { chains[k].left_reg, chains[k].right_reg };
		for (int s = 0; s < 2; s++) {
			uint32_t r = sides[s];
			if (r < n_reg) {
				ecnt[r]++;
				if (chains[k].bbox[0] < bbox[r * 4u + 0]) bbox[r * 4u + 0] = chains[k].bbox[0];
				if (chains[k].bbox[1] < bbox[r * 4u + 1]) bbox[r * 4u + 1] = chains[k].bbox[1];
				if (chains[k].bbox[2] > bbox[r * 4u + 2]) bbox[r * 4u + 2] = chains[k].bbox[2];
				if (chains[k].bbox[3] > bbox[r * 4u + 3]) bbox[r * 4u + 3] = chains[k].bbox[3];
			}
		}
	}
	uint32_t *off = xmalloc((n_reg + 1u) * sizeof(uint32_t));
	off[0] = 0;
	for (size_t r = 0; r < n_reg; r++) off[r + 1u] = off[r] + ecnt[r];
	uint32_t *edges = xmalloc((off[n_reg] ? off[n_reg] : 1u) * sizeof(uint32_t));
	uint8_t *revs = xmalloc((off[n_reg] ? off[n_reg] : 1u));
	uint32_t *cur = xcalloc(n_reg, sizeof(uint32_t));
	for (size_t k = 0; k < n_chains; k++) {
		uint32_t lr = chains[k].left_reg, rr = chains[k].right_reg;
		if (lr < n_reg) { uint32_t p = off[lr] + cur[lr]++; edges[p] = (uint32_t)k; revs[p] = 0; }
		if (rr < n_reg) { uint32_t p = off[rr] + cur[rr]++; edges[p] = (uint32_t)k; revs[p] = 1; }
	}
	memset(win->c, 0, npix * 3u * sizeof(float));
	float *wt = xcalloc(npix, sizeof(float)), *acc = xcalloc(stride * h, sizeof(float));
	float wf = (float)w, hf = (float)h;
	for (size_t r = 0; r < n_reg; r++) {
		const float *b = bbox + r * 4u;
		if (b[2] <= 0.0f || b[0] >= wf || b[3] <= 0.0f || b[1] >= hf) continue;
		for (uint32_t e = off[r]; e < off[r + 1u]; e++) {
			const CutoutChain *ch = &chains[edges[e]];
			if (ch->bbox[0] >= wf || ch->bbox[3] <= 0.0f || ch->bbox[1] >= hf) continue;
			bool rev = revs[e] != 0;
			for (size_t s = 0; s + 1u < ch->n; s++)
				line_clipped(acc, stride, h, ch->pts[rev ? s + 1u : s], ch->pts[rev ? s : s + 1u]);
		}
		size_t y0 = (size_t)fmaxf(floorf(b[1]), 0.0f), y1 = (size_t)fmaxf(ceilf(b[3]), 0.0f);
		size_t xe = (size_t)fmaxf(ceilf(b[2]), 0.0f) + 1u;
		if (y1 > h) y1 = h;
		if (xe > w) xe = w;
		const float *paint = colours + r * 3u;
		for (size_t y = y0; y < y1; y++) {
			float *row = acc + y * stride, sum = 0.0f;
			for (size_t x = 0; x < xe; x++) {
				sum += row[x];
				float cov = fabsf(sum); if (cov > 1.0f) cov = 1.0f;
				if (cov > 0.0f) {
					size_t idx = y * w + x;
					win->c[idx * 3u + 0] += paint[0] * cov;
					win->c[idx * 3u + 1] += paint[1] * cov;
					win->c[idx * 3u + 2] += paint[2] * cov;
					wt[idx] += cov;
				}
			}
			memset(row, 0, stride * sizeof(float));
		}
	}
	for (size_t i = 0; i < npix; i++) {
		if (wt[i] > 1e-6f) {
			win->c[i * 3u + 0] /= wt[i]; win->c[i * 3u + 1] /= wt[i]; win->c[i * 3u + 2] /= wt[i];
		}
	}
	xfree(acc); xfree(wt); xfree(cur); xfree(revs); xfree(edges); xfree(off); xfree(ecnt); xfree(bbox);
}

bool fg_apply_cutout(const GalleryEffect *e, FgWin *win) {
	if (!win || !win->c || win->w <= 0 || win->h <= 0) return false;
	PC_ZONE_BEGIN("filter.gallery.cutout", CAT_CPU);
	size_t w = (size_t)win->w, h = (size_t)win->h, npix = w * h;
	for (size_t i = 0; i < npix * 3u; i++) if (!isfinite(win->c[i])) win->c[i] = 0.0f;
	CutoutSettings s = {
		fg_iclamp((int)roundf(fg_effect_get(e, "numberOfLevels")), 2, 8),
		fg_effect_get(e, "edgeSimplicity"),
		fg_effect_get(e, "edgeFidelity")
	};
	uint8_t *labels = xmalloc(npix);
	for (size_t i = 0; i < npix; i++) {
		const float *p = win->c + i * 3u;
		float v = fg_clamp01((p[0] + p[1] + p[2]) / 3.0f);
		int b = (int)(v * (float)s.levels);
		if (b >= s.levels) b = s.levels - 1;
		labels[i] = (uint8_t)b;
	}
	uint32_t *comp = xmalloc(npix * sizeof(uint32_t));
	size_t n_comp = 0;
	cutout_components(labels, w, h, comp, &n_comp);
	xfree(labels);
	uint32_t *reg = xmalloc(npix * sizeof(uint32_t));
	float *colours = NULL; size_t n_reg = 0;
	merge_regions(comp, n_comp, win->c, w, h, s.simplicity, reg, &colours, &n_reg);
	xfree(comp);
	CutoutChain *chains = NULL; size_t n_chains = 0;
	fg_cutout_follow_edges(reg, colours, n_reg, win->c, w, h, &chains, &n_chains);
	xfree(reg);
	for (size_t i = 0; i < n_chains; i++) fg_cutout_fit_chain(&chains[i], &s);
	cutout_render(chains, n_chains, colours, n_reg, win);
	for (size_t i = 0; i < n_chains; i++) xfree(chains[i].pts);
	xfree(chains); xfree(colours);
	PC_ZONE_END();
	return true;
}
