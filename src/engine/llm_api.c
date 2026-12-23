/* Core LLM dispatcher and document/layer/command/history tools (L5). */
#define PC_MEM_TAG MEM_MISC
#include "llm.h"
#include "engine_fx_later.h"
#include "plat.h"
#include "trace/trace.h"
#include <stdio.h>
#include <ctype.h>
#include <string.h>

/* ---- shared helpers ---- */

void llm_result_free(LlmResult *r) {
	if (!r) return;
	xfree(r->json);
	xfree(r->png);
	memset(r, 0, sizeof *r);
}

static void res_fail(LlmResult *out, const char *msg) {
	out->ok = false;
	snprintf(out->error, sizeof out->error, "%s", msg ? msg : "error");
}

static void res_ok_buf(LlmResult *out, JsonBuf *b) {
	out->ok = true;
	out->json = b->data ? b->data : xstrdup("{}");
	b->data = NULL;
	b->len = b->cap = 0;
}

void llm_settle(Session *s) {
	int guard = 0;
	while (s && s->doc && !rect_is_empty(cache_update(&s->cache, s->doc)) && guard++ < 200000) { }
}

const char *llm_layer_kind_name(LayerKind k) {
	switch (k) {
	case LAYER_RASTER: return "raster";
	case LAYER_GROUP: return "group";
	case LAYER_ADJUSTMENT: return "adjustment";
	case LAYER_FILL: return "fill";
	case LAYER_TEXT: return "text";
	case LAYER_SHAPE: return "shape";
	case LAYER_SMART: return "smart";
	default: return "unknown";
	}
}

static bool ci_eq(const char *a, const char *b) {
	if (!a || !b) return false;
	while (*a && *b) {
		if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return false;
		a++; b++;
	}
	return *a == 0 && *b == 0;
}

/* A blend mode's LLM key: its name in snake case, "Linear Dodge (Add)" -> "linear_dodge_add".
 * Schemas list these keys; the display names are accepted too. */
const char *llm_blend_key(BlendMode m) {
	static char keys[BLEND_COUNT][32];
	if ((int)m < 0 || m >= BLEND_COUNT) return "normal";
	if (!keys[m][0]) {
		const char *n = blend_name(m);
		size_t o = 0;
		bool sep = false;
		for (; *n && o + 1 < sizeof keys[m]; n++) {
			char c = *n;
			if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) { if (sep && o) keys[m][o++] = '_'; keys[m][o++] = c; sep = false; }
			else if (c >= 'A' && c <= 'Z') { if (sep && o) keys[m][o++] = '_'; keys[m][o++] = (char)(c - 'A' + 'a'); sep = false; }
			else sep = true;
		}
		keys[m][o] = 0;
	}
	return keys[m];
}

BlendMode llm_parse_blend(const char *name, BlendMode def) {
	if (!name || !name[0]) return def;
	for (int i = 0; i < BLEND_COUNT; i++)
		if (ci_eq(llm_blend_key((BlendMode)i), name) || ci_eq(blend_name((BlendMode)i), name)) return (BlendMode)i;
	return def;
}

SelOp llm_parse_sel_op(const char *name) {
	if (!name) return SEL_NEW;
	if (ci_eq(name, "add")) return SEL_ADD;
	if (ci_eq(name, "subtract") || ci_eq(name, "sub")) return SEL_SUB;
	if (ci_eq(name, "intersect")) return SEL_INTERSECT;
	return SEL_NEW;
}

static int hex_nibble(char c) {
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	return -1;
}

bool llm_parse_color(const JsonVal *v, float out[4]) {
	if (!v) return false;
	if (v->type == JSON_STR && v->str) {
		const char *s = v->str;
		if (s[0] == '#') s++;
		size_t n = strlen(s);
		if (n == 6 || n == 8) {
			int b[8];
			for (size_t i = 0; i < n; i++) {
				b[i] = hex_nibble(s[i]);
				if (b[i] < 0) return false;
			}
			out[0] = ((b[0] << 4) | b[1]) / 255.0f;
			out[1] = ((b[2] << 4) | b[3]) / 255.0f;
			out[2] = ((b[4] << 4) | b[5]) / 255.0f;
			out[3] = (n == 8) ? (((b[6] << 4) | b[7]) / 255.0f) : 1.0f;
			return true;
		}
		return false;
	}
	/* [r, g, b(, a)] always in 0..255: guessing the scale from the values read [1, 1, 1] as white */
	if (v->type == JSON_ARRAY && (v->count == 3 || v->count == 4)) {
		for (int i = 0; i < v->count; i++) {
			const JsonVal *c = json_at(v, i);
			if (!c || c->type != JSON_NUM || !(c->num >= 0.0 && c->num <= 255.0)) return false;
			out[i] = (float)(c->num / 255.0);
		}
		if (v->count == 3) out[3] = 1.0f;
		return true;
	}
	return false;
}

/* ---- non-blocking Services guard (never open a modal dialog during LLM calls) ---- */

static char g_guard_msg[192];

static bool guard_pick_open(void *ctx, wchar_t *out, int cap) {
	(void)ctx; (void)out; (void)cap;
	snprintf(g_guard_msg, sizeof g_guard_msg, "blocking open dialog suppressed; use doc_open with a path");
	return false;
}

static bool guard_pick_save(void *ctx, wchar_t *out, int cap, const char *name, bool flat) {
	(void)ctx; (void)out; (void)cap; (void)name; (void)flat;
	snprintf(g_guard_msg, sizeof g_guard_msg, "blocking save dialog suppressed; use doc_save with a path");
	return false;
}

static void guard_new_dialog(void *ctx) {
	(void)ctx;
	snprintf(g_guard_msg, sizeof g_guard_msg, "blocking new-document dialog suppressed; use doc_new");
}

static void guard_message(void *ctx, const char *title, const char *text) {
	(void)ctx;
	snprintf(g_guard_msg, sizeof g_guard_msg, "%s: %s", title ? title : "notice", text ? text : "");
}

/* ---- document tools ---- */

static void write_doc_info_obj(const Session *s, JsonBuf *b) {
	const Document *d = s->doc;
	jbuf_cstr(b, "{");
	jbuf_key(b, "has_document"); jbuf_bool(b, d != NULL);
	if (d) {
		char path_utf8[520] = "";
		if (d->path[0]) plat_utf16_to_utf8(d->path, path_utf8, sizeof path_utf8);
		jbuf_cstr(b, ","); jbuf_key(b, "id"); jbuf_u64(b, d->id);
		jbuf_cstr(b, ","); jbuf_key(b, "name"); jbuf_str(b, d->name);
		jbuf_cstr(b, ","); jbuf_key(b, "path"); jbuf_str(b, path_utf8);
		jbuf_cstr(b, ","); jbuf_key(b, "width"); jbuf_int(b, d->w);
		jbuf_cstr(b, ","); jbuf_key(b, "height"); jbuf_int(b, d->h);
		jbuf_cstr(b, ","); jbuf_key(b, "dpi"); jbuf_num(b, d->dpi);
		jbuf_cstr(b, ","); jbuf_key(b, "mode"); jbuf_str(b, mode_name(d->mode));
		jbuf_cstr(b, ","); jbuf_key(b, "depth"); jbuf_str(b, sample_name(d->depth));
		jbuf_cstr(b, ","); jbuf_key(b, "layer_count"); jbuf_int(b, d->nlayers);
		jbuf_cstr(b, ","); jbuf_key(b, "active_layer"); jbuf_int(b, d->active);
		jbuf_cstr(b, ","); jbuf_key(b, "modified"); jbuf_bool(b, s->modified);
		jbuf_cstr(b, ","); jbuf_key(b, "has_selection"); jbuf_bool(b, d->has_selection);
		if (d->has_selection) {
			Rect sb = sel_bounds(d);
			jbuf_cstr(b, ","); jbuf_key(b, "selection_bounds");
			jbuf_cstr(b, "{\"x\":"); jbuf_int(b, sb.x0);
			jbuf_cstr(b, ",\"y\":"); jbuf_int(b, sb.y0);
			jbuf_cstr(b, ",\"w\":"); jbuf_int(b, rect_w(sb));
			jbuf_cstr(b, ",\"h\":"); jbuf_int(b, rect_h(sb));
			jbuf_cstr(b, "}");
		}
		jbuf_cstr(b, ","); jbuf_key(b, "history_count"); jbuf_int(b, s->nhist);
		jbuf_cstr(b, ","); jbuf_key(b, "history_pos"); jbuf_int(b, s->hist_pos);
		jbuf_cstr(b, ","); jbuf_key(b, "tool"); jbuf_str(b, tool_name(s->tool));
	}
	jbuf_cstr(b, "}");
}

static void tool_doc_new(Session *s, const JsonVal *args, LlmResult *out) {
	int w = json_int(json_get(args, "width"), json_int(json_get(args, "w"), 1024));
	int h = json_int(json_get(args, "height"), json_int(json_get(args, "h"), 1024));
	if (w < 1 || h < 1 || w > 30000 || h > 30000) {
		res_fail(out, "width and height must be in 1..30000");
		return;
	}
	const char *bg_s = json_str(json_get(args, "background"), "white");
	int bg = 0;
	if (ci_eq(bg_s, "black")) bg = 1;
	else if (ci_eq(bg_s, "transparent")) bg = 2;
	else if (ci_eq(bg_s, "background_color") || ci_eq(bg_s, "bg")) bg = 3;
	else if (json_get(args, "background") && json_get(args, "background")->type == JSON_NUM)
		bg = iclamp(json_int(json_get(args, "background"), 0), 0, 3);
	const char *name = json_str(json_get(args, "name"), "Untitled");
	session_new_document(s, w, h, bg, name);
	double dpi = json_num(json_get(args, "dpi"), 0.0);
	if (s->doc && dpi > 0.0) s->doc->dpi = (float)dpi;
	llm_settle(s);
	JsonBuf b; jbuf_init(&b);
	write_doc_info_obj(s, &b);
	res_ok_buf(out, &b);
}

static void tool_doc_open(Session *s, const JsonVal *args, LlmResult *out) {
	const char *path = json_str(json_get(args, "path"), NULL);
	if (!path || !path[0]) { res_fail(out, "doc_open requires 'path'"); return; }
	wchar_t wpath[520];
	plat_utf8_to_utf16(path, wpath, 520);
	if (!session_open_path(s, wpath)) {
		res_fail(out, s->status[0] ? s->status : "failed to open document");
		return;
	}
	llm_settle(s);
	JsonBuf b; jbuf_init(&b);
	write_doc_info_obj(s, &b);
	res_ok_buf(out, &b);
}

static void tool_doc_save(Session *s, const JsonVal *args, LlmResult *out) {
	if (!s->doc) { res_fail(out, "no open document"); return; }
	const char *path = json_str(json_get(args, "path"), NULL);
	wchar_t wpath[520];
	if (path && path[0]) {
		plat_utf8_to_utf16(path, wpath, 520);
	} else if (s->doc->path[0]) {
		wcsncpy(wpath, s->doc->path, 519);
		wpath[519] = 0;
	} else {
		res_fail(out, "doc_save requires 'path' for an unsaved document");
		return;
	}
	if (json_has(args, "jpeg_quality"))
		s->jpeg_quality = iclamp(json_int(json_get(args, "jpeg_quality"), 90), 1, 100);
	if (!session_save_path(s, wpath)) {
		res_fail(out, s->status[0] ? s->status : "failed to save document");
		return;
	}
	char saved_utf8[520] = "";
	plat_utf16_to_utf8(wpath, saved_utf8, sizeof saved_utf8);
	JsonBuf b; jbuf_init(&b);
	jbuf_cstr(&b, "{\"saved\":true,\"path\":");
	jbuf_str(&b, saved_utf8);
	jbuf_cstr(&b, "}");
	res_ok_buf(out, &b);
}

static void tool_doc_info(Session *s, LlmResult *out) {
	JsonBuf b; jbuf_init(&b);
	write_doc_info_obj(s, &b);
	res_ok_buf(out, &b);
}

/* ---- layers tools ---- */

static void write_layer_obj(const Document *d, int i, JsonBuf *b) {
	const Layer *l = d->layers[i];
	Rect tb = layer_tile_bounds(l);
	jbuf_cstr(b, "{");
	jbuf_key(b, "index"); jbuf_int(b, i);
	jbuf_cstr(b, ","); jbuf_key(b, "id"); jbuf_u64(b, l->id);
	jbuf_cstr(b, ","); jbuf_key(b, "name"); jbuf_str(b, l->name);
	jbuf_cstr(b, ","); jbuf_key(b, "kind"); jbuf_str(b, llm_layer_kind_name(l->kind));
	jbuf_cstr(b, ","); jbuf_key(b, "visible"); jbuf_bool(b, l->visible);
	jbuf_cstr(b, ","); jbuf_key(b, "opacity"); jbuf_num(b, l->opacity);
	jbuf_cstr(b, ","); jbuf_key(b, "fill_opacity"); jbuf_num(b, l->fill_opacity);
	jbuf_cstr(b, ","); jbuf_key(b, "blend"); jbuf_str(b, llm_blend_key(l->blend));
	jbuf_cstr(b, ","); jbuf_key(b, "clipped"); jbuf_bool(b, l->clipped);
	jbuf_cstr(b, ","); jbuf_key(b, "is_background"); jbuf_bool(b, l->is_background);
	jbuf_cstr(b, ","); jbuf_key(b, "active"); jbuf_bool(b, i == d->active);
	jbuf_cstr(b, ","); jbuf_key(b, "selected"); jbuf_bool(b, layer_is_selected(d, i));
	jbuf_cstr(b, ","); jbuf_key(b, "parent_id"); jbuf_u64(b, l->parent_id);
	jbuf_cstr(b, ","); jbuf_key(b, "depth"); jbuf_int(b, doc_layer_depth(d, i));
	jbuf_cstr(b, ","); jbuf_key(b, "has_mask"); jbuf_bool(b, l->has_mask);
	jbuf_cstr(b, ","); jbuf_key(b, "mask_enabled"); jbuf_bool(b, l->mask_enabled);
	jbuf_cstr(b, ","); jbuf_key(b, "has_fx"); jbuf_bool(b, l->fx && l->fx->n > 0);
	jbuf_cstr(b, ","); jbuf_key(b, "locks");
	jbuf_cstr(b, "{\"transparent\":"); jbuf_bool(b, l->locks.transparent);
	jbuf_cstr(b, ",\"pixels\":"); jbuf_bool(b, l->locks.pixels);
	jbuf_cstr(b, ",\"position\":"); jbuf_bool(b, l->locks.position);
	jbuf_cstr(b, ",\"all\":"); jbuf_bool(b, l->locks.all);
	jbuf_cstr(b, "},"); jbuf_key(b, "bounds");
	jbuf_cstr(b, "{\"x\":"); jbuf_int(b, tb.x0);
	jbuf_cstr(b, ",\"y\":"); jbuf_int(b, tb.y0);
	jbuf_cstr(b, ",\"w\":"); jbuf_int(b, rect_w(tb));
	jbuf_cstr(b, ",\"h\":"); jbuf_int(b, rect_h(tb));
	jbuf_cstr(b, "}}");
}

static void tool_layers_get(Session *s, LlmResult *out) {
	if (!s->doc) { res_fail(out, "no open document"); return; }
	const Document *d = s->doc;
	JsonBuf b; jbuf_init(&b);
	jbuf_cstr(&b, "{\"active\":"); jbuf_int(&b, d->active);
	jbuf_cstr(&b, ",\"count\":"); jbuf_int(&b, d->nlayers);
	jbuf_cstr(&b, ",\"layers\":[");
	for (int i = 0; i < d->nlayers; i++) {
		if (i) jbuf_cstr(&b, ",");
		write_layer_obj(d, i, &b);
	}
	jbuf_cstr(&b, "]}");
	res_ok_buf(out, &b);
}

static int resolve_layer_index(const Document *d, const JsonVal *args) {
	if (json_has(args, "id")) {
		uint64_t id = (uint64_t)llround(json_num(json_get(args, "id"), 0.0));
		return doc_find_layer_by_id(d, id);
	}
	if (json_has(args, "index")) return json_int(json_get(args, "index"), -1);
	return d->active;
}

/* Every value is checked before any is applied, so a bad one changes nothing; the dispatcher's
 * history group makes the changes one step. Opacities are percentages. */
static void tool_layer_set(Session *s, const JsonVal *args, LlmResult *out) {
	if (!s->doc) { res_fail(out, "no open document"); return; }
	if (json_has(args, "index") && json_has(args, "id")) { res_fail(out, "give index or id, not both"); return; }
	int idx = resolve_layer_index(s->doc, args);
	if (idx < 0 || idx >= s->doc->nlayers) { res_fail(out, "no layer with that index/id"); return; }
	const Layer *cur = s->doc->layers[idx];
	uint64_t lid = cur->id;
	if (json_has(args, "name") && !json_str(json_get(args, "name"), "")[0]) { res_fail(out, "name must not be empty"); return; }
	int to = json_int(json_get(args, "order"), idx);
	if (to >= s->doc->nlayers) { res_fail(out, "order is past the top of the stack"); return; }
	if (json_has(args, "clipped") && json_bool(json_get(args, "clipped"), false) && cur->is_background) {
		res_fail(out, "the background layer cannot be clipped"); return;
	}
	bool style = json_has(args, "name") || json_has(args, "opacity") || json_has(args, "fill_opacity") || json_has(args, "blend") || json_has(args, "clipped");
	if (style && !doc_layer_can(s->doc, idx, LOCK_ACT_STYLE, false)) { res_fail(out, "the layer is locked"); return; }
	if (json_has(args, "name")) layer_rename(s, idx, json_str(json_get(args, "name"), ""));
	if (json_has(args, "visible")) layer_set_visible(s, idx, json_bool(json_get(args, "visible"), true));
	if (json_has(args, "opacity")) layer_set_opacity(s, idx, (float)(json_num(json_get(args, "opacity"), 100.0) / 100.0), true);
	if (json_has(args, "fill_opacity")) layer_set_fill(s, idx, (float)(json_num(json_get(args, "fill_opacity"), 100.0) / 100.0), true);
	if (json_has(args, "blend")) layer_set_blend(s, idx, llm_parse_blend(json_str(json_get(args, "blend"), NULL), cur->blend));
	if (json_has(args, "clipped")) {
		bool want = json_bool(json_get(args, "clipped"), false);
		if (s->doc->layers[idx]->clipped != want) {
			Layer *ml = doc_layer_mut(s->doc, idx);
			ml->clipped = want;
			session_invalidate_layer(s, ml);
			history_push(s, want ? "Create Clipping Mask" : "Release Clipping Mask");
		}
	}
	if (to != idx) {
		layer_reorder(s, idx, to);
		idx = doc_find_layer_by_id(s->doc, lid);
	}
	if (json_bool(json_get(args, "active"), false)) layer_select(s, idx);
	llm_settle(s);
	if (idx < 0 || idx >= s->doc->nlayers) idx = doc_find_layer_by_id(s->doc, lid);
	JsonBuf b; jbuf_init(&b);
	if (idx >= 0 && idx < s->doc->nlayers) write_layer_obj(s->doc, idx, &b);
	else jbuf_cstr(&b, "{\"ok\":true}");
	res_ok_buf(out, &b);
}

/* ---- command tools ---- */

static void tool_commands_list(Session *s, const JsonVal *args, LlmResult *out) {
	bool only_enabled = json_bool(json_get(args, "enabled_only"), false);
	const char *prefix = json_str(json_get(args, "prefix"), NULL);
	JsonBuf b; jbuf_init(&b);
	jbuf_cstr(&b, "{\"commands\":[");
	int emitted = 0;
	for (int t = 0; t < 2; t++) {
		const Command *tbl = t == 0 ? COMMANDS : EXTRA_COMMANDS;
		int cnt = t == 0 ? COMMAND_COUNT : EXTRA_COMMAND_COUNT;
		for (int i = 0; i < cnt; i++) {
			const Command *c = &tbl[i];
			if (prefix && strncmp(c->id, prefix, strlen(prefix)) != 0) continue;
			bool en = c->enabled ? c->enabled(s) : true;
			if (only_enabled && !en) continue;
			if (emitted++) jbuf_cstr(&b, ",");
			jbuf_cstr(&b, "{\"id\":"); jbuf_str(&b, c->id);
			jbuf_cstr(&b, ",\"label\":"); jbuf_str(&b, c->label ? c->label : "");
			jbuf_cstr(&b, ",\"enabled\":"); jbuf_bool(&b, en);
			jbuf_cstr(&b, ",\"parameterized\":false}");
		}
	}
	int nops = llm_op_count();
	for (int i = 0; i < nops; i++) {
		const LlmOpSpec *op = llm_op_at(i);
		if (prefix && strncmp(op->id, prefix, strlen(prefix)) != 0) continue;
		bool en = op->enabled ? op->enabled(s) : true;
		if (only_enabled && !en) continue;
		if (emitted++) jbuf_cstr(&b, ",");
		jbuf_cstr(&b, "{\"id\":"); jbuf_str(&b, op->id);
		jbuf_cstr(&b, ",\"label\":"); jbuf_str(&b, op->desc ? op->desc : op->id);
		jbuf_cstr(&b, ",\"enabled\":"); jbuf_bool(&b, en);
		jbuf_cstr(&b, ",\"parameterized\":true,\"schema\":");
		jbuf_cstr(&b, op->schema_json ? op->schema_json : "{}");
		jbuf_cstr(&b, "}");
	}
	jbuf_cstr(&b, "],\"count\":"); jbuf_int(&b, emitted);
	jbuf_cstr(&b, "}");
	res_ok_buf(out, &b);
}

static void tool_command_run(Session *s, const JsonVal *args, LlmResult *out) {
	const char *id = json_str(json_get(args, "id"), NULL);
	if (!id || !id[0]) { res_fail(out, "command_run requires 'id'"); return; }
	const char *real = llm_alias(id);
	const JsonVal *settings = json_get(args, "settings");
	if (!settings) settings = json_get(args, "args");
	const LlmOpSpec *op = llm_op_find(real);
	if (op) {
		char err[256] = "";
		if (!llm_op_run(s, real, settings, err, sizeof err)) {
			res_fail(out, err[0] ? err : "operation failed");
			return;
		}
		llm_settle(s);
		JsonBuf b; jbuf_init(&b);
		jbuf_cstr(&b, "{\"ran\":"); jbuf_str(&b, real);
		jbuf_cstr(&b, ",\"status\":"); jbuf_str(&b, s->status);
		jbuf_cstr(&b, ",\"history_pos\":"); jbuf_int(&b, s->hist_pos);
		jbuf_cstr(&b, "}");
		res_ok_buf(out, &b);
		return;
	}
	const Command *c = cmd_find(real);
	if (!c) { res_fail(out, "unknown command id"); return; }
	if (!cmd_enabled(s, real)) { res_fail(out, "command is disabled in the current state"); return; }
	if (!cmd_run(s, real)) { res_fail(out, "command did not run"); return; }
	llm_settle(s);
	JsonBuf b; jbuf_init(&b);
	jbuf_cstr(&b, "{\"ran\":"); jbuf_str(&b, real);
	jbuf_cstr(&b, ",\"status\":"); jbuf_str(&b, s->status);
	jbuf_cstr(&b, ",\"history_pos\":"); jbuf_int(&b, s->hist_pos);
	jbuf_cstr(&b, "}");
	res_ok_buf(out, &b);
}

/* ---- history tools ---- */

static void tool_undo(Session *s, LlmResult *out) {
	if (!s->doc) { res_fail(out, "no open document"); return; }
	if (!history_undo(s)) { res_fail(out, "nothing to undo"); return; }
	llm_settle(s);
	JsonBuf b; jbuf_init(&b);
	jbuf_cstr(&b, "{\"history_pos\":"); jbuf_int(&b, s->hist_pos);
	jbuf_cstr(&b, ",\"history_count\":"); jbuf_int(&b, s->nhist);
	jbuf_cstr(&b, ",\"label\":"); jbuf_str(&b, s->hist_pos >= 0 && s->hist_pos < s->nhist ? s->hist[s->hist_pos].label : "");
	jbuf_cstr(&b, "}");
	res_ok_buf(out, &b);
}

static void tool_redo(Session *s, LlmResult *out) {
	if (!s->doc) { res_fail(out, "no open document"); return; }
	if (!history_redo(s)) { res_fail(out, "nothing to redo"); return; }
	llm_settle(s);
	JsonBuf b; jbuf_init(&b);
	jbuf_cstr(&b, "{\"history_pos\":"); jbuf_int(&b, s->hist_pos);
	jbuf_cstr(&b, ",\"history_count\":"); jbuf_int(&b, s->nhist);
	jbuf_cstr(&b, ",\"label\":"); jbuf_str(&b, s->hist_pos >= 0 && s->hist_pos < s->nhist ? s->hist[s->hist_pos].label : "");
	jbuf_cstr(&b, "}");
	res_ok_buf(out, &b);
}

static void tool_history_get(Session *s, LlmResult *out) {
	if (!s->doc) { res_fail(out, "no open document"); return; }
	JsonBuf b; jbuf_init(&b);
	jbuf_cstr(&b, "{\"pos\":"); jbuf_int(&b, s->hist_pos);
	jbuf_cstr(&b, ",\"count\":"); jbuf_int(&b, s->nhist);
	jbuf_cstr(&b, ",\"states\":[");
	for (int i = 0; i < s->nhist; i++) {
		if (i) jbuf_cstr(&b, ",");
		jbuf_cstr(&b, "{\"index\":"); jbuf_int(&b, i);
		jbuf_cstr(&b, ",\"id\":"); jbuf_u64(&b, s->hist[i].id);
		jbuf_cstr(&b, ",\"label\":"); jbuf_str(&b, s->hist[i].label);
		jbuf_cstr(&b, ",\"current\":"); jbuf_bool(&b, i == s->hist_pos);
		jbuf_cstr(&b, "}");
	}
	jbuf_cstr(&b, "]}");
	res_ok_buf(out, &b);
}

static void tool_ui_screenshot(const LlmHost *host, const JsonVal *args, LlmResult *out) {
	if (!host || !host->ui_screenshot) {
		res_fail(out, "ui_screenshot requires an attached GUI (--mcp --attach)");
		return;
	}
	int max_dim = iclamp(json_int(json_get(args, "max_dim"), 1280), 64, 4096);
	uint8_t *png = NULL;
	size_t png_len = 0;
	int w = 0, h = 0;
	char err[256] = "";
	if (!host->ui_screenshot(host->ctx, max_dim, &png, &png_len, &w, &h, err, sizeof err)) {
		res_fail(out, err[0] ? err : "failed to capture UI screenshot");
		return;
	}
	out->ok = true;
	out->is_image = true;
	out->png = png;
	out->png_len = png_len;
	out->png_w = w;
	out->png_h = h;
	JsonBuf b; jbuf_init(&b);
	jbuf_cstr(&b, "{\"width\":"); jbuf_int(&b, w);
	jbuf_cstr(&b, ",\"height\":"); jbuf_int(&b, h);
	jbuf_cstr(&b, ",\"bytes\":"); jbuf_u64(&b, (uint64_t)png_len);
	jbuf_cstr(&b, "}");
	out->json = b.data;
}

static void tool_ui_free_transform(const LlmHost *host, const JsonVal *args, LlmResult *out) {
	if (!host || !host->free_transform) { res_fail(out, "ui_free_transform requires an attached GUI (--mcp --attach)"); return; }
	const JsonVal *v;
	double scale = (v = json_get(args, "scale")) ? json_num(v, 1.0) : 1.0, angle = (v = json_get(args, "angle")) ? json_num(v, 0.0) : 0.0;
	double dx = (v = json_get(args, "dx")) ? json_num(v, 0.0) : 0.0, dy = (v = json_get(args, "dy")) ? json_num(v, 0.0) : 0.0;
	bool commit = (v = json_get(args, "commit")) ? json_bool(v, true) : true;
	char err[256] = "";
	if (!host->free_transform(host->ctx, scale, angle, dx, dy, commit, err, sizeof err)) { res_fail(out, err[0] ? err : "the transform did not start"); return; }
	JsonBuf b; jbuf_init(&b);
	jbuf_cstr(&b, "{\"committed\":"); jbuf_bool(&b, commit);
	jbuf_cstr(&b, "}");
	res_ok_buf(out, &b);
}

/* ---- single dispatcher ---- */

/* json (an object's text) with "notice": text added before its closing brace */
static char *add_notice(char *json, const char *text) {
	JsonBuf b; jbuf_init(&b);
	size_t n = json ? strlen(json) : 0;
	while (n && json[n - 1] != '}') n--;
	if (n) {
		jbuf_raw(&b, json, n - 1);
		jbuf_cstr(&b, n > 2 ? ",\"notice\":" : "\"notice\":");
	} else {
		jbuf_cstr(&b, "{\"notice\":");
	}
	jbuf_str(&b, text);
	jbuf_cstr(&b, "}");
	xfree(json);
	return b.data;
}

static uint64_t hist_now(const Session *s) {
	return s->doc && s->hist_pos >= 0 && s->hist_pos < s->nhist ? s->hist[s->hist_pos].id : 0;
}

static void run_tool(Session *s, const LlmHost *host, const char *tool_name, const JsonVal *args, LlmResult *out) {
	if (strcmp(tool_name, "doc_new") == 0) tool_doc_new(s, args, out);
	else if (strcmp(tool_name, "doc_open") == 0) tool_doc_open(s, args, out);
	else if (strcmp(tool_name, "doc_save") == 0) tool_doc_save(s, args, out);
	else if (strcmp(tool_name, "doc_info") == 0) tool_doc_info(s, out);
	else if (strcmp(tool_name, "layers_get") == 0) tool_layers_get(s, out);
	else if (strcmp(tool_name, "layer_set") == 0) tool_layer_set(s, args, out);
	else if (strcmp(tool_name, "commands_list") == 0) tool_commands_list(s, args, out);
	else if (strcmp(tool_name, "command_run") == 0) tool_command_run(s, args, out);
	else if (strcmp(tool_name, "select_rect") == 0) llm_tool_select_rect(s, args, out);
	else if (strcmp(tool_name, "select_ellipse") == 0) llm_tool_select_ellipse(s, args, out);
	else if (strcmp(tool_name, "select_lasso") == 0) llm_tool_select_lasso(s, args, out);
	else if (strcmp(tool_name, "select_subject") == 0) llm_tool_select_subject(s, args, out);
	else if (strcmp(tool_name, "select_object") == 0) llm_tool_select_object(s, args, out);
	else if (strcmp(tool_name, "paint_stroke") == 0) llm_tool_paint_stroke(s, args, out);
	else if (strcmp(tool_name, "undo") == 0) tool_undo(s, out);
	else if (strcmp(tool_name, "redo") == 0) tool_redo(s, out);
	else if (strcmp(tool_name, "history_get") == 0) tool_history_get(s, out);
	else if (strcmp(tool_name, "render") == 0) llm_tool_render(s, args, out);
	else if (strcmp(tool_name, "ui_screenshot") == 0) tool_ui_screenshot(host, args, out);
	else if (strcmp(tool_name, "ui_free_transform") == 0) tool_ui_free_transform(host, args, out);
	else res_fail(out, "unknown tool");
}

/* Single entry point. The GUI may refuse (a drag or a dialog in progress); the arguments are
 * checked against the tool's schema before anything runs; the call is one history step at
 * most; a message the engine would have shown in a dialog becomes the error when nothing
 * changed and a "notice" in the result when something did. */
void llm_dispatch_tool(Session *s, const LlmHost *host, const char *tool_name,
	const JsonVal *args, LlmResult *out) {
	memset(out, 0, sizeof *out);
	if (!s || !tool_name || !tool_name[0]) { res_fail(out, "invalid dispatch arguments"); return; }
	/* a screenshot only reads the window, and ui_free_transform drives the transform itself */
	bool ui_tool = !strcmp(tool_name, "ui_screenshot") || !strcmp(tool_name, "ui_free_transform");
	const char *busy = host && host->busy && !ui_tool ? host->busy(host->ctx) : NULL;
	if (busy) { res_fail(out, busy); return; }
	const char *schema = llm_tool_schema(tool_name);
	if (!schema) { res_fail(out, "unknown tool"); return; }
	char verr[256] = "";
	if (!llm_schema_check(schema, args, verr, sizeof verr)) { res_fail(out, verr); return; }

	PC_ZONE_BEGIN("llm.dispatch", CAT_CPU);
	PC_COUNT(C_COMMANDS, 1);

	Services saved_sv = s->sv;
	g_guard_msg[0] = 0;
	s->sv.pick_open_path = guard_pick_open;
	s->sv.pick_save_path = guard_pick_save;
	s->sv.polls = false;
	session_fx_settle(s);
	s->sv.new_document_dialog = guard_new_dialog;
	s->sv.message = guard_message;
	s->status[0] = 0;
	const Document *doc0 = s->doc;
	uint64_t h0 = hist_now(s);

	history_group_begin(s);
	run_tool(s, host, tool_name, args, out);
	history_group_end(s, NULL);

	s->sv = saved_sv;
	if (g_guard_msg[0] && out->ok) {
		bool changed = s->doc != doc0 || hist_now(s) != h0;
		if (changed) {
			out->json = add_notice(out->json, g_guard_msg);
		} else {
			llm_result_free(out);
			res_fail(out, g_guard_msg);
		}
	}
	if (host && host->after_dispatch) host->after_dispatch(host->ctx);
	PC_ZONE_END();
}
