/* Cutout stages 3 & 4: crack chain following and corner-preserving Douglas-Peucker outline fit. */
#define PC_MEM_TAG MEM_SCRATCH
#include "filters_gallery_int.h"

#define CUTOUT_OUT UINT32_MAX

enum { DIR_E = 0, DIR_S = 1, DIR_W = 2, DIR_N = 3 };

typedef struct {
	const uint32_t *reg;
	const float *colours;
	size_t n_colours;
	const float *c;
	size_t w, h;
	uint8_t *visited;
	uint8_t *is_edge;
	uint8_t *is_junction;
	size_t hcount;
} EdgeCtx;

static inline uint32_t edge_reg_at(const EdgeCtx *e, int64_t x, int64_t y) {
	if (x < 0 || y < 0 || x >= (int64_t)e->w || y >= (int64_t)e->h) return CUTOUT_OUT;
	return e->reg[(size_t)y * e->w + (size_t)x];
}

static bool edge_step(const EdgeCtx *e, int64_t x, int64_t y, int d,
                      size_t *cid, int64_t *lx, int64_t *ly, int64_t *rx, int64_t *ry,
                      int64_t *tx, int64_t *ty) {
	int64_t wi = (int64_t)e->w, hi = (int64_t)e->h;
	if (d == DIR_E && x < wi) {
		*cid = (size_t)y * e->w + (size_t)x;
		*lx = x; *ly = y - 1; *rx = x; *ry = y; *tx = x + 1; *ty = y;
		return true;
	}
	if (d == DIR_W && x > 0) {
		*cid = (size_t)y * e->w + (size_t)(x - 1);
		*lx = x - 1; *ly = y; *rx = x - 1; *ry = y - 1; *tx = x - 1; *ty = y;
		return true;
	}
	if (d == DIR_S && y < hi) {
		*cid = e->hcount + (size_t)y * (e->w + 1u) + (size_t)x;
		*lx = x; *ly = y; *rx = x - 1; *ry = y; *tx = x; *ty = y + 1;
		return true;
	}
	if (d == DIR_N && y > 0) {
		*cid = e->hcount + (size_t)(y - 1) * (e->w + 1u) + (size_t)x;
		*lx = x - 1; *ly = y - 1; *rx = x; *ry = y - 1; *tx = x; *ty = y - 1;
		return true;
	}
	return false;
}

static CutoutPt crack_point(const EdgeCtx *e, int64_t lx, int64_t ly, int64_t rx, int64_t ry) {
	CutoutPt mid = { (float)(lx + rx + 1) * 0.5f, (float)(ly + ry + 1) * 0.5f };
	uint32_t ra = edge_reg_at(e, lx, ly), rb = edge_reg_at(e, rx, ry);
	if (ra >= e->n_colours || rb >= e->n_colours) return mid;
	const float *ca = e->colours + ra * 3u, *cb = e->colours + rb * 3u;
	float d0 = cb[0] - ca[0], d1 = cb[1] - ca[1], d2 = cb[2] - ca[2];
	float dd = d0 * d0 + d1 * d1 + d2 * d2;
	if (dd < 1e-4f) return mid;
	const float *ql = e->c + ((size_t)ly * e->w + (size_t)lx) * 3u;
	const float *qr = e->c + ((size_t)ry * e->w + (size_t)rx) * 3u;
	float fl = fg_clamp01(((ql[0] - ca[0]) * d0 + (ql[1] - ca[1]) * d1 + (ql[2] - ca[2]) * d2) / dd);
	float fr = fg_clamp01(((qr[0] - ca[0]) * d0 + (qr[1] - ca[1]) * d1 + (qr[2] - ca[2]) * d2) / dd);
	float off = fg_clamp((1.0f - fr) - fl, -0.5f, 0.5f);
	return (CutoutPt){ mid.x + (float)(rx - lx) * off, mid.y + (float)(ry - ly) * off };
}

static void build_edge_maps(EdgeCtx *e) {
	size_t wi = e->w, hi = e->h;
	for (size_t y = 0; y <= hi; y++) {
		for (size_t x = 0; x < wi; x++)
			e->is_edge[y * wi + x] = edge_reg_at(e, (int64_t)x, (int64_t)y - 1) !=
			                         edge_reg_at(e, (int64_t)x, (int64_t)y);
	}
	for (size_t y = 0; y < hi; y++) {
		for (size_t x = 0; x <= wi; x++)
			e->is_edge[e->hcount + y * (wi + 1u) + x] =
				edge_reg_at(e, (int64_t)x - 1, (int64_t)y) != edge_reg_at(e, (int64_t)x, (int64_t)y);
	}
	for (size_t y = 0; y <= hi; y++) {
		for (size_t x = 0; x <= wi; x++) {
			int deg = 0;
			for (int d = 0; d < 4; d++) {
				size_t cid; int64_t lx, ly, rx, ry, tx, ty;
				if (edge_step(e, (int64_t)x, (int64_t)y, d, &cid, &lx, &ly, &rx, &ry, &tx, &ty) && e->is_edge[cid])
					deg++;
			}
			bool corner = (x == 0 || x == wi) && (y == 0 || y == hi);
			e->is_junction[y * (wi + 1u) + x] = (deg >= 3 || (deg > 0 && corner)) ? 1u : 0u;
		}
	}
}

static void walk_chain(EdgeCtx *e, int64_t sx, int64_t sy, int first_dir,
                       CutoutChain **arr, size_t *len, size_t *cap) {
	static const int BACK[4] = { DIR_W, DIR_N, DIR_E, DIR_S };
	static const int ORDER[4] = { DIR_E, DIR_S, DIR_W, DIR_N };
	bool open = e->is_junction[(size_t)sy * (e->w + 1u) + (size_t)sx] != 0;
	size_t pcap = 64, plen = 0;
	CutoutPt *pts = xmalloc(pcap * sizeof(CutoutPt));
	if (open) pts[plen++] = (CutoutPt){ (float)sx, (float)sy };
	int64_t cx = sx, cy = sy;
	int d = first_dir;
	uint32_t s_left = CUTOUT_OUT, s_right = CUTOUT_OUT;
	bool closed = !open;
	for (;;) {
		size_t cid; int64_t lx, ly, rx, ry, tx, ty;
		if (!edge_step(e, cx, cy, d, &cid, &lx, &ly, &rx, &ry, &tx, &ty) || !e->is_edge[cid] || e->visited[cid])
			break;
		e->visited[cid] = 1;
		if (plen <= (open ? 1u : 0u)) {
			s_left = edge_reg_at(e, lx, ly);
			s_right = edge_reg_at(e, rx, ry);
		}
		if (plen == pcap) { pcap *= 2; pts = xrealloc(pts, pcap * sizeof(CutoutPt)); }
		pts[plen++] = crack_point(e, lx, ly, rx, ry);
		cx = tx; cy = ty;
		if (e->is_junction[(size_t)cy * (e->w + 1u) + (size_t)cx]) {
			if (plen == pcap) { pcap *= 2; pts = xrealloc(pts, pcap * sizeof(CutoutPt)); }
			pts[plen++] = (CutoutPt){ (float)cx, (float)cy };
			closed = false;
			break;
		}
		int back = BACK[d], next_d = -1;
		for (int k = 0; k < 4; k++) {
			int nd = ORDER[k];
			if (nd == back) continue;
			size_t ncid; int64_t nlx, nly, nrx, nry, ntx, nty;
			if (edge_step(e, cx, cy, nd, &ncid, &nlx, &nly, &nrx, &nry, &ntx, &nty) &&
			    e->is_edge[ncid] && !e->visited[ncid]) {
				next_d = nd; break;
			}
		}
		if (next_d < 0) break;
		d = next_d;
	}
	if (plen < 2) { xfree(pts); return; }
	if (*len == *cap) { *cap = *cap ? *cap * 2 : 256; *arr = xrealloc(*arr, *cap * sizeof(CutoutChain)); }
	(*arr)[(*len)++] = (CutoutChain){ pts, plen, closed, s_left, s_right, {0} };
}

void fg_cutout_follow_edges(const uint32_t *reg, const float *colours, size_t n_colours,
                            const float *c, size_t w, size_t h,
                            CutoutChain **out_chains, size_t *out_n) {
	size_t hcount = w * (h + 1u), ncracks = hcount + (w + 1u) * h;
	EdgeCtx e = { reg, colours, n_colours, c, w, h,
		xcalloc(ncracks, 1), xcalloc(ncracks, 1), xcalloc((w + 1u) * (h + 1u), 1), hcount };
	build_edge_maps(&e);
	CutoutChain *chains = NULL;
	size_t len = 0, cap = 0;
	for (size_t y = 0; y <= h; y++) {
		for (size_t x = 0; x <= w; x++) {
			if (!e.is_junction[y * (w + 1u) + x]) continue;
			for (int k = 0; k < 4; k++) {
				static const int ORDER[4] = { DIR_E, DIR_S, DIR_W, DIR_N };
				size_t cid; int64_t lx, ly, rx, ry, tx, ty;
				if (edge_step(&e, (int64_t)x, (int64_t)y, ORDER[k], &cid, &lx, &ly, &rx, &ry, &tx, &ty) &&
				    e.is_edge[cid] && !e.visited[cid])
					walk_chain(&e, (int64_t)x, (int64_t)y, ORDER[k], &chains, &len, &cap);
			}
		}
	}
	for (size_t y = 0; y <= h; y++) {
		for (size_t x = 0; x <= w; x++) {
			for (int d = 0; d < 2; d++) {
				size_t cid; int64_t lx, ly, rx, ry, tx, ty;
				if (edge_step(&e, (int64_t)x, (int64_t)y, d, &cid, &lx, &ly, &rx, &ry, &tx, &ty) &&
				    e.is_edge[cid] && !e.visited[cid])
					walk_chain(&e, (int64_t)x, (int64_t)y, d, &chains, &len, &cap);
			}
		}
	}
	xfree(e.visited); xfree(e.is_edge); xfree(e.is_junction);
	*out_chains = chains;
	*out_n = len;
}

static inline CutoutPt pt_sub(CutoutPt a, CutoutPt b) { return (CutoutPt){ a.x - b.x, a.y - b.y }; }
static inline float pt_len(CutoutPt a) { return sqrtf(a.x * a.x + a.y * a.y); }

static void round_off(CutoutPt *p, size_t n, bool closed, size_t r) {
	if (r == 0 || n < 3) return;
	CutoutPt *src = xmalloc(n * sizeof(CutoutPt));
	for (int pass = 0; pass < 2; pass++) {
		memcpy(src, p, n * sizeof(CutoutPt));
		for (size_t i = 0; i < n; i++) {
			size_t rr = closed ? (r < (n - 1) / 2 ? r : (n - 1) / 2)
			                   : (r < i ? (r < n - 1 - i ? r : n - 1 - i) : (i < n - 1 - i ? i : n - 1 - i));
			if (rr == 0) continue;
			float sx = 0.0f, sy = 0.0f;
			int rri = (int)rr;
			for (int o = -rri; o <= rri; o++) {
				size_t idx = (size_t)fg_rem_euclid_i((int)i + o, (int)n);
				sx += src[idx].x; sy += src[idx].y;
			}
			float k = (float)(2u * rr + 1u);
			p[i].x = sx / k; p[i].y = sy / k;
		}
	}
	xfree(src);
}

static bool line_intersect(CutoutPt a0, CutoutPt a1, CutoutPt b0, CutoutPt b1, CutoutPt *out) {
	CutoutPt da = pt_sub(a1, a0), db = pt_sub(b1, b0);
	float den = da.x * db.y - da.y * db.x;
	if (fabsf(den) < 1e-6f) return false;
	float t = ((b0.x - a0.x) * db.y - (b0.y - a0.y) * db.x) / den;
	out->x = a0.x + da.x * t; out->y = a0.y + da.y * t;
	return true;
}

static void dp_simplify(const CutoutPt *p, size_t len, float tol, uint8_t *marks) {
	size_t cap = 64, sp = 0;
	size_t *st = xmalloc(cap * 2u * sizeof(size_t));
	st[0] = 0; st[1] = len - 1; sp = 1;
	while (sp > 0) {
		size_t a = st[(sp - 1) * 2u], b = st[(sp - 1) * 2u + 1];
		sp--;
		if (b <= a + 1) continue;
		CutoutPt pa = p[a], d = pt_sub(p[b], pa);
		float l = pt_len(d), best_d = 0.0f;
		size_t best_i = a;
		for (size_t i = a + 1; i < b; i++) {
			CutoutPt e = pt_sub(p[i], pa);
			float dist = l < 1e-6f ? pt_len(e) : fabsf(e.x * d.y - e.y * d.x) / l;
			if (dist > best_d) { best_d = dist; best_i = i; }
		}
		if (best_d > tol) {
			marks[best_i] = 1;
			if (sp + 2 >= cap) { cap *= 2; st = xrealloc(st, cap * 2u * sizeof(size_t)); }
			st[sp * 2u] = a; st[sp * 2u + 1] = best_i; sp++;
			st[sp * 2u] = best_i; st[sp * 2u + 1] = b; sp++;
		}
	}
	xfree(st);
}

static float point_turn(const CutoutPt *pts, size_t n, int i) {
	const int K = 3;
	CutoutPt pi = pts[fg_rem_euclid_i(i, (int)n)];
	CutoutPt pm = pts[fg_rem_euclid_i(i - K, (int)n)];
	CutoutPt pp = pts[fg_rem_euclid_i(i + K, (int)n)];
	CutoutPt a = pt_sub(pi, pm), b = pt_sub(pp, pi);
	float la = pt_len(a), lb = pt_len(b);
	if (la < 1e-6f || lb < 1e-6f) return 0.0f;
	return acosf(fg_clamp((a.x * b.x + a.y * b.y) / (la * lb), -1.0f, 1.0f));
}

static double signed_loop_area(const CutoutPt *pts, size_t n) {
	if (n == 0) return 0.0;
	double ox = pts[0].x, oy = pts[0].y, sum = 0.0;
	for (size_t i = 0; i < n; i++) {
		size_t j = (i + 1) % n;
		double ax = pts[i].x - ox, ay = pts[i].y - oy;
		double bx = pts[j].x - ox, by = pts[j].y - oy;
		sum += ax * by - bx * ay;
	}
	return sum * 0.5;
}

static void find_corners_and_square(const CutoutPt *pts, CutoutPt *p, size_t n, bool closed,
                                    float limit, size_t *keep, size_t *n_keep) {
	const int K = 3;
	int lo = closed ? 0 : K, hi = closed ? (int)n : (int)n - K;
	size_t klen = 0;
	if (!closed) keep[klen++] = 0;
	for (int i = lo; i < hi; i++) {
		float t = point_turn(pts, n, i);
		if (t <= limit) continue;
		bool sharpest = true;
		for (int o = -K; o <= K && sharpest; o++) {
			int j = i + o;
			if (o == 0 || (!closed && (j < lo || j >= hi))) continue;
			float tj = point_turn(pts, n, j);
			if (!(tj < t || (tj == t && o > 0))) sharpest = false;
		}
		if (sharpest) {
			size_t ci = (size_t)fg_rem_euclid_i(i, (int)n);
			keep[klen++] = ci;
			CutoutPt q;
			if (line_intersect(pts[fg_rem_euclid_i(i - K, (int)n)], pts[fg_rem_euclid_i(i - 1, (int)n)],
			                   pts[fg_rem_euclid_i(i + 1, (int)n)], pts[fg_rem_euclid_i(i + K, (int)n)], &q) &&
			    pt_len(pt_sub(q, pts[ci])) <= 1.0f)
				p[ci] = q;
		}
	}
	if (!closed) keep[klen++] = n - 1u;
	/* Insertion/bubble sort & dedup (corners is tiny) */
	for (size_t a = 1; a < klen; a++) {
		size_t v = keep[a], b = a;
		while (b > 0 && keep[b - 1] > v) { keep[b] = keep[b - 1]; b--; }
		keep[b] = v;
	}
	size_t u = 0;
	for (size_t a = 0; a < klen; a++)
		if (u == 0 || keep[a] != keep[u - 1]) keep[u++] = keep[a];
	*n_keep = u;
}

static void simplify_pieces(const CutoutPt *p, size_t n, bool closed, const size_t *keep, size_t n_keep,
                            float tol, size_t *verts, size_t *n_verts) {
	size_t vlen = 0;
	size_t pieces = closed ? n_keep : n_keep - 1u;
	CutoutPt *seg = xmalloc((n + 2u) * sizeof(CutoutPt));
	uint8_t *marks = xmalloc(n + 2u);
	for (size_t k = 0; k < pieces; k++) {
		size_t a = keep[k];
		size_t b = k + 1u < n_keep ? keep[k + 1u] : keep[0] + n;
		verts[vlen++] = a;
		size_t m = b - a + 1u;
		for (size_t j = 0; j < m; j++) { seg[j] = p[(a + j) % n]; marks[j] = 0; }
		dp_simplify(seg, m, tol, marks);
		for (size_t j = 1; j + 1 < m; j++)
			if (marks[j]) verts[vlen++] = (a + j) % n;
	}
	if (!closed) verts[vlen++] = n - 1u;
	xfree(marks); xfree(seg);
	*n_verts = vlen;
}

static void compute_chain_bounds(CutoutChain *ch) {
	float x0 = 1e30f, y0 = 1e30f, x1 = -1e30f, y1 = -1e30f;
	for (size_t i = 0; i < ch->n; i++) {
		if (ch->pts[i].x < x0) x0 = ch->pts[i].x;
		if (ch->pts[i].y < y0) y0 = ch->pts[i].y;
		if (ch->pts[i].x > x1) x1 = ch->pts[i].x;
		if (ch->pts[i].y > y1) y1 = ch->pts[i].y;
	}
	ch->bbox[0] = x0; ch->bbox[1] = y0; ch->bbox[2] = x1; ch->bbox[3] = y1;
}

void fg_cutout_fit_chain(CutoutChain *ch, const CutoutSettings *s) {
	size_t n = ch->n;
	if (n < 3) { compute_chain_bounds(ch); return; }
	float s_cl = fg_clamp(s->simplicity, 0.0f, 10.0f);
	float f_cl = fg_clamp(s->fidelity, 1.0f, 3.0f);
	static const float TOL[11] = {0.5f,0.5f,0.6f,0.8f,1.0f,1.5f,2.5f,4.0f,7.0f,12.0f,20.0f};
	int si = (int)floorf(s_cl); if (si > 9) si = 9;
	float tol = (TOL[si] + (TOL[si + 1] - TOL[si]) * (s_cl - (float)si)) * powf(2.0f, 2.0f - f_cl);
	size_t rounding = (size_t)fmaxf(roundf((2.0f - f_cl) * 3.0f), 0.0f);
	float turn_lim = (100.0f - 22.5f * f_cl) * (FG_PI / 180.0f);

	CutoutPt *rounded = xmalloc(n * sizeof(CutoutPt));
	memcpy(rounded, ch->pts, n * sizeof(CutoutPt));
	round_off(rounded, n, ch->closed, rounding);
	CutoutPt *p = xmalloc(n * sizeof(CutoutPt));
	memcpy(p, rounded, n * sizeof(CutoutPt));

	size_t *keep = xmalloc((n + 2u) * sizeof(size_t));
	size_t n_keep = 0;
	find_corners_and_square(rounded, p, n, ch->closed, turn_lim, keep, &n_keep);
	if (ch->closed && n_keep < 2) {
		size_t a = n_keep > 0 ? keep[0] : 0, far = a;
		float best_d = -1.0f;
		for (size_t i = 0; i < n; i++) {
			float d = pt_len(pt_sub(p[i], p[a]));
			if (d > best_d) { best_d = d; far = i; }
		}
		if (a == far) { keep[0] = a; keep[1] = (a + n / 2u) % n; }
		else if (a < far) { keep[0] = a; keep[1] = far; }
		else { keep[0] = far; keep[1] = a; }
		n_keep = 2;
	}
	size_t *verts = xmalloc((n + 2u) * sizeof(size_t));
	size_t n_verts = 0;
	simplify_pieces(p, n, ch->closed, keep, n_keep, tol, verts, &n_verts);
	size_t out_n = ch->closed ? n_verts + 1u : n_verts;
	CutoutPt *out = xmalloc(out_n * sizeof(CutoutPt));
	for (size_t i = 0; i < n_verts; i++) out[i] = p[verts[i]];
	if (ch->closed) {
		out[n_verts] = out[0];
		double before = signed_loop_area(ch->pts, n), after = signed_loop_area(out, n_verts);
		if (before * after <= 0.0 || fabs(after) < fabs(before) * 0.5) {
			xfree(out);
			out_n = n + 1u;
			out = xmalloc(out_n * sizeof(CutoutPt));
			memcpy(out, ch->pts, n * sizeof(CutoutPt));
			out[n] = ch->pts[0];
		}
	}
	xfree(ch->pts);
	ch->pts = out; ch->n = out_n;
	compute_chain_bounds(ch);
	xfree(verts); xfree(keep); xfree(p); xfree(rounded);
}
