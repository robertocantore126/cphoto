/* AI Object Selection (EfficientSAM ViT-T) and Select Subject (BiRefNet-Lite) with CPU Lab
 * colour-object segmentation fallback when ONNX Runtime or models are unavailable. */
#define PC_MEM_TAG MEM_DOC
#include "engine.h"
#include "job.h"
#include "trace/alloc.h"
#include "compose.h"
#include "plat.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

static volatile long g_ai_prewarm_started = 0;

static void ai_warmup_job(void *ctx, int i) { (void)ctx; (void)i; plat_ai_warmup(); }

void engine_ai_prewarm(void) {
	if (plat_cas(&g_ai_prewarm_started, 1, 0) == 0) {
		JobDesc desc = { JOB_PRIO_PREFETCH, 1, ai_warmup_job, NULL, NULL, 0, NULL };
		job_submit(&desc);
	}
}

static uint64_t hash_bytes(const void *data, size_t n, uint64_t seed) {
	const uint8_t *p = (const uint8_t *)data;
	uint64_t h = 14695981039346656037ULL ^ seed;
	for (size_t i = 0; i < n; i++) {
		h ^= p[i];
		h *= 1099511628211ULL;
	}
	return h;
}

/* The models see `roi` (document pixels) stretched to their square input, the way EfficientSAM
 * and BiRefNet preprocess. A 1920x1080 canvas holding a 600-px picture used to reach the model
 * whole, so the subject was ~200 px wide and squashed: outlines missed thin parts and left holes. */
static inline int roi_src(int i, int n, int r0, int rn) {
	return r0 + iclamp((int)floorf(((float)i + 0.5f) * (float)rn / (float)n), 0, rn - 1);
}

/* Composites `roi` of `d` over white into `dw x dh` RGB floats (0..1, HWC*3) in bounded strips. */
static bool render_composite_rgb(const Document *d, Rect roi, int dw, int dh, float *out_rgb3) {
	int rw = rect_w(roi), rh = rect_h(roi);
	if (rw <= 0 || rh <= 0 || dw <= 0 || dh <= 0 || !out_rgb3) return false;
	const int strip_h = 64;
	float *strip = (float *)xmalloc((size_t)rw * (size_t)strip_h * 4 * sizeof(float));
	if (!strip) return false;
	for (int sy0 = roi.y0; sy0 < roi.y1; sy0 += strip_h) {
		int sy1 = imin(roi.y1, sy0 + strip_h);
		bool composed = false;
		for (int dy = 0; dy < dh; dy++) {
			int iy = roi_src(dy, dh, roi.y0, rh);
			if (iy < sy0 || iy >= sy1) continue;
			if (!composed) { compose_region(d, rect_make(roi.x0, sy0, roi.x1, sy1), strip); composed = true; }
			const float *row = strip + (size_t)(iy - sy0) * (size_t)rw * 4;
			for (int dx = 0; dx < dw; dx++) {
				const float *px = row + (size_t)(roi_src(dx, dw, roi.x0, rw) - roi.x0) * 4;
				float a = fclamp(px[3], 0.0f, 1.0f);
				float *o = out_rgb3 + ((size_t)dy * (size_t)dw + (size_t)dx) * 3;
				for (int k = 0; k < 3; k++) o[k] = fclamp(px[k] * a + (1.0f - a), 0.0f, 1.0f); /* straight RGBA over white */
			}
		}
	}
	xfree(strip);
	return true;
}

static bool cache_is_clean(const CompCache *c) {
	if (!c || c->levels <= 0 || !c->lvl[c->dense_from] || c->edit_active) return false;
	if (cache_refine_pending(c)) return false; /* levels under a zoomed-out preview are not exact yet */
	if (c->dirty) {
		int ntiles = c->tw * c->th;
		for (int i = 0; i < ntiles; i++) {
			if (c->dirty[i]) return false;
		}
	}
	return true;
}

/* Only the active layer over white, `roi` into `dw x dh` RGB floats (bilinear sampled). */
static bool render_active_layer_rgb(const Document *d, const Layer *l, Rect roi, int dw, int dh, float *out_rgb3) {
	int rw = rect_w(roi), rh = rect_h(roi);
	if (!l || rw <= 0 || rh <= 0 || dw <= 0 || dh <= 0 || !out_rgb3) return false;
	size_t nout = (size_t)dw * (size_t)dh * 3;
	for (size_t i = 0; i < nout; i++) out_rgb3[i] = 1.0f;
	Rect tb = surface_tile_bounds(&l->pixels);
	Rect lb = rect_isect(roi, rect_make(tb.x0 + l->ox, tb.y0 + l->oy, tb.x1 + l->ox, tb.y1 + l->oy));
	int lw = rect_w(lb);
	if (lw <= 0 || rect_h(lb) <= 0) return true;
	const int strip_h = 64;
	float *strip = (float *)xmalloc((size_t)lw * (size_t)(strip_h + 1) * 4 * sizeof(float));
	if (!strip) return false;
	for (int sy0 = lb.y0; sy0 < lb.y1; sy0 += strip_h) {
		int sy1 = imin(lb.y1, sy0 + strip_h), read_y1 = imin(lb.y1, sy1 + 1);
		bool read = false;
		for (int dy = 0; dy < dh; dy++) {
			float fy = (float)roi.y0 + ((float)dy + 0.5f) * (float)rh / (float)dh - 0.5f;
			int iy0 = iclamp((int)floorf(fy), roi.y0, roi.y1 - 1);
			if (iy0 < sy0 || iy0 >= sy1) continue;
			if (!read) {
				surface_read_rgba_region(&l->pixels, rect_make(lb.x0 - l->ox, sy0 - l->oy, lb.x1 - l->ox, read_y1 - l->oy), strip);
				read = true;
			}
			int iy1 = imin(iy0 + 1, read_y1 - 1);
			float wy = fclamp(fy - (float)iy0, 0.0f, 1.0f);
			const float *r0 = strip + (size_t)(iy0 - sy0) * (size_t)lw * 4;
			const float *r1 = strip + (size_t)(iy1 - sy0) * (size_t)lw * 4;
			for (int dx = 0; dx < dw; dx++) {
				float fx = (float)roi.x0 + ((float)dx + 0.5f) * (float)rw / (float)dw - 0.5f;
				int ix0 = iclamp((int)floorf(fx), roi.x0, roi.x1 - 1);
				if (ix0 < lb.x0 || ix0 >= lb.x1) continue;
				int ix1 = imin(ix0 + 1, lb.x1 - 1);
				float wx = fclamp(fx - (float)ix0, 0.0f, 1.0f);
				const float *p00 = r0 + (size_t)(ix0 - lb.x0) * 4, *p10 = r0 + (size_t)(ix1 - lb.x0) * 4;
				const float *p01 = r1 + (size_t)(ix0 - lb.x0) * 4, *p11 = r1 + (size_t)(ix1 - lb.x0) * 4;
				float *o = out_rgb3 + ((size_t)dy * (size_t)dw + (size_t)dx) * 3;
				for (int k = 0; k < 3; k++) {
					float c00 = p00[k] * fclamp(p00[3], 0.0f, 1.0f) + (1.0f - fclamp(p00[3], 0.0f, 1.0f));
					float c10 = p10[k] * fclamp(p10[3], 0.0f, 1.0f) + (1.0f - fclamp(p10[3], 0.0f, 1.0f));
					float c01 = p01[k] * fclamp(p01[3], 0.0f, 1.0f) + (1.0f - fclamp(p01[3], 0.0f, 1.0f));
					float c11 = p11[k] * fclamp(p11[3], 0.0f, 1.0f) + (1.0f - fclamp(p11[3], 0.0f, 1.0f));
					o[k] = fclamp((c00 + (c10 - c00) * wx) * (1.0f - wy) + (c01 + (c11 - c01) * wx) * wy, 0.0f, 1.0f);
				}
			}
		}
	}
	xfree(strip);
	return true;
}

/* Active layer when !all_layers, else the clean CompCache pyramid level that still has >= the
 * model's resolution over `roi`, else a fresh composite. */
static bool render_composite_rgb_cached(const Document *d, const CompCache *c, bool all_layers, Rect roi,
                                        int dw, int dh, float *out_rgb3) {
	if (!d || dw <= 0 || dh <= 0 || !out_rgb3 || rect_is_empty(roi)) return false;
	if (!all_layers) {
		const Layer *al = (d->active >= 0 && d->active < d->nlayers) ? d->layers[d->active] : NULL;
		if (al && al->kind != LAYER_GROUP && al->kind != LAYER_ADJUSTMENT && al->kind != LAYER_FILL)
			return render_active_layer_rgb(d, al, roi, dw, dh, out_rgb3);
	}
	if (!cache_is_clean(c) || c->w != d->w || c->h != d->h)
		return render_composite_rgb(d, roi, dw, dh, out_rgb3);
	int rw = rect_w(roi), rh = rect_h(roi);
	int k = c->dense_from;
	if (rect_is_empty(c->mip_dirty)) {
		for (int i = c->dense_from + 1; i < c->levels; i++) {
			if (!c->lvl[i]) break;
			if ((double)c->lw[i] * rw / d->w >= dw && (double)c->lh[i] * rh / d->h >= dh) k = i;
			else break;
		}
	}
	const uint8_t *src = c->lvl[k];
	int sw = c->lw[k], sh = c->lh[k];
	if (!src || sw <= 0 || sh <= 0) return render_composite_rgb(d, roi, dw, dh, out_rgb3);
	double kx = (double)sw / d->w, ky = (double)sh / d->h;
	for (int dy = 0; dy < dh; dy++) {
		double fy = (roi.y0 + ((double)dy + 0.5) * rh / dh) * ky - 0.5;
		int y0 = iclamp((int)floor(fy), 0, sh - 1), y1 = imin(y0 + 1, sh - 1);
		float wy = fclamp((float)(fy - y0), 0.0f, 1.0f);
		const uint8_t *r0 = src + (size_t)y0 * sw * 4, *r1 = src + (size_t)y1 * sw * 4;
		for (int dx = 0; dx < dw; dx++) {
			double fx = (roi.x0 + ((double)dx + 0.5) * rw / dw) * kx - 0.5;
			int x0 = iclamp((int)floor(fx), 0, sw - 1), x1 = imin(x0 + 1, sw - 1);
			float wx = fclamp((float)(fx - x0), 0.0f, 1.0f);
			const uint8_t *p00 = r0 + (size_t)x0 * 4, *p10 = r0 + (size_t)x1 * 4;
			const uint8_t *p01 = r1 + (size_t)x0 * 4, *p11 = r1 + (size_t)x1 * 4;
			float *o = out_rgb3 + ((size_t)dy * dw + dx) * 3;
			for (int q = 0; q < 3; q++) {
				float c00 = (float)(p00[q] + 255 - p00[3]), c10 = (float)(p10[q] + 255 - p10[3]);
				float c01 = (float)(p01[q] + 255 - p01[3]), c11 = (float)(p11[q] + 255 - p11[3]);
				float v = (c00 + (c10 - c00) * wx) * (1.0f - wy) + (c01 + (c11 - c01) * wx) * wy;
				o[q] = fclamp(v / 255.0f, 0.0f, 1.0f);
			}
		}
	}
	return true;
}

typedef struct {
	const float *mask; /* coverage 0..1: the roi is its top-left mw x mh, rows `stride` apart */
	int mw, mh, stride;
	Rect roi;
	bool aa;
} AiMaskCtx;

static void ai_mask_fn(void *vctx, Rect r, float *out) {
	const AiMaskCtx *c = (const AiMaskCtx *)vctx;
	int rw = rect_w(r);
	float ksx = (float)c->mw / (float)rect_w(c->roi), ksy = (float)c->mh / (float)rect_h(c->roi);
	for (int y = r.y0; y < r.y1; y++) {
		float v = ((float)(y - c->roi.y0) + 0.5f) * ksy - 0.5f;
		int y0 = iclamp((int)floorf(v), 0, c->mh - 1);
		int y1 = iclamp(y0 + 1, 0, c->mh - 1);
		float fy = fclamp(v - (float)y0, 0.0f, 1.0f);
		float *dst = out + (size_t)(y - r.y0) * (size_t)rw;
		for (int x = r.x0; x < r.x1; x++) {
			float u = ((float)(x - c->roi.x0) + 0.5f) * ksx - 0.5f;
			int x0 = iclamp((int)floorf(u), 0, c->mw - 1);
			int x1 = iclamp(x0 + 1, 0, c->mw - 1);
			float fx = fclamp(u - (float)x0, 0.0f, 1.0f);
			float m00 = c->mask[(size_t)y0 * (size_t)c->stride + (size_t)x0];
			float m10 = c->mask[(size_t)y0 * (size_t)c->stride + (size_t)x1];
			float m01 = c->mask[(size_t)y1 * (size_t)c->stride + (size_t)x0];
			float m11 = c->mask[(size_t)y1 * (size_t)c->stride + (size_t)x1];
			float val = (m00 * (1.0f - fx) + m10 * fx) * (1.0f - fy) +
			            (m01 * (1.0f - fx) + m11 * fx) * fy;
			bool in = x >= c->roi.x0 && x < c->roi.x1 && y >= c->roi.y0 && y < c->roi.y1;
			dst[x - r.x0] = !in ? 0.0f : c->aa ? fclamp(val, 0.0f, 1.0f) : (val >= 0.5f ? 1.0f : 0.0f);
		}
	}
}

/* Document bounds (within roi) of the nonzero pixels of the mask's top-left mw x mh, padded by
 * two mask pixels. */
static Rect mask_nonzero_doc_bounds(const float *mask, int mw, int mh, int stride, Rect roi) {
	int x0 = mw, y0 = mh, x1 = -1, y1 = -1;
	for (int y = 0; y < mh; y++) {
		const float *row = mask + (size_t)y * (size_t)stride;
		for (int x = 0; x < mw; x++) {
			if (row[x] > (1.0f / 255.0f)) {
				if (x < x0) x0 = x;
				if (x > x1) x1 = x;
				if (y < y0) y0 = y;
				if (y > y1) y1 = y;
			}
		}
	}
	if (x1 < x0 || y1 < y0) return rect_make(0, 0, 0, 0);
	int rw = rect_w(roi), rh = rect_h(roi);
	int pad_x = imax(2, (rw + mw - 1) / mw * 2), pad_y = imax(2, (rh + mh - 1) / mh * 2);
	int dx0 = roi.x0 + (int)floorf((float)x0 * (float)rw / (float)mw) - pad_x;
	int dy0 = roi.y0 + (int)floorf((float)y0 * (float)rh / (float)mh) - pad_y;
	int dx1 = roi.x0 + (int)ceilf((float)(x1 + 1) * (float)rw / (float)mw) + pad_x;
	int dy1 = roi.y0 + (int)ceilf((float)(y1 + 1) * (float)rh / (float)mh) + pad_y;
	return rect_isect(rect_make(dx0, dy0, dx1, dy1), roi);
}

/* ROI for models: keep active layer's content bounds; for boxes never zoom past 1:1 (< 1024 px). */
static Rect ai_roi(const Document *d, bool all_layers, int kind, Rect box, int px, int py) {
	Rect db = doc_bounds(d), base = db;
	const Layer *al = (!all_layers && d->active >= 0 && d->active < d->nlayers) ? d->layers[d->active] : NULL;
	if (al && al->kind != LAYER_GROUP && al->kind != LAYER_ADJUSTMENT && al->kind != LAYER_FILL) {
		layer_ensure_loaded(al);
		Rect cb = surface_content_bounds(&al->pixels);
		Rect lb = rect_isect(rect_make(cb.x0 + al->ox, cb.y0 + al->oy, cb.x1 + al->ox, cb.y1 + al->oy), db);
		bool ok = rect_w(lb) >= 16 && rect_h(lb) >= 16 &&
		          (kind != 2 || (px >= lb.x0 && px < lb.x1 && py >= lb.y0 && py < lb.y1)) &&
		          (kind != 1 || !rect_is_empty(rect_isect(box, lb)));
		if (ok) {
			int pad = imax(16, imax(rect_w(lb), rect_h(lb)) / 8);
			base = rect_isect(rect_make(lb.x0 - pad, lb.y0 - pad, lb.x1 + pad, lb.y1 + pad), db);
		}
	}
	if (kind == 1 && (rect_w(base) > 1024 || rect_h(base) > 1024)) {
		int half = imax(512, imax(rect_w(box), rect_h(box)));
		int cx = (box.x0 + box.x1) / 2, cy = (box.y0 + box.y1) / 2;
		return rect_isect(rect_make(cx - half, cy - half, cx + half, cy + half), base);
	}
	return base;
}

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
	for (int y = ry0; y < ry1; y++) for (int x = rx0; x < rx1; x++) {
		size_t idx = (size_t)y * w + x;
		if (!bin[idx]) continue;
		const float *p = rgb3 + idx * 3;
		float L, A, B; rgb_to_lab_px(p[0], p[1], p[2], &L, &A, &B);
		float dl = L - ml, da = A - ma, db = B - mb;
		if (dl * dl + da * da + db * db <= thr2) cand[idx] = 1;
	}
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

/* Converts raw model logits into a solid interior mask with a 1px gradient-normalized AA edge. */
static void ai_logits_to_clean_mask(const float *logits, const float *rgb3, float *out_mask, int w, int h,
                                    int rx0, int ry0, int rx1, int ry1,
                                    int mode, int bx0, int by0, int bx1, int by1, int px, int py) {
	size_t n = (size_t)w * (size_t)h;
	uint8_t *bin = (uint8_t *)xcalloc(n, 1);
	if (!bin) return;
	for (int y = ry0; y < ry1; y++) {
		const float *lr = logits + (size_t)y * (size_t)w;
		uint8_t *br = bin + (size_t)y * (size_t)w;
		for (int x = rx0; x < rx1; x++) br[x] = lr[x] >= 0.0f ? 1 : 0;
	}
	ai_filter_components(bin, w, h, mode, bx0, by0, bx1, by1, px, py);
	ai_fill_small_holes(bin, w, h);
	ai_carve_bg_holes(rgb3, bin, w, h, rx0, ry0, rx1, ry1);
	uint8_t *sm = (uint8_t *)xmalloc(n);
	if (sm) {
		memcpy(sm, bin, n);
		for (int y = imax(1, ry0); y < imin(h - 1, ry1); y++) for (int x = imax(1, rx0); x < imin(w - 1, rx1); x++) {
			size_t idx = (size_t)y * w + x;
			int cnt = sm[idx - w - 1] + sm[idx - w] + sm[idx - w + 1] + sm[idx - 1] + sm[idx + 1] + sm[idx + w - 1] + sm[idx + w] + sm[idx + w + 1];
			if (sm[idx] && cnt <= 2) bin[idx] = 0; else if (!sm[idx] && cnt >= 6) bin[idx] = 1;
		}
		xfree(sm);
	}
	ops_ai_refine_edge(rgb3, logits, bin, out_mask, w, h, rx0, ry0, rx1, ry1, 5);
	xfree(bin);
}

/* CPU Lab colour-object fallback when ONNX Runtime or models are unavailable. */
static void fallback_lab_object_box(const float *rgb3, int w, int h, int bx0, int by0, int bx1, int by1, float *out_mask) {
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

/* One AI selection: prepared on the UI thread (renders the roi), run anywhere, applied to the doc.
 * The synchronous op_* functions and the app's background job share it. */
struct AiBgWork {
	uint64_t doc_id;
	int doc_w, doc_h;
	int kind; /* 0=subject, 1=box, 2=point */
	Rect roi, box, sb;
	int px, py;
	SelOp op;
	bool aa, ai_avail, ok;
	int ew, eh;  /* model input */
	int cw, ch;  /* the roi's part of it (top-left); the whole input while the roi is stretched */
	float *rgb3, *mask;
	volatile long done;
};

/* Renders w->roi stretched over the whole ew x eh input, as both models' own preprocessing does:
 * on provac.pcc keeping SAM's aspect with mean padding failed 4-6 of 108 boxes vs 0-3 stretched. */
static bool ai_render_input(AiBgWork *w, const Document *d, const CompCache *cache, bool all_layers) {
	w->cw = w->ew; w->ch = w->eh;
	w->rgb3 = xmalloc((size_t)w->ew * (size_t)w->eh * 3 * sizeof(float));
	return w->rgb3 && render_composite_rgb_cached(d, cache, all_layers, w->roi, w->ew, w->eh, w->rgb3);
}

static AiBgWork *ai_prepare(const Document *d, const CompCache *cache, bool all_layers, int kind, Rect box,
                            int px, int py, SelOp op, bool aa) {
	if (!d || d->w <= 0 || d->h <= 0) return NULL;
	if (kind == 1) {
		box = rect_isect(box, doc_bounds(d));
		if (rect_is_empty(box)) return NULL;
	}
	AiBgWork *w = xcalloc(1, sizeof *w);
	w->doc_id = d->id; w->doc_w = d->w; w->doc_h = d->h;
	w->kind = kind; w->box = box;
	w->px = iclamp(px, 0, d->w - 1); w->py = iclamp(py, 0, d->h - 1);
	w->op = op; w->aa = aa;
	w->ai_avail = plat_ai_available();
	w->roi = ai_roi(d, all_layers, kind, box, w->px, w->py);
	w->ew = w->eh = (kind == 0 && !w->ai_avail) ? 256 : 1024; /* the Lab fallback works small */
	if (!ai_render_input(w, d, cache, all_layers)) {
		engine_ai_bg_free(w);
		return NULL;
	}
	return w;
}

AiBgWork *engine_ai_bg_prepare(Session *s, int kind, Rect box, int px, int py, SelOp op, bool aa) {
	if (!s || !s->doc) return NULL;
	if (s->ai_sample_all) session_fx_settle_visible(s); else { int ai = s->doc->active; session_fx_settle_layers(s, &ai, 1); } render_thread_wait_deadline(100.0); return ai_prepare(s->doc, &s->cache, s->ai_sample_all, kind, box, px, py, op, aa);
}

static void ai_bg_subject(AiBgWork *w) {
	size_t npix = (size_t)w->ew * (size_t)w->eh;
	w->mask = xcalloc(npix, sizeof(float));
	if (!w->mask) return;
	if (w->ai_avail) {
		float *nchw = xmalloc(npix * 3 * sizeof(float));
		float *logits = xmalloc(npix * sizeof(float));
		const float mean[3] = { 0.485f, 0.456f, 0.406f }, stdv[3] = { 0.229f, 0.224f, 0.225f };
		for (size_t i = 0; i < npix; i++) {
			nchw[i] = (w->rgb3[i * 3 + 0] - mean[0]) / stdv[0];
			nchw[npix + i] = (w->rgb3[i * 3 + 1] - mean[1]) / stdv[1];
			nchw[npix * 2 + i] = (w->rgb3[i * 3 + 2] - mean[2]) / stdv[2];
		}
		if (nchw && logits && plat_ai_subject(nchw, w->ew, w->eh, logits)) {
			ai_logits_to_clean_mask(logits, w->rgb3, w->mask, w->ew, w->eh, 0, 0, w->cw, w->ch, 0, 0, 0, 0, 0, 0, 0);
			w->sb = mask_nonzero_doc_bounds(w->mask, w->cw, w->ch, w->ew, w->roi);
			w->ok = true;
		}
		xfree(logits);
		xfree(nchw);
	}
	if (!w->ok) {
		fallback_lab_object_box(w->rgb3, w->ew, w->eh, 0, 0, w->ew, w->eh, w->mask);
		w->sb = w->roi;
		w->ok = true;
	}
}

/* Of SAM's three box masks, the whole object: the largest one that stays inside the box and does
 * not run along its sides (background fills the box up to its edges, an object touches them only
 * where it is tightest). SAM's predicted IoU picked a part or the background on stylised art
 * (provac.pcc); it only decides when every mask looks like background. */
static int sam_pick_box_mask(const float *m3, const float *ious, int ew, int eh, int bx0, int by0, int bx1, int by1,
                             int tol) {
	size_t npix = (size_t)ew * (size_t)eh;
	int best = -1, best_iou = 0;
	double best_fill = -1.0;
	for (int k = 0; k < 3; k++) {
		const float *mk = m3 + (size_t)k * npix;
		double tot = 0, in_b = 0, side = 0, nside = 0;
		for (int y = 0; y < eh; y += 2) for (int x = 0; x < ew; x += 2) {
			bool on = mk[(size_t)y * ew + x] > 0.0f;
			bool ib = x >= bx0 - tol && x < bx1 + tol && y >= by0 - tol && y < by1 + tol;
			tot += on; in_b += on && ib;
			bool rim = x >= bx0 && x < bx1 && y >= by0 && y < by1 &&
				(x < bx0 + 2 || x >= bx1 - 2 || y < by0 + 2 || y >= by1 - 2);
			nside += rim; side += rim && on;
		}
		if (ious[k] > ious[best_iou]) best_iou = k;
		double fill = in_b / fmax(1.0, ((double)(bx1 - bx0) * (by1 - by0)) / 4.0); /* samples: every 2nd pixel both ways */
		double rim_frac = side / fmax(1.0, nside);
		bool is_bg_fill = fill > 0.90 && rim_frac > 0.75;
		bool object = tot > 0 && in_b / tot >= 0.80 && rim_frac < 0.45 && fill >= 0.02 && !is_bg_fill;
		double score = (double)ious[k] * (1.0 - 0.5 * rim_frac);
		if (object && score > best_fill) { best_fill = score; best = k; }
	}
	return best >= 0 ? best : best_iou;
}

/* Of SAM's three click masks, pick the highest-IoU non-background mask containing the click. */
static int sam_pick_point_mask(const float *m3, const float *ious, int cw, int ch, int ew, int eh, int px, int py) {
	size_t npix = (size_t)ew * (size_t)eh;
	int best = -1, best_iou = 0;
	double best_score = -1.0;
	int xlo = iclamp(1, 0, cw - 1), xhi = iclamp(cw - 2, 0, cw - 1);
	int ylo = iclamp(1, 0, ch - 1), yhi = iclamp(ch - 2, 0, ch - 1);
	for (int k = 0; k < 3; k++) {
		const float *mk = m3 + (size_t)k * npix;
		double on = 0, n = 0, side = 0, nside = 0;
		for (int y = 0; y < ch; y += 2) for (int x = 0; x < cw; x += 2) {
			bool v = mk[(size_t)y * ew + x] > 0.0f, rim = x < 2 || y < 2 || x >= cw - 2 || y >= ch - 2;
			on += v; n++; nside += rim; side += rim && v;
		}
		if (ious[k] > ious[best_iou]) best_iou = k;
		int corners = (mk[(size_t)ylo * ew + xlo] > 0.0f) + (mk[(size_t)ylo * ew + xhi] > 0.0f) +
		              (mk[(size_t)yhi * ew + xlo] > 0.0f) + (mk[(size_t)yhi * ew + xhi] > 0.0f);
		double cover = on / fmax(1.0, n), rim_frac = side / fmax(1.0, nside);
		bool is_bg = cover > 0.80 || (rim_frac > 0.55 && cover > 0.55) || (corners >= 3 && cover > 0.50);
		bool object = mk[(size_t)py * ew + px] > 0.0f && !is_bg;
		if (object && (double)ious[k] > best_score) { best_score = (double)ious[k]; best = k; }
	}
	return best >= 0 ? best : best_iou;
}

static void ai_bg_sam(AiBgWork *w) {
	size_t npix = (size_t)w->ew * (size_t)w->eh;
	w->mask = xcalloc(npix, sizeof(float));
	if (!w->mask) return;
	bool has_sam = false;
	uint64_t key = hash_bytes(w->rgb3, npix * 3 * sizeof(float), ((uint64_t)w->doc_w << 32) | (uint64_t)w->doc_h);
	key = hash_bytes(&w->roi, sizeof w->roi, key);
	if (w->ai_avail) {
		float *nchw = xmalloc(npix * 3 * sizeof(float));
		for (size_t i = 0; i < npix; i++) {
			nchw[i] = w->rgb3[i * 3 + 0];
			nchw[npix + i] = w->rgb3[i * 3 + 1];
			nchw[npix * 2 + i] = w->rgb3[i * 3 + 2];
		}
		has_sam = plat_ai_sam_encode(key, nchw, w->ew, w->eh);
		xfree(nchw);
	}
	/* document -> model pixels */
	float sx = (float)w->cw / (float)rect_w(w->roi), sy = (float)w->ch / (float)rect_h(w->roi);
	if (w->kind == 1) {
		int bx0 = iclamp((int)floorf((float)(w->box.x0 - w->roi.x0) * sx), 0, w->cw - 1);
		int by0 = iclamp((int)floorf((float)(w->box.y0 - w->roi.y0) * sy), 0, w->ch - 1);
		int bx1 = iclamp((int)ceilf((float)(w->box.x1 - w->roi.x0) * sx), bx0 + 1, w->cw);
		int by1 = iclamp((int)ceilf((float)(w->box.y1 - w->roi.y0) * sy), by0 + 1, w->ch);
		bool dec = false;
		if (has_sam) {
			float *m3 = xmalloc(npix * 3 * sizeof(float));
			float ious[3] = { 0 }, coords[4] = { (float)bx0, (float)by0, (float)(bx1 - 1), (float)(by1 - 1) }, labels[2] = { 2, 3 };
			if (m3 && plat_ai_sam_decode(key, w->ew, w->eh, coords, labels, 2, m3, ious)) {
				int tol = imax(4, (int)(0.03f * (float)imax(bx1 - bx0, by1 - by0)));
				int rx0 = imax(0, bx0 - tol), ry0 = imax(0, by0 - tol), rx1 = imin(w->cw, bx1 + tol), ry1 = imin(w->ch, by1 + tol);
				int best = sam_pick_box_mask(m3, ious, w->ew, w->eh, bx0, by0, bx1, by1, tol);
				ai_logits_to_clean_mask(m3 + (size_t)best * npix, w->rgb3, w->mask, w->ew, w->eh,
				                        rx0, ry0, rx1, ry1, 1, bx0, by0, bx1, by1, 0, 0);
				dec = true;
			}
			xfree(m3);
		}
		if (!dec) fallback_lab_object_box(w->rgb3, w->ew, w->eh, bx0, by0, bx1, by1, w->mask);
		w->sb = mask_nonzero_doc_bounds(w->mask, w->cw, w->ch, w->ew, w->roi);
		w->ok = true;
	} else {
		int px = iclamp((int)floorf(((float)(w->px - w->roi.x0) + 0.5f) * sx), 0, w->cw - 1);
		int py = iclamp((int)floorf(((float)(w->py - w->roi.y0) + 0.5f) * sy), 0, w->ch - 1);
		bool dec = false;
		if (has_sam) {
			float *m3 = xmalloc(npix * 3 * sizeof(float));
			float ious[3] = { 0 }, coords[2] = { (float)px, (float)py }, labels[1] = { 1 };
			if (m3 && plat_ai_sam_decode(key, w->ew, w->eh, coords, labels, 1, m3, ious)) {
				int best = sam_pick_point_mask(m3, ious, w->cw, w->ch, w->ew, w->eh, px, py);
				ai_logits_to_clean_mask(m3 + (size_t)best * npix, w->rgb3, w->mask, w->ew, w->eh,
				                        0, 0, w->cw, w->ch, 2, 0, 0, 0, 0, px, py);
				dec = true;
			}
			xfree(m3);
		}
		if (!dec) {
			int rad = imax(16, imin(w->ew, w->eh) / 4);
			fallback_lab_object_box(w->rgb3, w->ew, w->eh, px - rad, py - rad, px + rad, py + rad, w->mask);
		}
		w->sb = mask_nonzero_doc_bounds(w->mask, w->cw, w->ch, w->ew, w->roi);
		w->ok = true;
	}
}

void engine_ai_bg_run(AiBgWork *w) {
	if (!w) return;
	if (w->kind == 0) ai_bg_subject(w);
	else ai_bg_sam(w);
	plat_xchg(&w->done, 1);
}

bool engine_ai_bg_done(const AiBgWork *w) {
	return w && plat_cas((volatile long *)&w->done, 0, 0) != 0;
}

static Rect ai_apply(Document *d, const AiBgWork *w) {
	Rect sb = rect_isect(w->sb, w->roi);
	if (rect_is_empty(sb)) {
		if (w->op == SEL_NEW) sel_none(d);
		return rect_make(0, 0, 0, 0);
	}
	AiMaskCtx ctx = { w->mask, w->cw, w->ch, w->ew, w->roi, w->aa };
	return sel_apply_shape(d, sb, ai_mask_fn, &ctx, w->op);
}

bool engine_ai_bg_finish(Session *s, AiBgWork *w) {
	if (!w || !s || !s->doc || s->doc->id != w->doc_id || s->doc->w != w->doc_w || s->doc->h != w->doc_h ||
		!w->ok || !w->mask) return false;
	ai_apply(s->doc, w);
	sel_push_if_changed(s, w->kind == 0 ? "Select Subject" : "Object Selection");
	return true;
}

void engine_ai_bg_free(AiBgWork *w) {
	if (!w) return;
	xfree(w->rgb3);
	xfree(w->mask);
	xfree(w);
}

static Rect ai_run_sync(Document *d, const CompCache *cache, bool all_layers, int kind, Rect box, int px, int py,
                        SelOp op, bool aa) {
	AiBgWork *w = ai_prepare(d, cache, all_layers, kind, box, px, py, op, aa);
	if (!w) return rect_make(0, 0, 0, 0);
	engine_ai_bg_run(w);
	Rect r = (w->ok && w->mask) ? ai_apply(d, w) : rect_make(0, 0, 0, 0);
	engine_ai_bg_free(w);
	return r;
}

Rect op_select_subject_cached(Document *d, const CompCache *cache, bool all_layers, SelOp op, bool aa) {
	return ai_run_sync(d, cache, all_layers, 0, rect_make(0, 0, 0, 0), 0, 0, op, aa);
}

Rect op_object_select_box_cached(Document *d, const CompCache *cache, bool all_layers, Rect box, SelOp op, bool aa) {
	return ai_run_sync(d, cache, all_layers, 1, box, 0, 0, op, aa);
}

Rect op_object_select_point_cached(Document *d, const CompCache *cache, bool all_layers, int px, int py, SelOp op, bool aa) {
	return ai_run_sync(d, cache, all_layers, 2, rect_make(0, 0, 0, 0), px, py, op, aa);
}

Rect op_select_subject(Document *d, SelOp op, bool aa) {
	return op_select_subject_cached(d, NULL, false, op, aa);
}

Rect op_object_select_box(Document *d, Rect box, SelOp op, bool aa) {
	return op_object_select_box_cached(d, NULL, false, box, op, aa);
}

Rect op_object_select_point(Document *d, int px, int py, SelOp op, bool aa) {
	return op_object_select_point_cached(d, NULL, false, px, py, op, aa);
}
