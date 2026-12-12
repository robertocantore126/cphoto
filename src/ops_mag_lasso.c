/* Magnetic Lasso: multi-channel RGB+Alpha Sobel edge snapping and Livewire (Dijkstra) contour tracing. */
#define PC_MEM_TAG MEM_SCRATCH
#include "ops.h"
#include "trace/trace.h"
#include <math.h>
#include <string.h>

#define ML_MAX_GRID 72

static float sobel_mag_rgba8(const uint8_t *px, int w, int x, int y) {
	float mag = 0.0f;
	for (int c = 0; c < 4; c++) {
		float p00 = px[((size_t)(y - 1) * w + (x - 1)) * 4 + c];
		float p10 = px[((size_t)(y - 1) * w + x) * 4 + c];
		float p20 = px[((size_t)(y - 1) * w + (x + 1)) * 4 + c];
		float p01 = px[((size_t)y * w + (x - 1)) * 4 + c];
		float p21 = px[((size_t)y * w + (x + 1)) * 4 + c];
		float p02 = px[((size_t)(y + 1) * w + (x - 1)) * 4 + c];
		float p12 = px[((size_t)(y + 1) * w + x) * 4 + c];
		float p22 = px[((size_t)(y + 1) * w + (x + 1)) * 4 + c];
		float gx = -p00 + p20 - 2.0f * p01 + 2.0f * p21 - p02 + p22;
		float gy = -p00 - 2.0f * p10 - p20 + p02 + 2.0f * p12 + p22;
		float g = sqrtf(gx * gx + gy * gy) * (1.0f / (4.0f * 255.0f));
		if (c == 3) g *= 1.35f; /* alpha boundary is a strong natural edge */
		if (g > mag) mag = g;
	}
	return mag;
}

void op_mag_lasso_snap(const Document *d, const Layer *l, double x, double y,
	float width, float contrast, double *ox, double *oy) {
	*ox = x; *oy = y;
	if (!d) return;
	int rad = iclamp((int)roundf(width), 2, 48);
	int cx = (int)floor(x), cy = (int)floor(y);
	Rect r = rect_isect(rect_make(cx - rad - 1, cy - rad - 1, cx + rad + 2, cy + rad + 2), doc_bounds(d));
	int w = rect_w(r), h = rect_h(r);
	if (w < 3 || h < 3) return;
	uint8_t *px = xmalloc((size_t)w * h * 4);
	op_read_source_region_u8(d, l, r, !l, px);
	float thresh = fclamp(contrast, 1.0f, 100.0f) * 0.0025f;
	float inv_2s2 = 1.0f / (2.0f * (float)rad * (float)rad * 0.55f);
	float best = thresh;
	for (int py = 1; py < h - 1; py++) {
		for (int px_i = 1; px_i < w - 1; px_i++) {
			float dx = (float)(r.x0 + px_i) + 0.5f - (float)x;
			float dy = (float)(r.y0 + py) + 0.5f - (float)y;
			float d2 = dx * dx + dy * dy;
			if (d2 > (float)(rad * rad)) continue;
			float g = sobel_mag_rgba8(px, w, px_i, py);
			float score = g * expf(-d2 * inv_2s2);
			if (score > best) {
				best = score;
				*ox = (double)(r.x0 + px_i) + 0.5;
				*oy = (double)(r.y0 + py) + 0.5;
			}
		}
	}
	xfree(px);
}

/* The source at the grid's own points (one pixel in step), as 8 bit RGBA: 72 x 72 samples however
 * long the segment is. The whole bounding box was read before, 192 MB across a 8000 x 6000 canvas. */
static void read_grid(const Document *d, const Layer *l, Rect r, int step, int gw, int gh, uint8_t *out) {
	if (step == 1 && gw == rect_w(r) && gh == rect_h(r)) { op_read_source_region_u8(d, l, r, !l, out); return; }
	if (!l) { /* no layer: the composite, point by point */
		for (int k = 0; k < gw * gh; k++) {
			Rect p = rect_xywh(r.x0 + k % gw * step, r.y0 + k / gw * step, 1, 1);
			op_read_source_region_u8(d, l, p, true, out + (size_t)k * 4);
		}
		return;
	}
	float *buf = xmalloc((size_t)gw * gh * 4 * sizeof(float));
	surface_read_rgba_step(&l->pixels, r.x0 - l->ox, r.y0 - l->oy, gw, gh, step, buf);
	for (size_t i = 0; i < (size_t)gw * gh * 4; i++) out[i] = (uint8_t)(fclamp(buf[i], 0.0f, 1.0f) * 255.0f + 0.5f);
	xfree(buf);
}

typedef struct { float d; int idx; } HeapNode;

static void heap_push(HeapNode *h, int *n, float d, int idx) {
	int i = (*n)++;
	h[i].d = d; h[i].idx = idx;
	while (i > 0) {
		int p = (i - 1) >> 1;
		if (h[p].d <= h[i].d) break;
		HeapNode t = h[p]; h[p] = h[i]; h[i] = t;
		i = p;
	}
}

static HeapNode heap_pop(HeapNode *h, int *n) {
	HeapNode top = h[0];
	h[0] = h[--(*n)];
	int i = 0;
	for (;;) {
		int l = i * 2 + 1, r = l + 1, s = i;
		if (l < *n && h[l].d < h[s].d) s = l;
		if (r < *n && h[r].d < h[s].d) s = r;
		if (s == i) break;
		HeapNode t = h[s]; h[s] = h[i]; h[i] = t;
		i = s;
	}
	return top;
}

int op_mag_lasso_trace(const Document *d, const Layer *l, double x0, double y0, double x1, double y1,
	float width, float contrast, float *out_xy, int max_pts) {
	if (!d || !out_xy || max_pts < 2) return 0;
	PC_ZONE_BEGIN("op.mag_lasso_trace", CAT_CPU);
	int pad = iclamp((int)roundf(width * 0.75f), 4, 24);
	int rx0 = (int)floor(fmin(x0, x1)) - pad, ry0 = (int)floor(fmin(y0, y1)) - pad;
	int rx1 = (int)ceil(fmax(x0, x1)) + pad + 1, ry1 = (int)ceil(fmax(y0, y1)) + pad + 1;
	Rect r = rect_isect(rect_make(rx0, ry0, rx1, ry1), doc_bounds(d));
	int rw = rect_w(r), rh = rect_h(r);
	if (rw < 3 || rh < 3) {
		out_xy[0] = (float)x1; out_xy[1] = (float)y1;
		PC_ZONE_END();
		return 1;
	}
	int step = imax(1, (imax(rw, rh) + ML_MAX_GRID - 1) / ML_MAX_GRID);
	int gw = imax(2, (rw + step - 1) / step), gh = imax(2, (rh + step - 1) / step);
	uint8_t *px = xmalloc((size_t)gw * gh * 4);
	read_grid(d, l, r, step, gw, gh, px);
	int n = gw * gh;
	float *cost = xmalloc((size_t)n * sizeof(float));
	float *dist = xmalloc((size_t)n * sizeof(float));
	int *prev = xmalloc((size_t)n * sizeof(int));
	HeapNode *heap = xmalloc((size_t)(n * 4 + 16) * sizeof(HeapNode));
	float cscale = 0.6f + fclamp(contrast, 1.0f, 100.0f) * 0.08f;
	for (int gy = 0; gy < gh; gy++) {
		for (int gx = 0; gx < gw; gx++) {
			float g = gw >= 3 && gh >= 3 ? sobel_mag_rgba8(px, gw, iclamp(gx, 1, gw - 2), iclamp(gy, 1, gh - 2)) : 0.0f;
			cost[gy * gw + gx] = 1.0f / (0.04f + g * cscale);
			dist[gy * gw + gx] = 1e30f;
			prev[gy * gw + gx] = -1;
		}
	}
	xfree(px);
	int sx = iclamp((int)floor((x0 - r.x0) / step), 0, gw - 1);
	int sy = iclamp((int)floor((y0 - r.y0) / step), 0, gh - 1);
	int tx = iclamp((int)floor((x1 - r.x0) / step), 0, gw - 1);
	int ty = iclamp((int)floor((y1 - r.y0) / step), 0, gh - 1);
	int start = sy * gw + sx, goal = ty * gw + tx, hn = 0;
	dist[start] = 0.0f;
	heap_push(heap, &hn, 0.0f, start);
	static const int dx8[8] = { -1, 1, 0, 0, -1, 1, -1, 1 };
	static const int dy8[8] = { 0, 0, -1, 1, -1, -1, 1, 1 };
	static const float len8[8] = { 1, 1, 1, 1, 1.41421f, 1.41421f, 1.41421f, 1.41421f };
	while (hn > 0) {
		HeapNode cur = heap_pop(heap, &hn);
		if (cur.idx == goal) break;
		if (cur.d > dist[cur.idx]) continue;
		int cx = cur.idx % gw, cy = cur.idx / gw;
		for (int k = 0; k < 8; k++) {
			int nx = cx + dx8[k], ny = cy + dy8[k];
			if (nx < 0 || ny < 0 || nx >= gw || ny >= gh) continue;
			int ni = ny * gw + nx;
			float nd = cur.d + cost[ni] * len8[k];
			if (nd < dist[ni]) {
				dist[ni] = nd;
				prev[ni] = cur.idx;
				if (hn < n * 4 + 12) heap_push(heap, &hn, nd, ni);
			}
		}
	}
	/* Reconstruct path from goal back to start, then subsample into out_xy */
	int *path = xmalloc((size_t)(n + 1) * sizeof(int));
	int plen = 0;
	for (int cur = goal; cur >= 0 && cur != start && plen < n; cur = prev[cur]) path[plen++] = cur;
	int out_n = 0;
	int stride = imax(1, (plen + max_pts - 2) / imax(1, max_pts - 1));
	for (int i = plen - 1; i >= 0 && out_n < max_pts - 1; i -= stride) {
		int idx = path[i];
		out_xy[out_n * 2] = (float)(r.x0 + (idx % gw) * step) + 0.5f;
		out_xy[out_n * 2 + 1] = (float)(r.y0 + (idx / gw) * step) + 0.5f;
		out_n++;
	}
	out_xy[out_n * 2] = (float)x1;
	out_xy[out_n * 2 + 1] = (float)y1;
	out_n++;
	xfree(path); xfree(cost); xfree(dist); xfree(prev); xfree(heap);
	PC_ZONE_END();
	return out_n;
}
