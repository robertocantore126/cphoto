/* The selection as a path (L2): its outline found between the pixels (marching squares at one half), cut at its corners,
 * and each part drawn with as few curves as stay within the tolerance. Holes become subpaths of their own. */
#define PC_MEM_TAG MEM_SCRATCH
#include "ops_vector.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { float x, y; } TPt;
typedef struct { TPt *pts; int n; float abs_area; } Loop;

/* ---- a loop of points as few smooth curves (after Schneider, "An algorithm for automatically fitting digitized curves") ---- */

typedef struct { TPt c1, c2, end; bool straight; TPt on, dir; } Piece; /* on, dir: the line a straight one lies on, dir 0 if too short to tell */
typedef struct { const TPt *p; float *u; float tol; Piece *out; int n, cap; bool full; } Fit;

static TPt sub(TPt a, TPt b) { return (TPt){ a.x - b.x, a.y - b.y }; }
static float dot(TPt a, TPt b) { return a.x * b.x + a.y * b.y; }
static TPt unit(TPt v) { float l = hypotf(v.x, v.y); return l > 1e-6f ? (TPt){ v.x / l, v.y / l } : (TPt){ 0, 0 }; }
static TPt cubic(const TPt q[4], float t) {
	float s = 1.0f - t, b0 = s * s * s, b1 = 3 * s * s * t, b2 = 3 * s * t * t, b3 = t * t * t;
	return (TPt){ b0 * q[0].x + b1 * q[1].x + b2 * q[2].x + b3 * q[3].x, b0 * q[0].y + b1 * q[1].y + b2 * q[2].y + b3 * q[3].y };
}

/* Where the points from i on go (dir -1: come from), over the first few pixels: one step of a pixel edge says nothing. */
static TPt heading(const TPt *p, int i, int end, int dir) {
	TPt sum = { 0, 0 };
	for (int k = i + dir, n = 0; dir > 0 ? k <= end : k >= end; k += dir) {
		TPt v = sub(p[k], p[i]);
		if (n++ > 2 && hypotf(v.x, v.y) > 9.0f) break;
		sum.x += v.x; sum.y += v.y;
	}
	return unit(sum);
}

static void curve_through(const Fit *f, int a, int b, TPt ta, TPt tb, TPt q[4]) {
	const TPt *p = f->p;
	double c00 = 0, c01 = 0, c11 = 0, x0 = 0, x1 = 0;
	for (int i = a; i <= b; i++) {
		float t = f->u[i], s = 1.0f - t, b0 = s * s * s, b1 = 3 * s * s * t, b2 = 3 * s * t * t, b3 = t * t * t;
		TPt a1 = { ta.x * b1, ta.y * b1 }, a2 = { tb.x * b2, tb.y * b2 };
		TPt r = { p[i].x - (p[a].x * (b0 + b1) + p[b].x * (b2 + b3)), p[i].y - (p[a].y * (b0 + b1) + p[b].y * (b2 + b3)) };
		c00 += dot(a1, a1); c01 += dot(a1, a2); c11 += dot(a2, a2);
		x0 += dot(a1, r); x1 += dot(a2, r);
	}
	double det = c00 * c11 - c01 * c01, chord = hypotf(p[b].x - p[a].x, p[b].y - p[a].y);
	double l = fabs(det) > 1e-9 ? (x0 * c11 - x1 * c01) / det : 0.0, r = fabs(det) > 1e-9 ? (c00 * x1 - c01 * x0) / det : 0.0;
	if (l < chord * 0.02 || r < chord * 0.02 || l > chord * 3.0 || r > chord * 3.0) l = r = chord / 3.0;
	q[0] = p[a]; q[3] = p[b];
	q[1] = (TPt){ p[a].x + ta.x * (float)l, p[a].y + ta.y * (float)l };
	q[2] = (TPt){ p[b].x + tb.x * (float)r, p[b].y + tb.y * (float)r };
}

static float farthest(const Fit *f, int a, int b, const TPt q[4], int *at) {
	float far2 = 0.0f;
	*at = (a + b) / 2;
	for (int i = a + 1; i < b; i++) {
		TPt v = sub(cubic(q, f->u[i]), f->p[i]);
		if (dot(v, v) > far2) { far2 = dot(v, v); *at = i; }
	}
	return sqrtf(far2);
}

static void closer(const Fit *f, int a, int b, const TPt q[4]) { /* one step of Newton for the place of each point on the curve */
	for (int i = a + 1; i < b; i++) {
		float t = f->u[i], s = 1.0f - t;
		TPt d = sub(cubic(q, t), f->p[i]), v = { 0, 0 }, w = { 0, 0 };
		for (int k = 0; k < 3; k++) {
			TPt e = sub(q[k + 1], q[k]);
			float m = k == 0 ? 3 * s * s : k == 1 ? 6 * s * t : 3 * t * t;
			v.x += e.x * m; v.y += e.y * m;
		}
		for (int k = 0; k < 2; k++) {
			float m = 6 * (k ? t : s);
			w.x += (q[k + 2].x - 2 * q[k + 1].x + q[k].x) * m; w.y += (q[k + 2].y - 2 * q[k + 1].y + q[k].y) * m;
		}
		float den = dot(v, v) + dot(d, w);
		if (fabsf(den) > 1e-9f) f->u[i] = fclamp(t - dot(d, v) / den, 0.0f, 1.0f);
	}
}

static void fit_put(Fit *f, Piece p) { if (f->n < f->cap) f->out[f->n++] = p; else f->full = true; }

static bool is_straight(const TPt *p, int a, int b, float tol) {
	TPt d = unit(sub(p[b], p[a]));
	if (d.x == 0.0f && d.y == 0.0f) return false; /* it comes back to where it began */
	for (int i = a + 1; i < b; i++) { TPt v = sub(p[i], p[a]); if (fabsf(v.x * d.y - v.y * d.x) > tol) return false; }
	return true;
}

static void fit_curve(Fit *f, int a, int b, TPt ta, TPt tb) {
	const TPt *p = f->p;
	if (f->full) return;
	float len = 0.0f, chord = hypotf(p[b].x - p[a].x, p[b].y - p[a].y);
	bool loop = chord < 1.0f && b - a > 8;
	if (b - a < 3 || (chord < 1.0f && !loop)) { fit_put(f, (Piece){ .end = p[b], .straight = true }); return; }
	f->u[a] = 0.0f;
	for (int i = a + 1; i <= b; i++) f->u[i] = len += hypotf(p[i].x - p[i - 1].x, p[i].y - p[i - 1].y);
	for (int i = a + 1; i <= b; i++) f->u[i] /= len;
	TPt q[4];
	int at = a;
	float err = 0.0f;
	for (int k = 0; k < 5 && !loop; k++) {
		if (k) closer(f, a, b, q);
		curve_through(f, a, b, ta, tb, q);
		err = farthest(f, a, b, q, &at);
		if (err <= f->tol) { fit_put(f, (Piece){ q[1], q[2], p[b], false }); return; }
		if (err > f->tol * 6.0f) break;
	}
	at = iclamp(at, a + 2, b - 2);
	if (at <= a || at >= b) at = (a + b) / 2;
	TPt t = unit(sub(heading(p, at, b, 1), heading(p, at, a, -1)));
	if (t.x == 0.0f && t.y == 0.0f) t = unit(sub(p[b], p[a]));
	fit_curve(f, a, at, ta, (TPt){ -t.x, -t.y });
	fit_curve(f, at, b, t, tb);
}

/* The line that comes closest to the points of a straight part. Its ends are left out: at a corner the outline cuts the pixel. */
static void best_line(const TPt *p, int a, int b, Piece *out) {
	int n = b - a - 5;
	double mx = 0, my = 0, xx = 0, xy = 0, yy = 0;
	if (n < 4) return;
	for (int i = a + 3; i < b - 2; i++) { mx += p[i].x; my += p[i].y; }
	mx /= n; my /= n;
	for (int i = a + 3; i < b - 2; i++) { double x = p[i].x - mx, y = p[i].y - my; xx += x * x; xy += x * y; yy += y * y; }
	double ang = 0.5 * atan2(2.0 * xy, xx - yy);
	out->on = (TPt){ (float)mx, (float)my };
	out->dir = (TPt){ (float)cos(ang), (float)sin(ang) };
}

/* Two straight sides meet where their lines cross; a side and a curve meet on the side's line. */
static TPt meeting(const Piece *a, const Piece *b) {
	TPt p = a->end, q = p;
	bool la = a->straight && (a->dir.x || a->dir.y), lb = b->straight && (b->dir.x || b->dir.y);
	float cross = a->dir.x * b->dir.y - a->dir.y * b->dir.x;
	if (la && lb && fabsf(cross) > 0.2f) {
		float t = ((b->on.x - a->on.x) * b->dir.y - (b->on.y - a->on.y) * b->dir.x) / cross;
		q = (TPt){ a->on.x + a->dir.x * t, a->on.y + a->dir.y * t };
	} else if (la != lb) {
		const Piece *s = la ? a : b;
		float t = dot(sub(p, s->on), s->dir);
		q = (TPt){ s->on.x + s->dir.x * t, s->on.y + s->dir.y * t };
	}
	return hypotf(q.x - p.x, q.y - p.y) < 2.5f ? q : p;
}

/* The steps of the pixels, evened out; the corners stay. */
static void even_out(TPt *p, int n, const uint8_t *corner, int from) {
	if (n < 3) return;
	TPt *q = xmalloc((size_t)n * sizeof *q);
	for (int pass = 0; pass < 6; pass++) {
		for (int i = 0; i < n; i++) {
			TPt a = p[(i + n - 1) % n], b = p[(i + 1) % n];
			q[i] = corner[(from + i) % n] ? p[i] : (TPt){ p[i].x * 0.5f + (a.x + b.x) * 0.25f, p[i].y * 0.5f + (a.y + b.y) * 0.25f };
		}
		memcpy(p, q, (size_t)n * sizeof *p);
	}
	p[n] = p[0];
	xfree(q);
}

/* The corners of a closed loop: where it turns by more than about 50 degrees within a few pixels, once each. */
static int find_corners(const TPt *p, int n, uint8_t *corner) {
	const int reach = iclamp(n / 8, 2, 6);
	float *turn = xmalloc((size_t)n * sizeof *turn);
	int found = 0;
	for (int i = 0; i < n; i++) {
		TPt in = { 0, 0 }, out = { 0, 0 };
		for (int k = 2; k <= reach; k++) {
			TPt v = sub(p[i], p[(i - k + n) % n]), w = sub(p[(i + k) % n], p[i]);
			in.x += v.x; in.y += v.y; out.x += w.x; out.y += w.y;
		}
		turn[i] = dot(unit(in), unit(out));
	}
	memset(corner, 0, (size_t)n);
	for (int i = 0; i < n; i++) {
		bool sharpest = turn[i] < 0.64f;
		for (int k = 1; k <= reach && sharpest; k++) sharpest = turn[i] <= turn[(i + k) % n] && turn[i] < turn[(i - k + n) % n];
		if (sharpest) { corner[i] = 1; found++; }
	}
	xfree(turn);
	return found;
}

/* src: a loop, or a line from its first point to its last. False: more points than a subpath can hold at this tolerance. */
static bool fit_points(const TPt *src, int n, bool closed, float tol, PathSubpath *sp) {
	uint8_t *corner = xmalloc((size_t)n);
	int nc = find_corners(src, n, corner), from = 0, last = closed ? n : n - 1;
	if (!closed) { memset(corner, 0, (size_t)imin(4, n)); memset(corner + imax(n - 4, 0), 0, (size_t)imin(4, n)); corner[0] = corner[n - 1] = 1; nc = 2; }
	while (nc && !corner[from]) from++;
	TPt *p = xmalloc((size_t)(n + 1) * sizeof *p);
	for (int i = 0; i <= n; i++) p[i] = src[(from + i) % n];
	even_out(p, n, corner, from);
	Piece out[PATH_MAX_ANCHORS];
	Fit f = { .p = p, .u = xmalloc((size_t)(n + 1) * sizeof(float)), .tol = tol, .out = out, .cap = closed ? PATH_MAX_ANCHORS : PATH_MAX_ANCHORS - 1 };
	uint8_t sharp[PATH_MAX_ANCHORS + 1] = { nc > 0 };
	TPt around = unit(sub(heading(p, 0, n, 1), heading(p, n, 0, -1)));
	for (int a = 0, b; a < last; a = b) {
		for (b = a + 1; b < last && !corner[(from + b) % n]; b++) { }
		if (is_straight(p, a, b, tol * 0.6f)) {
			Piece line = { .end = p[b], .straight = true };
			if (closed) best_line(p, a, b, &line);
			fit_put(&f, line);
		}
		else if (nc) fit_curve(&f, a, b, heading(p, a, b, 1), heading(p, b, a, -1));
		else { /* round all the way: quarters that go on into each other */
			TPt t = around;
			for (int k = 0; k < 4; k++) {
				int m0 = n * k / 4, m1 = n * (k + 1) / 4;
				TPt e = k == 3 ? around : unit(sub(heading(p, m1, n, 1), heading(p, m1, 0, -1)));
				fit_curve(&f, m0, m1, t, (TPt){ -e.x, -e.y });
				t = e;
			}
		}
		if (f.n <= PATH_MAX_ANCHORS) sharp[f.n] = 1;
	}
	bool ok = !f.full && f.n >= (closed ? 2 : 1);
	if (ok) {
		static const Piece none = { .straight = true };
		memset(sp, 0, sizeof *sp);
		sp->closed = closed;
		sp->n = closed ? f.n : f.n + 1;
		for (int i = 0; i < sp->n; i++) {
			Piece first = { .end = p[0], .straight = true };
			const Piece *before = i ? &out[i - 1] : closed ? &out[f.n - 1] : &first, *after = i < f.n ? &out[i] : &none;
			PathAnchor *a = &sp->pts[i];
			TPt at = meeting(before, after), by = sub(at, before->end);
			a->ax = a->ix = a->ox = at.x; a->ay = a->iy = a->oy = at.y;
			if (!before->straight) { a->has_in = true; a->ix = before->c2.x + by.x; a->iy = before->c2.y + by.y; }
			if (!after->straight) { a->has_out = true; a->ox = after->c1.x + by.x; a->oy = after->c1.y + by.y; }
			a->smooth = a->has_in && a->has_out && !(sharp[i] && nc);
		}
	}
	xfree(f.u); xfree(p); xfree(corner);
	return ok;
}

bool op_points_to_subpath(const float *xy, int n, bool closed, float tol, PathSubpath *sp) {
	if (n < 3) return false;
	TPt *p = xmalloc((size_t)n * sizeof *p);
	for (int i = 0; i < n; i++) p[i] = (TPt){ xy[i * 2], xy[i * 2 + 1] };
	bool ok = false;
	for (; !ok && tol < 1e4f; tol *= 1.5f) ok = fit_points(p, n, closed, tol, sp);
	xfree(p);
	return ok;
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

/* The selection as a grid with an empty border. A very large one is read in cells of several pixels: its outline does not
 * need every one of them. */
static float *selection_grid(const Document *d, Rect b, int *step, int *gw, int *gh) {
	int64_t area = (int64_t)rect_w(b) * rect_h(b);
	for (*step = 1; area / ((int64_t)*step * *step) > 36000000; ) ++*step;
	int st = *step, cw = (rect_w(b) + st - 1) / st, ch = (rect_h(b) + st - 1) / st, rw = rect_w(b);
	*gw = cw + 2; *gh = ch + 2;
	float *grid = xcalloc((size_t)*gw * *gh, sizeof *grid), *rows = xmalloc((size_t)rw * st * sizeof *rows);
	for (int cy = 0; cy < ch; cy++) {
		Rect r = rect_make(b.x0, b.y0 + cy * st, b.x1, imin(b.y0 + (cy + 1) * st, b.y1));
		float *to = grid + (size_t)(cy + 1) * *gw + 1;
		surface_read_mask_region(&d->selection, r, rows);
		for (int y = 0; y < rect_h(r); y++) for (int x = 0; x < rw; x++) to[x / st] += rows[(size_t)y * rw + x];
		if (st > 1) for (int x = 0; x < cw; x++) to[x] /= (float)(st * st);
	}
	xfree(rows);
	return grid;
}

bool op_selection_to_path(const Document *d, PathData *out, float tolerance) {
	if (!d || !out || !d->has_selection) return false;
	Rect b = rect_isect(sel_bounds(d), doc_bounds(d));
	if (rect_is_empty(b)) return false;
	int gw, gh, step;
	float *grid = selection_grid(d, b, &step, &gw, &gh);
	int total_e = gw * gh * 2;
	int32_t *next_e = xmalloc((size_t)total_e * sizeof(int32_t));
	for (int i = 0; i < total_e; i++) next_e[i] = -1;
	build_ms_graph(grid, gw, gh, next_e);
	Loop *loops = NULL;
	int nl = extract_loops(grid, gw, gh, 0, 0, next_e, &loops);
	xfree(next_e);
	xfree(grid);
	if (nl <= 0) { xfree(loops); return false; }
	qsort(loops, (size_t)nl, sizeof *loops, cmp_loop_area);
	memset(out, 0, sizeof *out);
	out->refs = 1;
	snprintf(out->name, sizeof out->name, "Work Path");
	for (int i = 0; i < imin(nl, PATH_MAX_SUBPATHS); i++) {
		PathSubpath *sp = &out->subs[out->nsub];
		float tol = fmaxf(0.4f, tolerance) / (step > 1 ? (float)fmin(step, tolerance) : 1.0f);
		bool ok = false;
		for (; !ok && tol < 256.0f; tol *= 1.5f) ok = fit_points(loops[i].pts, loops[i].n, true, tol, sp);
		if (!ok) continue;
		for (int k = 0; k < sp->n; k++) {
			PathAnchor *a = &sp->pts[k];
			float *v[6] = { &a->ax, &a->ay, &a->ix, &a->iy, &a->ox, &a->oy };
			for (int j = 0; j < 6; j++) *v[j] = *v[j] * (float)step + (float)(j & 1 ? b.y0 : b.x0);
		}
		out->nsub++;
	}
	for (int i = 0; i < nl; i++) xfree(loops[i].pts);
	xfree(loops);
	return out->nsub > 0;
}
