/* The one description of every filter's parameters (L2): key, label, field, range and widget.
 * The filter dialog draws its rows from it (gui_dlg_filter_ex.c) and the LLM interface builds
 * its schemas and validation from it (llm_ops_2.c), so the two can never disagree. A new
 * FilterKind without a spec here fails the build (llm_selftest.c). */
#ifndef PC_FILTERS_PARAMS_H
#define PC_FILTERS_PARAMS_H

#include "filters.h"

typedef enum {
	FPW_NUMBER,  /* a value field (number box) */
	FPW_ENUM,    /* a dropdown over names[] */
	FPW_CHECK,   /* a checkbox */
	FPW_SEED,    /* a seed: the dialog shows a Randomize button */
	FPW_KERNEL,  /* Custom: the 5 x 5 kernel grid, 25 floats from off */
	FPW_MAP      /* Displace: the displacement map file (no field; LLM gets a path) */
} FpWidget;

typedef enum { FPS_F32, FPS_I32, FPS_BOOL } FpStore;

typedef struct {
	const char *key;    /* JSON key (snake_case) */
	const char *label;  /* dialog label */
	const char *uid;    /* dialog widget id */
	uint8_t widget, store;
	uint16_t off;       /* offsetof(FilterExParams, field) */
	float lo, hi, step; /* range and step as shown */
	float mul;          /* shown = stored * mul; 0 means 1 */
	const char *suffix;
	int dec;
	const char *const *names;
	int nnames;
	uint16_t link;      /* 1 + offset of a float field also set to shown * link_mul, or 0 */
	float link_mul;
	uint16_t cond;      /* 1 + offset of an int field; the row applies when (1 << it) & cond_mask */
	uint16_t cond_mask;
	uint8_t pin_stride; /* floats per Blur Gallery pin: the row edits the selected pin's value */
	bool llm_only;      /* not drawn by the dialog (pin positions it sets on the canvas) */
} FilterParamDesc;

typedef struct {
	FilterKind kind;
	const char *id;      /* menu command id, e.g. "filter.blur.motionBlur" */
	const FilterParamDesc *rows;
	int nrows;
	int pin_max;         /* Blur Gallery pins the rows with pin_stride can address */
} FilterSpec;

/* The spec of kind k, or NULL (FILTER_GALLERY has its own dialog). */
const FilterSpec *filter_spec(FilterKind k);
const FilterSpec *filter_spec_by_id(const char *id);

/* Whether the row applies to p's current settings (Lighting's rows depend on the light type). */
bool filter_param_active(const FilterExParams *p, const FilterParamDesc *d);
/* The row's value as shown (pin 0 for pin rows unless given), and setting it: rounds int fields,
 * clamps nothing (callers validate against lo..hi) and updates the linked field. */
float filter_param_get(const FilterExParams *p, const FilterParamDesc *d, int pin);
void filter_param_set(FilterExParams *p, const FilterParamDesc *d, int pin, float shown);

#endif
