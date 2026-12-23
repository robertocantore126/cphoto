/* 8-bit ICC Colour Management System (F3): ICC v2/v4 matrix/shaper + 3D LUT transforms. */
#ifndef PC_CMS_H
#define PC_CMS_H

#include "base.h"

typedef enum {
	CMS_INTENT_PERCEPTUAL = 0,
	CMS_INTENT_REL_COLORIMETRIC = 1,
	CMS_INTENT_SATURATION = 2,
	CMS_INTENT_ABS_COLORIMETRIC = 3
} CmsIntent;

typedef enum {
	CMS_SPACE_SRGB = 0,
	CMS_SPACE_ADOBE_RGB = 1,
	CMS_SPACE_DISPLAY_P3 = 2,
	CMS_SPACE_PROPHOTO = 3,
	CMS_SPACE_GRAY = 4,
	CMS_SPACE_LAB = 5,
	CMS_SPACE_CMYK = 6
} CmsBuiltinSpace;

typedef struct {
	bool valid;
	CmsBuiltinSpace space;
	float m_to_xyz[3][3];
	float m_from_xyz[3][3];
	float gamma[3];
	bool srgb_trc;
	float wtpt[3];
	float bkpt[3];
	uint8_t *raw_icc;
	size_t raw_size;
	char desc[64];
} CmsProfile;

typedef struct {
	uint8_t lut17[17 * 17 * 17 * 3];
	bool is_identity;
} CmsLut3D;

void cms_profile_builtin(CmsProfile *p, CmsBuiltinSpace space);
bool cms_profile_parse_icc(CmsProfile *p, const uint8_t *icc, size_t len);
void cms_profile_free(CmsProfile *p);

void cms_build_lut3d(const CmsProfile *src, const CmsProfile *dst, CmsIntent intent, bool bpc, CmsLut3D *out);
void cms_transform_rgba8(const CmsLut3D *lut, uint8_t *rgba, size_t npixels);
void cms_rgb8_to_cmyk8(const uint8_t *rgb, uint8_t *cmyk, size_t npixels);
void cms_cmyk8_to_rgb8(const uint8_t *cmyk, uint8_t *rgb, size_t npixels);
void cms_rgb8_to_lab8(const uint8_t *rgb, uint8_t *lab, size_t npixels);
void cms_lab8_to_rgb8(const uint8_t *lab, uint8_t *rgb, size_t npixels);
void cms_quantize_indexed_rgba8(uint8_t *rgba, size_t npixels, int levels_per_ch, bool dither);

#endif
