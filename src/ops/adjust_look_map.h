/* Declarative LightCraft Edit-panel map and value formatter for ADJ_PHOTO_LOOK (L0).
 * Shared by the UI (src/app_props_look*.c) and headless structure/format/honesty tests. */
#ifndef PC_ADJUST_LOOK_MAP_H
#define PC_ADJUST_LOOK_MAP_H

#include "adjust.h"
#include <stddef.h>
#include <stdint.h>

typedef enum {
	TRACK_PLAIN = 0,
	TRACK_CENTERED,
	TRACK_TEMP,
	TRACK_TINT,
	TRACK_GRADIENT,
	TRACK_RAINBOW,
	TRACK_MIXER_SAT,
	TRACK_MIXER_LUM,
} LookTrackStyle;

typedef enum {
	LR_SUBTITLE = 0,
	LR_SLIDER,
	LR_FLYOUT,
	LR_CHECKBOX,
	LR_DROPDOWN,
	LR_RADIO3,
	LR_WB_ROW,
	LR_CHMIX_BTNS,
	LR_AI_DENOISE,
	LR_LENS_READOUT,
	LR_LENS_BRUSH,
} LookRowKind;

typedef enum {
	LFLY_NONE = 0,
	LFLY_CURVE,
	LFLY_MIXER,
	LFLY_GRADING,
	LFLY_DEFRINGE,
	LFLY_SDR,
} LookFlyoutId;

typedef enum {
	LDEP_NONE = 0,
	LDEP_VIG_AMT,
	LDEP_GRAIN_AMT,
	LDEP_SHARP_AMT,
	LDEP_OPT_VIG,
	LDEP_LENS_BLUR,
	LDEP_HDR_ON,
	LDEP_COLOR_ONLY,
} LookDepCond;

typedef struct {
	LookRowKind kind;
	int section;           /* LOOK_SEC_* */
	const char *id;        /* LightCraft control id */
	const char *label;     /* visible caption */
	float lo, hi, def;
	int decimals;
	const char *suffix;
	LookTrackStyle track;
	uint32_t col_lo;       /* 0xRRGGBB for TRACK_GRADIENT */
	uint32_t col_hi;       /* 0xRRGGBB for TRACK_GRADIENT */
	LookDepCond dep;
	int flyout_id;         /* LFLY_* for LR_FLYOUT */
	int field_off;         /* offsetof(Adjust, ...) or -1 if unbacked */
	const char *tip;       /* tooltip (especially honest disabled reason) */
} LookRowSpec;

extern const char *const LOOK_BAND_NAMES[8];
extern const uint32_t LOOK_BAND_COLORS[8];

const char *look_section_title(int sec);
bool look_section_has_live(int sec);
const LookRowSpec *look_panel_rows(int *out_count);
bool look_row_dep_met(const LookRowSpec *r, const Adjust *a);
void look_format_value(char *out, size_t cap, float v, float lo, int decimals, const char *suffix);
size_t look_panel_dump_tree(char *out, size_t cap);
void look_reset_section(Adjust *a, int sec);

#endif
