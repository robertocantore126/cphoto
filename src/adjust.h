/* Adjustment parameters and their evaluation (port of the parts of photocraft-compose's `adjust`
 * module this build uses). Data plus pure math on straight RGBA floats, so doc.h (L1) can hold an
 * adjustment layer without depending on the compositor. */
#ifndef PC_ADJUST_H
#define PC_ADJUST_H

#include "base.h"

typedef enum {
	ADJ_NONE = 0,
	ADJ_INVERT, ADJ_DESATURATE,
	ADJ_BRIGHTNESS_CONTRAST, ADJ_LEVELS, ADJ_HUE_SATURATION,
	/* appended: the stored kind numbers of older .pcc files stay valid */
	ADJ_EXPOSURE, ADJ_VIBRANCE, ADJ_COLOR_BALANCE, ADJ_BLACK_WHITE, ADJ_POSTERIZE, ADJ_THRESHOLD,
	ADJ_KIND_COUNT
} AdjustKind;

/* Photoshop's Levels, per channel: input black/white, midtone gamma, output black/white. */
typedef struct { float in_black, in_white, gamma, out_black, out_white; } LevelsChannel;

/* Parameter ranges are PhotoCraft's (crates/engine/src/adjust_params.rs). Every field the
 * evaluation reads must also be in adjust_equal and in io.c's record. */
typedef struct {
	AdjustKind kind;
	float brightness, contrast;       /* -150..150 and -50..100 (Photoshop's modern curves) */
	LevelsChannel levels[4];          /* [0] composite (RGB), [1..3] red, green, blue */
	float hue, saturation, lightness; /* degrees; -100..100; -100..100 */
	float exposure, exposure_offset, exposure_gamma; /* stops -20..20; -0.5..0.5; 0.01..9.99 */
	float vibrance, vibrance_saturation;             /* -100..100 each */
	float balance[3][3];  /* shadows, midtones, highlights x cyan-red, magenta-green, yellow-blue, -100..100 */
	float bw[6];          /* Black & White: reds, yellows, greens, cyans, blues, magentas in percent, -200..300 */
	float posterize;      /* levels, whole, 2..255 */
	float threshold;      /* level / 255, whole levels 1..255 */
	bool balance_preserve; /* Color Balance's Preserve Luminosity */
} Adjust;

#define ADJ_LUT_SIZE 4096

typedef struct { float ch[3][ADJ_LUT_SIZE]; } AdjustLut;

const char *adjust_name(AdjustKind k);
bool adjust_has_params(AdjustKind k);  /* the dialog has something to edit */
bool adjust_needs_lut(AdjustKind k);   /* a per-channel tone curve, not a per-pixel colour op */
Adjust adjust_default(AdjustKind k);
bool adjust_is_identity(const Adjust *a);
bool adjust_equal(const Adjust *a, const Adjust *b);
uint64_t adjust_fingerprint(const Adjust *a); /* for caches: every field the result reads */

/* Per-channel lookup table; false when the adjustment is not a per-channel curve. quantum > 1
 * rounds to whole levels like Photoshop on a document of that depth (8-bit: 255); 0 keeps float
 * samples unrounded, as Photoshop's 32-bit path does. */
bool adjust_lut_build(AdjustLut *t, const Adjust *a, int quantum);
float adjust_lut_at(const AdjustLut *t, int channel, float v);

/* Apply to n straight RGBA pixels in place. mix (0..1) blends the result with the input;
 * coverage (n floats, or NULL) scales the mix per pixel (a clipping base's alpha). Alpha is
 * left alone, and a fully transparent pixel is skipped (photocraft-compose `map_rgb`). */
void adjust_apply(float *rgba, int n, const Adjust *a, float mix, const float *coverage, int quantum);

#endif
