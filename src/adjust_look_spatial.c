/* Spatial passes for ADJ_PHOTO_LOOK (L0): Optics (Distortion, Lateral CA, Optical Vignette),
 * Detail (Hot-Pixel Removal, Bilateral Luminance/Color NR, Unsharp Mask), Lens Blur (Bokeh),
 * and Effects (Post-Crop Vignette + Film Grain). */
#define PC_MEM_TAG MEM_MISC
#include "adjust.h"
#include "trace/trace.h"
#include <math.h>
#include <string.h>

static float smooth01(float x) { x = fclamp(x, 0.0f, 1.0f); return x * x * (3.0f - 2.0f * x); }

static void sample_bilerp(const float *src, int rw, int rh, float fx, float fy, float out[3]) {
	fx = fclamp(fx, 0.0f, (float)(rw - 1));
	fy = fclamp(fy, 0.0f, (float)(rh - 1));
	int x0 = (int)fx, y0 = (int)fy;
	int x1 = imin(x0 + 1, rw - 1), y1 = imin(y0 + 1, rh - 1);
	float tx = fx - (float)x0, ty = fy - (float)y0;
	const float *p00 = src + ((size_t)y0 * rw + x0) * 4;
	const float *p10 = src + ((size_t)y0 * rw + x1) * 4;
	const float *p01 = src + ((size_t)y1 * rw + x0) * 4;
	const float *p11 = src + ((size_t)y1 * rw + x1) * 4;
	for (int c = 0; c < 3; c++) {
		float a = p00[c] + (p10[c] - p00[c]) * tx;
		float b = p01[c] + (p11[c] - p01[c]) * tx;
		out[c] = a + (b - a) * ty;
	}
}

static void pass_optics(float *dst, const float *src, int rx0, int ry0, int rw, int rh,
	int doc_w, int doc_h, const Adjust *a) {
	float k_dist = (a->look_opt_dist * 0.0022f) + (a->look_opt_lens ? 0.04f : 0.0f);
	float ca_r = a->look_ca_red * 0.00025f + (a->look_opt_ca ? -0.004f : 0.0f);
	float ca_b = a->look_ca_blue * 0.00025f + (a->look_opt_ca ? 0.004f : 0.0f);
	float vig = (a->look_opt_vig * 0.01f) + (a->look_opt_lens ? 0.14f : 0.0f);
	float vmid = 0.25f + fclamp(a->look_opt_vig_mid * 0.01f, 0.0f, 1.0f) * 0.85f;
	float hw = 0.5f * (float)imax(doc_w, 1), hh = 0.5f * (float)imax(doc_h, 1);

	for (int y = 0; y < rh; y++) {
		float ny = ((float)(ry0 + y) + 0.5f - hh) / hh;
		for (int x = 0; x < rw; x++) {
			float nx = ((float)(rx0 + x) + 0.5f - hw) / hw;
			float r2 = nx * nx + ny * ny;
			float *q = dst + ((size_t)y * rw + x) * 4;
			if (fabsf(k_dist) > 1e-5f || fabsf(ca_r) > 1e-5f || fabsf(ca_b) > 1e-5f) {
				float s_g = 1.0f + k_dist * r2;
				float s_r = s_g * (1.0f + ca_r * r2);
				float s_b = s_g * (1.0f + ca_b * r2);
				float cr[3], cg[3], cb[3];
				sample_bilerp(src, rw, rh, (nx * s_r) * hw + hw - 0.5f - rx0, (ny * s_r) * hh + hh - 0.5f - ry0, cr);
				sample_bilerp(src, rw, rh, (nx * s_g) * hw + hw - 0.5f - rx0, (ny * s_g) * hh + hh - 0.5f - ry0, cg);
				sample_bilerp(src, rw, rh, (nx * s_b) * hw + hw - 0.5f - rx0, (ny * s_b) * hh + hh - 0.5f - ry0, cb);
				q[0] = cr[0]; q[1] = cg[1]; q[2] = cb[2];
			}
			if (fabsf(vig) > 1e-4f) {
				float vf = smooth01((sqrtf(r2) - (vmid - 0.35f)) / 0.70f);
				float mul = fmaxf(0.0f, 1.0f + vig * vf * 0.75f);
				for (int c = 0; c < 3; c++) q[c] = fclamp(q[c] * mul, 0.0f, 1.0f);
			}
		}
	}
}

static void pass_detail(float *dst, const float *src, int rw, int rh, const Adjust *a) {
	float nr_l = fclamp(a->look_nr_lum * 0.01f, 0.0f, 1.0f);
	float nr_c = fclamp(a->look_nr_color * 0.01f, 0.0f, 1.0f);
	float sig_l = 0.04f + (1.0f - fclamp(a->look_nr_detail * 0.01f, 0.0f, 1.0f)) * 0.22f;
	float sh_amt = fclamp(a->look_sharp_amt * 0.012f, 0.0f, 1.8f);
	float sh_det = 0.35f + fclamp(a->look_sharp_detail * 0.01f, 0.0f, 1.0f) * 0.65f;
	float sh_msk = fclamp(a->look_sharp_mask * 0.0025f, 0.0f, 0.25f);
	int step = imax(1, (int)lroundf(fclamp(a->look_sharp_rad, 0.5f, 3.0f)));

	for (int y = 0; y < rh; y++) {
		for (int x = 0; x < rw; x++) {
			const float *p = src + ((size_t)y * rw + x) * 4;
			float *q = dst + ((size_t)y * rw + x) * 4;
			float c[3] = { p[0], p[1], p[2] };
			float L0 = 0.299f * c[0] + 0.587f * c[1] + 0.114f * c[2];

			if (nr_l > 1e-4f || nr_c > 1e-4f || a->look_nr_outliers) {
				float sum[3] = { 0, 0, 0 }, wsum = 0.0f, csum[3] = { 0, 0, 0 }, cwsum = 0.0f;
				float avgL = 0.0f;
				for (int dy = -1; dy <= 1; dy++) {
					int yy = iclamp(y + dy, 0, rh - 1);
					for (int dx = -1; dx <= 1; dx++) {
						int xx = iclamp(x + dx, 0, rw - 1);
						const float *nb = src + ((size_t)yy * rw + xx) * 4;
						float Ln = 0.299f * nb[0] + 0.587f * nb[1] + 0.114f * nb[2];
						avgL += Ln;
						float dl = fabsf(Ln - L0);
						float wl = expf(-(dl * dl) / (2.0f * sig_l * sig_l));
						for (int k = 0; k < 3; k++) { sum[k] += nb[k] * wl; csum[k] += nb[k]; }
						wsum += wl; cwsum += 1.0f;
					}
				}
				avgL /= 9.0f;
				if (a->look_nr_outliers && fabsf(L0 - avgL) > 0.28f) {
					for (int k = 0; k < 3; k++) c[k] = csum[k] / cwsum;
				}
				if (nr_l > 1e-4f && wsum > 1e-5f) {
					float bl[3] = { sum[0] / wsum, sum[1] / wsum, sum[2] / wsum };
					float Lb = 0.299f * bl[0] + 0.587f * bl[1] + 0.114f * bl[2];
					float d = (Lb - L0) * nr_l * (1.0f - fclamp(a->look_nr_contrast * 0.005f, 0.0f, 0.5f));
					for (int k = 0; k < 3; k++) c[k] = fclamp(c[k] + d, 0.0f, 1.0f);
				}
				if (nr_c > 1e-4f && cwsum > 1e-5f) {
					float m[3] = { csum[0] / cwsum, csum[1] / cwsum, csum[2] / cwsum };
					float Lm = 0.299f * m[0] + 0.587f * m[1] + 0.114f * m[2];
					float Lc = 0.299f * c[0] + 0.587f * c[1] + 0.114f * c[2];
					float kcol = nr_c * (0.5f + fclamp(a->look_nr_color_smooth * 0.005f, 0.0f, 0.5f));
					for (int k = 0; k < 3; k++) c[k] = fclamp(Lc + ((c[k] - Lc) * (1.0f - kcol) + (m[k] - Lm) * kcol), 0.0f, 1.0f);
				}
			}

			if (sh_amt > 1e-4f) {
				const float *pl = src + ((size_t)y * rw + iclamp(x - step, 0, rw - 1)) * 4;
				const float *pr = src + ((size_t)y * rw + iclamp(x + step, 0, rw - 1)) * 4;
				const float *pu = src + ((size_t)iclamp(y - step, 0, rh - 1) * rw + x) * 4;
				const float *pd = src + ((size_t)iclamp(y + step, 0, rh - 1) * rw + x) * 4;
				float blurL = 0.25f * ((0.299f * pl[0] + 0.587f * pl[1] + 0.114f * pl[2]) +
					(0.299f * pr[0] + 0.587f * pr[1] + 0.114f * pr[2]) +
					(0.299f * pu[0] + 0.587f * pu[1] + 0.114f * pu[2]) +
					(0.299f * pd[0] + 0.587f * pd[1] + 0.114f * pd[2]));
				float diff = L0 - blurL;
				if (fabsf(diff) > sh_msk) {
					float d = diff * sh_amt * sh_det;
					for (int k = 0; k < 3; k++) c[k] = fclamp(c[k] + d, 0.0f, 1.0f);
				}
			}
			q[0] = c[0]; q[1] = c[1]; q[2] = c[2];
		}
	}
}

static void pass_lens_blur(float *dst, const float *src, int rx0, int ry0, int rw, int rh,
	int doc_w, int doc_h, const Adjust *a) {
	float max_r = fclamp(a->look_lb_amount * 0.12f, 0.0f, 12.0f);
	float boost = fclamp(a->look_lb_boost * 0.025f, 0.0f, 2.5f);
	float trans = 0.15f + fclamp(a->look_lb_trans * 0.01f, 0.0f, 1.0f) * 0.70f;
	float inv_w = 1.0f / (float)imax(doc_w, 1), inv_h = 1.0f / (float)imax(doc_h, 1);
	static const float OFF[12][2] = {
		{1,0}, {-1,0}, {0,1}, {0,-1}, {0.707f,0.707f}, {-0.707f,0.707f},
		{0.707f,-0.707f}, {-0.707f,-0.707f}, {0.5f,0}, {-0.5f,0}, {0,0.5f}, {0,-0.5f}
	};

	for (int y = 0; y < rh; y++) {
		float vy = ((float)(ry0 + y) + 0.5f) * inv_h;
		for (int x = 0; x < rw; x++) {
			float vx = ((float)(rx0 + x) + 0.5f) * inv_w;
			float dist = 0.0f;
			if (a->look_lb_focus == 0) dist = sqrtf((vx - 0.5f) * (vx - 0.5f) + (vy - 0.5f) * (vy - 0.5f)) * 1.8f;
			else if (a->look_lb_focus == 1) dist = fabsf(vy - 0.25f) * 1.6f;
			else if (a->look_lb_focus == 2) dist = fabsf(vy - 0.75f) * 1.6f;
			else dist = fabsf(vy - 0.5f) * 2.0f;
			float r = max_r * smooth01((dist - 0.22f) / trans);
			if (r < 0.35f) continue;
			float acc[3] = { 0, 0, 0 }, wsum = 0.0f;
			for (int k = 0; k < 12; k++) {
				int sx = iclamp(x + (int)lroundf(OFF[k][0] * r), 0, rw - 1);
				int sy = iclamp(y + (int)lroundf(OFF[k][1] * r), 0, rh - 1);
				const float *nb = src + ((size_t)sy * rw + sx) * 4;
				float L = 0.299f * nb[0] + 0.587f * nb[1] + 0.114f * nb[2];
				float w = 1.0f + (L > 0.72f ? (L - 0.72f) * 3.5f * boost : 0.0f);
				for (int c = 0; c < 3; c++) acc[c] += nb[c] * w;
				wsum += w;
			}
			float *q = dst + ((size_t)y * rw + x) * 4;
			for (int c = 0; c < 3; c++) q[c] = fclamp(acc[c] / wsum, 0.0f, 1.0f);
		}
	}
}

static float grain_hash(int x, int y) {
	uint32_t h = (uint32_t)x * 374761393u + (uint32_t)y * 668265263u + 1442695041u;
	h = (h ^ (h >> 13)) * 1274126177u;
	h ^= (h >> 16);
	return (float)(h & 0xFFFFu) * (1.0f / 32767.5f) - 1.0f;
}

static void pass_effects_spatial(float *rgba, int rx0, int ry0, int rw, int rh,
	int doc_w, int doc_h, const Adjust *a) {
	float vig = a->look_vig_amount * 0.01f;
	float mid = 0.25f + fclamp(a->look_vig_mid * 0.01f, 0.0f, 1.0f) * 0.85f;
	float feath = 0.08f + fclamp(a->look_vig_feather * 0.01f, 0.0f, 1.0f) * 0.80f;
	float rnd = fclamp(a->look_vig_round * 0.01f, -1.0f, 1.0f);
	float vhi = fclamp(a->look_vig_hi * 0.01f, 0.0f, 1.0f);
	float g_amt = fclamp(a->look_grain_amount * 0.0018f, 0.0f, 0.20f);
	int g_step = imax(1, 1 + (int)(fclamp(a->look_grain_size * 0.01f, 0.0f, 1.0f) * 3.0f));
	float g_rough = 0.4f + fclamp(a->look_grain_rough * 0.01f, 0.0f, 1.0f) * 0.6f;
	float inv_hw = 2.0f / (float)imax(doc_w, 1), inv_hh = 2.0f / (float)imax(doc_h, 1);

	for (int y = 0; y < rh; y++) {
		float ny = ((float)(ry0 + y) + 0.5f) * inv_hh - 1.0f;
		for (int x = 0; x < rw; x++) {
			float *q = rgba + ((size_t)y * rw + x) * 4;
			if (q[3] <= 0.0f) continue;
			float c[3] = { q[0], q[1], q[2] };
			if (fabsf(vig) > 1e-4f) {
				float nx = ((float)(rx0 + x) + 0.5f) * inv_hw - 1.0f;
				float p = rnd >= 0.0f ? 2.0f : (2.0f + (-rnd) * 2.5f);
				float rad = powf(powf(fabsf(nx), p) + powf(fabsf(ny), p), 1.0f / p);
				float vf = smooth01((rad - (mid - feath * 0.5f)) / fmaxf(feath, 0.05f));
				if (vig < 0.0f) {
					float L = 0.299f * c[0] + 0.587f * c[1] + 0.114f * c[2];
					float prot = a->look_vig_style == 2 ? 1.0f : (1.0f - vhi * smooth01((L - 0.5f) * 2.0f));
					float mul = a->look_vig_style == 2 ? (1.0f - fclamp(-vig * vf, 0.0f, 1.0f)) : fmaxf(0.0f, 1.0f + vig * vf * prot);
					for (int ch = 0; ch < 3; ch++) c[ch] *= mul;
				} else {
					for (int ch = 0; ch < 3; ch++) c[ch] = fclamp(c[ch] + (1.0f - c[ch]) * vig * vf, 0.0f, 1.0f);
				}
			}
			if (g_amt > 1e-5f) {
				int gx = (rx0 + x) / g_step, gy = (ry0 + y) / g_step;
				float n0 = grain_hash(gx, gy), n1 = grain_hash(rx0 + x, ry0 + y);
				float gn = (n0 * (1.0f - g_rough * 0.5f) + n1 * (g_rough * 0.5f)) * g_amt;
				float L = 0.299f * c[0] + 0.587f * c[1] + 0.114f * c[2];
				float midw = 1.0f - fabsf(L * 2.0f - 1.0f) * 0.45f;
				for (int ch = 0; ch < 3; ch++) c[ch] = fclamp(c[ch] + gn * midw, 0.0f, 1.0f);
			}
			q[0] = c[0]; q[1] = c[1]; q[2] = c[2];
		}
	}
}

void adj_look_spatial_tile(float *rgba, int rx0, int ry0, int rw, int rh, int doc_w, int doc_h,
	const Adjust *in_a, float mix, const float *coverage) {
	if (!rgba || rw <= 0 || rh <= 0 || doc_w <= 0 || doc_h <= 0 || !in_a) return;
	Adjust eff;
	adj_look_effective(in_a, &eff);
	const Adjust *a = &eff;
	float str = fclamp(a->look_intensity * 0.01f, 0.0f, 1.0f) * fclamp(mix, 0.0f, 1.0f);
	if (str <= 0.0f || !adj_look_has_spatial(a)) return;

	size_t n = (size_t)rw * rh, bytes = n * 4 * sizeof(float);
	float *orig = xmalloc(bytes), *work = xmalloc(bytes);
	memcpy(orig, rgba, bytes);
	memcpy(work, rgba, bytes);

	if (a->look_opt_ca || a->look_opt_lens || fabsf(a->look_opt_dist) > 1e-3f ||
		fabsf(a->look_opt_vig) > 1e-3f || fabsf(a->look_ca_red) > 1e-3f || fabsf(a->look_ca_blue) > 1e-3f) {
		pass_optics(work, orig, rx0, ry0, rw, rh, doc_w, doc_h, a);
	}
	if (a->look_sharp_amt > 1e-3f || a->look_nr_lum > 1e-3f || a->look_nr_color > 1e-3f || a->look_nr_outliers) {
		float *tmp = xmalloc(bytes);
		memcpy(tmp, work, bytes);
		pass_detail(work, tmp, rw, rh, a);
		xfree(tmp);
	}
	if (a->look_lb_enabled && a->look_lb_amount > 1e-3f) {
		float *tmp = xmalloc(bytes);
		memcpy(tmp, work, bytes);
		pass_lens_blur(work, tmp, rx0, ry0, rw, rh, doc_w, doc_h, a);
		xfree(tmp);
	}
	if (fabsf(a->look_vig_amount) > 1e-3f || a->look_grain_amount > 1e-3f)
		pass_effects_spatial(work, rx0, ry0, rw, rh, doc_w, doc_h, a);

	for (size_t i = 0; i < n; i++) {
		if (orig[i * 4 + 3] <= 0.0f) continue;
		float m = coverage ? str * coverage[i] : str;
		for (int c = 0; c < 3; c++) rgba[i * 4 + c] = orig[i * 4 + c] + (work[i * 4 + c] - orig[i * 4 + c]) * m;
	}
	xfree(work);
	xfree(orig);
}
