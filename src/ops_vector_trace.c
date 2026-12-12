/* Selection mask to smooth cubic Bezier PathData contour tracer (L2).
 * Uses sub-pixel Marching Squares (iso 0.5) + cyclic Douglas-Peucker + corner-preserving
 * cubic Bezier tangent fitting so any selection (including AI Object Selection with holes)
 * converts into a resolution-independent vector path / shape layer. */
#define PC_MEM_TAG MEM_SCRATCH
#include "ops_vector.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { float x, y; } TPt;
typedef struct { TPt *pts; int n; float abs_area; } Loop;

static float pt_seg_dist_sq(TPt p, TPt a, TPt b) {
	float dx = b.x - a.x, dy = b.y - a.y;
	float l2 = dx * dx + dy * dy;
	if (l2 < 1e-8f) return (p.x - a.x) * (p.x - a.x) + (p.y - a.y) * (p.y - a.y);
	float t = fclamp(((p.x - a.x) * dx + (p.y - a.y) * dy) / l2, 0.0f, 1.0f);
	float vx = p.x - (a.x + t * dx), vy = p.y - (a.y + t * dy);
	return vx * vx + vy * vy;
}

static void dp_mark(const TPt *pts, int a0, int b0, float eps2, uint8_t *keep) {
	if (b0 <= a0 + 1) return;
	int cap = 64, sp = 0;
	int *stk = xmalloc((size_t)cap * 2 * sizeof(int));
	stk[sp * 2] = a0; stk[sp * 2 + 1] = b0; sp++;
	while (sp > 0) {
		sp--;
		int a = stk[sp * 2], b = stk[sp * 2 + 1];
		if (b <= a + 1) continue;
		float max_d2 = -1.0f;
		int best = -1;
		for (int i = a + 1; i < b; i++) {
			float d2 = pt_seg_dist_sq(pts[i], pts[a], pts[b]);
			if (d2 > max_d2) { max_d2 = d2; best = i; }
		}
		if (best > a && max_d2 > eps2) {
			keep[best] = 1;
			if (sp + 2 > cap) { cap *= 2; stk = xrealloc(stk, (size_t)cap * 2 * sizeof(int)); }
			stk[sp * 2] = a; stk[sp * 2 + 1] = best; sp++;
			stk[sp * 2] = best; stk[sp * 2 + 1] = b; sp++;
		}
	}
	xfree(stk);
}

static int simplify_closed(const TPt *src, int n, float tol, TPt *dst, int dst_cap) {
	if (n <= 3) {
		int c = imin(n, dst_cap);
		memcpy(dst, src, (size_t)c * sizeof(TPt));
		return c;
	}
	/* Pick two farthest vertices on the loop to split cleanly for cyclic DP. */
	int i0 = 0, i1 = n / 2;
	float best_d2 = -1.0f;
	for (int i = 1; i < n; i++) {
		float dx = src[i].x - src[0].x, dy = src[i].y - src[0].y;
		float d2 = dx * dx + dy * dy;
		if (d2 > best_d2) { best_d2 = d2; i0 = i; }
	}
	best_d2 = -1.0f;
	for (int i = 0; i < n; i++) {
		float dx = src[i].x - src[i0].x, dy = src[i].y - src[i0].y;
		float d2 = dx * dx + dy * dy;
		if (d2 > best_d2) { best_d2 = d2; i1 = i; }
	}
	if (i0 == i1) i1 = (i0 + n / 2) % n;
	TPt *rot = xmalloc((size_t)(n + 1) * sizeof(TPt));
	uint8_t *keep = xcalloc((size_t)(n + 1), 1);
	for (int i = 0; i < n; i++) rot[i] = src[(i0 + i) % n];
	rot[n] = rot[0];
	int split = (i1 - i0 + n) % n;
	if (split <= 0 || split >= n) split = n / 2;
	keep[0] = 1;
	keep[split] = 1;
	keep[n] = 1;
	float eps2 = tol * tol;
	dp_mark(rot, 0, split, eps2, keep);
	dp_mark(rot, split, n, eps2, keep);
	int out_n = 0;
	for (int i = 0; i < n && out_n < dst_cap; i++)
		if (keep[i]) dst[out_n++] = rot[i];
	xfree(keep);
	xfree(rot);
	return out_n;
}

static void fit_subpath_bezier(const TPt *pts, int n, PathSubpath *sp) {
	sp->n = imin(n, PATH_MAX_ANCHORS);
	sp->closed = true;
	for (int i = 0; i < sp->n; i++) {
		TPt prev = pts[(i - 1 + sp->n) % sp->n];
		TPt curr = pts[i];
		TPt next = pts[(i + 1) % sp->n];
		float v1x = curr.x - prev.x, v1y = curr.y - prev.y;
		float v2x = next.x - curr.x, v2y = next.y - curr.y;
		float l1 = hypotf(v1x, v1y), l2 = hypotf(v2x, v2y);
		float cos_a = (l1 > 1e-4f && l2 > 1e-4f) ? (v1x * v2x + v1y * v2y) / (l1 * l2) : -1.0f;
		PathAnchor *a = &sp->pts[i];
		a->ax = curr.x; a->ay = curr.y;
		if (cos_a < 0.42f || l1 < 1e-3f || l2 < 1e-3f) {
			a->ix = curr.x; a->iy = curr.y;
			a->ox = curr.x; a->oy = curr.y;
			a->has_in = false; a->has_out = false; a->smooth = false;
		} else {
			float tx = next.x - prev.x, ty = next.y - prev.y;
			float tl = hypotf(tx, ty);
			if (tl < 1e-4f) {
				a->ix = curr.x; a->iy = curr.y; a->ox = curr.x; a->oy = curr.y;
				a->has_in = false; a->has_out = false; a->smooth = false;
			} else {
				tx /= tl; ty /= tl;
				float hi = l1 * 0.25f, ho = l2 * 0.25f;
				a->ix = curr.x - tx * hi; a->iy = curr.y - ty * hi;
				a->ox = curr.x + tx * ho; a->oy = curr.y + ty * ho;
				a->has_in = true; a->has_out = true; a->smooth = true;
			}
		}
	}
}

static void add_ms_seg(int32_t *next_e, int gw, int cx, int cy, int e_from, int e_to) {
	int ids[4] = {
		(cy * gw + cx) * 2 + 0,
		(cy * gw + (cx + 1)) * 2 + 1,
		((cy + 1) * gw + cx) * 2 + 0,
		(cy * gw + cx) * 2 + 1
	};
	next_e[ids[e_from]] = ids[e_to];
}

static void build_ms_graph(const float *grid, int gw, int gh, int32_t *next_e) {
	for (int cy = 0; cy < gh - 1; cy++) {
		for (int cx = 0; cx < gw - 1; cx++) {
			float v0 = grid[(size_t)cy * gw + cx];
			float v1 = grid[(size_t)cy * gw + cx + 1];
			float v2 = grid[(size_t)(cy + 1) * gw + cx + 1];
			float v3 = grid[(size_t)(cy + 1) * gw + cx];
			int idx = (v0 >= 0.5f ? 1 : 0) | (v1 >= 0.5f ? 2 : 0) | (v2 >= 0.5f ? 4 : 0) | (v3 >= 0.5f ? 8 : 0);
			if (idx == 0 || idx == 15) continue;
			switch (idx) {
			case 1: add_ms_seg(next_e, gw, cx, cy, 3, 0); break;
			case 2: add_ms_seg(next_e, gw, cx, cy, 0, 1); break;
			case 3: add_ms_seg(next_e, gw, cx, cy, 3, 1); break;
			case 4: add_ms_seg(next_e, gw, cx, cy, 1, 2); break;
			case 5:
				if (0.25f * (v0 + v1 + v2 + v3) >= 0.5f) {
					add_ms_seg(next_e, gw, cx, cy, 3, 2);
					add_ms_seg(next_e, gw, cx, cy, 1, 0);
				} else {
					add_ms_seg(next_e, gw, cx, cy, 3, 0);
					add_ms_seg(next_e, gw, cx, cy, 1, 2);
				}
				break;
			case 6: add_ms_seg(next_e, gw, cx, cy, 0, 2); break;
			case 7: add_ms_seg(next_e, gw, cx, cy, 3, 2); break;
			case 8: add_ms_seg(next_e, gw, cx, cy, 2, 3); break;
			case 9: add_ms_seg(next_e, gw, cx, cy, 2, 0); break;
			case 10:
				if (0.25f * (v0 + v1 + v2 + v3) >= 0.5f) {
					add_ms_seg(next_e, gw, cx, cy, 0, 3);
					add_ms_seg(next_e, gw, cx, cy, 2, 1);
				} else {
					add_ms_seg(next_e, gw, cx, cy, 0, 1);
					add_ms_seg(next_e, gw, cx, cy, 2, 3);
				}
				break;
			case 11: add_ms_seg(next_e, gw, cx, cy, 2, 1); break;
			case 12: add_ms_seg(next_e, gw, cx, cy, 1, 3); break;
			case 13: add_ms_seg(next_e, gw, cx, cy, 1, 0); break;
			case 14: add_ms_seg(next_e, gw, cx, cy, 0, 3); break;
			default: break;
			}
		}
	}
}

static TPt edge_point(const float *grid, int gw, int ox, int oy, int32_t eid) {
	int dir = eid & 1;
	int cell = eid >> 1;
	int gx = cell % gw, gy = cell / gw;
	float va = grid[(size_t)gy * gw + gx];
	if (dir == 0) {
		float vb = grid[(size_t)gy * gw + gx + 1];
		float t = fabsf(vb - va) > 1e-5f ? fclamp((0.5f - va) / (vb - va), 0.0f, 1.0f) : 0.5f;
		return (TPt){ (float)(ox + gx - 1) + 0.5f + t, (float)(oy + gy - 1) + 0.5f };
	}
	float vb = grid[(size_t)(gy + 1) * gw + gx];
	float t = fabsf(vb - va) > 1e-5f ? fclamp((0.5f - va) / (vb - va), 0.0f, 1.0f) : 0.5f;
	return (TPt){ (float)(ox + gx - 1) + 0.5f, (float)(oy + gy - 1) + 0.5f + t };
}

static int cmp_loop_area(const void *a, const void *b) {
	float aa = ((const Loop *)a)->abs_area, bb = ((const Loop *)b)->abs_area;
	return (bb > aa) - (bb < aa);
}

static int extract_loops(const float *grid, int gw, int gh, int ox, int oy, int32_t *next_e, Loop **out_loops) {
	int total_e = gw * gh * 2;
	int cap_l = 16, nl = 0;
	Loop *loops = xmalloc((size_t)cap_l * sizeof *loops);
	int pcap = 256;
	TPt *tmp = xmalloc((size_t)pcap * sizeof *tmp);
	for (int e = 0; e < total_e; e++) {
		if (next_e[e] < 0) continue;
		int cur = e, n = 0;
		while (cur >= 0 && next_e[cur] >= 0) {
			if (n == pcap) { pcap *= 2; tmp = xrealloc(tmp, (size_t)pcap * sizeof *tmp); }
			tmp[n++] = edge_point(grid, gw, ox, oy, cur);
			int nxt = next_e[cur];
			next_e[cur] = -2;
			cur = nxt;
			if (cur == e) break;
		}
		if (n < 3) continue;
		double area = 0.0;
		for (int i = 0, j = n - 1; i < n; j = i++)
			area += (double)tmp[j].x * tmp[i].y - (double)tmp[i].x * tmp[j].y;
		float abs_a = (float)fabs(area * 0.5);
		if (abs_a < 2.0f) continue;
		if (nl == cap_l) { cap_l *= 2; loops = xrealloc(loops, (size_t)cap_l * sizeof *loops); }
		loops[nl].pts = xmalloc((size_t)n * sizeof(TPt));
		memcpy(loops[nl].pts, tmp, (size_t)n * sizeof(TPt));
		loops[nl].n = n;
		loops[nl].abs_area = abs_a;
		nl++;
	}
	xfree(tmp);
	*out_loops = loops;
	return nl;
}

bool op_selection_to_path(const Document *d, PathData *out, float tolerance) {
	if (!d || !out || !d->has_selection) return false;
	Rect b = rect_isect(sel_bounds(d), doc_bounds(d));
	if (rect_is_empty(b)) return false;
	int rw = rect_w(b), rh = rect_h(b);
	int gw = rw + 2, gh = rh + 2;
	float *mask = xmalloc((size_t)rw * rh * sizeof(float));
	surface_read_mask_region(&d->selection, b, mask);
	float *grid = xcalloc((size_t)gw * gh, sizeof(float));
	for (int y = 0; y < rh; y++)
		memcpy(grid + (size_t)(y + 1) * gw + 1, mask + (size_t)y * rw, (size_t)rw * sizeof(float));
	xfree(mask);
	int total_e = gw * gh * 2;
	int32_t *next_e = xmalloc((size_t)total_e * sizeof(int32_t));
	for (int i = 0; i < total_e; i++) next_e[i] = -1;
	build_ms_graph(grid, gw, gh, next_e);
	Loop *loops = NULL;
	int nl = extract_loops(grid, gw, gh, b.x0, b.y0, next_e, &loops);
	xfree(next_e);
	xfree(grid);
	if (nl <= 0) { xfree(loops); return false; }
	qsort(loops, (size_t)nl, sizeof *loops, cmp_loop_area);
	memset(out, 0, sizeof *out);
	out->refs = 1;
	snprintf(out->name, sizeof out->name, "Work Path");
	float base_tol = fmaxf(0.4f, tolerance);
	TPt simp[PATH_MAX_ANCHORS + 4];
	int keep_n = imin(nl, PATH_MAX_SUBPATHS);
	for (int i = 0; i < keep_n; i++) {
		float tol = base_tol;
		int sn = simplify_closed(loops[i].pts, loops[i].n, tol, simp, PATH_MAX_ANCHORS + 1);
		while (sn > PATH_MAX_ANCHORS && tol < 64.0f) {
			tol *= 1.45f;
			sn = simplify_closed(loops[i].pts, loops[i].n, tol, simp, PATH_MAX_ANCHORS + 1);
		}
		if (sn >= 3) fit_subpath_bezier(simp, imin(sn, PATH_MAX_ANCHORS), &out->subs[out->nsub++]);
	}
	for (int i = 0; i < nl; i++) xfree(loops[i].pts);
	xfree(loops);
	return out->nsub > 0;
}
