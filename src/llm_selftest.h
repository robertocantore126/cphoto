/* Internals of the LLM contract gate (llm_selftest.c, llm_selftest_cases.c). L5. */
#ifndef PC_LLM_SELFTEST_H
#define PC_LLM_SELFTEST_H

#include "llm.h"

typedef enum {
	FX_NONE,    /* no document */
	FX_RASTER,  /* 64x64: white background, a hue/value wheel layer with soft edges and a transparent border */
	FX_SEL,     /* FX_RASTER with a rectangular selection */
	FX_FADE,    /* FX_RASTER right after an edit that can be faded */
	FX_FX,      /* FX_RASTER with a Drop Shadow */
	FX_TEXT,    /* a text layer over FX_RASTER */
	FX_SHAPES,  /* two overlapping shape layers, both selected */
	FX_SMART,   /* a Smart Object made of two different raster layers */
	FX_UNDONE   /* FX_RASTER with its last edit undone (something to redo) */
} StFixture;

typedef enum {
	EX_PIXELS,  /* one history step, the composite changes, undo restores it */
	EX_STEP,    /* one history step (what changes is not in the composite) */
	EX_SEL,     /* the selection changes */
	EX_DOC,     /* a new document is open */
	EX_OK,      /* succeeds and adds no history step (reads, files, history moves) */
	EX_FAIL     /* refused with an error in this setting */
} StExpect;

/* One hand-written operation or tool: where it runs, with what, and what it must do. Every
 * expectation but EX_PIXELS says why in reason. */
typedef struct {
	const char *name;     /* op id (run through command_run) or MCP tool name */
	bool tool;
	StFixture fixture;
	const char *args;     /* settings / arguments JSON; %TMP% is the gate's temp folder */
	StExpect expect;
	const char *reason;
} StCase;

/* A check that does not hold for a reason, named here so it is visible and reviewed. An entry
 * nothing needs any more fails the gate too: the list only shrinks. */
typedef struct {
	const char *op;
	const char *key;      /* "" for the defaults check */
	const char *reason;
} StExempt;

extern const StCase ST_CASES[];
extern const int ST_NCASES;
/* Settings (a JSON object's inside) that make a parameter's effect visible: Color Lookup's
 * strength needs a look, Black & White's tint colour needs the tint on. */
typedef struct {
	const char *op, *key, *settings;
} StContext;

extern const StExempt ST_EXEMPT[];
extern const int ST_NEXEMPT;
extern const StContext ST_CONTEXT[];
extern const int ST_NCONTEXT;
/* Dialog menu entries an MCP tool covers instead of an operation (File > New is doc_new). */
typedef struct { const char *menu_id, *tool; } StDialogTool;
extern const StDialogTool ST_DIALOG_TOOLS[];
extern const int ST_NDIALOG_TOOLS;
/* Dialog menu entries ("...") that have no LLM operation yet: debt, shrink only. */
extern const char *const ST_DIALOG_DEBT[];
extern const int ST_NDIALOG_DEBT;

#endif
