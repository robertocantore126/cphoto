/* The filters' algorithms (photocraft-algo blur.rs, sharpen/exact.rs, noise.rs) on straight RGBA
 * samples. Everything is separable or a running sum, so a pass costs O(pixels) whatever the
 * radius, and the kernel and the scratch row are allocated once per call, never per tile. */
#define PC_MEM_TAG MEM_SCRATCH /* the kernels and the scratch rows of one filter call */
#include "filters.h"
#include "plat.h"
#include "trace/trace.h"
#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
#include <emmintrin.h>
#define FILT_SSE2 1
#endif

/* ---- G3: the GPU route for heavy neighbourhood filters ---- */
static int g_fgpu_override = -1;
static volatile long g_fgpu_taken;
long filter_gpu_taken(void) { return g_fgpu_taken; }
void filter_gpu_set_override(int mode) { g_fgpu_override = mode; }

bool filter_gpu_try(int kind, const FilterPass *f, int r, const float *k, float p1, float p2, int cpu_taps) {
	if (!f || !f->in || !f->out || f->w <= 0 || f->h <= 0 || g_fgpu_override == 0) return false;
	if (!cphoto_env_on("CPHOTO_GPU_FILTERS")) return false;
	uint64_t npix = (uint64_t)f->w * (uint64_t)f->h;
	if (g_fgpu_override < 0 && (npix < (1u << 20) || npix > (64u << 20) || cpu_taps < GPU_FILTER_MIN_TAPS)) return false;
	PlatGpu *g = plat_gpu_shared();
	if (!g) return false;
	PlatGpuFilterParams gp = { (PlatGpuFilterKind)kind, f->w, f->h, r, p1, p2, k };
	PC_ZONE_BEGIN("filter.gpu", CAT_CPU);
	bool ok = plat_gpu_filter(g, &gp, f->in, f->out);
	PC_ZONE_END();
	if (ok) plat_inc(&g_fgpu_taken);
	return ok;
}

const char *filter_name(FilterKind k) {
	switch (k) {
	case FILTER_GAUSSIAN_BLUR: return "Gaussian Blur";
	case FILTER_BOX_BLUR: return "Box Blur";
	case FILTER_UNSHARP_MASK: return "Unsharp Mask";
	case FILTER_ADD_NOISE: return "Add Noise";
	}
	return "";
}

/* One tap neighbourhood: 3 * 1000 + 1 for the largest radius the dialogs allow. */
#define MAX_TAPS 8193

/* blur.rs gaussian_kernel: standard deviation sigma, sampled over three of them. */
static int gauss_taps(float sigma, float *k) {
	if (!(sigma >= 0.05f)) {
		k[0] = 1.0f;
		return 0;
	}
	int r = (int)ceilf(sigma * 3.0f);
	if (2 * r + 1 > MAX_TAPS) r = (MAX_TAPS - 1) / 2;
	float s = 0.0f;
	for (int i = -r; i <= r; i++) {
		k[i + r] = expf(-(float)(i * i) / (2.0f * sigma * sigma));
		s += k[i + r];
	}
	for (int i = 0; i <= 2 * r; i++) k[i] /= s;
	return r;
}

static int sample_taps(float width, int half, float *k) {
	float s = 0.0f;
	for (int i = -half; i <= half; i++) {
		k[i + half] = expf(-(float)(i * i) / (2.0f * width * width));
		s += k[i + half];
	}
	for (int i = 0; i <= 2 * half; i++) k[i] /= s;
	return half;
}

static float taps_variance(const float *k, int r) {
	float v = 0.0f;
	for (int i = -r; i <= r; i++) v += k[i + r] * (float)(i * i);
	return v;
}

/* blur.rs gaussian_blur_kernel: below a radius of 1 the taps are sampled over a fixed half-width
 * of three, with the width that gives the kernel the variance radius squared, so a small radius
 * still blurs as much as it asks (the 3 sigma truncation is within 0.4 % from 1 up). */
static int gauss_blur_taps(float radius, float *k) {
	if (!(radius >= 0.05f && radius < 1.0f)) return gauss_taps(radius, k);
	float lo = radius, hi = radius + 1.0f;
	for (int it = 0; it < 40; it++) {
		float mid = 0.5f * (lo + hi);
		int r = sample_taps(mid, 3, k);
		if (taps_variance(k, r) < radius * radius) lo = mid;
		else hi = mid;
	}
	return sample_taps(0.5f * (lo + hi), 3, k);
}

/* A separable pass: element i of dst is the sum of src over i - r ..= i + r, the samples past an
 * edge repeating it (the source is the layer grown by the radius). Alpha is carried through, not
 * blurred. */
typedef struct {
	const float *src, *k;
	float *dst;
	int w, h, x0, x1, r;
} SepPassCtx;

static void pass_h_rows(void *ctx, int y0, int y1) {
	SepPassCtx *sp = (SepPassCtx *)ctx;
	int w = sp->w, r = sp->r;
	const float *k = sp->k;
	for (int y = y0; y < y1; y++) {
		const float *row = sp->src + (size_t)y * (size_t)w * 4;
		float *o = sp->dst + (size_t)y * (size_t)w * 4;
		for (int x = 0; x < w; x++) {
			float *d = o + (size_t)x * 4;
#ifdef FILT_SSE2
			if (x >= r && x + r < w) {
				__m128 acc = _mm_setzero_ps();
				const float *p = row + (size_t)(x - r) * 4;
				for (int i = 0; i <= 2 * r; i++, p += 4)
					acc = _mm_add_ps(acc, _mm_mul_ps(_mm_loadu_ps(p), _mm_set1_ps(k[i])));
				_mm_storeu_ps(d, acc);
				d[3] = row[(size_t)x * 4 + 3];
				continue;
			}
#endif
			float a0 = 0.0f, a1 = 0.0f, a2 = 0.0f;
			for (int i = -r; i <= r; i++) {
				int xx = x + i;
				xx = xx < 0 ? 0 : xx >= w ? w - 1 : xx;
				const float *p = row + (size_t)xx * 4;
				float wgt = k[i + r];
				a0 += p[0] * wgt;
				a1 += p[1] * wgt;
				a2 += p[2] * wgt;
			}
			d[0] = a0; d[1] = a1; d[2] = a2;
			d[3] = row[(size_t)x * 4 + 3];
		}
	}
}

static int g_filter_par_override = -1;
void filter_set_par_override(int mode) { g_filter_par_override = mode; }
bool filter_par_enabled(void) {
	if (g_filter_par_override >= 0) return g_filter_par_override != 0;
	return true;
}
typedef struct { void (*fn)(void *, int, int); void *ctx; int h, bh; } FilterRowJob;
static void filter_row_worker(void *v, int b) {
	FilterRowJob *j = v;
	int y0 = b * j->bh, y1 = imin(j->h, y0 + j->bh);
	if (y0 < y1) j->fn(j->ctx, y0, y1);
}
void filter_par_rows(int h, void (*fn)(void *ctx, int y0, int y1), void *ctx) {
	if (h <= 0) return;
	if (!filter_par_enabled() || h < 16 || par_threads() <= 1) { fn(ctx, 0, h); return; }
	int nb = imin(h, imax(par_threads() * 4, 16));
	int bh = (h + nb - 1) / nb;
	nb = (h + bh - 1) / bh;
	FilterRowJob j = { fn, ctx, h, bh };
	par_for(nb, filter_row_worker, &j);
}

static void pass_h(const float *src, float *dst, int w, int h, const float *k, int r) {
	SepPassCtx sp = { src, k, dst, w, h, 0, w, r };
	filter_par_rows(h, pass_h_rows, &sp);
}

static void pass_v_rows(void *ctx, int y0, int y1) {
	SepPassCtx *sp = (SepPassCtx *)ctx;
	int w = sp->w, h = sp->h, r = sp->r, x0 = sp->x0, x1 = sp->x1;
	const float *k = sp->k;
	size_t stride = (size_t)w * 4;
	for (int y = y0; y < y1; y++) {
		float *drow = sp->dst + (size_t)y * stride;
		const float *srow0 = sp->src + (size_t)y * stride;
		for (int x = x0; x < x1; x++) {
			size_t o = (size_t)x * 4;
			drow[o] = 0.0f; drow[o + 1] = 0.0f; drow[o + 2] = 0.0f; drow[o + 3] = srow0[o + 3];
		}
		for (int i = -r; i <= r; i++) {
			int yy = y + i;
			yy = yy < 0 ? 0 : yy >= h ? h - 1 : yy;
			const float *srow = sp->src + (size_t)yy * stride;
			float wgt = k[i + r];
#ifdef FILT_SSE2
			__m128 vw = _mm_set_ps(0.0f, wgt, wgt, wgt);
			for (int x = x0; x < x1; x++) {
				size_t o = (size_t)x * 4;
				_mm_storeu_ps(drow + o, _mm_add_ps(_mm_loadu_ps(drow + o), _mm_mul_ps(_mm_loadu_ps(srow + o), vw)));
			}
#else
			for (int x = x0; x < x1; x++) {
				size_t o = (size_t)x * 4;
				drow[o] += srow[o] * wgt;
				drow[o + 1] += srow[o + 1] * wgt;
				drow[o + 2] += srow[o + 2] * wgt;
			}
#endif
		}
	}
}

static void pass_v(const float *src, float *dst, int w, int h, int x0, int x1, const float *k, int r) {
	SepPassCtx sp = { src, k, dst, w, h, x0, x1, r };
	filter_par_rows(h, pass_v_rows, &sp);
}

/* blur.rs box_pass as running sums: O(1) per pixel with zero per-row heap allocation. */
static void box_h_rows(void *ctx, int y0, int y1) {
	SepPassCtx *sp = (SepPassCtx *)ctx;
	int w = sp->w, r = sp->r;
	size_t stride = (size_t)w * 4;
	for (int y = y0; y < y1; y++) {
		const float *row = sp->src + (size_t)y * stride;
		float *o = sp->dst + (size_t)y * stride;
		double s0 = 0.0, s1 = 0.0, s2 = 0.0;
		int hi0 = imin(r, w - 1);
		for (int x = 0; x <= hi0; x++) { s0 += row[(size_t)x * 4]; s1 += row[(size_t)x * 4 + 1]; s2 += row[(size_t)x * 4 + 2]; }
		for (int x = 0; x < w; x++) {
			int lo = imax(x - r, 0), hi = imin(x + r, w - 1);
			if (x > 0) {
				if (x + r < w) { size_t a = (size_t)(x + r) * 4; s0 += row[a]; s1 += row[a + 1]; s2 += row[a + 2]; }
				if (x - r - 1 >= 0) { size_t b = (size_t)(x - r - 1) * 4; s0 -= row[b]; s1 -= row[b + 1]; s2 -= row[b + 2]; }
			}
			float inv = 1.0f / (float)(hi - lo + 1);
			float *d = o + (size_t)x * 4;
			d[0] = (float)s0 * inv; d[1] = (float)s1 * inv; d[2] = (float)s2 * inv; d[3] = row[(size_t)x * 4 + 3];
		}
	}
}

static void box_h(const float *src, float *dst, int w, int h, int r) {
	SepPassCtx sp = { src, NULL, dst, w, h, 0, w, r };
	filter_par_rows(h, box_h_rows, &sp);
}

static _Thread_local float *t_box_pre;
static _Thread_local size_t t_box_cap;

static void box_v_strip(void *ctx, int strip) {
	SepPassCtx *sp = (SepPassCtx *)ctx;
	int w = sp->w, h = sp->h, r = sp->r;
	int sx0 = sp->x0 + strip * 32, sx1 = imin(sx0 + 32, sp->x1);
	size_t need = (size_t)(h + 1) * 3;
	bool own = need > 262144;
	float *pre = own ? xmalloc(need * sizeof(float)) : t_box_pre;
	if (!own && need > t_box_cap) {
		t_box_pre = xrealloc(t_box_pre, need * sizeof(float));
		t_box_cap = need; pre = t_box_pre;
	}
	size_t stride = (size_t)w * 4;
	for (int x = sx0; x < sx1; x++) {
		pre[0] = pre[1] = pre[2] = 0.0f;
		for (int y = 0; y < h; y++) {
			const float *p = sp->src + (size_t)y * stride + (size_t)x * 4;
			for (int c = 0; c < 3; c++) pre[(size_t)(y + 1) * 3 + c] = pre[(size_t)y * 3 + c] + p[c];
		}
		for (int y = 0; y < h; y++) {
			int lo = imax(y - r, 0), hi = imin(y + r, h - 1);
			float n = (float)(hi - lo + 1);
			float *d = sp->dst + (size_t)y * stride + (size_t)x * 4;
			const float *p = sp->src + (size_t)y * stride + (size_t)x * 4;
			for (int c = 0; c < 3; c++) d[c] = (pre[(size_t)(hi + 1) * 3 + c] - pre[(size_t)lo * 3 + c]) / n;
			d[3] = p[3];
		}
	}
	if (own) xfree(pre);
}

static void box_v(const float *src, float *dst, int w, int h, int x0, int x1, int r) {
	SepPassCtx sp = { src, NULL, dst, w, h, x0, x1, r };
	int strips = (x1 - x0 + 31) / 32;
	if (strips > 0) par_for(strips, box_v_strip, &sp);
}

/* noise.rs hash01: a deterministic hash of the document pixel, so the noise follows the pixel and
 * not the tile it arrived in. */
static float hash01(int x, int y, unsigned c, unsigned seed) {
	unsigned h = (unsigned)x * 0x8da6b343u ^ (unsigned)y * 0xd8163841u ^ c * 0xcb1ab31fu ^ seed * 0x9e3779b9u;
	h ^= h >> 16;
	h *= 0x7feb352du;
	h ^= h >> 15;
	h *= 0x846ca68bu;
	h ^= h >> 16;
	return (float)(h >> 8) / (float)(1u << 24);
}

int filter_halo(const FilterParams *p) {
	switch (p->kind) {
	case FILTER_GAUSSIAN_BLUR: return (int)ceilf(fmaxf(p->radius, 0.05f) * 3.0f);
	case FILTER_BOX_BLUR: return (int)fmaxf(p->radius, 0.0f) + 1;
	case FILTER_UNSHARP_MASK: return (int)ceilf(fmaxf(p->radius, 0.0f) * 3.0f) + 1;
	default: return 0;
	}
}

/* Gaussian Blur and Unsharp Mask share the separable Gaussian (Unsharp Mask keeps blur.rs
 * gaussian_kernel, which is not variance-matched below 1); Unsharp Mask then keeps a sample where
 * the blurred copy is within the threshold and sharpens the difference otherwise
 * (sharpen/exact.rs). */
static void gaussian_and_sharpen(const FilterParams *p, const FilterPass *f, bool sharpen) {
	float *k = xmalloc(MAX_TAPS * sizeof(float));
	int r = sharpen ? gauss_taps(p->radius, k) : gauss_blur_taps(p->radius, k);
	if (filter_gpu_try(sharpen ? GPU_FILTER_UNSHARP : GPU_FILTER_GAUSSIAN, f, r, k,
			p->amount / 100.0f, p->threshold / 255.0f, 2 * (2 * r + 1))) {
		xfree(k);
		return;
	}
	/* one row of horizontal results at a time would be better still (PhotoCraft streams rows);
	 * here the second pass writes straight into the caller's buffer, so a call costs one extra
	 * buffer the size of the region, not two */
	size_t n = (size_t)f->w * (size_t)f->h;
	float *tmp = xmalloc(n * 4 * sizeof(float));
	pass_h(f->in, tmp, f->w, f->h, k, r);
	pass_v(tmp, f->out, f->w, f->h, 0, f->w, k, r);
	if (sharpen) {
		float amount = p->amount / 100.0f, thresh = p->threshold / 255.0f;
		for (size_t i = 0; i < n; i++) {
			const float *o = f->in + i * 4;
			float *d = f->out + i * 4; /* the blurred sample, replaced in place */
			for (int c = 0; c < 3; c++) {
				float diff = o[c] - d[c];
				d[c] = fabsf(diff) + 1e-6f >= thresh ? o[c] + amount * diff : o[c];
			}
			d[3] = o[3];
		}
	}
	xfree(k);
	xfree(tmp);
}

static void box_blur(const FilterParams *p, const FilterPass *f) {
	int r = (int)lroundf(fmaxf(p->radius, 0.0f)); /* blur.rs box_widths rounds to whole pixels */
	size_t n = (size_t)f->w * (size_t)f->h;
	if (r <= 0) {
		memcpy(f->out, f->in, n * 4 * sizeof(float));
		return;
	}
	float *tmp = xmalloc(n * 4 * sizeof(float));
	box_h(f->in, tmp, f->w, f->h, r);
	box_v(tmp, f->out, f->w, f->h, 0, f->w, r);
	xfree(tmp);
}

/* noise.rs add: 100 % spans +-50 % of the range (uniform), or the same amount as about two sigma
 * (Gaussian, Box-Muller on two hashes). Monochromatic draws one sample for the three channels. */
typedef struct { const FilterParams *p; const FilterPass *f; float a; } NoiseCtx;

static void add_noise_rows(void *vctx, int y0, int y1) {
	const NoiseCtx *nc = (const NoiseCtx *)vctx;
	const FilterParams *p = nc->p;
	const FilterPass *f = nc->f;
	float a = nc->a;
	for (int y = y0; y < y1; y++) {
		for (int x = 0; x < f->w; x++) {
			size_t i = ((size_t)y * (size_t)f->w + (size_t)x) * 4;
			const float *o = f->in + i;
			float *d = f->out + i;
			if (o[3] <= 0.0f) { memcpy(d, o, 4 * sizeof(float)); continue; }
			if (p->mono) {
				float v;
				if (p->gaussian) {
					float u1 = fmaxf(hash01(f->x0 + x, f->y0 + y, 101u, p->seed), 1e-7f);
					float u2 = hash01(f->x0 + x, f->y0 + y, 102u, p->seed);
					v = sqrtf(-2.0f * logf(u1)) * cosf(6.28318530718f * u2) * a * 0.5f;
				} else {
					v = (hash01(f->x0 + x, f->y0 + y, 0u, p->seed) - 0.5f) * 2.0f * a;
				}
				d[0] = o[0] + v; d[1] = o[1] + v; d[2] = o[2] + v; d[3] = o[3];
			} else {
				for (int c = 0; c < 3; c++) {
					unsigned ch = (unsigned)c;
					float v;
					if (p->gaussian) {
						float u1 = fmaxf(hash01(f->x0 + x, f->y0 + y, ch * 2 + 101, p->seed), 1e-7f);
						float u2 = hash01(f->x0 + x, f->y0 + y, ch * 2 + 102, p->seed);
						v = sqrtf(-2.0f * logf(u1)) * cosf(6.28318530718f * u2) * a * 0.5f;
					} else {
						v = (hash01(f->x0 + x, f->y0 + y, ch, p->seed) - 0.5f) * 2.0f * a;
					}
					d[c] = o[c] + v;
				}
				d[3] = o[3];
			}
		}
	}
}

static void add_noise(const FilterParams *p, const FilterPass *f) {
	NoiseCtx nc = { p, f, fmaxf(p->amount, 0.0f) / 100.0f * 0.5f };
	filter_par_rows(f->h, add_noise_rows, &nc);
}

void filter_apply(const FilterParams *p, const FilterPass *f) {
	if (!p || !f || !f->in || !f->out || f->w <= 0 || f->h <= 0 || f->rw <= 0 || f->rh <= 0) return;
	/* the kernels work on the whole buffer, the rectangle is what the caller keeps */
	FilterPass all = *f;
	switch (p->kind) {
	case FILTER_GAUSSIAN_BLUR: gaussian_and_sharpen(p, &all, false); break;
	case FILTER_UNSHARP_MASK: gaussian_and_sharpen(p, &all, true); break;
	case FILTER_BOX_BLUR: box_blur(p, &all); break;
	case FILTER_ADD_NOISE: add_noise(p, &all); break;
	}
}
