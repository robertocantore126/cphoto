/* Minimal zero-dependency JSON parser, writer, and Base64 encoder (L0). */
#ifndef PC_JSON_H
#define PC_JSON_H

#include "base.h"

typedef enum {
	JSON_NULL = 0,
	JSON_BOOL,
	JSON_NUM,
	JSON_STR,
	JSON_ARRAY,
	JSON_OBJECT
} JsonType;

typedef struct JsonVal JsonVal;
typedef struct {
	char *key;
	JsonVal *val;
} JsonPair;

struct JsonVal {
	JsonType type;
	bool b;
	double num;
	char *str;
	size_t str_len;
	JsonVal **items;
	JsonPair *pairs;
	int count, cap;
};

/* Parse UTF-8 JSON text. Returns NULL on error with err filled. Free with json_free. */
JsonVal *json_parse(const char *src, size_t len, char *err, size_t err_cap);
void json_free(JsonVal *v);

/* Safe accessors (return def / NULL when v is NULL or wrong type). */
const JsonVal *json_get(const JsonVal *obj, const char *key);
const JsonVal *json_at(const JsonVal *arr, int index);
const char *json_str(const JsonVal *v, const char *def);
double json_num(const JsonVal *v, double def);
int json_int(const JsonVal *v, int def);
bool json_bool(const JsonVal *v, bool def);
bool json_has(const JsonVal *obj, const char *key);

/* Growable JSON writer buffer (UTF-8, NUL-terminated). */
typedef struct {
	char *data;
	size_t len, cap;
} JsonBuf;

void jbuf_init(JsonBuf *b);
void jbuf_free(JsonBuf *b);
void jbuf_raw(JsonBuf *b, const char *s, size_t n);
void jbuf_cstr(JsonBuf *b, const char *s);
void jbuf_str(JsonBuf *b, const char *s);
void jbuf_str_n(JsonBuf *b, const char *s, size_t n);
void jbuf_key(JsonBuf *b, const char *key);
void jbuf_num(JsonBuf *b, double v);
void jbuf_int(JsonBuf *b, int v);
void jbuf_i64(JsonBuf *b, int64_t v);
void jbuf_u64(JsonBuf *b, uint64_t v);
void jbuf_bool(JsonBuf *b, bool v);
void jbuf_null(JsonBuf *b);
void jbuf_val(JsonBuf *b, const JsonVal *v);

/* Base64 encoder (caller frees with xfree). */
char *json_base64_encode(const uint8_t *data, size_t len, size_t *out_len);

#endif
