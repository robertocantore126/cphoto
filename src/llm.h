/* Headless LLM control dispatcher, parameterized dialog operations, and MCP JSON-RPC protocol (L5).
 * No UI or Win32 dependencies: testable headless in tests/test_llm_api.c and shared by both
 * cphoto.exe --mcp (headless) and the GUI named-pipe server (--mcp --attach). */
#ifndef PC_LLM_H
#define PC_LLM_H

#include "engine.h"
#include "json.h"

typedef struct {
	bool ok;
	bool is_image;
	char *json;       /* heap-allocated JSON text payload (xfree) */
	uint8_t *png;     /* heap-allocated PNG bytes when is_image (xfree) */
	size_t png_len;
	int png_w, png_h;
	char error[256];
} LlmResult;

/* Optional host hooks provided by the GUI (L6) when attached; all NULL in headless mode. */
typedef struct {
	bool (*ui_screenshot)(void *ctx, int max_dim, uint8_t **out_png, size_t *out_len,
		int *out_w, int *out_h, char *err, size_t err_cap);
	void (*after_dispatch)(void *ctx);
	/* why the GUI cannot take a call now (a drag, an open dialog), or NULL when it can */
	const char *(*busy)(void *ctx);
	void *ctx;
	/* Free Transform on the active layer/group: the box scaled and rotated about its centre, then
	 * moved; commit = Enter. The real Ctrl+T path, for driving the GUI from tests. */
	bool (*free_transform)(void *ctx, double scale, double angle_deg, double dx, double dy, bool commit, char *err, size_t err_cap);
} LlmHost;

void llm_result_free(LlmResult *r);

/* Single dispatcher entry point. Never opens a blocking dialog (guards Services callbacks). */
void llm_dispatch_tool(Session *s, const LlmHost *host, const char *tool_name,
	const JsonVal *args, LlmResult *out);

/* Pure JSON-RPC 2.0 MCP message handler.
 * Returns a heap-allocated JSON response string (caller calls xfree), or NULL for notifications. */
char *llm_mcp_handle_request(Session *s, const LlmHost *host,
	const char *req_json, size_t req_len, bool *out_has_reply);

/* ---- Phase 2: shared settings structs and schema-driven dialog operations ---- */

typedef struct {
	int w, h;
	float dpi;
	bool resample;
	ResampleMode mode;
	bool scale_styles;
} LlmImageSizeSettings;

typedef struct {
	int w, h;
	int anchor_x, anchor_y; /* 0 left/top, 1 center, 2 right/bottom */
	ExtColorKind ext;
} LlmCanvasSizeSettings;

typedef struct {
	double deg_cw;
	InterpMode interp;
} LlmRotateCanvasSettings;

typedef struct {
	TrimBasedOn based;
	bool top, bottom, left, right;
} LlmTrimSettings;

typedef struct {
	int kind; /* 0=FG, 1=BG, 2=Color, 3=Pattern, 4=Black, 5=Gray, 6=White */
	float color[4];
	float opacity;
	BlendMode mode;
	bool preserve_alpha;
	float pat_scale, pat_angle;
} LlmFillSettings;

typedef struct {
	float width;
	int position; /* 0=Inside, 1=Center, 2=Outside */
	float color[4];
	float opacity;
	BlendMode mode;
	bool preserve_alpha;
} LlmStrokeSettings;

bool llm_apply_image_size(Session *s, const LlmImageSizeSettings *p, char *err, size_t cap);
bool llm_apply_canvas_size(Session *s, const LlmCanvasSizeSettings *p, char *err, size_t cap);
bool llm_apply_rotate_canvas(Session *s, const LlmRotateCanvasSettings *p, char *err, size_t cap);
bool llm_apply_trim(Session *s, const LlmTrimSettings *p, char *err, size_t cap);
bool llm_apply_fill(Session *s, const LlmFillSettings *p, char *err, size_t cap);
bool llm_apply_stroke(Session *s, const LlmStrokeSettings *p, char *err, size_t cap);

typedef struct {
	const char *id;          /* canonical command id, e.g. "filter.gaussianBlur" */
	const char *desc;        /* short human/LLM description */
	const char *schema_json; /* JSON Schema object for the settings parameter */
	bool (*enabled)(Session *s);
	bool (*apply)(Session *s, const JsonVal *settings, char *err, size_t err_cap);
	/* generated operations (llm_ops_2.c) carry their table row instead */
	const void *data;
	bool (*apply_data)(Session *s, const void *data, const JsonVal *settings, char *err, size_t err_cap);
} LlmOpSpec;

const LlmOpSpec *llm_op_find(const char *id);
int llm_op_count(void);
const LlmOpSpec *llm_op_at(int index);
bool llm_op_run(Session *s, const char *id, const JsonVal *settings, char *err, size_t err_cap);

/* Strict schema checks (llm_schema.c): every key known, every type and range right. lint is the
 * build gate's: every numeric property declares minimum and maximum, every array maxItems. */
bool llm_schema_check(const char *schema_json, const JsonVal *v, char *err, size_t err_cap);
bool llm_schema_lint(const char *schema_json, char *err, size_t err_cap);
const JsonVal *llm_schema_parsed(const char *schema_json);
/* schema text with @BLEND@ and @COLOR@ expanded into pool; NULL when the pool is full */
const char *llm_schema_expand(const char *text, char *pool, size_t pool_cap, size_t *used);
const char *llm_color_schema(void);
void llm_schema_cache_free(void);

/* The MCP tools (llm_mcp.c). */
int llm_tool_count(void);
const char *llm_tool_name(int i);
const char *llm_tool_schema(const char *name);

/* The contract gate (llm_selftest.c): run by cphoto.exe --llm-selftest after every build and by
 * tests/test_llm_api.c. menu is the menu's entries (the menu catalog is L6, so the caller passes
 * it: menu_catalog_llm_items). Writes one line per failure to report; returns the failures. */
typedef struct { const char *id, *label; } LlmMenuItem;
int llm_selftest(Services sv, const LlmMenuItem *menu, int nmenu, char *report, size_t cap);

/* True if menu catalog id (after alias resolution) is reachable by an LLM via command_run or a tool. */
bool llm_menu_reachable(const char *catalog_id);

/* Internal helpers shared across llm_*.c */
const char *llm_alias(const char *id);
bool llm_parse_color(const JsonVal *v, float out[4]);
BlendMode llm_parse_blend(const char *name, BlendMode def);
const char *llm_blend_key(BlendMode m);
SelOp llm_parse_sel_op(const char *name);
const char *llm_layer_kind_name(LayerKind k);
void llm_settle(Session *s);
void llm_tool_select_rect(Session *s, const JsonVal *args, LlmResult *out);
void llm_tool_select_ellipse(Session *s, const JsonVal *args, LlmResult *out);
void llm_tool_select_lasso(Session *s, const JsonVal *args, LlmResult *out);
void llm_tool_select_subject(Session *s, const JsonVal *args, LlmResult *out);
void llm_tool_select_object(Session *s, const JsonVal *args, LlmResult *out);
void llm_tool_paint_stroke(Session *s, const JsonVal *args, LlmResult *out);
void llm_tool_render(Session *s, const JsonVal *args, LlmResult *out);
const LlmOpSpec *llm_ops2_table(int *out_count);

#endif
