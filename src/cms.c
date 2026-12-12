/* 8-bit ICC Colour Management System (F3). */
#define PC_MEM_TAG MEM_MISC
#include "cms.h"
#include "trace/alloc.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static uint32_t rd_be32(const uint8_t *p) {
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}
static uint16_t rd_be16(const uint8_t *p) { return ((uint16_t)p[0] << 8) | (uint16_t)p[1]; }
static float rd_s15f16(const uint8_t *p) {
	int32_t v = (int32_t)rd_be32(p);
	return (float)v / 65536.0f;
}

static bool mat3_inv(const float m[3][3], float out[3][3]) {
	float a = m[0][0], b = m[0][1], c = m[0][2];
	float d = m[1][0], e = m[1][1], f = m[1][2];
	float g = m[2][0], h = m[2][1], i = m[2][2];
	float A = e * i - f * h, B = -(d * i - f * g), C = d * h - e * g;
	float D = -(b * i - c * h), E = a * i - c * g, F = -(a * h - b * g);
	float G = b * f - c * e, H = -(a * f - c * d), I = a * e - b * d;
	float det = a * A + b * B + c * C;
	if (fabsf(det) < 1e-12f) return false;
	float inv = 1.0f / det;
	out[0][0] = A * inv; out[0][1] = D * inv; out[0][2] = G * inv;
	out[1][0] = B * inv; out[1][1] = E * inv; out[1][2] = H * inv;
	out[2][0] = C * inv; out[2][1] = F * inv; out[2][2] = I * inv;
	return true;
}

static void mat3_mul_vec(const float m[3][3], const float v[3], float o[3]) {
	o[0] = m[0][0] * v[0] + m[0][1] * v[1] + m[0][2] * v[2];
	o[1] = m[1][0] * v[0] + m[1][1] * v[1] + m[1][2] * v[2];
	o[2] = m[2][0] * v[0] + m[2][1] * v[1] + m[2][2] * v[2];
}

void cms_profile_builtin(CmsProfile *p, CmsBuiltinSpace space) {
	memset(p, 0, sizeof *p);
	p->valid = true;
	p->space = space;
	p->wtpt[0] = 0.9642f; p->wtpt[1] = 1.0000f; p->wtpt[2] = 0.8249f; /* D50 PCS */
	static const float SRGB_M[3][3] = {
		{ 0.4360747f, 0.3850649f, 0.1430804f },
		{ 0.2225045f, 0.7168786f, 0.0606169f },
		{ 0.0139322f, 0.0971045f, 0.7141733f },
	};
	static const float ADOBE_M[3][3] = {
		{ 0.6097559f, 0.2052401f, 0.1492240f },
		{ 0.3111242f, 0.6256560f, 0.0632197f },
		{ 0.0194811f, 0.0608902f, 0.7448387f },
	};
	static const float P3_M[3][3] = {
		{ 0.5151020f, 0.2919650f, 0.1571530f },
		{ 0.2411820f, 0.6922360f, 0.0665819f },
		{ -0.001049f, 0.0418818f, 0.7843780f },
	};
	if (space == CMS_SPACE_ADOBE_RGB) {
		memcpy(p->m_to_xyz, ADOBE_M, sizeof ADOBE_M);
		p->gamma[0] = p->gamma[1] = p->gamma[2] = 563.0f / 256.0f;
		snprintf(p->desc, sizeof p->desc, "Adobe RGB (1998)");
	} else if (space == CMS_SPACE_DISPLAY_P3) {
		memcpy(p->m_to_xyz, P3_M, sizeof P3_M);
		p->srgb_trc = true;
		snprintf(p->desc, sizeof p->desc, "Display P3");
	} else {
		memcpy(p->m_to_xyz, SRGB_M, sizeof SRGB_M);
		p->srgb_trc = true;
		snprintf(p->desc, sizeof p->desc, "sRGB IEC61966-2.1");
	}
	mat3_inv(p->m_to_xyz, p->m_from_xyz);
}

static float parse_trc(const uint8_t *tag, size_t len, bool *is_srgb) {
	if (len < 12) return 2.2f;
	if (memcmp(tag, "curv", 4) == 0) {
		uint32_t cnt = rd_be32(tag + 8);
		if (cnt == 0) return 1.0f;
		if (cnt == 1 && len >= 14) return (float)rd_be16(tag + 12) / 256.0f;
		*is_srgb = true;
		return 2.2f;
	}
	if (memcmp(tag, "para", 4) == 0 && len >= 16) {
		uint16_t fn = rd_be16(tag + 8);
		if (fn == 3) *is_srgb = true;
		return rd_s15f16(tag + 12);
	}
	return 2.2f;
}

bool cms_profile_parse_icc(CmsProfile *p, const uint8_t *icc, size_t len) {
	if (!p || !icc || len < 132) return false;
	cms_profile_builtin(p, CMS_SPACE_SRGB);
	uint32_t ntags = rd_be32(icc + 128);
	if (132 + (size_t)ntags * 12 > len) return false;
	bool has_r = false, has_g = false, has_b = false;
	for (uint32_t i = 0; i < ntags; i++) {
		const uint8_t *e = icc + 132 + (size_t)i * 12;
		uint32_t off = rd_be32(e + 4), sz = rd_be32(e + 8);
		if ((uint64_t)off + sz > len) continue;
		const uint8_t *td = icc + off;
		if (memcmp(e, "rXYZ", 4) == 0 && sz >= 20) {
			p->m_to_xyz[0][0] = rd_s15f16(td + 8); p->m_to_xyz[1][0] = rd_s15f16(td + 12); p->m_to_xyz[2][0] = rd_s15f16(td + 16);
			has_r = true;
		} else if (memcmp(e, "gXYZ", 4) == 0 && sz >= 20) {
			p->m_to_xyz[0][1] = rd_s15f16(td + 8); p->m_to_xyz[1][1] = rd_s15f16(td + 12); p->m_to_xyz[2][1] = rd_s15f16(td + 16);
			has_g = true;
		} else if (memcmp(e, "bXYZ", 4) == 0 && sz >= 20) {
			p->m_to_xyz[0][2] = rd_s15f16(td + 8); p->m_to_xyz[1][2] = rd_s15f16(td + 12); p->m_to_xyz[2][2] = rd_s15f16(td + 16);
			has_b = true;
		} else if (memcmp(e, "rTRC", 4) == 0) {
			p->srgb_trc = false; p->gamma[0] = parse_trc(td, sz, &p->srgb_trc);
		} else if (memcmp(e, "gTRC", 4) == 0) {
			p->gamma[1] = parse_trc(td, sz, &p->srgb_trc);
		} else if (memcmp(e, "bTRC", 4) == 0) {
			p->gamma[2] = parse_trc(td, sz, &p->srgb_trc);
		} else if (memcmp(e, "wtpt", 4) == 0 && sz >= 20) {
			p->wtpt[0] = rd_s15f16(td + 8); p->wtpt[1] = rd_s15f16(td + 12); p->wtpt[2] = rd_s15f16(td + 16);
		}
	}
	if (has_r && has_g && has_b) mat3_inv(p->m_to_xyz, p->m_from_xyz);
	if (!p->srgb_trc) {
		p->gamma[0] = fmaxf(p->gamma[0], 0.1f);
		if (p->gamma[1] <= 0.0f) p->gamma[1] = p->gamma[0];
		if (p->gamma[2] <= 0.0f) p->gamma[2] = p->gamma[0];
		p->gamma[1] = fmaxf(p->gamma[1], 0.1f);
		p->gamma[2] = fmaxf(p->gamma[2], 0.1f);
	}
	return true;
}

void cms_profile_free(CmsProfile *p) {
	if (!p) return;
	xfree(p->raw_icc);
	memset(p, 0, sizeof *p);
}

static float trc_to_lin(float v, bool srgb, float gamma) {
	v = fclamp(v, 0.0f, 1.0f);
	if (srgb) return v <= 0.04045f ? v / 12.92f : powf((v + 0.055f) / 1.055f, 2.4f);
	return powf(v, fmaxf(gamma, 0.1f));
}

static float lin_to_trc(float v, bool srgb, float gamma) {
	v = fclamp(v, 0.0f, 1.0f);
	if (srgb) return v <= 0.0031308f ? v * 12.92f : 1.055f * powf(v, 1.0f / 2.4f) - 0.055f;
	return powf(v, 1.0f / fmaxf(gamma, 0.1f));
}

void cms_build_lut3d(const CmsProfile *src, const CmsProfile *dst, CmsIntent intent, bool bpc, CmsLut3D *out) {
	(void)intent; (void)bpc;
	if (!src || !dst || !out) return;
	out->is_identity = (memcmp(src->m_to_xyz, dst->m_to_xyz, sizeof src->m_to_xyz) == 0 &&
		src->srgb_trc == dst->srgb_trc && fabsf(src->gamma[0] - dst->gamma[0]) < 1e-4f &&
		fabsf(src->gamma[1] - dst->gamma[1]) < 1e-4f && fabsf(src->gamma[2] - dst->gamma[2]) < 1e-4f);
	for (int b = 0; b < 17; b++) {
		for (int g = 0; g < 17; g++) {
			for (int r = 0; r < 17; r++) {
				float lin[3] = {
					trc_to_lin(r / 16.0f, src->srgb_trc, src->gamma[0]),
					trc_to_lin(g / 16.0f, src->srgb_trc, src->gamma[1]),
					trc_to_lin(b / 16.0f, src->srgb_trc, src->gamma[2]),
				};
				float xyz[3], dlin[3];
				mat3_mul_vec(src->m_to_xyz, lin, xyz);
				mat3_mul_vec(dst->m_from_xyz, xyz, dlin);
				size_t o = ((size_t)(b * 17 + g) * 17 + r) * 3u;
				out->lut17[o + 0] = (uint8_t)iclamp((int)(lin_to_trc(dlin[0], dst->srgb_trc, dst->gamma[0]) * 255.0f + 0.5f), 0, 255);
				out->lut17[o + 1] = (uint8_t)iclamp((int)(lin_to_trc(dlin[1], dst->srgb_trc, dst->gamma[1]) * 255.0f + 0.5f), 0, 255);
				out->lut17[o + 2] = (uint8_t)iclamp((int)(lin_to_trc(dlin[2], dst->srgb_trc, dst->gamma[2]) * 255.0f + 0.5f), 0, 255);
			}
		}
	}
}

void cms_transform_rgba8(const CmsLut3D *lut, uint8_t *rgba, size_t npixels) {
	if (!lut || lut->is_identity || !rgba) return;
	for (size_t i = 0; i < npixels; i++) {
		uint8_t *p = rgba + i * 4u;
		float fr = p[0] * (16.0f / 255.0f), fg = p[1] * (16.0f / 255.0f), fb = p[2] * (16.0f / 255.0f);
		int r0 = imin((int)fr, 15), g0 = imin((int)fg, 15), b0 = imin((int)fb, 15);
		float dr = fr - r0, dg = fg - g0, db = fb - b0;
		for (int c = 0; c < 3; c++) {
			size_t idx = ((size_t)(b0 * 17 + g0) * 17 + r0) * 3u + (size_t)c;
			float c000 = lut->lut17[idx], c100 = lut->lut17[idx + 3];
			float c010 = lut->lut17[idx + 51], c110 = lut->lut17[idx + 54];
			float c001 = lut->lut17[idx + 867], c101 = lut->lut17[idx + 870];
			float c011 = lut->lut17[idx + 918], c111 = lut->lut17[idx + 921];
			float v00 = c000 + (c100 - c000) * dr, v10 = c010 + (c110 - c010) * dr;
			float v01 = c001 + (c101 - c001) * dr, v11 = c011 + (c111 - c011) * dr;
			float v0 = v00 + (v10 - v00) * dg, v1 = v01 + (v11 - v01) * dg;
			p[c] = (uint8_t)iclamp((int)(v0 + (v1 - v0) * db + 0.5f), 0, 255);
		}
	}
}

void cms_rgb8_to_cmyk8(const uint8_t *rgb, uint8_t *cmyk, size_t npixels) {
	for (size_t i = 0; i < npixels; i++) {
		float r = rgb[i * 4 + 0] / 255.0f, g = rgb[i * 4 + 1] / 255.0f, b = rgb[i * 4 + 2] / 255.0f;
		float k = 1.0f - fmaxf(r, fmaxf(g, b));
		float inv = (k < 1.0f - 1e-5f) ? 1.0f / (1.0f - k) : 0.0f;
		cmyk[i * 4 + 0] = (uint8_t)iclamp((int)((1.0f - r - k) * inv * 255.0f + 0.5f), 0, 255);
		cmyk[i * 4 + 1] = (uint8_t)iclamp((int)((1.0f - g - k) * inv * 255.0f + 0.5f), 0, 255);
		cmyk[i * 4 + 2] = (uint8_t)iclamp((int)((1.0f - b - k) * inv * 255.0f + 0.5f), 0, 255);
		cmyk[i * 4 + 3] = (uint8_t)iclamp((int)(k * 255.0f + 0.5f), 0, 255);
	}
}

void cms_cmyk8_to_rgb8(const uint8_t *cmyk, uint8_t *rgb, size_t npixels) {
	for (size_t i = 0; i < npixels; i++) {
		float c = cmyk[i * 4 + 0] / 255.0f, m = cmyk[i * 4 + 1] / 255.0f;
		float y = cmyk[i * 4 + 2] / 255.0f, k = cmyk[i * 4 + 3] / 255.0f;
		rgb[i * 4 + 0] = (uint8_t)iclamp((int)((1.0f - c) * (1.0f - k) * 255.0f + 0.5f), 0, 255);
		rgb[i * 4 + 1] = (uint8_t)iclamp((int)((1.0f - m) * (1.0f - k) * 255.0f + 0.5f), 0, 255);
		rgb[i * 4 + 2] = (uint8_t)iclamp((int)((1.0f - y) * (1.0f - k) * 255.0f + 0.5f), 0, 255);
		rgb[i * 4 + 3] = 255;
	}
}

static float lab_f(float t) { return t > 0.008856f ? cbrtf(t) : 7.787f * t + 16.0f / 116.0f; }

void cms_rgb8_to_lab8(const uint8_t *rgb, uint8_t *lab, size_t npixels) {
	CmsProfile p; cms_profile_builtin(&p, CMS_SPACE_SRGB);
	for (size_t i = 0; i < npixels; i++) {
		float lin[3] = { trc_to_lin(rgb[i * 4] / 255.0f, true, 2.2f), trc_to_lin(rgb[i * 4 + 1] / 255.0f, true, 2.2f), trc_to_lin(rgb[i * 4 + 2] / 255.0f, true, 2.2f) };
		float xyz[3]; mat3_mul_vec(p.m_to_xyz, lin, xyz);
		float fx = lab_f(xyz[0] / 0.9642f), fy = lab_f(xyz[1]), fz = lab_f(xyz[2] / 0.8249f);
		float L = 116.0f * fy - 16.0f, a = 500.0f * (fx - fy), b = 200.0f * (fy - fz);
		lab[i * 4 + 0] = (uint8_t)iclamp((int)(L * 2.55f + 0.5f), 0, 255);
		lab[i * 4 + 1] = (uint8_t)iclamp((int)(a + 128.5f), 0, 255);
		lab[i * 4 + 2] = (uint8_t)iclamp((int)(b + 128.5f), 0, 255);
		lab[i * 4 + 3] = rgb[i * 4 + 3];
	}
}

void cms_lab8_to_rgb8(const uint8_t *lab, uint8_t *rgb, size_t npixels) {
	CmsProfile p; cms_profile_builtin(&p, CMS_SPACE_SRGB);
	for (size_t i = 0; i < npixels; i++) {
		float L = lab[i * 4 + 0] / 2.55f, a = (float)lab[i * 4 + 1] - 128.0f, b = (float)lab[i * 4 + 2] - 128.0f;
		float fy = (L + 16.0f) / 116.0f, fx = a / 500.0f + fy, fz = fy - b / 200.0f;
		float xyz[3] = {
			0.9642f * (fx > 0.206893f ? fx * fx * fx : (fx - 16.0f / 116.0f) / 7.787f),
			(fy > 0.206893f ? fy * fy * fy : (fy - 16.0f / 116.0f) / 7.787f),
			0.8249f * (fz > 0.206893f ? fz * fz * fz : (fz - 16.0f / 116.0f) / 7.787f),
		};
		float lin[3]; mat3_mul_vec(p.m_from_xyz, xyz, lin);
		rgb[i * 4 + 0] = (uint8_t)iclamp((int)(lin_to_trc(lin[0], true, 2.2f) * 255.0f + 0.5f), 0, 255);
		rgb[i * 4 + 1] = (uint8_t)iclamp((int)(lin_to_trc(lin[1], true, 2.2f) * 255.0f + 0.5f), 0, 255);
		rgb[i * 4 + 2] = (uint8_t)iclamp((int)(lin_to_trc(lin[2], true, 2.2f) * 255.0f + 0.5f), 0, 255);
		rgb[i * 4 + 3] = lab[i * 4 + 3];
	}
}

void cms_quantize_indexed_rgba8(uint8_t *rgba, size_t npixels, int levels_per_ch, bool dither) {
	int lv = iclamp(levels_per_ch, 2, 16);
	float step = 255.0f / (float)(lv - 1);
	for (size_t i = 0; i < npixels; i++) {
		float bayer = dither ? (((float)((i & 3) * 4 + ((i >> 2) & 3)) / 16.0f) - 0.5f) * step : 0.0f;
		for (int c = 0; c < 3; c++) {
			float v = fclamp((float)rgba[i * 4 + c] + bayer, 0.0f, 255.0f);
			int q = (int)(v / step + 0.5f);
			rgba[i * 4 + c] = (uint8_t)iclamp((int)(q * step + 0.5f), 0, 255);
		}
	}
}
