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

static void ai_warmup_job(void *ctx, int i) {
	(void)ctx;
	(void)i;
	plat_ai_warmup();
}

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

/* Composites `d` into a downsampled `dw x dh` RGB float buffer (0..1, HWC*3) in bounded strips. */
static bool render_composite_rgb(const Document *d, int dw, int dh, float *out_rgb3) {
	if (!d || dw <= 0 || dh <= 0 || !out_rgb3) return false;
	const int strip_h = 64;
	float *strip = (float *)xmalloc((size_t)d->w * (size_t)strip_h * 4 * sizeof(float));
	if (!strip) return false;
	for (int sy0 = 0; sy0 < d->h; sy0 += strip_h) {
		int sy1 = imin(d->h, sy0 + strip_h);
		compose_region(d, rect_make(0, sy0, d->w, sy1), strip);
		for (int dy = 0; dy < dh; dy++) {
			float fy = ((float)dy + 0.5f) * (float)d->h / (float)dh - 0.5f;
			int iy = iclamp((int)floorf(fy + 0.5f), 0, d->h - 1);
			if (iy < sy0 || iy >= sy1) continue;
			const float *row = strip + (size_t)(iy - sy0) * (size_t)d->w * 4;
			for (int dx = 0; dx < dw; dx++) {
				float fx = ((float)dx + 0.5f) * (float)d->w / (float)dw - 0.5f;
				int ix = iclamp((int)floorf(fx + 0.5f), 0, d->w - 1);
				const float *px = row + (size_t)ix * 4;
				float a = px[3];
				float r = a > 1e-4f ? fclamp(px[0] / a, 0.0f, 1.0f) : 1.0f;
				float g = a > 1e-4f ? fclamp(px[1] / a, 0.0f, 1.0f) : 1.0f;
				float b = a > 1e-4f ? fclamp(px[2] / a, 0.0f, 1.0f) : 1.0f;
				size_t idx = ((size_t)dy * (size_t)dw + (size_t)dx) * 3;
				out_rgb3[idx + 0] = r;
				out_rgb3[idx + 1] = g;
				out_rgb3[idx + 2] = b;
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

/* Composites only the active layer over white into a downsampled `dw x dh` RGB float buffer. */
static bool render_active_layer_rgb(const Document *d, const Layer *l, int dw, int dh, float *out_rgb3) {
	if (!d || !l || dw <= 0 || dh <= 0 || !out_rgb3) return false;
	size_t nout = (size_t)dw * (size_t)dh * 3;
	for (size_t i = 0; i < nout; i++) out_rgb3[i] = 1.0f;
	Rect tb = surface_tile_bounds(&l->pixels);
	Rect lb = rect_isect(doc_bounds(d), rect_make(tb.x0 + l->ox, tb.y0 + l->oy, tb.x1 + l->ox, tb.y1 + l->oy));
	int lw = rect_w(lb);
	if (lw <= 0 || rect_h(lb) <= 0) return true;
	const int strip_h = 64;
	float *strip = (float *)xmalloc((size_t)lw * (size_t)strip_h * 4 * sizeof(float));
	if (!strip) return false;
	for (int sy0 = lb.y0; sy0 < lb.y1; sy0 += strip_h) {
		int sy1 = imin(lb.y1, sy0 + strip_h);
		surface_read_rgba_region(&l->pixels, rect_make(lb.x0 - l->ox, sy0 - l->oy, lb.x1 - l->ox, sy1 - l->oy), strip);
		for (int dy = 0; dy < dh; dy++) {
			float fy = ((float)dy + 0.5f) * (float)d->h / (float)dh - 0.5f;
			int iy = iclamp((int)floorf(fy + 0.5f), 0, d->h - 1);
			if (iy < sy0 || iy >= sy1) continue;
			const float *row = strip + (size_t)(iy - sy0) * (size_t)lw * 4;
			for (int dx = 0; dx < dw; dx++) {
				float fx = ((float)dx + 0.5f) * (float)d->w / (float)dw - 0.5f;
				int ix = iclamp((int)floorf(fx + 0.5f), 0, d->w - 1);
				if (ix < lb.x0 || ix >= lb.x1) continue;
				const float *px = row + (size_t)(ix - lb.x0) * 4;
				float a = fclamp(px[3], 0.0f, 1.0f);
				size_t idx = ((size_t)dy * (size_t)dw + (size_t)dx) * 3;
				out_rgb3[idx + 0] = fclamp(px[0] * a + (1.0f - a), 0.0f, 1.0f);
				out_rgb3[idx + 1] = fclamp(px[1] * a + (1.0f - a), 0.0f, 1.0f);
				out_rgb3[idx + 2] = fclamp(px[2] * a + (1.0f - a), 0.0f, 1.0f);
			}
		}
	}
	xfree(strip);
	return true;
}

/* Fast path: samples active layer when !all_layers, or pre-flattened CompCache mip pyramid when all_layers. */
static bool render_composite_rgb_cached(const Document *d, const CompCache *c, bool all_layers, int dw, int dh, float *out_rgb3) {
	if (!d || dw <= 0 || dh <= 0 || !out_rgb3) return false;
	if (!all_layers) {
		const Layer *al = (d->active >= 0 && d->active < d->nlayers) ? d->layers[d->active] : NULL;
		if (al && al->kind != LAYER_GROUP && al->kind != LAYER_ADJUSTMENT && al->kind != LAYER_FILL)
			return render_active_layer_rgb(d, al, dw, dh, out_rgb3);
	}
	if (!cache_is_clean(c) || c->w != d->w || c->h != d->h)
		return render_composite_rgb(d, dw, dh, out_rgb3);

	int k = c->dense_from;
	if (rect_is_empty(c->mip_dirty)) {
		for (int i = c->dense_from + 1; i < c->levels; i++) {
			if (!c->lvl[i]) break;
			if (c->lw[i] >= dw && c->lh[i] >= dh) k = i;
			else break;
		}
	}
	const uint8_t *src = c->lvl[k];
	int sw = c->lw[k], sh = c->lh[k];
	if (!src || sw <= 0 || sh <= 0)
		return render_composite_rgb(d, dw, dh, out_rgb3);

	for (int dy = 0; dy < dh; dy++) {
		float fy = ((float)dy + 0.5f) * (float)sh / (float)dh - 0.5f;
		int iy = iclamp((int)floorf(fy + 0.5f), 0, sh - 1);
		const uint8_t *row = src + (size_t)iy * (size_t)sw * 4;
		for (int dx = 0; dx < dw; dx++) {
			float fx = ((float)dx + 0.5f) * (float)sw / (float)dw - 0.5f;
			int ix = iclamp((int)floorf(fx + 0.5f), 0, sw - 1);
			const uint8_t *px = row + (size_t)ix * 4;
			uint8_t a8 = px[3];
			size_t idx = ((size_t)dy * (size_t)dw + (size_t)dx) * 3;
			if (a8 > 0) {
				float inv_a = 1.0f / (float)a8;
				out_rgb3[idx + 0] = fclamp((float)px[0] * inv_a, 0.0f, 1.0f);
				out_rgb3[idx + 1] = fclamp((float)px[1] * inv_a, 0.0f, 1.0f);
				out_rgb3[idx + 2] = fclamp((float)px[2] * inv_a, 0.0f, 1.0f);
			} else {
				out_rgb3[idx + 0] = 1.0f;
				out_rgb3[idx + 1] = 1.0f;
				out_rgb3[idx + 2] = 1.0f;
			}
		}
	}
	return true;
}

typedef struct {
	const float *mask; /* mw x mh coverage 0..1 */
	int mw, mh;
	int doc_w, doc_h;
	bool aa;
} AiMaskCtx;

static void ai_mask_fn(void *vctx, Rect r, float *out) {
	const AiMaskCtx *c = (const AiMaskCtx *)vctx;
	int rw = rect_w(r);
	for (int y = r.y0; y < r.y1; y++) {
		float v = ((float)y + 0.5f) * (float)c->mh / (float)c->doc_h - 0.5f;
		int y0 = iclamp((int)floorf(v), 0, c->mh - 1);
		int y1 = iclamp(y0 + 1, 0, c->mh - 1);
		float fy = fclamp(v - (float)y0, 0.0f, 1.0f);
		float *dst = out + (size_t)(y - r.y0) * (size_t)rw;
		for (int x = r.x0; x < r.x1; x++) {
			float u = ((float)x + 0.5f) * (float)c->mw / (float)c->doc_w - 0.5f;
			int x0 = iclamp((int)floorf(u), 0, c->mw - 1);
			int x1 = iclamp(x0 + 1, 0, c->mw - 1);
			float fx = fclamp(u - (float)x0, 0.0f, 1.0f);
			float m00 = c->mask[(size_t)y0 * (size_t)c->mw + (size_t)x0];
			float m10 = c->mask[(size_t)y0 * (size_t)c->mw + (size_t)x1];
			float m01 = c->mask[(size_t)y1 * (size_t)c->mw + (size_t)x0];
			float m11 = c->mask[(size_t)y1 * (size_t)c->mw + (size_t)x1];
			float val = (m00 * (1.0f - fx) + m10 * fx) * (1.0f - fy) +
			            (m01 * (1.0f - fx) + m11 * fx) * fy;
			dst[x - r.x0] = c->aa ? fclamp(val, 0.0f, 1.0f) : (val >= 0.5f ? 1.0f : 0.0f);
		}
	}
}

static inline float sigmoidf_safe(float x) {
	if (x >= 6.0f) return 1.0f;
	if (x <= -6.0f) return 0.0f;
	return 1.0f / (1.0f + expf(-x));
}

static Rect mask_nonzero_doc_bounds(const float *mask, int mw, int mh, int doc_w, int doc_h) {
	int x0 = mw, y0 = mh, x1 = -1, y1 = -1;
	for (int y = 0; y < mh; y++) {
		const float *row = mask + (size_t)y * (size_t)mw;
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
	int pad_x = imax(2, (doc_w + mw - 1) / mw * 2);
	int pad_y = imax(2, (doc_h + mh - 1) / mh * 2);
	int dx0 = iclamp((int)floorf((float)x0 * (float)doc_w / (float)mw) - pad_x, 0, doc_w);
	int dy0 = iclamp((int)floorf((float)y0 * (float)doc_h / (float)mh) - pad_y, 0, doc_h);
	int dx1 = iclamp((int)ceilf((float)(x1 + 1) * (float)doc_w / (float)mw) + pad_x, 0, doc_w);
	int dy1 = iclamp((int)ceilf((float)(y1 + 1) * (float)doc_h / (float)mh) + pad_y, 0, doc_h);
	return rect_make(dx0, dy0, dx1, dy1);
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

/* Keeps only the 4-connected component(s) of `mask` (> 0.5) that touch `(seed_x, seed_y)` or
 * lie inside `[bx0..bx1, by0..by1]` (if `use_box` is true). */
static void keep_connected_mask(float *mask, int w, int h, int seed_x, int seed_y,
                                bool use_box, int bx0, int by0, int bx1, int by1) {
	size_t n = (size_t)w * (size_t)h;
	uint8_t *vis = (uint8_t *)xcalloc(n, 1);
	int *queue = (int *)xmalloc(n * sizeof(int));
	if (!vis || !queue) { xfree(vis); xfree(queue); return; }

	int head = 0, tail = 0;
	if (use_box) {
		int cx0 = iclamp(bx0, 0, w - 1), cy0 = iclamp(by0, 0, h - 1);
		int cx1 = iclamp(bx1, 0, w - 1), cy1 = iclamp(by1, 0, h - 1);
		int mx = (cx0 + cx1) / 2, my = (cy0 + cy1) / 2;
		if (mask[(size_t)my * (size_t)w + (size_t)mx] > 0.45f) {
			int idx = my * w + mx;
			vis[idx] = 1;
			queue[tail++] = idx;
		} else {
			for (int y = cy0; y <= cy1; y++) {
				for (int x = cx0; x <= cx1; x++) {
					int idx = y * w + x;
					if (mask[idx] > 0.5f && !vis[idx]) {
						vis[idx] = 1;
						queue[tail++] = idx;
					}
				}
			}
		}
	} else {
		int sx = iclamp(seed_x, 0, w - 1), sy = iclamp(seed_y, 0, h - 1);
		int best_idx = -1, best_d2 = 1 << 30;
		for (int dy = -6; dy <= 6; dy++) {
			for (int dx = -6; dx <= 6; dx++) {
				int nx = iclamp(sx + dx, 0, w - 1), ny = iclamp(sy + dy, 0, h - 1);
				int idx = ny * w + nx;
				if (mask[idx] > 0.45f && dx * dx + dy * dy < best_d2) {
					best_d2 = dx * dx + dy * dy;
					best_idx = idx;
				}
			}
		}
		if (best_idx >= 0) {
			vis[best_idx] = 1;
			queue[tail++] = best_idx;
		}
	}

	while (head < tail) {
		int cur = queue[head++];
		int cx = cur % w, cy = cur / w;
		const int dx4[4] = { -1, 1, 0, 0 };
		const int dy4[4] = { 0, 0, -1, 1 };
		for (int k = 0; k < 4; k++) {
			int nx = cx + dx4[k], ny = cy + dy4[k];
			if (nx < 0 || nx >= w || ny < 0 || ny >= h) continue;
			int nidx = ny * w + nx;
			if (!vis[nidx] && mask[nidx] > 0.25f) {
				vis[nidx] = 1;
				queue[tail++] = nidx;
			}
		}
	}

	if (tail > 0) {
		for (size_t i = 0; i < n; i++)
			if (!vis[i]) mask[i] = 0.0f;
	}
	xfree(vis);
	xfree(queue);
}

/* CPU Lab colour-object fallback when ONNX Runtime or models are unavailable. */
static void fallback_lab_object_box(const float *rgb3, int w, int h, int bx0, int by0, int bx1, int by1, float *out_mask) {
	memset(out_mask, 0, (size_t)w * (size_t)h * sizeof(float));
	bx0 = iclamp(bx0, 0, w - 1); by0 = iclamp(by0, 0, h - 1);
	bx1 = iclamp(bx1, bx0 + 1, w); by1 = iclamp(by1, by0 + 1, h);
	/* Sample background Lab from the outer ring of the box (or image border). */
	float bg_l = 0, bg_a = 0, bg_b = 0;
	int bg_n = 0;
	for (int x = bx0; x < bx1; x++) {
		int ytop = imax(0, by0 - 2), ybot = imin(h - 1, by1 + 1);
		const int ys[2] = { ytop, ybot };
		for (int k = 0; k < 2; k++) {
			size_t idx = ((size_t)ys[k] * (size_t)w + (size_t)x) * 3;
			float L, A, B;
			rgb_to_lab_px(rgb3[idx], rgb3[idx + 1], rgb3[idx + 2], &L, &A, &B);
			bg_l += L; bg_a += A; bg_b += B; bg_n++;
		}
	}
	for (int y = by0; y < by1; y++) {
		int xleft = imax(0, bx0 - 2), xright = imin(w - 1, bx1 + 1);
		const int xs[2] = { xleft, xright };
		for (int k = 0; k < 2; k++) {
			size_t idx = ((size_t)y * (size_t)w + (size_t)xs[k]) * 3;
			float L, A, B;
			rgb_to_lab_px(rgb3[idx], rgb3[idx + 1], rgb3[idx + 2], &L, &A, &B);
			bg_l += L; bg_a += A; bg_b += B; bg_n++;
		}
	}
	if (bg_n > 0) { bg_l /= bg_n; bg_a /= bg_n; bg_b /= bg_n; }

	/* Sample foreground Lab from the central 40% of the box. */
	int fx0 = bx0 + (bx1 - bx0) * 3 / 10, fx1 = bx0 + (bx1 - bx0) * 7 / 10;
	int fy0 = by0 + (by1 - by0) * 3 / 10, fy1 = by0 + (by1 - by0) * 7 / 10;
	if (fx1 <= fx0) { fx0 = bx0; fx1 = bx1; }
	if (fy1 <= fy0) { fy0 = by0; fy1 = by1; }
	float fg_l = 0, fg_a = 0, fg_b = 0;
	int fg_n = 0;
	for (int y = fy0; y < fy1; y++) {
		for (int x = fx0; x < fx1; x++) {
			size_t idx = ((size_t)y * (size_t)w + (size_t)x) * 3;
			float L, A, B;
			rgb_to_lab_px(rgb3[idx], rgb3[idx + 1], rgb3[idx + 2], &L, &A, &B);
			fg_l += L; fg_a += A; fg_b += B; fg_n++;
		}
	}
	if (fg_n > 0) { fg_l /= fg_n; fg_a /= fg_n; fg_b /= fg_n; }

	for (int y = by0; y < by1; y++) {
		for (int x = bx0; x < bx1; x++) {
			size_t idx = ((size_t)y * (size_t)w + (size_t)x) * 3;
			float L, A, B;
			rgb_to_lab_px(rgb3[idx], rgb3[idx + 1], rgb3[idx + 2], &L, &A, &B);
			float d_bg = (L - bg_l) * (L - bg_l) + (A - bg_a) * (A - bg_a) + (B - bg_b) * (B - bg_b);
			float d_fg = (L - fg_l) * (L - fg_l) + (A - fg_a) * (A - fg_a) + (B - fg_b) * (B - fg_b);
			if (d_bg > 18.0f * 18.0f && d_fg < d_bg * 1.35f)
				out_mask[(size_t)y * (size_t)w + (size_t)x] = 1.0f;
		}
	}
	keep_connected_mask(out_mask, w, h, (bx0 + bx1) / 2, (by0 + by1) / 2, true, bx0, by0, bx1 - 1, by1 - 1);
}

static void sam_target_size(int doc_w, int doc_h, int *enc_w, int *enc_h) {
	(void)doc_w; (void)doc_h;
	*enc_w = 1024;
	*enc_h = 1024;
}

static bool run_sam_encode(const Document *d, const CompCache *cache, bool all_layers, int *out_ew, int *out_eh, float **out_rgb3) {
	int ew = 0, eh = 0;
	sam_target_size(d->w, d->h, &ew, &eh);
	size_t npix = (size_t)ew * (size_t)eh;
	float *rgb3 = (float *)xmalloc(npix * 3 * sizeof(float));
	if (!rgb3) return false;
	if (!render_composite_rgb_cached(d, cache, all_layers, ew, eh, rgb3)) { xfree(rgb3); return false; }
	*out_ew = ew;
	*out_eh = eh;
	*out_rgb3 = rgb3;

	if (!plat_ai_available()) return false;
	float *nchw = (float *)xmalloc(npix * 3 * sizeof(float));
	if (!nchw) return false;
	for (size_t i = 0; i < npix; i++) {
		nchw[i] = rgb3[i * 3 + 0];
		nchw[npix + i] = rgb3[i * 3 + 1];
		nchw[npix * 2 + i] = rgb3[i * 3 + 2];
	}
	uint64_t key = hash_bytes(rgb3, npix * 3 * sizeof(float), ((uint64_t)d->w << 32) | (uint64_t)d->h);
	bool ok = plat_ai_sam_encode(key, nchw, ew, eh);
	xfree(nchw);
	return ok;
}

Rect op_select_subject_cached(Document *d, const CompCache *cache, bool all_layers, SelOp op, bool aa) {
	if (!d || d->w <= 0 || d->h <= 0) return rect_make(0, 0, 0, 0);
	const int S = 1024;
	if (plat_ai_available()) {
		size_t npix = (size_t)S * (size_t)S;
		float *rgb3 = (float *)xmalloc(npix * 3 * sizeof(float));
		float *nchw = (float *)xmalloc(npix * 3 * sizeof(float));
		float *logits = (float *)xmalloc(npix * sizeof(float));
		if (rgb3 && nchw && logits && render_composite_rgb_cached(d, cache, all_layers, S, S, rgb3)) {
			const float mean[3] = { 0.485f, 0.456f, 0.406f };
			const float stdv[3] = { 0.229f, 0.224f, 0.225f };
			for (size_t i = 0; i < npix; i++) {
				nchw[i] = (rgb3[i * 3 + 0] - mean[0]) / stdv[0];
				nchw[npix + i] = (rgb3[i * 3 + 1] - mean[1]) / stdv[1];
				nchw[npix * 2 + i] = (rgb3[i * 3 + 2] - mean[2]) / stdv[2];
			}
			if (plat_ai_subject(nchw, S, S, logits)) {
				for (size_t i = 0; i < npix; i++)
					logits[i] = sigmoidf_safe(logits[i]);
				Rect sb = mask_nonzero_doc_bounds(logits, S, S, d->w, d->h);
				if (rect_is_empty(sb)) {
					if (op == SEL_NEW) sel_none(d);
					xfree(rgb3); xfree(nchw); xfree(logits);
					return rect_make(0, 0, 0, 0);
				}
				AiMaskCtx ctx = { logits, S, S, d->w, d->h, aa };
				Rect r = sel_apply_shape(d, sb, ai_mask_fn, &ctx, op);
				xfree(rgb3); xfree(nchw); xfree(logits);
				return r;
			}
		}
		xfree(rgb3); xfree(nchw); xfree(logits);
	}

	/* CPU fallback when ONNX Runtime or BiRefNet is unavailable. */
	int fw = 0, fh = 0;
	sam_target_size(d->w, d->h, &fw, &fh);
	fw = imin(fw, 256);
	fh = imin(fh, 256);
	float *rgb3 = (float *)xmalloc((size_t)fw * (size_t)fh * 3 * sizeof(float));
	float *mask = (float *)xmalloc((size_t)fw * (size_t)fh * sizeof(float));
	if (!rgb3 || !mask || !render_composite_rgb_cached(d, cache, all_layers, fw, fh, rgb3)) {
		xfree(rgb3); xfree(mask);
		return rect_make(0, 0, 0, 0);
	}
	fallback_lab_object_box(rgb3, fw, fh, 0, 0, fw, fh, mask);
	AiMaskCtx ctx = { mask, fw, fh, d->w, d->h, aa };
	Rect r = sel_apply_shape(d, doc_bounds(d), ai_mask_fn, &ctx, op);
	xfree(rgb3); xfree(mask);
	return r;
}

Rect op_object_select_box_cached(Document *d, const CompCache *cache, bool all_layers, Rect box, SelOp op, bool aa) {
	if (!d || d->w <= 0 || d->h <= 0) return rect_make(0, 0, 0, 0);
	box.x0 = iclamp(box.x0, 0, d->w);
	box.y0 = iclamp(box.y0, 0, d->h);
	box.x1 = iclamp(box.x1, 0, d->w);
	box.y1 = iclamp(box.y1, 0, d->h);
	if (rect_is_empty(box)) return rect_make(0, 0, 0, 0);

	int ew = 0, eh = 0;
	float *rgb3 = NULL;
	bool has_sam = run_sam_encode(d, cache, all_layers, &ew, &eh, &rgb3);
	size_t npix = (size_t)ew * (size_t)eh;
	float *mask = (float *)xcalloc(npix, sizeof(float));
	if (!mask) { xfree(rgb3); return rect_make(0, 0, 0, 0); }

	float sx = (float)ew / (float)d->w, sy = (float)eh / (float)d->h;
	int bx0 = iclamp((int)floorf((float)box.x0 * sx), 0, ew - 1);
	int by0 = iclamp((int)floorf((float)box.y0 * sy), 0, eh - 1);
	int bx1 = iclamp((int)ceilf((float)box.x1 * sx), bx0 + 1, ew);
	int by1 = iclamp((int)ceilf((float)box.y1 * sy), by0 + 1, eh);

	bool decoded = false;
	if (has_sam && rgb3) {
		uint64_t key = hash_bytes(rgb3, npix * 3 * sizeof(float), ((uint64_t)d->w << 32) | (uint64_t)d->h);
		float *masks3 = (float *)xmalloc(npix * 3 * sizeof(float));
		float ious[3] = { 0, 0, 0 };
		float coords[4] = { (float)bx0, (float)by0, (float)(bx1 - 1), (float)(by1 - 1) };
		float labels[2] = { 2.0f, 3.0f };
		if (masks3 && plat_ai_sam_decode(key, ew, eh, coords, labels, 2, masks3, ious)) {
			int best = 0;
			float best_score = -1.0f;
			int tol = imax(4, (int)(0.03f * (float)imax(bx1 - bx0, by1 - by0)));
			int rx0 = imax(0, bx0 - tol), ry0 = imax(0, by0 - tol);
			int rx1 = imin(ew, bx1 + tol), ry1 = imin(eh, by1 + tol);
			double box_area = ((double)(bx1 - bx0) * (double)(by1 - by0)) / 16.0;
			for (int k = 0; k < 3; k++) {
				const float *mk = masks3 + (size_t)k * npix;
				double in_box = 0, total = 0;
				for (int y = 0; y < eh; y += 4) {
					const float *row = mk + (size_t)y * (size_t)ew;
					bool y_in = (y >= ry0 && y < ry1);
					for (int x = 0; x < ew; x += 4) {
						if (row[x] > 0.0f) {
							total++;
							if (y_in && x >= rx0 && x < rx1) in_box++;
						}
					}
				}
				if (in_box < box_area * 0.05) continue;
				float containment = (float)(in_box / fmax(1.0, total));
				float sc = ious[k] * containment;
				if (sc > best_score) { best_score = sc; best = k; }
			}
			const float *win = masks3 + (size_t)best * npix;
			for (int y = ry0; y < ry1; y++) {
				for (int x = rx0; x < rx1; x++) {
					size_t idx = (size_t)y * (size_t)ew + (size_t)x;
					mask[idx] = sigmoidf_safe(win[idx]);
				}
			}
			keep_connected_mask(mask, ew, eh, (bx0 + bx1) / 2, (by0 + by1) / 2, true, bx0, by0, bx1 - 1, by1 - 1);
			decoded = true;
		}
		xfree(masks3);
	}
	if (!decoded && rgb3)
		fallback_lab_object_box(rgb3, ew, eh, bx0, by0, bx1, by1, mask);

	AiMaskCtx ctx = { mask, ew, eh, d->w, d->h, aa };
	Rect r = sel_apply_shape(d, box, ai_mask_fn, &ctx, op);
	xfree(mask);
	xfree(rgb3);
	return r;
}

Rect op_object_select_point_cached(Document *d, const CompCache *cache, bool all_layers, int px, int py, SelOp op, bool aa) {
	if (!d || d->w <= 0 || d->h <= 0) return rect_make(0, 0, 0, 0);
	px = iclamp(px, 0, d->w - 1);
	py = iclamp(py, 0, d->h - 1);

	int ew = 0, eh = 0;
	float *rgb3 = NULL;
	bool has_sam = run_sam_encode(d, cache, all_layers, &ew, &eh, &rgb3);
	size_t npix = (size_t)ew * (size_t)eh;
	float *mask = (float *)xcalloc(npix, sizeof(float));
	if (!mask) { xfree(rgb3); return rect_make(0, 0, 0, 0); }

	int sx = iclamp((int)lroundf((float)px * (float)ew / (float)d->w), 0, ew - 1);
	int sy = iclamp((int)lroundf((float)py * (float)eh / (float)d->h), 0, eh - 1);
	bool decoded = false;
	if (has_sam && rgb3) {
		uint64_t key = hash_bytes(rgb3, npix * 3 * sizeof(float), ((uint64_t)d->w << 32) | (uint64_t)d->h);
		float *masks3 = (float *)xmalloc(npix * 3 * sizeof(float));
		float ious[3] = { 0, 0, 0 };
		float coords[2] = { (float)sx, (float)sy };
		float labels[1] = { 1.0f };
		if (masks3 && plat_ai_sam_decode(key, ew, eh, coords, labels, 1, masks3, ious)) {
			int best = 0;
			if (ious[1] > ious[best]) best = 1;
			if (ious[2] > ious[best]) best = 2;
			const float *win = masks3 + (size_t)best * npix;
			for (size_t i = 0; i < npix; i++) mask[i] = sigmoidf_safe(win[i]);
			keep_connected_mask(mask, ew, eh, sx, sy, false, 0, 0, 0, 0);
			decoded = true;
		}
		xfree(masks3);
	}
	if (!decoded && rgb3) {
		int rad = imax(16, imin(ew, eh) / 4);
		fallback_lab_object_box(rgb3, ew, eh, sx - rad, sy - rad, sx + rad, sy + rad, mask);
	}

	Rect sb = mask_nonzero_doc_bounds(mask, ew, eh, d->w, d->h);
	if (rect_is_empty(sb)) {
		if (op == SEL_NEW) sel_none(d);
		xfree(mask); xfree(rgb3);
		return rect_make(0, 0, 0, 0);
	}
	AiMaskCtx ctx = { mask, ew, eh, d->w, d->h, aa };
	Rect r = sel_apply_shape(d, sb, ai_mask_fn, &ctx, op);
	xfree(mask);
	xfree(rgb3);
	return r;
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

struct AiBgWork {
	uint64_t doc_id;
	int doc_w, doc_h;
	int kind; /* 0=subject, 1=box, 2=point */
	Rect box, sb;
	int px, py;
	SelOp op;
	bool aa, ai_avail, ok;
	int ew, eh;
	float *rgb3, *mask;
	volatile long done;
};

AiBgWork *engine_ai_bg_prepare(Session *s, int kind, Rect box, int px, int py, SelOp op, bool aa) {
	if (!s || !s->doc || s->doc->w <= 0 || s->doc->h <= 0) return NULL;
	Document *d = s->doc;
	AiBgWork *w = xcalloc(1, sizeof *w);
	w->doc_id = d->id; w->doc_w = d->w; w->doc_h = d->h;
	w->kind = kind; w->box = box; w->px = px; w->py = py;
	w->op = op; w->aa = aa;
	w->ai_avail = plat_ai_available();
	if (kind == 0) {
		w->ew = w->ai_avail ? 1024 : 256;
		w->eh = w->ai_avail ? 1024 : 256;
		if (!w->ai_avail) {
			sam_target_size(d->w, d->h, &w->ew, &w->eh);
			w->ew = imin(w->ew, 256); w->eh = imin(w->eh, 256);
		}
	} else {
		sam_target_size(d->w, d->h, &w->ew, &w->eh);
	}
	w->rgb3 = xmalloc((size_t)w->ew * (size_t)w->eh * 3 * sizeof(float));
	if (!w->rgb3 || !render_composite_rgb_cached(d, &s->cache, s->ai_sample_all, w->ew, w->eh, w->rgb3)) {
		engine_ai_bg_free(w);
		return NULL;
	}
	return w;
}

static void ai_bg_subject(AiBgWork *w) {
	size_t npix = (size_t)w->ew * (size_t)w->eh;
	w->mask = xcalloc(npix, sizeof(float));
	if (!w->mask) return;
	if (w->ai_avail) {
		float *nchw = xmalloc(npix * 3 * sizeof(float));
		const float mean[3] = { 0.485f, 0.456f, 0.406f }, stdv[3] = { 0.229f, 0.224f, 0.225f };
		for (size_t i = 0; i < npix; i++) {
			nchw[i] = (w->rgb3[i * 3 + 0] - mean[0]) / stdv[0];
			nchw[npix + i] = (w->rgb3[i * 3 + 1] - mean[1]) / stdv[1];
			nchw[npix * 2 + i] = (w->rgb3[i * 3 + 2] - mean[2]) / stdv[2];
		}
		if (plat_ai_subject(nchw, w->ew, w->eh, w->mask)) {
			for (size_t i = 0; i < npix; i++) w->mask[i] = sigmoidf_safe(w->mask[i]);
			w->sb = mask_nonzero_doc_bounds(w->mask, w->ew, w->eh, w->doc_w, w->doc_h);
			w->ok = true;
		}
		xfree(nchw);
	}
	if (!w->ok) {
		fallback_lab_object_box(w->rgb3, w->ew, w->eh, 0, 0, w->ew, w->eh, w->mask);
		w->sb = rect_make(0, 0, w->doc_w, w->doc_h);
		w->ok = true;
	}
}

static void ai_bg_sam(AiBgWork *w) {
	size_t npix = (size_t)w->ew * (size_t)w->eh;
	w->mask = xcalloc(npix, sizeof(float));
	if (!w->mask) return;
	bool has_sam = false;
	uint64_t key = hash_bytes(w->rgb3, npix * 3 * sizeof(float), ((uint64_t)w->doc_w << 32) | (uint64_t)w->doc_h);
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
	float sx = (float)w->ew / (float)w->doc_w, sy = (float)w->eh / (float)w->doc_h;
	if (w->kind == 1) {
		int bx0 = iclamp((int)floorf((float)w->box.x0 * sx), 0, w->ew - 1);
		int by0 = iclamp((int)floorf((float)w->box.y0 * sy), 0, w->eh - 1);
		int bx1 = iclamp((int)ceilf((float)w->box.x1 * sx), bx0 + 1, w->ew);
		int by1 = iclamp((int)ceilf((float)w->box.y1 * sy), by0 + 1, w->eh);
		bool dec = false;
		if (has_sam) {
			float *m3 = xmalloc(npix * 3 * sizeof(float));
			float ious[3] = { 0 }, coords[4] = { (float)bx0, (float)by0, (float)(bx1 - 1), (float)(by1 - 1) }, labels[2] = { 2, 3 };
			if (m3 && plat_ai_sam_decode(key, w->ew, w->eh, coords, labels, 2, m3, ious)) {
				int best = 0; float best_s = -1.0f;
				int tol = imax(4, (int)(0.03f * (float)imax(bx1 - bx0, by1 - by0)));
				int rx0 = imax(0, bx0 - tol), ry0 = imax(0, by0 - tol), rx1 = imin(w->ew, bx1 + tol), ry1 = imin(w->eh, by1 + tol);
				for (int k = 0; k < 3; k++) {
					const float *mk = m3 + (size_t)k * npix;
					double in_b = 0, tot = 0;
					for (int y = 0; y < w->eh; y += 4) for (int x = 0; x < w->ew; x += 4)
						if (mk[(size_t)y * w->ew + x] > 0.0f) { tot++; if (y >= ry0 && y < ry1 && x >= rx0 && x < rx1) in_b++; }
					float sc = ious[k] * (float)(in_b / fmax(1.0, tot));
					if (sc > best_s) { best_s = sc; best = k; }
				}
				const float *win = m3 + (size_t)best * npix;
				for (int y = ry0; y < ry1; y++) for (int x = rx0; x < rx1; x++)
					w->mask[(size_t)y * w->ew + x] = sigmoidf_safe(win[(size_t)y * w->ew + x]);
				keep_connected_mask(w->mask, w->ew, w->eh, (bx0 + bx1) / 2, (by0 + by1) / 2, true, bx0, by0, bx1 - 1, by1 - 1);
				dec = true;
			}
			xfree(m3);
		}
		if (!dec) fallback_lab_object_box(w->rgb3, w->ew, w->eh, bx0, by0, bx1, by1, w->mask);
		w->sb = w->box; w->ok = true;
	} else {
		int px = iclamp((int)lroundf((float)w->px * sx), 0, w->ew - 1);
		int py = iclamp((int)lroundf((float)w->py * sy), 0, w->eh - 1);
		bool dec = false;
		if (has_sam) {
			float *m3 = xmalloc(npix * 3 * sizeof(float));
			float ious[3] = { 0 }, coords[2] = { (float)px, (float)py }, labels[1] = { 1 };
			if (m3 && plat_ai_sam_decode(key, w->ew, w->eh, coords, labels, 1, m3, ious)) {
				int best = (ious[1] > ious[0]) ? 1 : 0;
				if (ious[2] > ious[best]) best = 2;
				const float *win = m3 + (size_t)best * npix;
				for (size_t i = 0; i < npix; i++) w->mask[i] = sigmoidf_safe(win[i]);
				keep_connected_mask(w->mask, w->ew, w->eh, px, py, false, 0, 0, 0, 0);
				dec = true;
			}
			xfree(m3);
		}
		if (!dec) {
			int rad = imax(16, imin(w->ew, w->eh) / 4);
			fallback_lab_object_box(w->rgb3, w->ew, w->eh, px - rad, py - rad, px + rad, py + rad, w->mask);
		}
		w->sb = mask_nonzero_doc_bounds(w->mask, w->ew, w->eh, w->doc_w, w->doc_h);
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

bool engine_ai_bg_finish(Session *s, AiBgWork *w) {
	if (!w || !s || !s->doc || s->doc->id != w->doc_id || !w->ok || !w->mask) return false;
	Document *d = s->doc;
	bool had_sel = d->has_selection;
	Rect res = rect_make(0, 0, 0, 0);
	if (!rect_is_empty(w->sb)) {
		AiMaskCtx ctx = { w->mask, w->ew, w->eh, d->w, d->h, w->aa };
		res = sel_apply_shape(d, w->sb, ai_mask_fn, &ctx, w->op);
	} else if (w->op == SEL_NEW) {
		sel_none(d);
	}
	if (!rect_is_empty(res) || (had_sel && !d->has_selection)) {
		s->sel_changed = true;
		history_push(s, w->kind == 0 ? "Select Subject" : "Object Selection");
	}
	return true;
}

void engine_ai_bg_free(AiBgWork *w) {
	if (!w) return;
	xfree(w->rgb3);
	xfree(w->mask);
	xfree(w);
}
