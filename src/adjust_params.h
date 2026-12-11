/* The one description of every adjustment's parameters (L0): key, label, field, range. The
 * Properties panel draws its sliders from it (app_props.c) and the LLM interface builds its
 * schemas and validation from it (llm_ops_2.c). A new AdjustKind without a spec here fails the
 * build (llm_selftest.c). */
#ifndef PC_ADJUST_PARAMS_H
#define PC_ADJUST_PARAMS_H

#include "adjust.h"

typedef enum {
	APW_NUMBER,  /* a float slider */
	APW_CHECK,   /* a bool */
	APW_COLOR,   /* three floats 0..1 */
	APW_ENUM,    /* an int over names[] */
	APW_CURVE    /* Curves: one CurveChannel (points in 0..255 as shown) */
} ApWidget;

typedef struct {
	const char *key;
	const char *label;
	uint8_t widget;
	uint16_t off;          /* offsetof(Adjust, field) for sel == sel_from */
	uint16_t stride;       /* bytes from one sel to the next */
	int8_t sel_from, sel_to; /* the sels the row exists for; -1, -1: one value for all */
	float lo, hi;          /* range as shown */
	float mul;             /* shown = stored * mul; 0 means 1 */
	int dec;
	const char *suffix;
	const char *const *names;
	int nnames;
	const char *(*name_fn)(int i); /* names from a function instead (Color Lookup's presets) */
	uint16_t cond;         /* 1 + offset of a bool; the row applies when it equals cond_val */
	bool cond_val;
	bool custom_ui;        /* the panel draws it itself (not one of the slider rows) */
} AdjustParamDesc;

typedef struct {
	AdjustKind kind;
	const char *key;       /* the id's last part: image.adjustments.<key>, layer.adjustment.<key> */
	const char *label;
	const AdjustParamDesc *rows;
	int nrows;
	const char *const *sels; /* channel / tone / range names, or NULL */
	int nsels;
	int flat_sel;          /* the sel top-level keys address; -1 when every value is per sel */
} AdjustSpec;

const AdjustSpec *adjust_spec(AdjustKind k);
int adjust_spec_count(void);
const AdjustSpec *adjust_spec_at(int i);

bool adjust_param_has_sel(const AdjustParamDesc *d, int sel);
bool adjust_param_active(const Adjust *a, const AdjustParamDesc *d);
/* the stored value's address for sel (sel ignored when the row has none) */
void *adjust_param_ptr(Adjust *a, const AdjustParamDesc *d, int sel);
float adjust_param_get(const Adjust *a, const AdjustParamDesc *d, int sel);
void adjust_param_set(Adjust *a, const AdjustParamDesc *d, int sel, float shown);

#endif
