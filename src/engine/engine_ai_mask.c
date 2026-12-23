/* From a model's answer to a selection mask: choosing among SAM's answers, cleaning the chosen one
 * and refining its edge; and the colour-only answer used without the models. */
#define PC_MEM_TAG MEM_DOC
#include "engine_ai_mask.h"
#include "ops.h"
#include "trace/alloc.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

static void rgb_to_lab_px(float r, float g, float b, float *L, float *A, float *B) {
	float rl = r <= 0.04045f ? r / 12.92f : powf((r + 0.055f) / 1.055f, 2.4f);
	float gl = g <= 0.04045f ? g / 12.92f : powf((g + 0.055f) / 1.055f, 2.4f);
	float bl = b <= 0.04045f ? b / 12.92f : powf((b + 0.055f) / 1.055f, 2.4f);
	float x = (0.4124f * rl + 0.3576f * gl + 0.1805f * bl) / 0.95047f;
	float y = (0.2126f * rl + 0.7152f * gl + 0.0722f * bl);
	float z = (0.0193f * rl + 0.1192f * gl + 0.9505f * bl) / 1.08883f;
	float fx = x > 0.008856f ? cbrtf(x) : 7.787f * x + 16.0f / 116.0f;
	float fy = y > 0.008856f ? cbrtf(y) : 7.787f * y + 16.0f / 116.0f;
	float fz = z > 0.008856f ? cbrtf(z) : 7.787f * z + 16.0f / 116.0f;
	*L = 116.0f * fy - 16.0f;
	*A = 500.0f * (fx - fy);
	*B = 200.0f * (fy - fz);
}

/* Floods one 4-connected component of `bin` starting at `seed`, writing `cid` into `labels`. */
static int ai_bfs_comp(const uint8_t *bin, int32_t *labels, int *queue, int w, int h,
                       int seed, int32_t cid, int bx0, int by0, int bx1, int by1, int *out_inbox) {
	int head = 0, tail = 0, inbox = 0;
	labels[seed] = cid;
	queue[tail++] = seed;
	while (head < tail) {
		int cur = queue[head++], cx = cur % w, cy = cur / w;
		if (cx >= bx0 && cx < bx1 && cy >= by0 && cy < by1) inbox++;
		const int dx4[4] = { -1, 1, 0, 0 }, dy4[4] = { 0, 0, -1, 1 };
		for (int k = 0; k < 4; k++) {
			int nx = cx + dx4[k], ny = cy + dy4[k];
			if ((unsigned)nx >= (unsigned)w || (unsigned)ny >= (unsigned)h) continue;
			int nidx = ny * w + nx;
			if (bin[nidx] && labels[nidx] == 0) {
				labels[nidx] = cid;
				queue[tail++] = nidx;
			}
		}
	}
	if (out_inbox) *out_inbox = inbox;
	return tail;
}

/* Filters foreground components on `bin`: mode 0 drops tiny speckles; mode 1 keeps components
 * inside [bx0..bx1, by0..by1] that are >= 2% of the largest; mode 2 keeps only the click component. */
static void ai_filter_components(uint8_t *bin, int w, int h, int mode,
                                 int bx0, int by0, int bx1, int by1, int px, int py) {
	size_t n = (size_t)w * (size_t)h;
	int32_t *labels = (int32_t *)xcalloc(n, sizeof(int32_t));
	int *queue = (int *)xmalloc(n * sizeof(int));
	if (!labels || !queue) { xfree(labels); xfree(queue); return; }
	if (mode == 2) {
		int sx = iclamp(px, 0, w - 1), sy = iclamp(py, 0, h - 1), best = -1, best_d2 = 1 << 30;
		for (int dy = -6; dy <= 6; dy++) {
			for (int dx = -6; dx <= 6; dx++) {
				int nx = iclamp(sx + dx, 0, w - 1), ny = iclamp(sy + dy, 0, h - 1), idx = ny * w + nx;
				if (bin[idx] && dx * dx + dy * dy < best_d2) { best_d2 = dx * dx + dy * dy; best = idx; }
			}
		}
		if (best >= 0) ai_bfs_comp(bin, labels, queue, w, h, best, 1, 0, 0, w, h, NULL);
		for (size_t i = 0; i < n; i++) bin[i] = labels[i] == 1 ? 1 : 0;
		xfree(queue); xfree(labels);
		return;
	}
	int cap = 64, ncomp = 0, max_box = 0, total_fg = 0;
	int *area = (int *)xmalloc((size_t)cap * sizeof(int));
	int *inbox = (int *)xmalloc((size_t)cap * sizeof(int));
	for (size_t i = 0; i < n; i++) {
		if (!bin[i] || labels[i] != 0) continue;
		if (ncomp + 1 >= cap) {
			cap *= 2;
			area = (int *)xrealloc(area, (size_t)cap * sizeof(int));
			inbox = (int *)xrealloc(inbox, (size_t)cap * sizeof(int));
		}
		int cid = ++ncomp, ib = 0;
		int a = ai_bfs_comp(bin, labels, queue, w, h, (int)i, cid, bx0, by0, bx1, by1, &ib);
		area[cid] = a; inbox[cid] = ib;
		total_fg += a;
		if (ib > max_box) max_box = ib;
	}
	int min_keep = (mode == 1) ? imin(max_box, imax(16, max_box / 50)) : imin(total_fg, imax(16, total_fg / 1000));
	for (size_t i = 0; i < n; i++) {
		int cid = labels[i];
		if (cid <= 0) { bin[i] = 0; continue; }
		int val = (mode == 1) ? inbox[cid] : area[cid];
		bin[i] = (val > 0 && val >= min_keep) ? 1 : 0;
	}
	xfree(inbox); xfree(area); xfree(queue); xfree(labels);
}

/* Fills small enclosed interior holes in `bin` while preserving real background gaps. */
static void ai_fill_small_holes(uint8_t *bin, int w, int h) {
	if (w <= 2 || h <= 2) return;
	size_t n = (size_t)w * (size_t)h;
	uint8_t *vis = (uint8_t *)xcalloc(n, 1);
	int *queue = (int *)xmalloc(n * sizeof(int));
	if (!vis || !queue) { xfree(vis); xfree(queue); return; }
	int fg = 0, head = 0, tail = 0;
	for (size_t i = 0; i < n; i++) fg += bin[i];
	int max_hole = imin(128, imax(24, fg / 500));
	for (int x = 0; x < w; x++) {
		int t = x, b = (h - 1) * w + x;
		if (!bin[t] && !vis[t]) { vis[t] = 1; queue[tail++] = t; }
		if (!bin[b] && !vis[b]) { vis[b] = 1; queue[tail++] = b; }
	}
	for (int y = 1; y < h - 1; y++) {
		int l = y * w, r = y * w + w - 1;
		if (!bin[l] && !vis[l]) { vis[l] = 1; queue[tail++] = l; }
		if (!bin[r] && !vis[r]) { vis[r] = 1; queue[tail++] = r; }
	}
	const int dx4[4] = { -1, 1, 0, 0 }, dy4[4] = { 0, 0, -1, 1 };
	while (head < tail) {
		int cur = queue[head++], cx = cur % w, cy = cur / w;
		for (int k = 0; k < 4; k++) {
			int nx = cx + dx4[k], ny = cy + dy4[k];
			if ((unsigned)nx >= (unsigned)w || (unsigned)ny >= (unsigned)h) continue;
			int ni = ny * w + nx;
			if (!bin[ni] && !vis[ni]) { vis[ni] = 1; queue[tail++] = ni; }
		}
	}
	for (size_t i = 0; i < n; i++) {
		if (bin[i] || vis[i]) continue;
		head = 0; tail = 0;
		vis[i] = 1; queue[tail++] = (int)i;
		while (head < tail) {
			int cur = queue[head++], cx = cur % w, cy = cur / w;
			for (int k = 0; k < 4; k++) {
				int nx = cx + dx4[k], ny = cy + dy4[k];
				if ((unsigned)nx >= (unsigned)w || (unsigned)ny >= (unsigned)h) continue;
				int ni = ny * w + nx;
				if (!bin[ni] && !vis[ni]) { vis[ni] = 1; queue[tail++] = ni; }
			}
		}
		if (tail <= max_hole) for (int k = 0; k < tail; k++) bin[queue[k]] = 1;
	}
	xfree(queue); xfree(vis);
}

typedef struct { const float *rgb3; const uint8_t *bin; uint8_t *cand; int w, x0, x1; float l, a, b, thr2; } NearBg;

/* Marks a row's mask pixels that have the background's colour. */
static void near_bg_row(void *vctx, int y) {
	const NearBg *c = (const NearBg *)vctx;
	for (int x = c->x0; x < c->x1; x++) {
		size_t i = (size_t)y * c->w + x;
		if (!c->bin[i]) continue;
		const float *p = c->rgb3 + i * 3;
		float L, A, B; rgb_to_lab_px(p[0], p[1], p[2], &L, &A, &B);
		float dl = L - c->l, da = A - c->a, db = B - c->b;
		c->cand[i] = dl * dl + da * da + db * db <= c->thr2;
	}
}

/* Carves enclosed interior background pockets (key rings, handles, letters) on coherent backgrounds. */
static void ai_carve_bg_holes(const float *rgb3, uint8_t *bin, int w, int h, int rx0, int ry0, int rx1, int ry1) {
	if (!rgb3 || !bin || rx1 - rx0 < 8 || ry1 - ry0 < 8) return;
	double sl = 0, sa = 0, sb = 0, sl2 = 0, sa2 = 0, sb2 = 0; int bgn = 0;
	for (int y = ry0; y < ry1; y += 2) for (int x = rx0; x < rx1; x += 2) {
		if (bin[(size_t)y * w + x]) continue;
		if (!((x >= rx0 + 6 && bin[(size_t)y * w + x - 6]) || (x + 6 < rx1 && bin[(size_t)y * w + x + 6]) ||
		      (y >= ry0 + 6 && bin[(size_t)(y - 6) * w + x]) || (y + 6 < ry1 && bin[(size_t)(y + 6) * w + x]))) continue;
		const float *p = rgb3 + ((size_t)y * w + x) * 3;
		float L, A, B; rgb_to_lab_px(p[0], p[1], p[2], &L, &A, &B);
		sl += L; sa += A; sb += B; sl2 += L * L; sa2 += A * A; sb2 += B * B; bgn++;
	}
	if (bgn < 16) return;
	float ml = (float)(sl / bgn), ma = (float)(sa / bgn), mb = (float)(sb / bgn);
	float bstd = (float)sqrt(fmax(0.0, sl2 / bgn - ml * ml) + fmax(0.0, sa2 / bgn - ma * ma) + fmax(0.0, sb2 / bgn - mb * mb));
	if (bstd > 14.0f) return;
	float thr = fmaxf(11.0f, 2.5f * bstd), thr2 = thr * thr;
	size_t n = (size_t)w * h;
	uint8_t *cand = (uint8_t *)xcalloc(n, 1), *vis = (uint8_t *)xcalloc(n, 1);
	int *q = (int *)xmalloc(n * sizeof(int));
	if (!cand || !vis || !q) { xfree(cand); xfree(vis); xfree(q); return; }
	NearBg nb = { rgb3, bin, cand, w, rx0, rx1, ml, ma, mb, thr2 };
	par_for(ry1, near_bg_row, &nb); /* above ry0 the mask is empty */
	const int dx4[4] = { -1, 1, 0, 0 }, dy4[4] = { 0, 0, -1, 1 };
	for (int y = ry0 + 1; y < ry1 - 1; y++) for (int x = rx0 + 1; x < rx1 - 1; x++) {
		int seed = y * w + x;
		if (!cand[seed] || vis[seed]) continue;
		int hd = 0, tl = 0, rn = 0; bool outer = false; double rsum = 0;
		vis[seed] = 1; q[tl++] = seed;
		while (hd < tl) {
			int cur = q[hd++], cx = cur % w, cy = cur / w;
			for (int k = 0; k < 4; k++) {
				int nx = cx + dx4[k], ny = cy + dy4[k];
				if (nx < rx0 || nx >= rx1 || ny < ry0 || ny >= ry1 || !bin[ny * w + nx]) { outer = true; continue; }
				int ni = ny * w + nx;
				if (cand[ni]) { if (!vis[ni]) { vis[ni] = 1; q[tl++] = ni; } }
				else {
					const float *p = rgb3 + (size_t)ni * 3; float L, A, B; rgb_to_lab_px(p[0], p[1], p[2], &L, &A, &B);
					float dl = L - ml, da = A - ma, db = B - mb; rsum += sqrt((double)(dl * dl + da * da + db * db)); rn++;
				}
			}
		}
		if (!outer && tl >= 24 && rn > 0 && rsum / rn >= 14.0) for (int k = 0; k < tl; k++) bin[q[k]] = 0;
	}
	xfree(q); xfree(vis); xfree(cand);
}

/* `lo` (logits, lw x lh) enlarged to ew x eh, only the pixels of `r`. */
static void enlarge_logits(const float *lo, int lw, int lh, int ew, int eh, Rect r, float *out) {
	float sx = (float)lw / (float)ew, sy = (float)lh / (float)eh;
	int w = rect_w(r);
	for (int y = r.y0; y < r.y1; y++) {
		float fy = ((float)y + 0.5f) * sy - 0.5f;
		int y0 = iclamp((int)floorf(fy), 0, lh - 1), y1 = imin(y0 + 1, lh - 1);
		float wy = fclamp(fy - (float)y0, 0.0f, 1.0f);
		const float *r0 = lo + (size_t)y0 * lw, *r1 = lo + (size_t)y1 * lw;
		float *o = out + (size_t)(y - r.y0) * w;
		for (int x = r.x0; x < r.x1; x++) {
			float fx = ((float)x + 0.5f) * sx - 0.5f;
			int x0 = iclamp((int)floorf(fx), 0, lw - 1), x1 = imin(x0 + 1, lw - 1);
			float wx = fclamp(fx - (float)x0, 0.0f, 1.0f);
			float a = r0[x0] + (r0[x1] - r0[x0]) * wx, b = r1[x0] + (r1[x1] - r1[x0]) * wx;
			o[x - r.x0] = a + (b - a) * wy;
		}
	}
}

/* Where `lo` says "object", in the ew x eh picture. */
static Rect object_bounds(const float *lo, int lw, int lh, int ew, int eh) {
	int x0 = lw, y0 = lh, x1 = 0, y1 = 0;
	for (int y = 0; y < lh; y++) for (int x = 0; x < lw; x++) if (lo[(size_t)y * lw + x] >= 0.0f) {
		x0 = imin(x0, x); x1 = imax(x1, x + 1); y0 = imin(y0, y); y1 = imax(y1, y + 1);
	}
	if (x1 <= x0) return rect_make(0, 0, 0, 0);
	int kx = (ew + lw - 1) / lw, ky = (eh + lh - 1) / lh;
	return rect_isect(rect_make((x0 - 1) * kx, (y0 - 1) * ky, (x1 + 1) * kx, (y1 + 1) * ky), rect_make(0, 0, ew, eh));
}

void ai_mask_from_logits(const float *lo, int lw, int lh, const float *rgb3, int ew, int eh, Rect region,
                         AiKeep keep, Rect box, int px, int py, float *mask) {
	enum { RAD = 5, PAD = 2 * RAD + 4 }; /* the edge filter reads 2 radii around, the background test 6 pixels */
	region = rect_isect(region, object_bounds(lo, lw, lh, ew, eh));
	if (rect_is_empty(region)) return;
	Rect c = rect_isect(rect_make(region.x0 - PAD, region.y0 - PAD, region.x1 + PAD, region.y1 + PAD), rect_make(0, 0, ew, eh));
	int w = rect_w(c), h = rect_h(c);
	size_t n = (size_t)w * h;
	float *big = xmalloc(n * sizeof(float)), *rgb = xmalloc(n * 3 * sizeof(float)), *soft = xmalloc(n * sizeof(float));
	uint8_t *bin = xcalloc(n, 1), *was = xmalloc(n);
	if (big && rgb && soft && bin && was) {
		enlarge_logits(lo, lw, lh, ew, eh, c, big);
		for (int y = 0; y < h; y++) memcpy(rgb + (size_t)y * w * 3, rgb3 + ((size_t)(y + c.y0) * ew + c.x0) * 3, (size_t)w * 3 * sizeof(float));
		int rx0 = region.x0 - c.x0, ry0 = region.y0 - c.y0, rx1 = region.x1 - c.x0, ry1 = region.y1 - c.y0;
		for (int y = ry0; y < ry1; y++) for (int x = rx0; x < rx1; x++) bin[(size_t)y * w + x] = big[(size_t)y * w + x] >= 0.0f;
		ai_filter_components(bin, w, h, (int)keep, box.x0 - c.x0, box.y0 - c.y0, box.x1 - c.x0, box.y1 - c.y0, px - c.x0, py - c.y0);
		ai_fill_small_holes(bin, w, h);
		ai_carve_bg_holes(rgb, bin, w, h, imax(0, rx0 - 6), imax(0, ry0 - 6), imin(w, rx1 + 6), imin(h, ry1 + 6));
		memcpy(was, bin, n);
		for (int y = imax(1, ry0); y < imin(h - 1, ry1); y++) for (int x = imax(1, rx0); x < imin(w - 1, rx1); x++) {
			const uint8_t *p = was + (size_t)y * w + x;
			int cnt = p[-w - 1] + p[-w] + p[-w + 1] + p[-1] + p[1] + p[w - 1] + p[w] + p[w + 1];
			if (*p && cnt <= 2) bin[(size_t)y * w + x] = 0; else if (!*p && cnt >= 6) bin[(size_t)y * w + x] = 1;
		}
		ops_ai_refine_edge(rgb, big, bin, soft, w, h, rx0, ry0, rx1, ry1, RAD);
		for (int y = 0; y < h; y++) memcpy(mask + (size_t)(y + c.y0) * ew + c.x0, soft + (size_t)y * w, (size_t)w * sizeof(float));
	}
	xfree(big); xfree(rgb); xfree(soft); xfree(bin); xfree(was);
}

/* How well one answer suits the box the user drew: its outline meets the box, and it hardly changes
 * when the model's threshold moves. An answer running along the box's sides is background (it also
 * meets the box perfectly), so it only wins when every answer does. SAM's own score prefers parts:
 * on the 16 boxes Photoshop was asked too, overlap with its answer was 0.72 with the score and
 * 0.76 with this. */
static double box_fit(const float *m, int w, int h, const float b[4]) {
	int few = imax(1, w / 256), x0 = w, x1 = 0, y0 = h, y1 = 0;
	double sure = 0, maybe = 0, rim = 0, rim_on = 0;
	int *col = xcalloc((size_t)w, sizeof(int));
	for (int y = 0; y < h; y++) {
		int row = 0;
		bool in_y = y + 0.5f >= b[1] && y + 0.5f < b[3], edge_y = y + 0.5f < b[1] + few || y + 0.5f >= b[3] - few;
		for (int x = 0; x < w; x++) {
			float v = m[(size_t)y * w + x];
			bool on = v > 0.0f;
			sure += v > 1.0f; maybe += v > -1.0f; row += on; col[x] += on;
			if (in_y && x + 0.5f >= b[0] && x + 0.5f < b[2] && (edge_y || x + 0.5f < b[0] + few || x + 0.5f >= b[2] - few)) { rim++; rim_on += on; }
		}
		if (row > few) { y0 = imin(y0, y); y1 = y + 1; }
	}
	for (int x = 0; x < w; x++) if (col[x] > few) { x0 = imin(x0, x); x1 = x + 1; }
	xfree(col);
	if (x1 <= x0 || y1 <= y0) return -10.0;
	double iw = fmax(0.0, fmin(x1, b[2]) - fmax(x0, b[0])), ih = fmax(0.0, fmin(y1, b[3]) - fmax(y0, b[1])), both = iw * ih;
	double meets = both / ((double)(x1 - x0) * (y1 - y0) + (double)(b[2] - b[0]) * (b[3] - b[1]) - both);
	return meets * sure / fmax(1.0, maybe) - (rim_on > 0.6 * rim ? 5.0 : 0.0);
}

void ai_pick_box(const PlatSamMasks *s, const float box[4], float *out) {
	size_t n = (size_t)s->w * s->h;
	memset(out, 0, n * sizeof(float));
	for (int g = 0; g + 3 <= s->n; g += 3) {
		int best = g;
		double fit = -100.0;
		for (int k = g; k < g + 3; k++) {
			double f = box_fit(s->m + (size_t)k * n, s->w, s->h, box);
			if (f > fit) { fit = f; best = k; }
		}
		const float *m = s->m + (size_t)best * n;
		for (size_t i = 0; i < n; i++) out[i] += m[i];
	}
}

/* Of SAM's three click masks, the highest-scored one that contains the click and is not background. */
int ai_pick_point(const PlatSamMasks *s, int px, int py) {
	int w = s->w, h = s->h, best = -1, best_iou = 0;
	double best_score = -1.0;
	for (int k = 0; k < 3; k++) {
		const float *m = s->m + (size_t)k * w * h;
		double on = 0, side = 0, nside = 0;
		for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
			bool v = m[(size_t)y * w + x] > 0.0f, rim = x < 1 || y < 1 || x >= w - 1 || y >= h - 1;
			on += v; nside += rim; side += rim && v;
		}
		if (s->iou[k] > s->iou[best_iou]) best_iou = k;
		int corners = (m[0] > 0.0f) + (m[w - 1] > 0.0f) + (m[(size_t)(h - 1) * w] > 0.0f) + (m[(size_t)h * w - 1] > 0.0f);
		double cover = on / ((double)w * h), rim_frac = side / fmax(1.0, nside);
		bool is_bg = cover > 0.80 || (rim_frac > 0.55 && cover > 0.55) || (corners >= 3 && cover > 0.50);
		if (m[(size_t)py * w + px] > 0.0f && !is_bg && s->iou[k] > best_score) { best_score = s->iou[k]; best = k; }
	}
	return best >= 0 ? best : best_iou;
}

/* CPU Lab colour-object fallback when ONNX Runtime or models are unavailable. */
void ai_colour_object(const float *rgb3, int w, int h, int bx0, int by0, int bx1, int by1, float *out_mask) {
	memset(out_mask, 0, (size_t)w * (size_t)h * sizeof(float));
	bx0 = iclamp(bx0, 0, w - 1); by0 = iclamp(by0, 0, h - 1);
	bx1 = iclamp(bx1, bx0 + 1, w); by1 = iclamp(by1, by0 + 1, h);
	float bg_l = 0, bg_a = 0, bg_b = 0, fg_l = 0, fg_a = 0, fg_b = 0;
	int bg_n = 0, fg_n = 0;
	int ytop = imax(0, by0 - 2), ybot = imin(h - 1, by1 + 1), xleft = imax(0, bx0 - 2), xright = imin(w - 1, bx1 + 1);
	for (int x = bx0; x < bx1; x++) {
		const int ys[2] = { ytop, ybot };
		for (int k = 0; k < 2; k++) {
			size_t idx = ((size_t)ys[k] * w + x) * 3; float L, A, B;
			rgb_to_lab_px(rgb3[idx], rgb3[idx + 1], rgb3[idx + 2], &L, &A, &B);
			bg_l += L; bg_a += A; bg_b += B; bg_n++;
		}
	}
	for (int y = by0; y < by1; y++) {
		const int xs[2] = { xleft, xright };
		for (int k = 0; k < 2; k++) {
			size_t idx = ((size_t)y * w + xs[k]) * 3; float L, A, B;
			rgb_to_lab_px(rgb3[idx], rgb3[idx + 1], rgb3[idx + 2], &L, &A, &B);
			bg_l += L; bg_a += A; bg_b += B; bg_n++;
		}
	}
	if (bg_n > 0) { bg_l /= bg_n; bg_a /= bg_n; bg_b /= bg_n; }
	int fx0 = bx0 + (bx1 - bx0) * 3 / 10, fx1 = bx0 + (bx1 - bx0) * 7 / 10;
	int fy0 = by0 + (by1 - by0) * 3 / 10, fy1 = by0 + (by1 - by0) * 7 / 10;
	if (fx1 <= fx0) { fx0 = bx0; fx1 = bx1; }
	if (fy1 <= fy0) { fy0 = by0; fy1 = by1; }
	for (int y = fy0; y < fy1; y++) for (int x = fx0; x < fx1; x++) {
		size_t idx = ((size_t)y * w + x) * 3; float L, A, B;
		rgb_to_lab_px(rgb3[idx], rgb3[idx + 1], rgb3[idx + 2], &L, &A, &B);
		fg_l += L; fg_a += A; fg_b += B; fg_n++;
	}
	if (fg_n > 0) { fg_l /= fg_n; fg_a /= fg_n; fg_b /= fg_n; }
	for (int y = by0; y < by1; y++) for (int x = bx0; x < bx1; x++) {
		size_t idx = ((size_t)y * w + x) * 3; float L, A, B;
		rgb_to_lab_px(rgb3[idx], rgb3[idx + 1], rgb3[idx + 2], &L, &A, &B);
		float d_bg = (L - bg_l) * (L - bg_l) + (A - bg_a) * (A - bg_a) + (B - bg_b) * (B - bg_b);
		float d_fg = (L - fg_l) * (L - fg_l) + (A - fg_a) * (A - fg_a) + (B - fg_b) * (B - fg_b);
		if (d_bg > 18.0f * 18.0f && d_fg < d_bg * 1.35f) out_mask[(size_t)y * w + x] = 1.0f;
	}
	size_t n = (size_t)w * h;
	uint8_t *bin = (uint8_t *)xcalloc(n, 1);
	if (bin) {
		for (size_t i = 0; i < n; i++) bin[i] = out_mask[i] > 0.5f ? 1 : 0;
		ai_filter_components(bin, w, h, 1, bx0, by0, bx1, by1, (bx0 + bx1) / 2, (by0 + by1) / 2);
		ai_fill_small_holes(bin, w, h);
		ai_carve_bg_holes(rgb3, bin, w, h, bx0, by0, bx1, by1);
		for (size_t i = 0; i < n; i++) out_mask[i] = bin[i] ? 1.0f : 0.0f;
		xfree(bin);
	}
}
