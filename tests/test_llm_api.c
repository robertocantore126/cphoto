/* Gate: drives every LLM tool and parameterized operation through the dispatcher and MCP
 * JSON-RPC protocol, asserting invariants: history integrity, clean composite cache, valid PNG
 * rendering, structured errors, and zero blocking dialogs. */
#define PC_MEM_TAG MEM_MISC
#include "llm.h"
#include "menu_catalog.h"
#include "io.h"
#include "plat.h"
#include "trace/trace.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fail;
static int g_dialog_triggered;

#define CHECK(cond, msg) do { \
	if (!(cond)) { fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg)); g_fail++; } \
} while (0)

/* Sentinel Services callbacks: must NEVER be called by any LLM dispatch. */
static bool sentinel_open(void *a, wchar_t *o, int c) { (void)a; (void)o; (void)c; g_dialog_triggered++; return false; }
static bool sentinel_save(void *a, wchar_t *o, int c, const char *n, bool f) { (void)a; (void)o; (void)c; (void)n; (void)f; g_dialog_triggered++; return false; }
static void sentinel_new(void *a) { (void)a; g_dialog_triggered++; }
static void sentinel_msg(void *a, const char *t, const char *m) { (void)a; (void)t; (void)m; g_dialog_triggered++; }

static void call_tool(Session *s, const LlmHost *host, const char *name, const char *args_json, LlmResult *out) {
	char err[128] = "";
	JsonVal *args = args_json ? json_parse(args_json, strlen(args_json), err, sizeof err) : NULL;
	CHECK(!args_json || args != NULL, "test args JSON must parse");
	llm_dispatch_tool(s, host, name, args, out);
	json_free(args);
}

static bool composite_is_clean(Session *s) {
	if (!s || !s->doc) return true;
	Rect dirty = cache_update(&s->cache, s->doc);
	return rect_is_empty(dirty);
}

static void test_json_roundtrip(void) {
	const char *src = "{\"a\":1,\"b\":-2.5,\"c\":[true,false,null,\"hi\\n\\u0041\"]}";
	char err[128] = "";
	JsonVal *v = json_parse(src, strlen(src), err, sizeof err);
	CHECK(v != NULL, "json_parse valid object");
	CHECK(json_int(json_get(v, "a"), 0) == 1, "json_int");
	CHECK(fabs(json_num(json_get(v, "b"), 0.0) - (-2.5)) < 1e-6, "json_num");
	const JsonVal *arr = json_get(v, "c");
	CHECK(arr && arr->type == JSON_ARRAY && arr->count == 4, "json array");
	CHECK(json_bool(json_at(arr, 0), false) == true, "json bool true");
	CHECK(json_bool(json_at(arr, 1), true) == false, "json bool false");
	CHECK(strcmp(json_str(json_at(arr, 3), ""), "hi\nA") == 0, "json unicode + escape");
	json_free(v);

	JsonVal *bad = json_parse("{bad}", 5, err, sizeof err);
	CHECK(bad == NULL && err[0] != 0, "json_parse rejects invalid JSON");
}

static void test_mcp_protocol(Session *s) {
	bool has_reply = false;
	const char *init_req = "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\",\"params\":{}}";
	char *resp = llm_mcp_handle_request(s, NULL, init_req, strlen(init_req), &has_reply);
	CHECK(has_reply && resp && strstr(resp, "\"protocolVersion\"") && strstr(resp, "\"cphoto\""), "MCP initialize");
	xfree(resp);

	const char *notif = "{\"jsonrpc\":\"2.0\",\"method\":\"notifications/initialized\"}";
	resp = llm_mcp_handle_request(s, NULL, notif, strlen(notif), &has_reply);
	CHECK(!has_reply && resp == NULL, "MCP notification produces no reply");

	const char *list_req = "{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"tools/list\"}";
	resp = llm_mcp_handle_request(s, NULL, list_req, strlen(list_req), &has_reply);
	CHECK(has_reply && resp && strstr(resp, "\"doc_new\"") && strstr(resp, "\"render\"") && strstr(resp, "\"ui_screenshot\""), "MCP tools/list");
	xfree(resp);

	const char *ping_req = "{\"jsonrpc\":\"2.0\",\"id\":3,\"method\":\"ping\"}";
	resp = llm_mcp_handle_request(s, NULL, ping_req, strlen(ping_req), &has_reply);
	CHECK(has_reply && resp && strstr(resp, "\"result\":{}"), "MCP ping");
	xfree(resp);

	const char *bad_req = "{not json";
	resp = llm_mcp_handle_request(s, NULL, bad_req, strlen(bad_req), &has_reply);
	CHECK(has_reply && resp && strstr(resp, "-32700"), "MCP parse error");
	xfree(resp);
}

static void test_doc_layers_paint_select(Session *s) {
	LlmResult r;

	/* doc_new + doc_info */
	call_tool(s, NULL, "doc_new", "{\"width\":256,\"height\":256,\"background\":\"white\",\"name\":\"gate\"}", &r);
	CHECK(r.ok && s->doc && s->doc->w == 256 && s->doc->h == 256, "doc_new creates 256x256 doc");
	CHECK(composite_is_clean(s), "composite clean after doc_new");
	llm_result_free(&r);

	call_tool(s, NULL, "doc_info", "{}", &r);
	CHECK(r.ok && r.json && strstr(r.json, "\"width\":256") && strstr(r.json, "\"gate\""), "doc_info returns dimensions");
	llm_result_free(&r);

	/* command_run: layer.new */
	int h0 = s->hist_pos;
	call_tool(s, NULL, "command_run", "{\"id\":\"layer.new\"}", &r);
	CHECK(r.ok && s->doc->nlayers == 2 && s->hist_pos == h0 + 1, "command_run layer.new adds layer and history");
	llm_result_free(&r);

	/* layers_get + layer_set */
	call_tool(s, NULL, "layers_get", "{}", &r);
	CHECK(r.ok && r.json && strstr(r.json, "\"count\":2"), "layers_get reports 2 layers");
	llm_result_free(&r);

	call_tool(s, NULL, "layer_set", "{\"index\":1,\"name\":\"Paint\",\"opacity\":80,\"blend\":\"multiply\",\"visible\":true,\"clipped\":false}", &r);
	CHECK(r.ok && strcmp(s->doc->layers[1]->name, "Paint") == 0 && s->doc->layers[1]->blend == BLEND_MULTIPLY, "layer_set updates name and blend");
	CHECK(fabsf(s->doc->layers[1]->opacity - 0.8f) < 0.01f, "layer_set updates opacity");
	llm_result_free(&r);

	/* paint_stroke */
	call_tool(s, NULL, "paint_stroke", "{\"points\":[[20,20],[200,200]],\"tool\":\"brush\",\"size\":24,\"hardness\":100,\"opacity\":100,\"color\":\"#ff0000\"}", &r);
	CHECK(r.ok && composite_is_clean(s), "paint_stroke succeeds and settles composite");
	llm_result_free(&r);

	/* selections: rect, ellipse, lasso, object, subject */
	call_tool(s, NULL, "select_rect", "{\"x\":10,\"y\":10,\"w\":100,\"h\":100}", &r);
	CHECK(r.ok && s->doc->has_selection, "select_rect creates selection");
	llm_result_free(&r);

	call_tool(s, NULL, "select_ellipse", "{\"x\":50,\"y\":50,\"w\":80,\"h\":80,\"op\":\"add\"}", &r);
	CHECK(r.ok && s->doc->has_selection, "select_ellipse adds selection");
	llm_result_free(&r);

	call_tool(s, NULL, "select_lasso", "{\"points\":[[10,10],[120,20],[60,140]],\"op\":\"new\"}", &r);
	CHECK(r.ok && s->doc->has_selection, "select_lasso creates polygon selection");
	llm_result_free(&r);

	call_tool(s, NULL, "select_object", "{\"box\":{\"x\":10,\"y\":10,\"w\":120,\"h\":120}}", &r);
	CHECK(r.ok, "select_object completes without blocking");
	llm_result_free(&r);

	call_tool(s, NULL, "select_subject", "{}", &r);
	CHECK(r.ok, "select_subject completes without blocking");
	llm_result_free(&r);

	/* render: composite, single layer, region */
	call_tool(s, NULL, "render", "{\"max_dim\":128}", &r);
	CHECK(r.ok && r.is_image && r.png && r.png_len > 8 && r.png[0] == 0x89 && r.png[1] == 'P' && r.png[2] == 'N' && r.png[3] == 'G', "render returns valid PNG");
	CHECK(r.png_w == 128 && r.png_h == 128, "render downscales to max_dim");
	llm_result_free(&r);

	call_tool(s, NULL, "render", "{\"layer\":1,\"region\":{\"x\":0,\"y\":0,\"w\":64,\"h\":64},\"max_dim\":64}", &r);
	CHECK(r.ok && r.is_image && r.png_w == 64 && r.png_h == 64, "render single layer + region");
	llm_result_free(&r);

	/* history_get, undo, redo */
	int before_undo = s->hist_pos;
	call_tool(s, NULL, "history_get", "{}", &r);
	CHECK(r.ok && r.json && strstr(r.json, "\"states\""), "history_get returns states");
	llm_result_free(&r);

	call_tool(s, NULL, "undo", "{}", &r);
	CHECK(r.ok && s->hist_pos == before_undo - 1 && composite_is_clean(s), "undo steps back cleanly");
	llm_result_free(&r);

	call_tool(s, NULL, "redo", "{}", &r);
	CHECK(r.ok && s->hist_pos == before_undo && composite_is_clean(s), "redo steps forward cleanly");
	llm_result_free(&r);

	/* doc_save + doc_open roundtrip */
	call_tool(s, NULL, "doc_save", "{\"path\":\"obj/tests/llm_gate_out.pcc\"}", &r);
	CHECK(r.ok, "doc_save writes .pcc");
	llm_result_free(&r);

	call_tool(s, NULL, "doc_open", "{\"path\":\"obj/tests/llm_gate_out.pcc\"}", &r);
	CHECK(r.ok && s->doc && s->doc->w == 256 && s->doc->nlayers == 2, "doc_open reloads saved .pcc");
	llm_result_free(&r);
	plat_file_delete(L"obj/tests/llm_gate_out.pcc");
}

static void test_phase2_ops_and_guards(Session *s) {
	LlmResult r;

	/* commands_list includes both standard commands and parameterized ops */
	call_tool(s, NULL, "commands_list", "{\"enabled_only\":true}", &r);
	CHECK(r.ok && r.json && strstr(r.json, "\"filter.gaussianBlur\"") && strstr(r.json, "\"image.imageSize\""), "commands_list exposes parameterized ops");
	llm_result_free(&r);

	/* Parameterized filter.gaussianBlur */
	call_tool(s, NULL, "command_run", "{\"id\":\"filter.gaussianBlur\",\"settings\":{\"radius\":3.0}}", &r);
	CHECK(r.ok && composite_is_clean(s), "filter.gaussianBlur applies cleanly");
	llm_result_free(&r);

	/* Parameterized image.imageSize */
	call_tool(s, NULL, "command_run", "{\"id\":\"image.imageSize\",\"settings\":{\"width\":128,\"height\":128,\"resample\":true,\"method\":\"bilinear\"}}", &r);
	CHECK(r.ok && s->doc->w == 128 && s->doc->h == 128 && composite_is_clean(s), "image.imageSize resizes document");
	llm_result_free(&r);

	/* Parameterized image.canvasSize */
	call_tool(s, NULL, "command_run", "{\"id\":\"image.canvasSize\",\"settings\":{\"width\":160,\"height\":160,\"anchor_x\":\"center\",\"anchor_y\":\"center\",\"extension\":\"transparent\"}}", &r);
	CHECK(r.ok && s->doc->w == 160 && s->doc->h == 160, "image.canvasSize expands canvas");
	llm_result_free(&r);

	/* Parameterized edit.fill */
	call_tool(s, NULL, "command_run", "{\"id\":\"edit.fill\",\"settings\":{\"contents\":\"color\",\"color\":\"#336699\",\"opacity\":50}}", &r);
	CHECK(r.ok && composite_is_clean(s), "edit.fill applies cleanly");
	llm_result_free(&r);

	/* Blocking dialog guard: calling file.open via command_run must NEVER invoke sentinel_open */
	call_tool(s, NULL, "command_run", "{\"id\":\"file.open\"}", &r);
	CHECK(!r.ok && g_dialog_triggered == 0, "file.open returns structured error without invoking dialog");
	llm_result_free(&r);

	/* ui_screenshot in headless mode returns structured error */
	call_tool(s, NULL, "ui_screenshot", "{}", &r);
	CHECK(!r.ok && strstr(r.error, "attach") != NULL, "ui_screenshot headless returns structured error");
	llm_result_free(&r);

	/* MCP tools/call end-to-end with render returning base64 PNG */
	bool has_reply = false;
	const char *call_req = "{\"jsonrpc\":\"2.0\",\"id\":9,\"method\":\"tools/call\",\"params\":{\"name\":\"render\",\"arguments\":{\"max_dim\":64}}}";
	char *resp = llm_mcp_handle_request(s, NULL, call_req, strlen(call_req), &has_reply);
	CHECK(has_reply && resp && strstr(resp, "\"type\":\"image\"") && strstr(resp, "\"mimeType\":\"image/png\""), "MCP tools/call render returns base64 PNG");
	xfree(resp);
}

int main(void) {
	trace_init();
	par_init();
	io_init();

	test_json_roundtrip();

	Session *s = xmalloc(sizeof *s);
	Services sv = { sentinel_open, sentinel_save, sentinel_new, sentinel_msg, NULL, NULL, NULL };
	session_init(s, sv);

	test_mcp_protocol(s);
	test_doc_layers_paint_select(s);
	test_phase2_ops_and_guards(s);

	/* the contract gate build.bat runs on every build, here without the type rasterizer */
	{
		size_t cap = 256 * 1024;
		char *report = xmalloc(cap);
		int nmenu = 0;
		const LlmMenuItem *menu = menu_catalog_llm_items(&nmenu);
		int fails = llm_selftest(sv, menu, nmenu, report, cap);
		if (fails) fputs(report, stderr);
		CHECK(fails == 0, "llm_selftest: the LLM contract holds");
		xfree(report);
	}

	CHECK(g_dialog_triggered == 0, "no blocking dialog callback was ever invoked");

	session_close_document(s);
	xfree(s);

	if (g_fail) {
		fprintf(stderr, "test_llm_api: %d failure(s)\n", g_fail);
		return 1;
	}
	printf("test_llm_api: OK\n");
	return 0;
}
