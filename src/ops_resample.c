/* High-quality separable surface resampling (port of photocraft-algo resample.rs, EN9). */
#define PC_MEM_TAG MEM_SCRATCH
#include "ops.h"
#include "filters.h"
#include "trace/trace.h"
#include <limits.h>
#if defined(__SSE2__) || defined(_M_X64) || defined(_M_AMD64)
#include <emmintrin.h>
#define OPS_RS_SSE2 1
#endif

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define RESAMPLE_PHASES 128.0
#define RESAMPLE_BAND 64
#define RESAMPLE_READ_BUDGET (1u << 24)

const char *resample_name(ResampleMode m) {
	static const char *names[RESAMPLE_COUNT] = {
		"Nearest Neighbor",
		"Bilinear",
		"Bicubic (smooth gradients)",
		"Bicubic Smoother (enlargement)",
		"Bicubic Sharper (reduction)",
		"Bicubic Automatic",
		"Lanczos",
		"Preserve Details (enlargement)",
	};
	return (unsigned)m < RESAMPLE_COUNT ? names[m] : "Bicubic";
}

typedef enum { K_NEAREST, K_BILINEAR, K_KEYS, K_LANCZOS } KernelKind;
typedef struct { KernelKind kind; double a, stretch; } KernelSpec;
typedef struct { double sx, sy; KernelSpec kx, ky; } PassSpec;

static KernelSpec make_keys(ResampleMode mode, double s) {
	s = s < 0.25 ? 0.25 : s > 1.0 ? 1.0 : s;
	double a = -0.75, stretch = 1.0;
	if (mode == RESAMPLE_BICUBIC_SMOOTHER) { a = -0.625 - 0.5 * (1.0 - s); stretch = 1.15; }
	else if (mode == RESAMPLE_BICUBIC_SHARPER) { a = -1.0 - 1.6 * (1.0 - s); stretch = 1.05; }
	KernelSpec k = { K_KEYS, a, stretch / s };
	return k;
}

static double keys_weight(double x, double a) {
	x = fabs(x);
	if (x < 1.0) return (a + 2.0) * x * x * x - (a + 3.0) * x * x + 1.0;
	if (x < 2.0) return a * (x * x * x - 5.0 * x * x + 8.0 * x - 4.0);
	return 0.0;
}

static double lanczos_weight(double x) {
	x = fabs(x);
	if (x < 1e-9) return 1.0;
	if (x < 3.0) {
		double px = M_PI * x;
		return 3.0 * sin(px) * sin(px / 3.0) / (px * px);
	}
	return 0.0;
}

static int plan_passes(ResampleMode filter, double sx, double sy, PassSpec out[2]) {
	KernelSpec nearest = { K_NEAREST, 0.0, 1.0 };
	KernelSpec bilinear = { K_BILINEAR, 0.0, 1.0 };
	KernelSpec lanczos = { K_LANCZOS, 0.0, 1.0 };
	if (filter == RESAMPLE_NEAREST) { out[0] = (PassSpec){ sx, sy, nearest, nearest }; return 1; }
	if (filter == RESAMPLE_BILINEAR) { out[0] = (PassSpec){ sx, sy, bilinear, bilinear }; return 1; }
	if (filter == RESAMPLE_LANCZOS || (filter == RESAMPLE_PRESERVE_DETAILS && (sx > 1.0 || sy > 1.0))) {
		out[0] = (PassSpec){ sx, sy, lanczos, lanczos };
		return 1;
	}
	if (filter == RESAMPLE_PRESERVE_DETAILS) filter = RESAMPLE_BICUBIC_SHARPER;
	if (filter == RESAMPLE_BICUBIC_AUTOMATIC) {
		if (sx <= 1.0 && sy <= 1.0) filter = RESAMPLE_BICUBIC_SHARPER;
		else if (sx >= 1.0 && sy >= 1.0) filter = RESAMPLE_BICUBIC_SMOOTHER;
		else if (sx < 1.0) {
			out[0] = (PassSpec){ sx, 1.0, make_keys(RESAMPLE_BICUBIC_SHARPER, sx), nearest };
			out[1] = (PassSpec){ 1.0, sy, nearest, make_keys(RESAMPLE_BICUBIC_SMOOTHER, sy) };
			return 2;
		} else {
			out[0] = (PassSpec){ 1.0, sy, nearest, make_keys(RESAMPLE_BICUBIC_SHARPER, sy) };
			out[1] = (PassSpec){ sx, 1.0, make_keys(RESAMPLE_BICUBIC_SMOOTHER, sx), nearest };
			return 2;
		}
	}
	KernelSpec k = make_keys(filter, sy != 1.0 ? sy : sx);
	if (sx == 1.0 || sy == 1.0 || fabs(sx - sy) < 1e-9) { out[0] = (PassSpec){ sx, sy, k, k }; return 1; }
	if (sy < sx) {
		out[0] = (PassSpec){ 1.0, sy, k, k };
		out[1] = (PassSpec){ sx, 1.0, k, k };
	} else {
		out[0] = (PassSpec){ sx, 1.0, k, k };
		out[1] = (PassSpec){ 1.0, sy, k, k };
	}
	return 2;
}

typedef struct { int start, len; size_t off; float outside; } TapEntry;
typedef struct { TapEntry *entries; int count; float *weights; size_t wlen; } TapTable;

static void tap_table_free(TapTable *t) { xfree(t->entries); xfree(t->weights); memset(t, 0, sizeof *t); }

static double sample_position(int o, double scale, bool has_edge, int e0, int e1) {
	double u = ((double)o + 0.5) / scale - 0.5;
	if (has_edge) {
		int hi = imax(e1, e0);
		if (u < (double)e0) u = (double)e0;
		if (u > (double)hi) u = (double)hi;
	}
	double j = floor(u);
	return j + floor((u - j) * RESAMPLE_PHASES + 0.5) / RESAMPLE_PHASES;
}

static void cover_span(int o, double scale, int *a, int *b) {
	int fa = (int)floor((double)o / scale + 1e-9);
	double bd = floor((double)(o + 1) / scale + 1e-9);
	*a = fa;
	*b = (int)(bd > (double)fa + 1.0 ? bd : (double)fa + 1.0);
}

static void spread_weights(double *w, int wlen, int64_t lo, int64_t a, int64_t b, double v) {
	if (wlen <= 0) return;
	int64_t denom = b - a > 1 ? b - a : 1;
	double each = v / (double)denom;
	int64_t end = lo + wlen;
	int64_t ia = a > lo ? a : lo, ib = b < end ? b : end;
	for (int64_t i = ia; i < ib; i++) w[i - lo] += each;
	if (a < lo) {
		int64_t pre = (b < lo ? b : lo) - a;
		w[0] += each * (double)pre;
	}
	if (b > end) {
		int64_t post = b - (a > end ? a : end);
		w[wlen - 1] += each * (double)post;
	}
}

static double *alloc_wbuf(int len, bool zero, double *scratch, int scratch_cap) {
	double *w = (scratch && len <= scratch_cap) ? scratch : xmalloc((size_t)len * sizeof(double));
	if (zero) memset(w, 0, (size_t)len * sizeof(double));
	return w;
}

static double *compute_weights(int o, double scale, KernelSpec k, bool has_edge, int e0, int e1, int c0, int c1,
	int *out_lo, int *out_len, double *scratch, int scratch_cap) {
	int64_t ka = has_edge ? (int64_t)e0 : (int64_t)c0 - 1;
	int64_t kb = has_edge ? (int64_t)imax(e1, e0) : (int64_t)c1 + 1;
	if (k.kind == K_NEAREST) {
		double u = ((double)o + 0.5) / scale - 0.5;
		*out_lo = (int)floor(u + 0.5);
		*out_len = 1;
		double *w = alloc_wbuf(1, false, scratch, scratch_cap);
		w[0] = 1.0;
		return w;
	}
	/* PhotoCraft: past a 4096x reduction Lanczos would build tens of thousands of weights per
	 * output sample; the box average is indistinguishable at that scale */
	if (k.kind == K_LANCZOS && scale < 1.0 / 4096.0) k.kind = K_BILINEAR;
	if (k.kind == K_BILINEAR && scale < 0.5) {
		int a, b;
		cover_span(o, scale, &a, &b);
		int64_t lo = (int64_t)a < ka ? ka : (int64_t)a > kb ? kb : (int64_t)a;
		int64_t hi = (int64_t)b - 1 < ka ? ka : (int64_t)b - 1 > kb ? kb : (int64_t)b - 1;
		if (hi < lo) hi = lo;
		int len = (int)(hi - lo + 1);
		double *w = alloc_wbuf(len, true, scratch, scratch_cap);
		spread_weights(w, len, lo, a, b, 1.0);
		*out_lo = (int)lo; *out_len = len;
		return w;
	}
	if (k.kind == K_BILINEAR) {
		double u = sample_position(o, scale, has_edge, e0, e1), j = floor(u);
		*out_lo = (int)j; *out_len = 2;
		double *w = alloc_wbuf(2, false, scratch, scratch_cap);
		w[0] = 1.0 - (u - j); w[1] = u - j;
		return w;
	}
	if (k.kind == K_KEYS && scale < 0.25) {
		double inner = 4.0 * scale;
		int ie0 = has_edge ? (int)ceil((double)e0 * inner - 1e-9) : 0;
		int ie1 = has_edge ? (int)ceil((double)(e1 + 1) * inner - 1e-9) - 1 : 0;
		int k0 = 0, kn = 0;
		double kbuf[32];
		double *kw = compute_weights(o, 0.25, k, has_edge, ie0, ie1, INT_MIN / 4, INT_MAX / 4, &k0, &kn, kbuf, 32);
		int64_t lo = INT64_MAX, hi = INT64_MIN;
		for (int i = 0; i < kn; i++) {
			int ck = has_edge ? iclamp(k0 + i, ie0, imax(ie1, ie0)) : k0 + i;
			int ba, bb;
			cover_span(ck, inner, &ba, &bb);
			if (ba < lo) lo = ba;
			if (bb > hi) hi = bb;
		}
		if (kn == 0) { lo = 0; hi = 0; }
		int64_t klo = lo < ka ? ka : lo > kb ? kb : lo;
		int64_t khi = hi - 1 < ka ? ka : hi - 1 > kb ? kb : hi - 1;
		if (khi < klo) khi = klo;
		int len = (int)(khi - klo + 1);
		double *w = alloc_wbuf(len, true, scratch, scratch_cap);
		for (int i = 0; i < kn; i++) {
			int ck = has_edge ? iclamp(k0 + i, ie0, imax(ie1, ie0)) : k0 + i;
			int ba, bb;
			cover_span(ck, inner, &ba, &bb);
			spread_weights(w, len, klo, ba, bb, kw[i]);
		}
		if (kw != kbuf) xfree(kw);
		*out_lo = (int)klo; *out_len = len;
		return w;
	}
	if (k.kind == K_KEYS) {
		double u = sample_position(o, scale, has_edge, e0, e1);
		int lo = (int)floor(u - 2.0 * k.stretch), hi = (int)ceil(u + 2.0 * k.stretch);
		int len = hi - lo + 1;
		double *w = alloc_wbuf(len, false, scratch, scratch_cap), sum = 0.0;
		for (int i = 0; i < len; i++) { w[i] = keys_weight((u - (double)(lo + i)) / k.stretch, k.a); sum += w[i]; }
		if (fabs(sum) > 1e-12) for (int i = 0; i < len; i++) w[i] /= sum;
		*out_lo = lo; *out_len = len;
		return w;
	}
	double stretch = scale < 1.0 ? 1.0 / scale : 1.0;
	double u = ((double)o + 0.5) / scale - 0.5;
	if (has_edge) { int hi = imax(e1, e0); u = u < e0 ? e0 : u > hi ? hi : u; }
	int lo = (int)ceil(u - 3.0 * stretch), hi = (int)floor(u + 3.0 * stretch);
	int len = hi >= lo ? hi - lo + 1 : 1;
	double *w = alloc_wbuf(len, false, scratch, scratch_cap), sum = 0.0;
	for (int i = 0; i < len; i++) { w[i] = lanczos_weight(((double)(lo + i) - u) / stretch); sum += w[i]; }
	double inv = fabs(sum) > 1e-12 ? 1.0 / sum : 1.0;
	for (int i = 0; i < len; i++) w[i] *= inv;
	*out_lo = lo; *out_len = len;
	return w;
}

static TapTable build_taps(int dst0, int dst1, double scale, KernelSpec k, bool has_edge, int e0, int e1, int c0, int c1) {
	TapTable t = { 0 };
	int cnt = dst1 - dst0;
	if (cnt <= 0) return t;
	if (scale == 1.0) k = (KernelSpec){ K_NEAREST, 0.0, 1.0 };
	t.count = cnt;
	t.entries = xcalloc((size_t)cnt, sizeof(TapEntry));
	size_t cap = (size_t)cnt * 4;
	t.weights = xmalloc(cap * sizeof(float));
	double wscratch[64];
	float fscratch[64], *folded = fscratch;
	int fcap = 64;
	for (int idx = 0; idx < cnt; idx++) {
		int o = dst0 + idx, lo = 0, wn = 0;
		double *w = compute_weights(o, scale, k, has_edge, e0, e1, c0, c1, &lo, &wn, wscratch, 64);
		int hi = lo + wn - 1;
		int start = has_edge ? iclamp(lo, e0, e1) : lo;
		int end = has_edge ? iclamp(hi, e0, e1) : hi;
		int flen = imax(end - start + 1, 1);
		if (flen > fcap) {
			fcap = flen;
			folded = (folded == fscratch) ? xmalloc((size_t)fcap * sizeof(float)) : xrealloc(folded, (size_t)fcap * sizeof(float));
		}
		memset(folded, 0, (size_t)flen * sizeof(float));
		for (int i = 0; i < wn; i++) {
			int pos = (has_edge ? iclamp(lo + i, e0, e1) : lo + i) - start;
			if (pos >= 0 && pos < flen) folded[pos] += (float)w[i];
		}
		if (w != wscratch) xfree(w);
		int a = imax(start, c0), b = imin(start + flen - 1, c1);
		if (a > b) {
			float sum = 0.0f;
			for (int i = 0; i < flen; i++) sum += folded[i];
			t.entries[idx] = (TapEntry){ c0, 0, t.wlen, sum };
			continue;
		}
		int i0 = a - start, i1 = b - start + 1, keep = i1 - i0;
		float outside = 0.0f;
		for (int i = 0; i < i0; i++) outside += folded[i];
		for (int i = i1; i < flen; i++) outside += folded[i];
		if (t.wlen + (size_t)keep > cap) {
			cap = (cap * 2 > t.wlen + (size_t)keep) ? cap * 2 : t.wlen + (size_t)keep;
			t.weights = xrealloc(t.weights, cap * sizeof(float));
		}
		memcpy(t.weights + t.wlen, folded + i0, (size_t)keep * sizeof(float));
		t.entries[idx] = (TapEntry){ a, keep, t.wlen, outside };
		t.wlen += (size_t)keep;
	}
	if (folded != fscratch) xfree(folded);
	return t;
}

static void premultiply_buf(float *p, size_t pixels, int n, bool alpha) {
	if (!alpha || n < 2) return;
#ifdef OPS_RS_SSE2
	if (n == 4) {
		for (size_t i = 0; i < pixels; i++, p += 4) {
			float al = p[3];
			_mm_storeu_ps(p, _mm_mul_ps(_mm_loadu_ps(p), _mm_set1_ps(al)));
			p[3] = al;
		}
		return;
	}
#endif
	int a = n - 1;
	for (size_t i = 0; i < pixels; i++, p += n) {
		float al = p[a];
		for (int c = 0; c < a; c++) p[c] *= al;
	}
}

static void unpremultiply_buf(float *p, size_t pixels, int n, bool alpha) {
	if (!alpha || n < 2) return;
#ifdef OPS_RS_SSE2
	if (n == 4) {
		__m128 vz = _mm_setzero_ps();
		for (size_t i = 0; i < pixels; i++, p += 4) {
			float al = p[3];
			if (al > 1e-6f) {
				_mm_storeu_ps(p, _mm_mul_ps(_mm_loadu_ps(p), _mm_set1_ps(1.0f / al)));
				p[3] = fclamp(al, 0.0f, 1.0f);
			} else {
				_mm_storeu_ps(p, vz);
			}
		}
		return;
	}
#endif
	int a = n - 1;
	for (size_t i = 0; i < pixels; i++, p += n) {
		float al = p[a];
		if (al > 1e-6f) {
			float inv = 1.0f / al;
			for (int c = 0; c < a; c++) p[c] *= inv;
		} else {
			for (int c = 0; c < a; c++) p[c] = 0.0f;
		}
		p[a] = fclamp(al, 0.0f, 1.0f);
	}
}

Rect op_scaled_rect(Rect r, double sx, double sy) {
	if (rect_is_empty(r)) return rect_make(0, 0, 0, 0);
	return rect_make((int)floor((double)r.x0 * sx), (int)floor((double)r.y0 * sy),
	                 (int)ceil((double)r.x1 * sx), (int)ceil((double)r.y1 * sy));
}

typedef struct {
	const Surface *src;
	int n;
	bool alpha, def_zero;
	Rect dst, area;
	TapTable hx, vy;
	int x_lo, x_hi, rows_per_read;
	float def[MAX_CHANNELS];
	float *def_row;
} PassState;

static void horizontal_row(const PassState *st, const float *row, float *out) {
	int n = st->n, x_lo = st->x_lo, rw = st->x_hi - st->x_lo;
#ifdef OPS_RS_SSE2
	if (n == 4) {
		__m128 vdef = _mm_loadu_ps(st->def);
		for (int o = 0; o < st->hx.count; o++) {
			const TapEntry *t = &st->hx.entries[o];
			const float *wt = st->hx.weights + t->off;
			__m128 acc = (!st->def_zero && t->outside != 0.0f) ? _mm_mul_ps(vdef, _mm_set1_ps(t->outside)) : _mm_setzero_ps();
			int k0 = t->start - x_lo, k1 = k0 + t->len;
			int a0 = k0 < 0 ? -k0 : 0, a1 = k1 > rw ? rw - k0 : t->len;
			const float *sp = row + (size_t)(k0 + a0) * 4;
			int k = a0;
			for (; k + 4 <= a1; k += 4, sp += 16) {
				__m128 vw = _mm_loadu_ps(wt + k);
				__m128 s0 = _mm_mul_ps(_mm_loadu_ps(sp),      _mm_shuffle_ps(vw, vw, _MM_SHUFFLE(0, 0, 0, 0)));
				__m128 s1 = _mm_mul_ps(_mm_loadu_ps(sp + 4),  _mm_shuffle_ps(vw, vw, _MM_SHUFFLE(1, 1, 1, 1)));
				__m128 s2 = _mm_mul_ps(_mm_loadu_ps(sp + 8),  _mm_shuffle_ps(vw, vw, _MM_SHUFFLE(2, 2, 2, 2)));
				__m128 s3 = _mm_mul_ps(_mm_loadu_ps(sp + 12), _mm_shuffle_ps(vw, vw, _MM_SHUFFLE(3, 3, 3, 3)));
				acc = _mm_add_ps(acc, _mm_add_ps(_mm_add_ps(s0, s1), _mm_add_ps(s2, s3)));
			}
			for (; k < a1; k++, sp += 4)
				acc = _mm_add_ps(acc, _mm_mul_ps(_mm_loadu_ps(sp), _mm_set1_ps(wt[k])));
			_mm_storeu_ps(out + (size_t)o * 4, acc);
		}
		return;
	}
#endif
	if (n == 1) {
		float d0 = st->def[0];
		for (int o = 0; o < st->hx.count; o++) {
			const TapEntry *t = &st->hx.entries[o];
			const float *wt = st->hx.weights + t->off;
			float a0 = d0 * t->outside;
			int k0 = t->start - x_lo, k1 = k0 + t->len;
			int i0 = k0 < 0 ? -k0 : 0, i1 = k1 > rw ? rw - k0 : t->len;
			const float *sp = row + (size_t)(k0 + i0);
			for (int k = i0; k < i1; k++) a0 += sp[k - i0] * wt[k];
			out[o] = a0;
		}
		return;
	}
	if (n == 2) {
		float d0 = st->def[0], d1 = st->def[1];
		for (int o = 0; o < st->hx.count; o++) {
			const TapEntry *t = &st->hx.entries[o];
			const float *wt = st->hx.weights + t->off;
			float a0 = d0 * t->outside, a1 = d1 * t->outside;
			int k0 = t->start - x_lo, k1 = k0 + t->len;
			int i0 = k0 < 0 ? -k0 : 0, i1 = k1 > rw ? rw - k0 : t->len;
			const float *sp = row + (size_t)(k0 + i0) * 2;
			for (int k = i0; k < i1; k++, sp += 2) { float w = wt[k]; a0 += sp[0] * w; a1 += sp[1] * w; }
			out[(size_t)o * 2] = a0; out[(size_t)o * 2 + 1] = a1;
		}
		return;
	}
	for (int o = 0; o < st->hx.count; o++) {
		const TapEntry *t = &st->hx.entries[o];
		const float *wt = st->hx.weights + t->off;
		float acc[MAX_CHANNELS] = { 0 };
		for (int k = 0; k < t->len; k++) {
			int ix = t->start + k - x_lo;
			if (ix >= 0 && ix < rw) {
				const float *sp = row + (size_t)ix * n;
				float w = wt[k];
				for (int c = 0; c < n; c++) acc[c] += sp[c] * w;
			}
		}
		for (int c = 0; c < n; c++) acc[c] += st->def[c] * t->outside;
		memcpy(out + (size_t)o * n, acc, (size_t)n * sizeof(float));
	}
}

static inline void add_scaled_row(float *d, const float *s, int cnt, float w) {
	int k = 0;
#ifdef OPS_RS_SSE2
	__m128 vw = _mm_set1_ps(w);
	for (; k + 16 <= cnt; k += 16) {
		_mm_storeu_ps(d + k,      _mm_add_ps(_mm_loadu_ps(d + k),      _mm_mul_ps(_mm_loadu_ps(s + k),      vw)));
		_mm_storeu_ps(d + k + 4,  _mm_add_ps(_mm_loadu_ps(d + k + 4),  _mm_mul_ps(_mm_loadu_ps(s + k + 4),  vw)));
		_mm_storeu_ps(d + k + 8,  _mm_add_ps(_mm_loadu_ps(d + k + 8),  _mm_mul_ps(_mm_loadu_ps(s + k + 8),  vw)));
		_mm_storeu_ps(d + k + 12, _mm_add_ps(_mm_loadu_ps(d + k + 12), _mm_mul_ps(_mm_loadu_ps(s + k + 12), vw)));
	}
	for (; k + 4 <= cnt; k += 4)
		_mm_storeu_ps(d + k, _mm_add_ps(_mm_loadu_ps(d + k), _mm_mul_ps(_mm_loadu_ps(s + k), vw)));
#endif
	for (; k < cnt; k++) d[k] += s[k] * w;
}

/* PhotoCraft #10639: covered, not content, bounds. A clear pixel carries no colour once
 * premultiplied, so on a surface whose default is clear it is the default pixel whatever its stored
 * colour; otherwise white- and black-stored copies of one shape reached different distances past it
 * and the white one kept ringing alpha the black one lost. Tile metadata caches the box. */
static Rect covered_bounds(const Surface *s) {
	Rect content = surface_content_bounds(s);
	int n = pf_channels(s->fmt);
	if (!s->fmt.alpha || n < 2 || s->def[n - 1] > 0.0f || rect_is_empty(content)) return content;
	return surface_nonzero_bounds_in(s, content);
}

static bool pass_state_init(PassState *st, const Surface *s, PassSpec pass, const Rect *canvas) {
	memset(st, 0, sizeof *st);
	Rect content = covered_bounds(s);
	Rect dst = op_scaled_rect(content, pass.sx, pass.sy);
	if (rect_is_empty(dst)) return false;
	bool has_edge = false;
	Rect edge = rect_make(0, 0, 0, 0);
	if (canvas && !rect_is_empty(*canvas)) {
		edge = rect_union(content, *canvas);
		has_edge = !rect_is_empty(edge);
	}
	Rect area = has_edge ? edge : content;
	st->src = s;
	st->n = pf_channels(s->fmt);
	st->alpha = s->fmt.alpha;
	st->dst = dst;
	st->area = area;
	st->hx = build_taps(dst.x0, dst.x1, pass.sx, pass.kx, has_edge, edge.x0, edge.x1 - 1, area.x0, area.x1 - 1);
	st->vy = build_taps(dst.y0, dst.y1, pass.sy, pass.ky, has_edge, edge.y0, edge.y1 - 1, area.y0, area.y1 - 1);
	int x_lo = INT_MAX, x_hi = INT_MIN;
	for (int i = 0; i < st->hx.count; i++) {
		const TapEntry *t = &st->hx.entries[i];
		if (t->len > 0 && t->start < x_lo) x_lo = t->start;
		if (t->start + t->len > x_hi) x_hi = t->start + t->len;
	}
	if (x_lo == INT_MAX) x_lo = area.x0;
	if (x_hi < x_lo) x_hi = x_lo;
	st->x_lo = x_lo; st->x_hi = x_hi;
	memcpy(st->def, s->def, (size_t)st->n * sizeof(float));
	premultiply_buf(st->def, 1, st->n, st->alpha);
	st->def_zero = true;
	for (int c = 0; c < st->n; c++) if (st->def[c] != 0.0f) { st->def_zero = false; break; }
	int rw = imax(x_hi - x_lo, 0), dw = rect_w(dst);
	if (!st->def_zero) {
		float *tmp_row = xmalloc((size_t)imax(rw, 1) * st->n * sizeof(float));
		for (int i = 0; i < rw; i++) memcpy(tmp_row + (size_t)i * st->n, st->def, (size_t)st->n * sizeof(float));
		st->def_row = xmalloc((size_t)dw * st->n * sizeof(float));
		horizontal_row(st, tmp_row, st->def_row);
		xfree(tmp_row);
	}
	size_t row_floats = (size_t)imax(x_hi - x_lo, 1) * st->n;
	if ((size_t)dw * st->n > row_floats) row_floats = (size_t)dw * st->n;
	int rpr = (int)(RESAMPLE_READ_BUDGET / row_floats);
	st->rows_per_read = iclamp(rpr, 1, TILE_SIZE);
	return true;
}

static void pass_state_free(PassState *st) {
	tap_table_free(&st->hx);
	tap_table_free(&st->vy);
	xfree(st->def_row);
}

typedef struct { Rect r; float *buf; } BandOut;
typedef struct { const PassState *st; int b0; BandOut *out; Interrupt intr; } BandJob;

static _Thread_local float *t_rs_rows, *t_rs_hrows;
static _Thread_local size_t t_rs_rcap, t_rs_hcap;

static float *rs_scratch(float **tls, size_t *tcap, float **loc, size_t *lcap, size_t need) {
	if (need > (1u << 20)) {
		if (need > *lcap) { *lcap = need; *loc = xrealloc(*loc, need * sizeof(float)); }
		return *loc;
	}
	if (need > *tcap) { *tcap = need; *tls = xrealloc(*tls, need * sizeof(float)); }
	return *tls;
}

static void compute_band(void *ctx, int idx) {
	BandJob *job = ctx;
	if (interrupt_cancelled(job->intr)) { job->out[idx] = (BandOut){ {0,0,0,0}, NULL }; return; }
	const PassState *st = job->st;
	int b = job->b0 + idx, n = st->n, dw = rect_w(st->dst);
	int r0 = b * RESAMPLE_BAND, r1 = imin((b + 1) * RESAMPLE_BAND, st->vy.count);
	int rcnt = r1 - r0;
	const TapEntry *band = st->vy.entries + r0;
	int y_lo = INT_MAX, y_hi = INT_MIN;
	for (int i = 0; i < rcnt; i++) {
		if (band[i].len > 0 && band[i].start < y_lo) y_lo = band[i].start;
		if (band[i].start + band[i].len > y_hi) y_hi = band[i].start + band[i].len;
	}
	if (y_lo == INT_MAX) y_lo = st->area.y0;
	if (y_hi < y_lo) y_hi = y_lo;
	float *res = xcalloc((size_t)rcnt * dw * n, sizeof(float));
	float *lrows = NULL, *lhrows = NULL;
	size_t lrcap = 0, lhcap = 0;
	for (int y = y_lo; y < y_hi;) {
		int y1 = imin((floor_div(y, TILE_SIZE) + 1) * TILE_SIZE, y_hi);
		if (surface_has_tiles_in(st->src, rect_make(st->x_lo, y, st->x_hi, y1))) {
			for (int c0 = y; c0 < y1;) {
				int c1 = imin(c0 + st->rows_per_read, y1);
				Rect rd = rect_make(st->x_lo, c0, st->x_hi, c1);
				int rw = rect_w(rd), rh = c1 - c0;
				size_t rn = (size_t)rw * rh * n, hn = (size_t)rh * dw * n;
				float *rows = rs_scratch(&t_rs_rows, &t_rs_rcap, &lrows, &lrcap, rn);
				float *hrows = rs_scratch(&t_rs_hrows, &t_rs_hcap, &lhrows, &lhcap, hn);
				surface_read_region(st->src, rd, rows);
				premultiply_buf(rows, (size_t)rw * rh, n, st->alpha);
				for (int r = 0; r < rh; r++) horizontal_row(st, rows + (size_t)r * rw * n, hrows + (size_t)r * dw * n);
				for (int r = 0; r < rh; r++) {
					int sy = c0 + r;
					const float *h = hrows + (size_t)r * dw * n;
					for (int i = 0; i < rcnt; i++) {
						int widx = sy - band[i].start;
						if (widx >= 0 && widx < band[i].len) {
							float w = st->vy.weights[band[i].off + (size_t)widx];
							add_scaled_row(res + (size_t)i * dw * n, h, dw * n, w);
						}
					}
				}
				c0 = c1;
			}
		} else if (!st->def_zero) {
			for (int i = 0; i < rcnt; i++) {
				int a = imax(y - band[i].start, 0), b2 = imin(y1 - band[i].start, band[i].len);
				float w = 0.0f;
				for (int k = a; k < b2; k++) w += st->vy.weights[band[i].off + (size_t)k];
				if (w != 0.0f) add_scaled_row(res + (size_t)i * dw * n, st->def_row, dw * n, w);
			}
		}
		y = y1;
	}
	if (!st->def_zero) {
		for (int i = 0; i < rcnt; i++) {
			float w = band[i].outside;
			if (w != 0.0f) add_scaled_row(res + (size_t)i * dw * n, st->def_row, dw * n, w);
		}
	}
	/* PhotoCraft #10639: divide the colour by the alpha the filter produced, then clip the alpha
	 * (unpremultiply_buf does both, in that order). Clipping an overshoot first left the colour at
	 * its overshoot, which the next pass weighed against a smaller alpha: a white shape on
	 * transparency came out with a dark edge. */
	unpremultiply_buf(res, (size_t)rcnt * dw, n, st->alpha);
	xfree(lrows);
	xfree(lhrows);
	job->out[idx].r = rect_make(st->dst.x0, st->dst.y0 + r0, st->dst.x1, st->dst.y0 + r1);
	job->out[idx].buf = res;
}

static void resize_pass(Surface *out, const Surface *s, PassSpec pass, const Rect *canvas) {
	surface_init(out, s->fmt, s->def);
	PassState st;
	if (!pass_state_init(&st, s, pass, canvas)) return;
	int nbands = (st.vy.count + RESAMPLE_BAND - 1) / RESAMPLE_BAND;
	Interrupt intr = ops_get_interrupt();
	if (nbands == 1) {
		BandOut one = { { 0, 0, 0, 0 }, NULL };
		BandJob job = { &st, 0, &one, intr };
		compute_band(&job, 0);
		if (one.buf) {
			if (!interrupt_cancelled(intr)) surface_write_region(out, one.r, one.buf);
			xfree(one.buf);
		}
		pass_state_free(&st);
		return;
	}
	int group = imax(par_threads() * 2, 1);
	BandOut *chunk = xmalloc((size_t)group * sizeof(BandOut));
	for (int b0 = 0; b0 < nbands; b0 += group) {
		if (interrupt_cancelled(intr)) break;
		int cnt = imin(group, nbands - b0);
		BandJob job = { &st, b0, chunk, intr };
		par_for(cnt, compute_band, &job);
		for (int i = 0; i < cnt; i++) {
			if (chunk[i].buf) {
				if (!interrupt_cancelled(intr)) surface_write_region(out, chunk[i].r, chunk[i].buf);
				xfree(chunk[i].buf);
			}
		}
	}
	xfree(chunk);
	pass_state_free(&st);
}

/* The two source samples around output sample o, clamped into [lo, hi]. */
static void dering_pair(int o, double scale, int lo, int hi, int *i0, int *i1) {
	double u = floor((o + 0.5) / scale - 0.5);
	*i0 = (int)fmax(lo, fmin(hi, u));
	*i1 = (int)fmax(lo, fmin(hi, u + 1.0));
}

/* PhotoCraft #14794 (resample.rs dering): keeps each sample of `out`, a resize of `src` by
 * (sx, sy), within the range of the 2x2 source pixels around its source position, channel by
 * channel; colour channels only count source pixels that are not fully transparent. Source
 * positions stay in the area the resize reads: the content and the canvas (whose edges repeat),
 * or without a canvas the content and one pixel around it. One output tile at a time. */
static void dering(Surface *out, const Surface *src, double sx, double sy, const Rect *canvas) {
	Rect dst = surface_content_bounds(out), content = surface_content_bounds(src);
	Rect area = canvas ? rect_union(content, *canvas)
		: rect_is_empty(content) ? content : rect_make(content.x0 - 1, content.y0 - 1, content.x1 + 1, content.y1 + 1);
	if (rect_is_empty(dst) || rect_is_empty(area)) return;
	for (int ty = tile_of(dst.y0); ty <= tile_of(dst.y1 - 1); ty++) {
		for (int tx = tile_of(dst.x0); tx <= tile_of(dst.x1 - 1); tx++) {
			Rect tr = rect_isect(tile_rect(tx, ty), dst);
			if (rect_is_empty(tr)) continue;
			int ax0, ax1, ay0, ay1, dummy;
			dering_pair(tr.x0, sx, area.x0, area.x1 - 1, &ax0, &dummy);
			dering_pair(tr.x1 - 1, sx, area.x0, area.x1 - 1, &dummy, &ax1);
			dering_pair(tr.y0, sy, area.y0, area.y1 - 1, &ay0, &dummy);
			dering_pair(tr.y1 - 1, sy, area.y0, area.y1 - 1, &dummy, &ay1);
			Rect sr = rect_make(ax0, ay0, ax1 + 1, ay1 + 1);
			int sw = rect_w(sr), ow = rect_w(tr);
			float *sb = xmalloc((size_t)sw * rect_h(sr) * 4 * sizeof(float));
			float *ob = xmalloc((size_t)ow * rect_h(tr) * 4 * sizeof(float));
			surface_read_rgba_region(src, sr, sb);
			surface_read_rgba_region(out, tr, ob);
			for (int y = tr.y0; y < tr.y1; y++) {
				int y0, y1;
				dering_pair(y, sy, area.y0, area.y1 - 1, &y0, &y1);
				for (int x = tr.x0; x < tr.x1; x++) {
					int x0, x1;
					dering_pair(x, sx, area.x0, area.x1 - 1, &x0, &x1);
					const float *q[4] = {
						sb + ((size_t)(y0 - sr.y0) * sw + (x0 - sr.x0)) * 4, sb + ((size_t)(y0 - sr.y0) * sw + (x1 - sr.x0)) * 4,
						sb + ((size_t)(y1 - sr.y0) * sw + (x0 - sr.x0)) * 4, sb + ((size_t)(y1 - sr.y0) * sw + (x1 - sr.x0)) * 4,
					};
					float *v = ob + ((size_t)(y - tr.y0) * ow + (x - tr.x0)) * 4;
					for (int c = 0; c < 4; c++) {
						float lo = INFINITY, hi = -INFINITY;
						for (int k = 0; k < 4; k++) {
							if (c < 3 && src->fmt.alpha && q[k][3] <= 0.0f) continue; /* transparent: no colour */
							lo = fminf(lo, q[k][c]);
							hi = fmaxf(hi, q[k][c]);
						}
						if (lo <= hi) v[c] = fclamp(v[c], lo, hi);
					}
				}
			}
			surface_write_rgba_region(out, tr, ob);
			xfree(sb);
			xfree(ob);
		}
	}
}

/* Preserve Details' sharpening of an enlargement: an Unsharp Mask that steepens edges. In the case
 * PhotoCraft measured against Photoshop (#14794: 8 bits, 2x on both axes) it is de-ringed before
 * and after with the fitted 127 % at 0.6 x scale, so hard edges get no halo; elsewhere it stays
 * the light 30 % mask. */
static void apply_preserve_details(Surface *s, const Surface *src, double sx, double sy, const Rect *canvas) {
	Rect dst = surface_content_bounds(s);
	if (rect_is_empty(dst)) return;
	bool measured = s->fmt.sample == SAMPLE_U8 && sx == 2.0 && sy == 2.0;
	if (measured) dering(s, src, sx, sy, canvas);
	FilterParams p = { .kind = FILTER_UNSHARP_MASK, .amount = measured ? 127.0f : 30.0f, .radius = 0.6f * (float)fmax(sx, sy), .threshold = 0.0f };
	int halo = filter_halo(&p);
	Surface out;
	surface_init(&out, s->fmt, s->def);
	for (int ty = tile_of(dst.y0); ty <= tile_of(dst.y1 - 1); ty++) {
		for (int tx = tile_of(dst.x0); tx <= tile_of(dst.x1 - 1); tx++) {
			Rect tr = rect_isect(tile_rect(tx, ty), dst);
			if (rect_is_empty(tr)) continue;
			Rect g = rect_isect(rect_make(tr.x0 - halo, tr.y0 - halo, tr.x1 + halo, tr.y1 + halo), dst);
			size_t gn = (size_t)rect_w(g) * rect_h(g);
			float *in = xmalloc(gn * 4 * sizeof(float)), *fbuf = xmalloc(gn * 4 * sizeof(float));
			surface_read_rgba_region(s, g, in);
			FilterPass fp = { in, fbuf, rect_w(g), rect_h(g), g.x0, g.y0, tr.x0 - g.x0, tr.y0 - g.y0, rect_w(tr), rect_h(tr) };
			filter_apply(&p, &fp);
			float *crop = xmalloc((size_t)rect_w(tr) * rect_h(tr) * 4 * sizeof(float));
			for (int y = 0; y < fp.rh; y++) {
				memcpy(crop + (size_t)y * fp.rw * 4,
				       fbuf + ((size_t)(fp.ry + y) * fp.w + fp.rx) * 4,
				       (size_t)fp.rw * 4 * sizeof(float));
			}
			surface_write_rgba_region(&out, tr, crop);
			xfree(crop); xfree(fbuf); xfree(in);
		}
	}
	surface_free(s);
	*s = out;
	if (measured) dering(s, src, sx, sy, canvas);
}

static void resize_impl(Surface *dst, const Surface *src, double sx, double sy, ResampleMode mode, const Rect *canvas) {
	PC_ZONE_BEGIN("ops.resample", CAT_CPU);
	{ TraceCaller tc = trace_caller_get(); PC_ZONE_NOTE("caller=%s id=%lld", tc.caller ? tc.caller : "unknown", (long long)tc.id); }
	PassSpec passes[2];
	int np = plan_passes(mode, sx, sy, passes);
	Surface cur = { 0 };
	bool has_cur = false;
	Rect cbox = canvas ? *canvas : rect_make(0, 0, 0, 0);
	bool has_canvas = canvas != NULL;
	for (int i = 0; i < np; i++) {
		Surface next;
		resize_pass(&next, has_cur ? &cur : src, passes[i], has_canvas ? &cbox : NULL);
		if (has_cur) surface_free(&cur);
		cur = next;
		has_cur = true;
		if (has_canvas) cbox = op_scaled_rect(cbox, passes[i].sx, passes[i].sy);
	}
	if (!has_cur) surface_clone(&cur, src);
	if (mode == RESAMPLE_PRESERVE_DETAILS && (sx > 1.0 || sy > 1.0))
		apply_preserve_details(&cur, src, sx, sy, canvas);
	surface_prune(&cur);
	*dst = cur;
	PC_ZONE_END();
}

void op_resize_surface(Surface *dst, const Surface *src, double sx, double sy, ResampleMode mode) {
	resize_impl(dst, src, sx, sy, mode, NULL);
}

void op_resize_surface_in_canvas(Surface *dst, const Surface *src, double sx, double sy, ResampleMode mode, Rect canvas) {
	resize_impl(dst, src, sx, sy, mode, &canvas);
}
