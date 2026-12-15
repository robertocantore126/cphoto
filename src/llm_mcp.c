/* MCP JSON-RPC 2.0 protocol handler (L5, pure buffer-to-buffer, no stdio/Win32). */
#define PC_MEM_TAG MEM_MISC
#include "llm.h"
#include "trace/trace.h"
#include <stdio.h>
#include <string.h>

typedef struct {
	const char *name;
	const char *desc;
	const char *schema;
} McpToolDef;

#define XY "\"x\":{\"type\":\"integer\",\"minimum\":-30000,\"maximum\":30000},\"y\":{\"type\":\"integer\",\"minimum\":-30000,\"maximum\":30000}"
#define WH "\"w\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":30000},\"h\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":30000}"
#define SELOP "\"op\":{\"type\":\"string\",\"enum\":[\"new\",\"add\",\"subtract\",\"intersect\"],\"default\":\"new\"}"
#define AA "\"aa\":{\"type\":\"boolean\",\"default\":true,\"description\":\"anti-aliased edge\"}"
#define POINTS(n, d) "\"points\":{\"type\":\"array\",\"minItems\":" #n ",\"maxItems\":100000,\"description\":\"" d "\",\"items\":{\"type\":\"array\",\"minItems\":2,\"maxItems\":3,\"items\":{\"type\":\"number\",\"minimum\":-30000,\"maximum\":30000}}}"
#define EMPTY "{\"type\":\"object\",\"additionalProperties\":false,\"properties\":{}}"

static const McpToolDef MCP_TOOLS[] = {
	{ "doc_new", "Create a new blank document.",
		"{\"type\":\"object\",\"additionalProperties\":false,\"properties\":{"
		"\"width\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":30000,\"default\":1024},"
		"\"height\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":30000,\"default\":1024},"
		"\"background\":{\"type\":\"string\",\"enum\":[\"white\",\"black\",\"transparent\",\"background_color\"],\"default\":\"white\"},"
		"\"name\":{\"type\":\"string\",\"maxLength\":255,\"default\":\"Untitled\"},"
		"\"dpi\":{\"type\":\"number\",\"minimum\":1,\"maximum\":10000,\"default\":72}}}" },
	{ "doc_open", "Open an image or document (.pcc, .psd, .psb, .png, .jpg, .bmp, .tif).",
		"{\"type\":\"object\",\"additionalProperties\":false,\"required\":[\"path\"],\"properties\":{\"path\":{\"type\":\"string\",\"maxLength\":1024}}}" },
	{ "doc_save", "Save the open document (.pcc, .psd, .png, .jpg); without a path, to its own file.",
		"{\"type\":\"object\",\"additionalProperties\":false,\"properties\":{"
		"\"path\":{\"type\":\"string\",\"maxLength\":1024},"
		"\"jpeg_quality\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":100,\"default\":90}}}" },
	{ "doc_info", "Document metadata: size, mode, depth, selection, history, active layer.", EMPTY },
	{ "layers_get", "The layer stack, bottom to top.", EMPTY },
	{ "layer_set", "Change one layer (by index or id, default the active one). All values are checked before any is applied; the changes are one history step.",
		"{\"type\":\"object\",\"additionalProperties\":false,\"properties\":{"
		"\"index\":{\"type\":\"integer\",\"minimum\":0,\"maximum\":100000},"
		"\"id\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":9007199254740991},"
		"\"name\":{\"type\":\"string\",\"maxLength\":255},"
		"\"visible\":{\"type\":\"boolean\"},"
		"\"opacity\":{\"type\":\"number\",\"minimum\":0,\"maximum\":100,\"description\":\"%\"},"
		"\"fill_opacity\":{\"type\":\"number\",\"minimum\":0,\"maximum\":100,\"description\":\"%\"},"
		"\"blend\":@BLEND@,"
		"\"clipped\":{\"type\":\"boolean\"},"
		"\"order\":{\"type\":\"integer\",\"minimum\":0,\"maximum\":100000,\"description\":\"new index in the stack\"},"
		"\"active\":{\"type\":\"boolean\"}}}" },
	{ "commands_list", "List commands and parameterized operations, with enabled state and settings schemas.",
		"{\"type\":\"object\",\"additionalProperties\":false,\"properties\":{"
		"\"enabled_only\":{\"type\":\"boolean\",\"default\":false},"
		"\"prefix\":{\"type\":\"string\",\"maxLength\":128}}}" },
	{ "command_run", "Run a command or parameterized operation by id (e.g. 'layer.new', 'filter.gaussianBlur'). settings must match the operation's schema from commands_list.",
		"{\"type\":\"object\",\"additionalProperties\":false,\"required\":[\"id\"],\"properties\":{"
		"\"id\":{\"type\":\"string\",\"maxLength\":128},"
		"\"settings\":{\"type\":\"object\",\"additionalProperties\":true,\"description\":\"checked against the operation's own schema\"}}}" },
	{ "select_rect", "Make or change a rectangular selection.",
		"{\"type\":\"object\",\"additionalProperties\":false,\"required\":[\"x\",\"y\",\"w\",\"h\"],\"properties\":{" XY "," WH "," SELOP "}}" },
	{ "select_ellipse", "Make or change an elliptical selection.",
		"{\"type\":\"object\",\"additionalProperties\":false,\"required\":[\"x\",\"y\",\"w\",\"h\"],\"properties\":{" XY "," WH "," SELOP "," AA "}}" },
	{ "select_lasso", "Make or change a polygonal selection from [x, y] points.",
		"{\"type\":\"object\",\"additionalProperties\":false,\"required\":[\"points\"],\"properties\":{" POINTS(3, "[x, y] vertices") "," SELOP "," AA "}}" },
	{ "select_subject", "AI Select Subject.",
		"{\"type\":\"object\",\"additionalProperties\":false,\"properties\":{" SELOP "," AA ",\"all_layers\":{\"type\":\"boolean\"}}}" },
	{ "select_object", "AI Object Selection inside a box {x,y,w,h} or from a seed point {x,y}.",
		"{\"type\":\"object\",\"additionalProperties\":false,\"properties\":{"
		"\"box\":{\"type\":\"object\",\"additionalProperties\":false,\"required\":[\"x\",\"y\",\"w\",\"h\"],\"properties\":{" XY "," WH "}},"
		"\"point\":{\"type\":\"object\",\"additionalProperties\":false,\"required\":[\"x\",\"y\"],\"properties\":{" XY "}},"
		SELOP "," AA ",\"all_layers\":{\"type\":\"boolean\"}}}" },
	{ "paint_stroke", "Paint one brush, pencil or eraser stroke through [x, y] or [x, y, pressure 0..1] points. The user's own tool, brush and colour are left as they were.",
		"{\"type\":\"object\",\"additionalProperties\":false,\"required\":[\"points\"],\"properties\":{" POINTS(1, "[x, y] or [x, y, pressure]") ","
		"\"tool\":{\"type\":\"string\",\"enum\":[\"brush\",\"pencil\",\"eraser\"],\"default\":\"brush\"},"
		"\"size\":{\"type\":\"number\",\"minimum\":1,\"maximum\":5000,\"description\":\"px\"},"
		"\"hardness\":{\"type\":\"number\",\"minimum\":0,\"maximum\":100,\"description\":\"%\"},"
		"\"opacity\":{\"type\":\"number\",\"minimum\":0,\"maximum\":100,\"description\":\"%\"},"
		"\"flow\":{\"type\":\"number\",\"minimum\":1,\"maximum\":100,\"description\":\"%\"},"
		"\"spacing\":{\"type\":\"number\",\"minimum\":1,\"maximum\":500,\"description\":\"% of the size\"},"
		"\"blend\":@BLEND@,"
		"\"color\":@COLOR@}}" },
	{ "undo", "Undo the last history step.", EMPTY },
	{ "redo", "Redo the next history step.", EMPTY },
	{ "history_get", "The document's history states.", EMPTY },
	{ "render", "Render the composite, one layer, or a region as a downscaled PNG.",
		"{\"type\":\"object\",\"additionalProperties\":false,\"properties\":{"
		"\"layer\":{\"type\":\"integer\",\"minimum\":0,\"maximum\":100000,\"description\":\"render this layer index alone\"},"
		"\"region\":{\"type\":\"object\",\"additionalProperties\":false,\"required\":[\"x\",\"y\",\"w\",\"h\"],\"properties\":{" XY "," WH "}},"
		"\"max_dim\":{\"type\":\"integer\",\"minimum\":16,\"maximum\":4096,\"default\":1024}}}" },
	{ "ui_screenshot", "Capture the live cphoto window as a PNG (needs --mcp --attach).",
		"{\"type\":\"object\",\"additionalProperties\":false,\"properties\":{"
		"\"max_dim\":{\"type\":\"integer\",\"minimum\":64,\"maximum\":4096,\"default\":1280}}}" },
	{ "ui_free_transform", "Free Transform (Ctrl+T) the active layer or group in the live window: scale and rotate the box about its centre, move it, and apply it like Enter unless commit is false (needs --mcp --attach).",
		"{\"type\":\"object\",\"additionalProperties\":false,\"properties\":{"
		"\"scale\":{\"type\":\"number\",\"minimum\":0.01,\"maximum\":100,\"default\":1},"
		"\"angle\":{\"type\":\"number\",\"minimum\":-360,\"maximum\":360,\"default\":0,\"description\":\"degrees clockwise\"},"
		"\"dx\":{\"type\":\"number\",\"minimum\":-100000,\"maximum\":100000,\"default\":0},"
		"\"dy\":{\"type\":\"number\",\"minimum\":-100000,\"maximum\":100000,\"default\":0},"
		"\"commit\":{\"type\":\"boolean\",\"default\":true}}}" },
};

/* the schemas with @BLEND@ / @COLOR@ expanded, built once */
static const char *g_tool_schema[sizeof MCP_TOOLS / sizeof MCP_TOOLS[0]];
static char g_tool_pool[48 * 1024];

static const char *tool_schema_at(int i) {
	if (!g_tool_schema[0]) {
		size_t used = 0;
		for (int k = 0; k < (int)(sizeof MCP_TOOLS / sizeof MCP_TOOLS[0]); k++) {
			const char *x = llm_schema_expand(MCP_TOOLS[k].schema, g_tool_pool, sizeof g_tool_pool, &used);
			g_tool_schema[k] = x ? x : MCP_TOOLS[k].schema;
		}
	}
	return g_tool_schema[i];
}

int llm_tool_count(void) { return (int)(sizeof MCP_TOOLS / sizeof MCP_TOOLS[0]); }
const char *llm_tool_name(int i) { return i >= 0 && i < llm_tool_count() ? MCP_TOOLS[i].name : NULL; }
const char *llm_tool_schema(const char *name) {
	for (int i = 0; name && i < llm_tool_count(); i++)
		if (!strcmp(MCP_TOOLS[i].name, name)) return tool_schema_at(i);
	return NULL;
}

static char *make_rpc_error(const JsonVal *id, int code, const char *msg) {
	JsonBuf b; jbuf_init(&b);
	jbuf_cstr(&b, "{\"jsonrpc\":\"2.0\",\"id\":");
	jbuf_val(&b, id);
	jbuf_cstr(&b, ",\"error\":{\"code\":");
	jbuf_int(&b, code);
	jbuf_cstr(&b, ",\"message\":");
	jbuf_str(&b, msg ? msg : "error");
	jbuf_cstr(&b, "}}");
	return b.data;
}

static char *handle_initialize(const JsonVal *id) {
	JsonBuf b; jbuf_init(&b);
	jbuf_cstr(&b, "{\"jsonrpc\":\"2.0\",\"id\":");
	jbuf_val(&b, id);
	jbuf_cstr(&b, ",\"result\":{\"protocolVersion\":\"2024-11-05\","
		"\"capabilities\":{\"tools\":{}},"
		"\"serverInfo\":{\"name\":\"cphoto\",\"version\":\"1.0.0\"}}}");
	return b.data;
}

static char *handle_tools_list(const JsonVal *id) {
	JsonBuf b; jbuf_init(&b);
	jbuf_cstr(&b, "{\"jsonrpc\":\"2.0\",\"id\":");
	jbuf_val(&b, id);
	jbuf_cstr(&b, ",\"result\":{\"tools\":[");
	size_t n = sizeof MCP_TOOLS / sizeof MCP_TOOLS[0];
	for (size_t i = 0; i < n; i++) {
		if (i) jbuf_cstr(&b, ",");
		jbuf_cstr(&b, "{\"name\":"); jbuf_str(&b, MCP_TOOLS[i].name);
		jbuf_cstr(&b, ",\"description\":"); jbuf_str(&b, MCP_TOOLS[i].desc);
		jbuf_cstr(&b, ",\"inputSchema\":"); jbuf_cstr(&b, tool_schema_at((int)i));
		jbuf_cstr(&b, "}");
	}
	jbuf_cstr(&b, "]}}");
	return b.data;
}

static char *handle_tools_call(Session *s, const LlmHost *host, const JsonVal *id, const JsonVal *params) {
	const char *name = json_str(json_get(params, "name"), NULL);
	if (!name || !name[0]) return make_rpc_error(id, -32602, "tools/call requires 'name'");
	const JsonVal *args = json_get(params, "arguments");
	LlmResult r;
	llm_dispatch_tool(s, host, name, args, &r);

	JsonBuf b; jbuf_init(&b);
	jbuf_cstr(&b, "{\"jsonrpc\":\"2.0\",\"id\":");
	jbuf_val(&b, id);
	jbuf_cstr(&b, ",\"result\":{\"content\":[");
	if (!r.ok) {
		jbuf_cstr(&b, "{\"type\":\"text\",\"text\":");
		JsonBuf eb; jbuf_init(&eb);
		jbuf_cstr(&eb, "{\"error\":"); jbuf_str(&eb, r.error); jbuf_cstr(&eb, "}");
		jbuf_str(&b, eb.data);
		jbuf_free(&eb);
		jbuf_cstr(&b, "}],\"isError\":true}}");
	} else if (r.is_image && r.png && r.png_len > 0) {
		char *b64 = json_base64_encode(r.png, r.png_len, NULL);
		jbuf_cstr(&b, "{\"type\":\"image\",\"data\":");
		jbuf_str(&b, b64);
		jbuf_cstr(&b, ",\"mimeType\":\"image/png\"}");
		xfree(b64);
		if (r.json) {
			jbuf_cstr(&b, ",{\"type\":\"text\",\"text\":");
			jbuf_str(&b, r.json);
			jbuf_cstr(&b, "}");
		}
		jbuf_cstr(&b, "],\"isError\":false}}");
	} else {
		jbuf_cstr(&b, "{\"type\":\"text\",\"text\":");
		jbuf_str(&b, r.json ? r.json : "{}");
		jbuf_cstr(&b, "}],\"isError\":false}}");
	}
	llm_result_free(&r);
	return b.data;
}

char *llm_mcp_handle_request(Session *s, const LlmHost *host,
	const char *req_json, size_t req_len, bool *out_has_reply) {
	if (out_has_reply) *out_has_reply = true;
	PC_ZONE_BEGIN("llm.mcp_request", CAT_CPU);
	char err[160] = "";
	JsonVal *req = json_parse(req_json, req_len, err, sizeof err);
	if (!req || req->type != JSON_OBJECT) {
		json_free(req);
		PC_ZONE_END();
		return make_rpc_error(NULL, -32700, err[0] ? err : "parse error");
	}
	const JsonVal *id = json_get(req, "id");
	const char *method = json_str(json_get(req, "method"), NULL);
	const JsonVal *params = json_get(req, "params");

	if (!method) {
		char *resp = make_rpc_error(id, -32600, "missing method");
		json_free(req);
		PC_ZONE_END();
		return resp;
	}
	if (!id || strncmp(method, "notifications/", 12) == 0) {
		if (out_has_reply) *out_has_reply = false;
		json_free(req);
		PC_ZONE_END();
		return NULL;
	}

	char *resp = NULL;
	if (strcmp(method, "initialize") == 0) resp = handle_initialize(id);
	else if (strcmp(method, "ping") == 0) {
		JsonBuf b; jbuf_init(&b);
		jbuf_cstr(&b, "{\"jsonrpc\":\"2.0\",\"id\":"); jbuf_val(&b, id); jbuf_cstr(&b, ",\"result\":{}}");
		resp = b.data;
	} else if (strcmp(method, "tools/list") == 0) resp = handle_tools_list(id);
	else if (strcmp(method, "tools/call") == 0) resp = handle_tools_call(s, host, id, params);
	else resp = make_rpc_error(id, -32601, "method not found");

	json_free(req);
	PC_ZONE_END();
	return resp;
}
