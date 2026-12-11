/* Strict JSON Schema subset for the LLM interface (L5): every tool's arguments and every
 * operation's settings are checked against their schema before anything runs, so a typo, an
 * unknown key, a wrong type or an out-of-range value is an error and never a silent default.
 * llm_schema_lint is the build gate's side: every numeric property must say its range. */
#define PC_MEM_TAG MEM_MISC
#include "llm.h"
#include <stdio.h>
#include <string.h>

/* Parsed schemas, keyed by the text's address (the tables are static or live for the process). */
typedef struct { const char *text; JsonVal *val; } SchemaSlot;
static SchemaSlot g_cache[512];
static int g_ncache;

const JsonVal *llm_schema_parsed(const char *text) {
	if (!text) return NULL;
	for (int i = 0; i < g_ncache; i++)
		if (g_cache[i].text == text) return g_cache[i].val;
	char err[128];
	JsonVal *v = json_parse(text, strlen(text), err, sizeof err);
	if (g_ncache < (int)(sizeof g_cache / sizeof g_cache[0])) g_cache[g_ncache++] = (SchemaSlot){ text, v };
	return v;
}

void llm_schema_cache_free(void) {
	for (int i = 0; i < g_ncache; i++) json_free(g_cache[i].val);
	g_ncache = 0;
}

static const char *json_type_name(const JsonVal *v) {
	if (!v) return "missing";
	switch (v->type) {
	case JSON_NULL: return "null";
	case JSON_BOOL: return "boolean";
	case JSON_NUM: return "number";
	case JSON_STR: return "string";
	case JSON_ARRAY: return "array";
	default: return "object";
	}
}

static bool type_matches(const char *t, const JsonVal *v) {
	if (!t || !v) return false;
	if (!strcmp(t, "integer")) return v->type == JSON_NUM && isfinite(v->num) && v->num == floor(v->num);
	if (!strcmp(t, "number")) return v->type == JSON_NUM && isfinite(v->num);
	return !strcmp(t, json_type_name(v));
}

static bool any_type_matches(const JsonVal *type, const JsonVal *v) {
	if (!type) return true;
	if (type->type == JSON_STR) return type_matches(type->str, v);
	for (int i = 0; type->type == JSON_ARRAY && i < type->count; i++)
		if (type_matches(json_str(json_at(type, i), NULL), v)) return true;
	return false;
}

static void type_text(const JsonVal *type, char *out, size_t cap) {
	out[0] = 0;
	if (type && type->type == JSON_STR) { snprintf(out, cap, "%s", type->str); return; }
	for (int i = 0; type && type->type == JSON_ARRAY && i < type->count; i++) {
		size_t n = strlen(out);
		snprintf(out + n, cap - n, "%s%s", i ? " or " : "", json_str(json_at(type, i), "?"));
	}
}

static void key_list(const JsonVal *props, char *out, size_t cap) {
	out[0] = 0;
	for (int i = 0; props && props->type == JSON_OBJECT && i < props->count; i++) {
		size_t n = strlen(out);
		if (n + 4 >= cap) break;
		snprintf(out + n, cap - n, "%s%s", i ? ", " : "", props->pairs[i].key);
	}
	if (!out[0]) snprintf(out, cap, "(none)");
}

static bool check_node(const JsonVal *sc, const JsonVal *v, const char *path, char *err, size_t cap) {
	if (!sc || sc->type != JSON_OBJECT) return true;
	const JsonVal *type = json_get(sc, "type");
	if (!any_type_matches(type, v)) {
		char want[64];
		type_text(type, want, sizeof want);
		snprintf(err, cap, "'%s' must be %s, got %s", path, want, json_type_name(v));
		return false;
	}
	if (v->type == JSON_NUM) {
		const JsonVal *lo = json_get(sc, "minimum"), *hi = json_get(sc, "maximum");
		if ((lo && v->num < lo->num) || (hi && v->num > hi->num)) {
			snprintf(err, cap, "'%s' = %g is out of range %g..%g", path, v->num, lo ? lo->num : -INFINITY, hi ? hi->num : INFINITY);
			return false;
		}
	}
	if (v->type == JSON_STR) {
		const JsonVal *en = json_get(sc, "enum");
		if (en && en->type == JSON_ARRAY) {
			bool found = false;
			for (int i = 0; i < en->count && !found; i++) found = !strcmp(json_str(json_at(en, i), ""), v->str);
			if (!found) {
				char list[400] = "";
				for (int i = 0; i < en->count; i++) {
					size_t n = strlen(list);
					if (n + 4 >= sizeof list) break;
					snprintf(list + n, sizeof list - n, "%s'%s'", i ? ", " : "", json_str(json_at(en, i), ""));
				}
				snprintf(err, cap, "'%s' = '%s' is not one of %s", path, v->str, list);
				return false;
			}
		}
		const JsonVal *ml = json_get(sc, "maxLength");
		if (ml && (double)v->str_len > ml->num) { snprintf(err, cap, "'%s' is longer than %g characters", path, ml->num); return false; }
	}
	if (v->type == JSON_ARRAY) {
		const JsonVal *mn = json_get(sc, "minItems"), *mx = json_get(sc, "maxItems");
		if ((mn && v->count < mn->num) || (mx && v->count > mx->num)) {
			snprintf(err, cap, "'%s' has %d items; it needs %g..%g", path, v->count, mn ? mn->num : 0.0, mx ? mx->num : INFINITY);
			return false;
		}
		const JsonVal *items = json_get(sc, "items");
		for (int i = 0; items && i < v->count; i++) {
			char sub[160];
			snprintf(sub, sizeof sub, "%s[%d]", path, i);
			if (!check_node(items, json_at(v, i), sub, err, cap)) return false;
		}
	}
	if (v->type == JSON_OBJECT) {
		const JsonVal *props = json_get(sc, "properties");
		const JsonVal *addl = json_get(sc, "additionalProperties");
		bool open = addl && addl->type == JSON_BOOL && addl->b;
		for (int i = 0; i < v->count; i++) {
			const char *k = v->pairs[i].key;
			char sub[160];
			snprintf(sub, sizeof sub, "%s%s%s", path, path[0] ? "." : "", k);
			const JsonVal *ps = json_get(props, k);
			if (!ps) {
				if (open) continue;
				char keys[400];
				key_list(props, keys, sizeof keys);
				snprintf(err, cap, "unknown key '%s'; valid keys: %s", sub, keys);
				return false;
			}
			if (!check_node(ps, v->pairs[i].val, sub, err, cap)) return false;
		}
		const JsonVal *req = json_get(sc, "required");
		for (int i = 0; req && req->type == JSON_ARRAY && i < req->count; i++) {
			const char *k = json_str(json_at(req, i), "");
			if (!json_has(v, k)) { snprintf(err, cap, "'%s%s%s' is required", path, path[0] ? "." : "", k); return false; }
		}
	}
	return true;
}

bool llm_schema_check(const char *schema_text, const JsonVal *v, char *err, size_t cap) {
	const JsonVal *sc = llm_schema_parsed(schema_text);
	if (!sc) { snprintf(err, cap, "internal: the schema does not parse"); return false; }
	static const JsonVal EMPTY = { JSON_OBJECT };
	if (!v || v->type == JSON_NULL) v = &EMPTY; /* no arguments: an empty object */
	return check_node(sc, v, "", err, cap);
}

/* ---- the gate's side ---- */

static bool lint_node(const JsonVal *sc, const char *path, char *err, size_t cap) {
	if (!sc || sc->type != JSON_OBJECT) { snprintf(err, cap, "%s: not a schema object", path); return false; }
	const JsonVal *type = json_get(sc, "type");
	if (!type) { snprintf(err, cap, "%s: no type", path); return false; }
	bool num = false, arr = false, obj = false;
	for (int i = 0; i < (type->type == JSON_ARRAY ? type->count : 1); i++) {
		const char *t = type->type == JSON_ARRAY ? json_str(json_at(type, i), "") : json_str(type, "");
		num |= !strcmp(t, "number") || !strcmp(t, "integer");
		arr |= !strcmp(t, "array");
		obj |= !strcmp(t, "object");
	}
	if (num) {
		const JsonVal *lo = json_get(sc, "minimum"), *hi = json_get(sc, "maximum");
		if (!lo || !hi) { snprintf(err, cap, "%s: a number needs minimum and maximum", path); return false; }
		if (lo->num > hi->num) { snprintf(err, cap, "%s: minimum > maximum", path); return false; }
	}
	if (arr) {
		const JsonVal *items = json_get(sc, "items");
		if (!items || !json_get(sc, "maxItems")) { snprintf(err, cap, "%s: an array needs items and maxItems", path); return false; }
		char sub[160];
		snprintf(sub, sizeof sub, "%s[]", path);
		if (!lint_node(items, sub, err, cap)) return false;
	}
	if (obj) {
		const JsonVal *props = json_get(sc, "properties");
		const JsonVal *addl = json_get(sc, "additionalProperties");
		if (!props && !(addl && addl->type == JSON_BOOL && addl->b)) {
			snprintf(err, cap, "%s: an object needs properties (or additionalProperties:true when another schema checks it)", path);
			return false;
		}
		for (int i = 0; props && i < props->count; i++) {
			char sub[160];
			snprintf(sub, sizeof sub, "%s.%s", path, props->pairs[i].key);
			if (!lint_node(props->pairs[i].val, sub, err, cap)) return false;
		}
	}
	return true;
}

bool llm_schema_lint(const char *schema_text, char *err, size_t cap) {
	char perr[128] = "";
	JsonVal *sc = schema_text ? json_parse(schema_text, strlen(schema_text), perr, sizeof perr) : NULL;
	if (!sc) { snprintf(err, cap, "does not parse: %s", perr); return false; }
	bool ok = true;
	if (strcmp(json_str(json_get(sc, "type"), ""), "object")) { snprintf(err, cap, "the root is not an object"); ok = false; }
	if (ok) ok = lint_node(sc, "settings", err, cap);
	json_free(sc);
	return ok;
}
