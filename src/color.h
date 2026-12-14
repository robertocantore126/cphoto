/* Pixel formats, colour models and blend-mode math (port of photocraft-color).
 * Bit depth and colour model are runtime data: nothing here assumes 8-bit or RGB. */
#ifndef PC_COLOR_H
#define PC_COLOR_H

#include "base.h"

typedef enum { SAMPLE_U8, SAMPLE_U16, SAMPLE_F32 } SampleType;

typedef enum {
	MODE_BITMAP, MODE_GRAYSCALE, MODE_INDEXED, MODE_RGB, MODE_CMYK, MODE_LAB, MODE_MULTICHANNEL, MODE_DUOTONE
} ColorMode;

typedef struct {
	ColorMode mode;
	SampleType sample;
	bool alpha;
} PixelFormat;

#define MAX_CHANNELS 5

static inline int sample_bytes(SampleType s) { return s == SAMPLE_U8 ? 1 : s == SAMPLE_U16 ? 2 : 4; }
static inline int mode_color_channels(ColorMode m) {
	switch (m) {
	case MODE_BITMAP: case MODE_GRAYSCALE: case MODE_DUOTONE: return 1;
	case MODE_CMYK: return 4;
	default: return 3;
	}
}
static inline int pf_channels(PixelFormat f) { return mode_color_channels(f.mode) + (f.alpha ? 1 : 0); }
static inline int pf_bpp(PixelFormat f) { return pf_channels(f) * sample_bytes(f.sample); }
static inline PixelFormat pf_make(ColorMode m, SampleType s, bool a) { PixelFormat f = { m, s, a }; return f; }
static inline bool pf_eq(PixelFormat a, PixelFormat b) { return a.mode == b.mode && a.sample == b.sample && a.alpha == b.alpha; }

const char *mode_name(ColorMode m);
const char *sample_name(SampleType s);

/* Read/write one sample (sample index, not byte index) as normalised f32. */
static inline float read_sample(const uint8_t *bytes, SampleType s, size_t i) {
	switch (s) {
	case SAMPLE_U8: return bytes[i] * (1.0f / 255.0f);
	case SAMPLE_U16: return ((const uint16_t *)bytes)[i] * (1.0f / 65535.0f);
	default: return ((const float *)bytes)[i];
	}
}
static inline void write_sample(uint8_t *bytes, SampleType s, size_t i, float v) {
	switch (s) {
	case SAMPLE_U8: bytes[i] = (uint8_t)(fclamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); break;
	case SAMPLE_U16: ((uint16_t *)bytes)[i] = (uint16_t)(fclamp(v, 0.0f, 1.0f) * 65535.0f + 0.5f); break;
	default: ((float *)bytes)[i] = v; break;
	}
}

/* Straight RGBA <-> native pixel of format f (Gray uses Rec.601 luma, as photocraft-raster to_rgba/from_rgba). */
void pf_to_rgba(PixelFormat f, const float *px, float rgba[4]);
void pf_from_rgba(PixelFormat f, const float rgba[4], float *px);

typedef enum {
	BLEND_PASS_THROUGH, BLEND_NORMAL, BLEND_DISSOLVE,
	BLEND_DARKEN, BLEND_MULTIPLY, BLEND_COLOR_BURN, BLEND_LINEAR_BURN, BLEND_DARKER_COLOR,
	BLEND_LIGHTEN, BLEND_SCREEN, BLEND_COLOR_DODGE, BLEND_LINEAR_DODGE, BLEND_LIGHTER_COLOR,
	BLEND_OVERLAY, BLEND_SOFT_LIGHT, BLEND_HARD_LIGHT, BLEND_VIVID_LIGHT, BLEND_LINEAR_LIGHT, BLEND_PIN_LIGHT, BLEND_HARD_MIX,
	BLEND_DIFFERENCE, BLEND_EXCLUSION, BLEND_SUBTRACT, BLEND_DIVIDE,
	BLEND_HUE, BLEND_SATURATION, BLEND_COLOR, BLEND_LUMINOSITY,
	BLEND_GRAIN_EXTRACT, BLEND_GRAIN_MERGE,
	BLEND_HSV_HUE, BLEND_HSV_SATURATION, BLEND_HSV_VALUE, BLEND_HSL_COLOR,
	BLEND_LCH_HUE, BLEND_LCH_CHROMA, BLEND_LCH_COLOR, BLEND_LCH_LIGHTNESS,
	BLEND_COLOR_ERASE, BLEND_ERASE, BLEND_BEHIND, BLEND_MERGE, BLEND_SPLIT,
	BLEND_COUNT
} BlendMode;

const char *blend_name(BlendMode m);
/* Photoshop's grouping of the layer blend list: a separator goes before these. */
bool blend_group_start(BlendMode m);
bool blend_is_separable(BlendMode m);

float blend_channel(BlendMode m, float cb, float cs);
void blend_rgb(BlendMode m, const float cb[3], const float cs[3], float out[3]);
/* sRGB <-> CIE Lab (D65), as the LCh blend modes use it */
void color_srgb_to_lab(const float c[3], float lab[3]);
void color_lab_to_srgb(const float lab[3], float out[3]);

/* W3C/PDF general formula over straight alpha:
 *   ao = as + ab(1-as);  ao*Co = (1-as)*ab*Cb + (1-ab)*as*Cs + as*ab*B(Cb,Cs).
 * Dissolve must be resolved by the caller before calling. */
void composite(BlendMode m, const float backdrop[4], const float source[4], float opacity, float out[4]);
/* Source-atop (Lock Transparent Pixels): Co = (1-as)Cb + as*B(Cb,Cs), ao = ab. */
void composite_atop(BlendMode m, const float backdrop[4], const float source[4], float opacity, float out[4]);

/* HSV helpers for the colour panel. */
void rgb_to_hsv(const float rgb[3], float hsv[3]);
void hsv_to_rgb(const float hsv[3], float rgb[3]);

#endif
