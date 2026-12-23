/* Descriptor writer (psd_descw.h). */
#define PC_MEM_TAG MEM_IO
#include "psd_descw.h"
#include <string.h>

void pw_init(PsdW *w) { memset(w, 0, sizeof *w); w->ok = true; }
void pw_free(PsdW *w) { xfree(w->b); memset(w, 0, sizeof *w); }

void pw_bytes(PsdW *w, const void *p, size_t n) {
	if (!n) return;
	if (w->n + n > w->cap) {
		size_t c = w->cap ? w->cap * 2 : 1024;
		while (c < w->n + n) c *= 2;
		w->b = xrealloc(w->b, c);
		w->cap = c;
	}
	memcpy(w->b + w->n, p, n);
	w->n += n;
}
void pw_u8(PsdW *w, uint8_t v) { pw_bytes(w, &v, 1); }
void pw_u16(PsdW *w, uint16_t v) { uint8_t b[2] = { (uint8_t)(v >> 8), (uint8_t)v }; pw_bytes(w, b, 2); }
void pw_u32(PsdW *w, uint32_t v) {
	uint8_t b[4] = { (uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v };
	pw_bytes(w, b, 4);
}
void pw_f64(PsdW *w, double v) {
	uint64_t bits;
	memcpy(&bits, &v, 8);
	pw_u32(w, (uint32_t)(bits >> 32));
	pw_u32(w, (uint32_t)bits);
}
void pw_pad(PsdW *w, size_t multiple) {
	while (multiple > 1 && w->n % multiple) pw_u8(w, 0);
}

void pw_block(PsdW *w, const char key[4], const void *data, size_t n, size_t pad) {
	size_t padded = pad > 1 ? (n + pad - 1) / pad * pad : n;
	pw_bytes(w, "8BIM", 4);
	pw_bytes(w, key, 4);
	pw_u32(w, (uint32_t)padded);
	pw_bytes(w, data, n);
	for (size_t i = n; i < padded; i++) pw_u8(w, 0);
}

static void put32_at(PsdW *w, size_t at, uint32_t v) {
	w->b[at] = (uint8_t)(v >> 24); w->b[at + 1] = (uint8_t)(v >> 16);
	w->b[at + 2] = (uint8_t)(v >> 8); w->b[at + 3] = (uint8_t)v;
}

/* A 4-character id is written as length 0 and the key; any other as its length and bytes. */
static void id(PsdW *w, const char *s) {
	size_t n = strlen(s);
	if (n == 4) { pw_u32(w, 0); pw_bytes(w, s, 4); }
	else { pw_u32(w, (uint32_t)n); pw_bytes(w, s, n); }
}

/* Unicode string with its trailing NUL counted, as Photoshop writes it. UTF-8 is widened byte
 * by byte above ASCII only through plat-free decoding of two- and three-byte sequences. */
static void unicode(PsdW *w, const char *s) {
	uint16_t units[256];
	uint32_t k = 0;
	for (const unsigned char *p = (const unsigned char *)s; *p && k < 255;) {
		uint32_t c = *p++;
		if (c >= 0xE0 && p[0] && p[1]) { c = (c & 0x0F) << 12 | (uint32_t)(p[0] & 0x3F) << 6 | (p[1] & 0x3F); p += 2; }
		else if (c >= 0xC0 && p[0]) { c = (c & 0x1F) << 6 | (p[0] & 0x3F); p += 1; }
		units[k++] = (uint16_t)c;
	}
	pw_u32(w, k + 1);
	for (uint32_t i = 0; i < k; i++) pw_u16(w, units[i]);
	pw_u16(w, 0);
}

static void push(PsdW *w) {
	if (w->depth >= PW_DEPTH) { w->ok = false; return; }
	w->count_at[w->depth] = w->n;
	w->count[w->depth] = 0;
	w->depth++;
	pw_u32(w, 0);
}

/* The key and OSType of an item; inside a list only the OSType. */
static void item(PsdW *w, const char *key, const char *type) {
	if (w->depth > 0) w->count[w->depth - 1]++;
	if (key) id(w, key);
	pw_bytes(w, type, 4);
}

static void descriptor_head(PsdW *w, const char *cls) {
	unicode(w, "");
	id(w, cls);
	push(w);
}

void pw_versioned(PsdW *w, const char *cls) {
	pw_u32(w, 16);
	descriptor_head(w, cls);
}

void pw_end(PsdW *w) {
	if (w->depth <= 0) { w->ok = false; return; }
	w->depth--;
	put32_at(w, w->count_at[w->depth], w->count[w->depth]);
}

void pw_obj(PsdW *w, const char *key, const char *cls) { item(w, key, "Objc"); descriptor_head(w, cls); }
void pw_list(PsdW *w, const char *key) { item(w, key, "VlLs"); push(w); }
void pw_bool(PsdW *w, const char *key, bool v) { item(w, key, "bool"); pw_u8(w, v ? 1 : 0); }
void pw_long(PsdW *w, const char *key, int32_t v) { item(w, key, "long"); pw_u32(w, (uint32_t)v); }
void pw_doub(PsdW *w, const char *key, double v) { item(w, key, "doub"); pw_f64(w, v); }
void pw_unit(PsdW *w, const char *key, const char unit[4], double v) { item(w, key, "UntF"); pw_bytes(w, unit, 4); pw_f64(w, v); }
void pw_enum(PsdW *w, const char *key, const char *type, const char *value) { item(w, key, "enum"); id(w, type); id(w, value); }
void pw_text(PsdW *w, const char *key, const char *utf8) { item(w, key, "TEXT"); unicode(w, utf8); }
