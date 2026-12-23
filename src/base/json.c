/* Minimal zero-dependency JSON parser, writer, and Base64 encoder (L0). */
#define PC_MEM_TAG MEM_MISC
#include "json.h"
#include <stdio.h>
#include <limits.h>
#include <ctype.h>
#include <math.h>

/* ---- parser ---- */

typedef struct {
	const char *s;
	size_t n, pos;
	int depth;
	char *err;
	size_t err_cap;
} JParse;

static void jfail(JParse *p, const char *msg) {
	if (p->err && p->err_cap && !p->err[0])
		snprintf(p->err, p->err_cap, "json offset %zu: %s", p->pos, msg);
}

static void skip_ws(JParse *p) {
	while (p->pos < p->n) {
		char c = p->s[p->pos];
		if (c == ' ' || c == '\t' || c == '\r' || c == '\n') p->pos++;
		else break;
	}
}

static JsonVal *jnew(JsonType t) {
	JsonVal *v = xcalloc(1, sizeof *v);
	v->type = t;
	return v;
}

void json_free(JsonVal *v) {
	if (!v) return;
	if (v->type == JSON_STR) {
		xfree(v->str);
	} else if (v->type == JSON_ARRAY) {
		for (int i = 0; i < v->count; i++) json_free(v->items[i]);
		xfree(v->items);
	} else if (v->type == JSON_OBJECT) {
		for (int i = 0; i < v->count; i++) {
			xfree(v->pairs[i].key);
			json_free(v->pairs[i].val);
		}
		xfree(v->pairs);
	}
	xfree(v);
}

static int hex_val(char c) {
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	return -1;
}

static bool read_hex4(JParse *p, unsigned *out) {
	if (p->pos + 4 > p->n) return false;
	unsigned v = 0;
	for (int i = 0; i < 4; i++) {
		int h = hex_val(p->s[p->pos + i]);
		if (h < 0) return false;
		v = (v << 4) | (unsigned)h;
	}
	p->pos += 4;
	*out = v;
	return true;
}

static void push_utf8(JsonBuf *b, unsigned cp) {
	char tmp[4];
	if (cp < 0x80) {
		tmp[0] = (char)cp;
		jbuf_raw(b, tmp, 1);
	} else if (cp < 0x800) {
		tmp[0] = (char)(0xC0 | (cp >> 6));
		tmp[1] = (char)(0x80 | (cp & 0x3F));
		jbuf_raw(b, tmp, 2);
	} else if (cp < 0x10000) {
		tmp[0] = (char)(0xE0 | (cp >> 12));
		tmp[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
		tmp[2] = (char)(0x80 | (cp & 0x3F));
		jbuf_raw(b, tmp, 3);
	} else {
		tmp[0] = (char)(0xF0 | (cp >> 18));
		tmp[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
		tmp[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
		tmp[3] = (char)(0x80 | (cp & 0x3F));
		jbuf_raw(b, tmp, 4);
	}
}

static char *parse_string_raw(JParse *p, size_t *out_len) {
	if (p->pos >= p->n || p->s[p->pos] != '"') { jfail(p, "expected '\"'"); return NULL; }
	p->pos++;
	JsonBuf b;
	jbuf_init(&b);
	while (p->pos < p->n) {
		char c = p->s[p->pos++];
		if (c == '"') {
			if (out_len) *out_len = b.len;
			return b.data ? b.data : xstrdup("");
		}
		if ((unsigned char)c < 0x20) { jbuf_free(&b); jfail(p, "control char in string"); return NULL; }
		if (c != '\\') { jbuf_raw(&b, &c, 1); continue; }
		if (p->pos >= p->n) { jbuf_free(&b); jfail(p, "unterminated escape"); return NULL; }
		char e = p->s[p->pos++];
		char out = 0;
		switch (e) {
		case '"': out = '"'; break;
		case '\\': out = '\\'; break;
		case '/': out = '/'; break;
		case 'b': out = '\b'; break;
		case 'f': out = '\f'; break;
		case 'n': out = '\n'; break;
		case 'r': out = '\r'; break;
		case 't': out = '\t'; break;
		case 'u': {
			unsigned cp = 0;
			if (!read_hex4(p, &cp)) { jbuf_free(&b); jfail(p, "bad \\u escape"); return NULL; }
			if (cp >= 0xD800 && cp <= 0xDBFF && p->pos + 6 <= p->n && p->s[p->pos] == '\\' && p->s[p->pos + 1] == 'u') {
				p->pos += 2;
				unsigned lo = 0;
				if (!read_hex4(p, &lo) || lo < 0xDC00 || lo > 0xDFFF) {
					jbuf_free(&b); jfail(p, "bad surrogate pair"); return NULL;
				}
				cp = 0x10000 + (((cp - 0xD800) << 10) | (lo - 0xDC00));
			}
			push_utf8(&b, cp);
			continue;
		}
		default: jbuf_free(&b); jfail(p, "invalid escape"); return NULL;
		}
		jbuf_raw(&b, &out, 1);
	}
	jbuf_free(&b);
	jfail(p, "unterminated string");
	return NULL;
}

static JsonVal *parse_val(JParse *p);

static JsonVal *parse_array(JParse *p) {
	p->pos++; /* '[' */
	JsonVal *v = jnew(JSON_ARRAY);
	skip_ws(p);
	if (p->pos < p->n && p->s[p->pos] == ']') { p->pos++; return v; }
	for (;;) {
		JsonVal *item = parse_val(p);
		if (!item) { json_free(v); return NULL; }
		if (v->count == v->cap) {
			v->cap = v->cap ? v->cap * 2 : 8;
			v->items = xrealloc(v->items, (size_t)v->cap * sizeof(JsonVal *));
		}
		v->items[v->count++] = item;
		skip_ws(p);
		if (p->pos < p->n && p->s[p->pos] == ',') { p->pos++; continue; }
		if (p->pos < p->n && p->s[p->pos] == ']') { p->pos++; return v; }
		json_free(v);
		jfail(p, "expected ',' or ']'");
		return NULL;
	}
}

static JsonVal *parse_object(JParse *p) {
	p->pos++; /* '{' */
	JsonVal *v = jnew(JSON_OBJECT);
	skip_ws(p);
	if (p->pos < p->n && p->s[p->pos] == '}') { p->pos++; return v; }
	for (;;) {
		skip_ws(p);
		char *key = parse_string_raw(p, NULL);
		if (!key) { json_free(v); return NULL; }
		skip_ws(p);
		if (p->pos >= p->n || p->s[p->pos] != ':') {
			xfree(key); json_free(v); jfail(p, "expected ':'"); return NULL;
		}
		p->pos++;
		JsonVal *val = parse_val(p);
		if (!val) { xfree(key); json_free(v); return NULL; }
		if (v->count == v->cap) {
			v->cap = v->cap ? v->cap * 2 : 8;
			v->pairs = xrealloc(v->pairs, (size_t)v->cap * sizeof(JsonPair));
		}
		v->pairs[v->count].key = key;
		v->pairs[v->count].val = val;
		v->count++;
		skip_ws(p);
		if (p->pos < p->n && p->s[p->pos] == ',') { p->pos++; continue; }
		if (p->pos < p->n && p->s[p->pos] == '}') { p->pos++; return v; }
		json_free(v);
		jfail(p, "expected ',' or '}'");
		return NULL;
	}
}

static JsonVal *parse_number(JParse *p) {
	size_t start = p->pos;
	if (p->s[p->pos] == '-') p->pos++;
	if (p->pos >= p->n || !isdigit((unsigned char)p->s[p->pos])) { jfail(p, "bad number"); return NULL; }
	if (p->s[p->pos] == '0') p->pos++;
	else while (p->pos < p->n && isdigit((unsigned char)p->s[p->pos])) p->pos++;
	if (p->pos < p->n && p->s[p->pos] == '.') {
		p->pos++;
		if (p->pos >= p->n || !isdigit((unsigned char)p->s[p->pos])) { jfail(p, "bad fraction"); return NULL; }
		while (p->pos < p->n && isdigit((unsigned char)p->s[p->pos])) p->pos++;
	}
	if (p->pos < p->n && (p->s[p->pos] == 'e' || p->s[p->pos] == 'E')) {
		p->pos++;
		if (p->pos < p->n && (p->s[p->pos] == '+' || p->s[p->pos] == '-')) p->pos++;
		if (p->pos >= p->n || !isdigit((unsigned char)p->s[p->pos])) { jfail(p, "bad exponent"); return NULL; }
		while (p->pos < p->n && isdigit((unsigned char)p->s[p->pos])) p->pos++;
	}
	char buf[512];
	size_t len = p->pos - start;
	if (len >= sizeof buf) { jfail(p, "number too long"); return NULL; } /* never a silently cut value */
	memcpy(buf, p->s + start, len);
	buf[len] = 0;
	JsonVal *v = jnew(JSON_NUM);
	v->num = strtod(buf, NULL);
	return v;
}

static JsonVal *parse_val(JParse *p) {
	skip_ws(p);
	if (p->pos >= p->n) { jfail(p, "unexpected end of input"); return NULL; }
	if (p->depth > 64) { jfail(p, "nesting too deep"); return NULL; }
	char c = p->s[p->pos];
	if (c == '{') { p->depth++; JsonVal *v = parse_object(p); p->depth--; return v; }
	if (c == '[') { p->depth++; JsonVal *v = parse_array(p); p->depth--; return v; }
	if (c == '"') {
		size_t slen = 0;
		char *s = parse_string_raw(p, &slen);
		if (!s) return NULL;
		JsonVal *v = jnew(JSON_STR);
		v->str = s;
		v->str_len = slen;
		return v;
	}
	if (c == '-' || isdigit((unsigned char)c)) return parse_number(p);
	if (p->pos + 4 <= p->n && memcmp(p->s + p->pos, "true", 4) == 0) {
		p->pos += 4; JsonVal *v = jnew(JSON_BOOL); v->b = true; return v;
	}
	if (p->pos + 5 <= p->n && memcmp(p->s + p->pos, "false", 5) == 0) {
		p->pos += 5; JsonVal *v = jnew(JSON_BOOL); v->b = false; return v;
	}
	if (p->pos + 4 <= p->n && memcmp(p->s + p->pos, "null", 4) == 0) {
		p->pos += 4; return jnew(JSON_NULL);
	}
	jfail(p, "unexpected token");
	return NULL;
}

JsonVal *json_parse(const char *src, size_t len, char *err, size_t err_cap) {
	if (err && err_cap) err[0] = 0;
	if (!src) { if (err && err_cap) snprintf(err, err_cap, "null input"); return NULL; }
	JParse p = { src, len, 0, 0, err, err_cap };
	JsonVal *v = parse_val(&p);
	if (!v) return NULL;
	skip_ws(&p);
	if (p.pos != p.n) { json_free(v); jfail(&p, "trailing characters"); return NULL; }
	return v;
}

/* ---- accessors ---- */

const JsonVal *json_get(const JsonVal *obj, const char *key) {
	if (!obj || obj->type != JSON_OBJECT || !key) return NULL;
	for (int i = 0; i < obj->count; i++)
		if (strcmp(obj->pairs[i].key, key) == 0) return obj->pairs[i].val;
	return NULL;
}

const JsonVal *json_at(const JsonVal *arr, int index) {
	if (!arr || arr->type != JSON_ARRAY || index < 0 || index >= arr->count) return NULL;
	return arr->items[index];
}

const char *json_str(const JsonVal *v, const char *def) {
	return (v && v->type == JSON_STR && v->str) ? v->str : def;
}

double json_num(const JsonVal *v, double def) {
	return (v && v->type == JSON_NUM && isfinite(v->num)) ? v->num : def;
}

int json_int(const JsonVal *v, int def) {
	if (!v || v->type != JSON_NUM || !isfinite(v->num)) return def;
	/* llround is undefined outside the long long range: clamp first, so 1e300 answers INT_MAX,
	 * not whatever the cast happens to produce */
	if (v->num <= (double)INT_MIN) return INT_MIN;
	if (v->num >= (double)INT_MAX) return INT_MAX;
	return (int)llround(v->num);
}

bool json_bool(const JsonVal *v, bool def) {
	return (v && v->type == JSON_BOOL) ? v->b : def;
}

bool json_has(const JsonVal *obj, const char *key) {
	return json_get(obj, key) != NULL;
}

/* ---- writer ---- */

void jbuf_init(JsonBuf *b) {
	b->data = NULL;
	b->len = 0;
	b->cap = 0;
}

void jbuf_free(JsonBuf *b) {
	xfree(b->data);
	b->data = NULL;
	b->len = b->cap = 0;
}

static void jbuf_grow(JsonBuf *b, size_t need) {
	if (b->len + need + 1 <= b->cap) return;
	size_t nc = b->cap ? b->cap * 2 : 256;
	while (nc < b->len + need + 1) nc *= 2;
	b->data = xrealloc(b->data, nc);
	b->cap = nc;
}

void jbuf_raw(JsonBuf *b, const char *s, size_t n) {
	jbuf_grow(b, n);
	if (n) memcpy(b->data + b->len, s, n);
	b->len += n;
	b->data[b->len] = 0;
}

void jbuf_cstr(JsonBuf *b, const char *s) {
	if (s) jbuf_raw(b, s, strlen(s));
}

void jbuf_str_n(JsonBuf *b, const char *s, size_t n) {
	jbuf_raw(b, "\"", 1);
	for (size_t i = 0; i < n; i++) {
		unsigned char c = (unsigned char)s[i];
		switch (c) {
		case '"':  jbuf_raw(b, "\\\"", 2); break;
		case '\\': jbuf_raw(b, "\\\\", 2); break;
		case '\b': jbuf_raw(b, "\\b", 2); break;
		case '\f': jbuf_raw(b, "\\f", 2); break;
		case '\n': jbuf_raw(b, "\\n", 2); break;
		case '\r': jbuf_raw(b, "\\r", 2); break;
		case '\t': jbuf_raw(b, "\\t", 2); break;
		default:
			if (c < 0x20) {
				char esc[8];
				snprintf(esc, sizeof esc, "\\u%04x", c);
				jbuf_raw(b, esc, 6);
			} else {
				jbuf_raw(b, (const char *)&c, 1);
			}
			break;
		}
	}
	jbuf_raw(b, "\"", 1);
}

void jbuf_str(JsonBuf *b, const char *s) {
	if (!s) s = "";
	jbuf_str_n(b, s, strlen(s));
}

void jbuf_key(JsonBuf *b, const char *key) {
	jbuf_str(b, key);
	jbuf_raw(b, ":", 1);
}

void jbuf_num(JsonBuf *b, double v) {
	if (!isfinite(v)) { jbuf_raw(b, "0", 1); return; }
	char tmp[64];
	int n = snprintf(tmp, sizeof tmp, "%.6g", v);
	if (n > 0) jbuf_raw(b, tmp, (size_t)n);
}

void jbuf_int(JsonBuf *b, int v) {
	char tmp[32];
	int n = snprintf(tmp, sizeof tmp, "%d", v);
	if (n > 0) jbuf_raw(b, tmp, (size_t)n);
}

void jbuf_i64(JsonBuf *b, int64_t v) {
	char tmp[32];
	int n = snprintf(tmp, sizeof tmp, "%lld", (long long)v);
	if (n > 0) jbuf_raw(b, tmp, (size_t)n);
}

void jbuf_u64(JsonBuf *b, uint64_t v) {
	char tmp[32];
	int n = snprintf(tmp, sizeof tmp, "%llu", (unsigned long long)v);
	if (n > 0) jbuf_raw(b, tmp, (size_t)n);
}

void jbuf_bool(JsonBuf *b, bool v) {
	if (v) jbuf_raw(b, "true", 4);
	else jbuf_raw(b, "false", 5);
}

void jbuf_null(JsonBuf *b) {
	jbuf_raw(b, "null", 4);
}

void jbuf_val(JsonBuf *b, const JsonVal *v) {
	if (!v || v->type == JSON_NULL) { jbuf_null(b); return; }
	switch (v->type) {
	case JSON_BOOL: jbuf_bool(b, v->b); break;
	case JSON_NUM: jbuf_num(b, v->num); break;
	case JSON_STR: jbuf_str_n(b, v->str ? v->str : "", v->str_len); break;
	case JSON_ARRAY:
		jbuf_raw(b, "[", 1);
		for (int i = 0; i < v->count; i++) {
			if (i) jbuf_raw(b, ",", 1);
			jbuf_val(b, v->items[i]);
		}
		jbuf_raw(b, "]", 1);
		break;
	case JSON_OBJECT:
		jbuf_raw(b, "{", 1);
		for (int i = 0; i < v->count; i++) {
			if (i) jbuf_raw(b, ",", 1);
			jbuf_key(b, v->pairs[i].key);
			jbuf_val(b, v->pairs[i].val);
		}
		jbuf_raw(b, "}", 1);
		break;
	default: jbuf_null(b); break;
	}
}

/* ---- base64 ---- */

char *json_base64_encode(const uint8_t *data, size_t len, size_t *out_len) {
	static const char T[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	size_t n = ((len + 2) / 3) * 4;
	char *out = xmalloc(n + 1);
	size_t j = 0;
	for (size_t i = 0; i < len; i += 3) {
		uint32_t v = (uint32_t)data[i] << 16;
		if (i + 1 < len) v |= (uint32_t)data[i + 1] << 8;
		if (i + 2 < len) v |= (uint32_t)data[i + 2];
		out[j++] = T[(v >> 18) & 63];
		out[j++] = T[(v >> 12) & 63];
		out[j++] = (i + 1 < len) ? T[(v >> 6) & 63] : '=';
		out[j++] = (i + 2 < len) ? T[v & 63] : '=';
	}
	out[j] = 0;
	if (out_len) *out_len = j;
	return out;
}
