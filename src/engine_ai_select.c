/* AI Object Selection (SAM 2.1 small, or EfficientSAM ViT-T without it) and Select Subject (BiRefNet-Lite) with CPU Lab
 * colour-object segmentation fallback when ONNX Runtime or models are unavailable. */
#define PC_MEM_TAG MEM_DOC
#include "engine.h"
#include "engine_ai_mask.h"
#include "job.h"
#include "trace/alloc.h"
#include "compose.h"
#include "plat.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* An object may run past the box drawn around it by this part of the box; Photoshop finishes it too. */
#ifndef AI_BOX_ROOM
#define AI_BOX_ROOM 0.10f
#endif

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
	for (size_t i = 0; i < n; i += 8) { /* the whole model input, 12 MB, is hashed on every click */
		uint64_t v = 0;
		memcpy(&v, p + i, n - i < 8 ? n - i : 8);
		h = (h ^ v) * 0x9E3779B97F4A7C15ULL;
		h ^= h >> 32;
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

typedef struct { const float *strip; float *out; Rect roi, lb; int dw, dh, sy0, sy1, read_y1, dy0; } LayerRows;

/* One output row of render_active_layer_rgb, bilinear from the strip that holds it. */
static void layer_row(void *vctx, int i) {
	const LayerRows *c = (const LayerRows *)vctx;
	Rect roi = c->roi, lb = c->lb;
	int rw = rect_w(roi), lw = rect_w(lb), dy = c->dy0 + i;
	float fy = (float)roi.y0 + ((float)dy + 0.5f) * (float)rect_h(roi) / (float)c->dh - 0.5f;
	int iy0 = iclamp((int)floorf(fy), roi.y0, roi.y1 - 1);
	if (iy0 < c->sy0 || iy0 >= c->sy1) return;
	int iy1 = imin(iy0 + 1, c->read_y1 - 1);
	float wy = fclamp(fy - (float)iy0, 0.0f, 1.0f);
	const float *r0 = c->strip + (size_t)(iy0 - c->sy0) * (size_t)lw * 4;
	const float *r1 = c->strip + (size_t)(iy1 - c->sy0) * (size_t)lw * 4;
	for (int dx = 0; dx < c->dw; dx++) {
		float fx = (float)roi.x0 + ((float)dx + 0.5f) * (float)rw / (float)c->dw - 0.5f;
		int ix0 = iclamp((int)floorf(fx), roi.x0, roi.x1 - 1);
		if (ix0 < lb.x0 || ix0 >= lb.x1) continue;
		int ix1 = imin(ix0 + 1, lb.x1 - 1);
		float wx = fclamp(fx - (float)ix0, 0.0f, 1.0f);
		const float *p00 = r0 + (size_t)(ix0 - lb.x0) * 4, *p10 = r0 + (size_t)(ix1 - lb.x0) * 4;
		const float *p01 = r1 + (size_t)(ix0 - lb.x0) * 4, *p11 = r1 + (size_t)(ix1 - lb.x0) * 4;
		float a00 = fclamp(p00[3], 0.0f, 1.0f), a10 = fclamp(p10[3], 0.0f, 1.0f), a01 = fclamp(p01[3], 0.0f, 1.0f), a11 = fclamp(p11[3], 0.0f, 1.0f);
		float *o = c->out + ((size_t)dy * (size_t)c->dw + (size_t)dx) * 3;
		for (int k = 0; k < 3; k++) {
			float c00 = p00[k] * a00 + (1.0f - a00), c10 = p10[k] * a10 + (1.0f - a10);
			float c01 = p01[k] * a01 + (1.0f - a01), c11 = p11[k] * a11 + (1.0f - a11);
			o[k] = fclamp((c00 + (c10 - c00) * wx) * (1.0f - wy) + (c01 + (c11 - c01) * wx) * wy, 0.0f, 1.0f);
		}
	}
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
		/* the output rows that can fall in this strip, one to spare on both sides: layer_row checks */
		int dy0 = iclamp((int)((double)(sy0 - roi.y0) * dh / rh) - 1, 0, dh), dy1 = iclamp((int)((double)(sy1 - roi.y0 + 1) * dh / rh) + 2, 0, dh);
		if (dy1 <= dy0) continue;
		surface_read_rgba_region(&l->pixels, rect_make(lb.x0 - l->ox, sy0 - l->oy, lb.x1 - l->ox, read_y1 - l->oy), strip);
		LayerRows c = { strip, out_rgb3, roi, lb, dw, dh, sy0, sy1, read_y1, dy0 };
		par_for(dy1 - dy0, layer_row, &c);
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
			ai_mask_from_logits(logits, w->ew, w->eh, w->rgb3, w->ew, w->eh, rect_make(0, 0, w->cw, w->ch), AI_KEEP_ALL, rect_make(0, 0, 0, 0), 0, 0, w->mask);
			w->sb = mask_nonzero_doc_bounds(w->mask, w->cw, w->ch, w->ew, w->roi);
			w->ok = true;
		}
		xfree(logits);
		xfree(nchw);
	}
	if (!w->ok) {
		ai_colour_object(w->rgb3, w->ew, w->eh, 0, 0, w->ew, w->eh, w->mask);
		w->sb = w->roi;
		w->ok = true;
	}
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
			/* the box as drawn, a little larger and a little smaller: a box is a rough gesture, and the
			 * answers' average does not jump when it moves by a few pixels */
			float dx = 0.06f * (float)(bx1 - bx0), dy = 0.06f * (float)(by1 - by0), b[12];
			for (int i = 0; i < 3; i++) {
				float g = i == 0 ? 0.0f : i == 1 ? 1.0f : -1.0f;
				b[i * 4 + 0] = fmax2(0.0f, (float)bx0 - g * dx); b[i * 4 + 1] = fmax2(0.0f, (float)by0 - g * dy);
				b[i * 4 + 2] = fmin2((float)(w->cw - 1), (float)(bx1 - 1) + g * dx); b[i * 4 + 3] = fmin2((float)(w->ch - 1), (float)(by1 - 1) + g * dy);
			}
			PlatSamMasks m = { 0 };
			if (plat_ai_sam_decode(key, w->ew, w->eh, b, 3, NULL, &m)) {
				float kx = (float)m.w / (float)w->ew, ky = (float)m.h / (float)w->eh, mb[4] = { bx0 * kx, by0 * ky, bx1 * kx, by1 * ky };
				float *lo = xmalloc((size_t)m.w * m.h * sizeof(float));
				ai_pick_box(&m, mb, lo);
				int tx = imax(4, (int)(AI_BOX_ROOM * (float)(bx1 - bx0))), ty = imax(4, (int)(AI_BOX_ROOM * (float)(by1 - by0)));
				Rect box = rect_make(bx0, by0, bx1, by1), room = rect_isect(rect_make(bx0 - tx, by0 - ty, bx1 + tx, by1 + ty), rect_make(0, 0, w->cw, w->ch));
				ai_mask_from_logits(lo, m.w, m.h, w->rgb3, w->ew, w->eh, room, AI_KEEP_BOX, box, 0, 0, w->mask);
				xfree(lo);
				dec = true;
			}
			xfree(m.m);
		}
		if (!dec) ai_colour_object(w->rgb3, w->ew, w->eh, bx0, by0, bx1, by1, w->mask);
		w->sb = mask_nonzero_doc_bounds(w->mask, w->cw, w->ch, w->ew, w->roi);
		w->ok = true;
	} else {
		int px = iclamp((int)floorf(((float)(w->px - w->roi.x0) + 0.5f) * sx), 0, w->cw - 1);
		int py = iclamp((int)floorf(((float)(w->py - w->roi.y0) + 0.5f) * sy), 0, w->ch - 1);
		bool dec = false;
		if (has_sam) {
			float pt[2] = { (float)px, (float)py };
			PlatSamMasks m = { 0 };
			if (plat_ai_sam_decode(key, w->ew, w->eh, NULL, 0, pt, &m)) {
				int k = ai_pick_point(&m, px * m.w / w->ew, py * m.h / w->eh);
				ai_mask_from_logits(m.m + (size_t)k * m.w * m.h, m.w, m.h, w->rgb3, w->ew, w->eh, rect_make(0, 0, w->cw, w->ch),
				                    AI_KEEP_CLICK, rect_make(0, 0, 0, 0), px, py, w->mask);
				dec = true;
			}
			xfree(m.m);
		}
		if (!dec) {
			int rad = imax(16, imin(w->ew, w->eh) / 4);
			ai_colour_object(w->rgb3, w->ew, w->eh, px - rad, py - rad, px + rad, py + rad, w->mask);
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
