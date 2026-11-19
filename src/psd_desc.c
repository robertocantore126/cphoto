/* Photoshop action descriptors, read only as far as adjustment records need (see psd.h):
 * top-level numbers, booleans, enums, lists, nested objects and references (psd_fx.c needs the
 * last two) by key. Every value type in the file format is skipped by its length; an unknown type
 * stops the walk (not found). */
#define PC_MEM_TAG MEM_IO
#include "psd.h"
#include "plat.h"

typedef struct { const uint8_t *p; size_t n, at; bool ok; } Cur;

static bool need(Cur *c, size_t k) { if (!c->ok || c->at + k > c->n) c->ok = false; return c->ok; }
static uint32_t u32(Cur *c) {
	if (!need(c, 4)) return 0;
	const uint8_t *b = c->p + c->at;
	c->at += 4;
	return (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3];
}
static void skip(Cur *c, size_t k) { if (need(c, k)) c->at += k; }
static void unicode(Cur *c) { uint32_t n = u32(c); skip(c, (size_t)n * 2); }

/* A key or class id: a length, or 0 then four characters. Copies up to cap-1 bytes into out. */
static void id(Cur *c, char *out, size_t cap) {
	uint32_t n = u32(c);
	size_t len = n ? n : 4;
	if (!need(c, len)) { if (cap) out[0] = 0; return; }
	size_t k = len < cap - 1 ? len : cap - 1;
	memcpy(out, c->p + c->at, k);
	out[k] = 0;
	c->at += len;
}

static double be_double(const uint8_t *b) {
	uint64_t v = 0;
	for (int i = 0; i < 8; i++) v = v << 8 | b[i];
	double d;
	memcpy(&d, &v, 8);
	return d;
}

static bool skip_value(Cur *c, const char type[4], int depth);

static void skip_descriptor(Cur *c, int depth) {
	if (depth > 32) { c->ok = false; return; }
	unicode(c);
	char cls[64];
	id(c, cls, sizeof cls);
	uint32_t items = u32(c);
	for (uint32_t i = 0; c->ok && i < items; i++) {
		char key[64], type[4];
		id(c, key, sizeof key);
		if (!need(c, 4)) return;
		memcpy(type, c->p + c->at, 4);
		c->at += 4;
		if (!skip_value(c, type, depth + 1)) c->ok = false;
	}
}

/* A reference ('obj '): a count, then items whose payload depends on their type — 'prop' (a class
 * and a key), 'Clss' (a class), 'Enmr' (class, type, value), 'Idnt' (a key), 'Indx' and 'rele' (a
 * long), 'name' (a unicode name and a class), 'RlOf' (a long and a key). Effect descriptors carry
 * them (a bevel's texture, a stroke's pattern) and a walk that stops on them loses every key
 * after it. */
static bool skip_reference(Cur *c) {
	char tmp[64];
	uint32_t n = u32(c);
	for (uint32_t i = 0; c->ok && i < n; i++) {
		char it[4];
		if (!need(c, 4)) return false;
		memcpy(it, c->p + c->at, 4);
		c->at += 4;
		if (!memcmp(it, "prop", 4)) { id(c, tmp, sizeof tmp); id(c, tmp, sizeof tmp); }
		else if (!memcmp(it, "Clss", 4)) id(c, tmp, sizeof tmp);
		else if (!memcmp(it, "Enmr", 4)) { id(c, tmp, sizeof tmp); id(c, tmp, sizeof tmp); id(c, tmp, sizeof tmp); }
		else if (!memcmp(it, "Idnt", 4)) id(c, tmp, sizeof tmp);
		else if (!memcmp(it, "Indx", 4) || !memcmp(it, "rele", 4)) skip(c, 4);
		else if (!memcmp(it, "name", 4)) { unicode(c); id(c, tmp, sizeof tmp); }
		else if (!memcmp(it, "RlOf", 4)) { skip(c, 4); id(c, tmp, sizeof tmp); }
		else return false;
	}
	return c->ok;
}

static bool skip_value(Cur *c, const char t[4], int depth) {
	if (depth > 32) return false;
	char tmp[64];
	if (!memcmp(t, "Objc", 4) || !memcmp(t, "GlbO", 4)) { skip_descriptor(c, depth + 1); return c->ok; }
	if (!memcmp(t, "VlLs", 4)) {
		uint32_t n = u32(c);
		for (uint32_t i = 0; c->ok && i < n; i++) {
			char it[4];
			if (!need(c, 4)) return false;
			memcpy(it, c->p + c->at, 4);
			c->at += 4;
			if (!skip_value(c, it, depth + 1)) return false;
		}
		return c->ok;
	}
	if (!memcmp(t, "doub", 4) || !memcmp(t, "comp", 4)) { skip(c, 8); return c->ok; }
	if (!memcmp(t, "UntF", 4)) { skip(c, 12); return c->ok; }
	if (!memcmp(t, "UnFl", 4)) { skip(c, 4); uint32_t n = u32(c); skip(c, (size_t)n * 8); return c->ok; }
	if (!memcmp(t, "long", 4)) { skip(c, 4); return c->ok; }
	if (!memcmp(t, "bool", 4)) { skip(c, 1); return c->ok; }
	if (!memcmp(t, "TEXT", 4)) { unicode(c); return c->ok; }
	if (!memcmp(t, "enum", 4)) { id(c, tmp, sizeof tmp); id(c, tmp, sizeof tmp); return c->ok; }
	if (!memcmp(t, "type", 4) || !memcmp(t, "GlbC", 4)) { unicode(c); id(c, tmp, sizeof tmp); return c->ok; }
	if (!memcmp(t, "tdta", 4) || !memcmp(t, "alis", 4) || !memcmp(t, "Pth ", 4)) { uint32_t n = u32(c); skip(c, n); return c->ok; }
	if (!memcmp(t, "obj ", 4)) return skip_reference(c);
	return false; /* anything else: the walk cannot go on */
}

/* Walks the items of the descriptor at d (its unicode name first) until key; leaves the cursor on
 * the value and its type in type. */
static bool find(PsdBytes d, const char *key, Cur *c, char type[4]) {
	*c = (Cur){ d.p, d.n, 0, true };
	unicode(c);
	char cls[64];
	id(c, cls, sizeof cls);
	uint32_t items = u32(c);
	for (uint32_t i = 0; c->ok && i < items; i++) {
		char k[64];
		id(c, k, sizeof k);
		if (!need(c, 4)) return false;
		memcpy(type, c->p + c->at, 4);
		c->at += 4;
		if (strcmp(k, key) == 0) return true;
		if (!skip_value(c, type, 0)) return false;
	}
	return false;
}

bool psd_desc_number(PsdBytes d, const char *key, double *out) {
	Cur c;
	char t[4];
	if (!find(d, key, &c, t)) return false;
	if (!memcmp(t, "long", 4)) { if (!need(&c, 4)) return false; *out = (double)(int32_t)u32(&c); return true; }
	if (!memcmp(t, "doub", 4)) { if (!need(&c, 8)) return false; *out = be_double(c.p + c.at); return true; }
	if (!memcmp(t, "UntF", 4)) { if (!need(&c, 12)) return false; *out = be_double(c.p + c.at + 4); return true; }
	return false;
}

bool psd_desc_bool(PsdBytes d, const char *key, bool *out) {
	Cur c;
	char t[4];
	if (!find(d, key, &c, t) || memcmp(t, "bool", 4) || !need(&c, 1)) return false;
	*out = c.p[c.at] != 0;
	return true;
}

bool psd_desc_object(PsdBytes d, const char *key, PsdBytes *out) {
	Cur c;
	char t[4];
	if (!find(d, key, &c, t) || (memcmp(t, "Objc", 4) && memcmp(t, "GlbO", 4))) return false;
	*out = (PsdBytes){ c.p + c.at, c.n - c.at };
	return true;
}

bool psd_desc_enum(PsdBytes d, const char *key, char *out, size_t cap) {
	Cur c;
	char t[4], type[64];
	if (!find(d, key, &c, t) || memcmp(t, "enum", 4)) return false;
	id(&c, type, sizeof type);
	id(&c, out, cap);
	return c.ok;
}

/* A TEXT value (UTF-16) as ASCII/UTF-8, without its trailing NUL: pattern ids are UUIDs. */
bool psd_desc_text(PsdBytes d, const char *key, char *out, size_t cap) {
	Cur c;
	char t[4];
	if (!cap || !find(d, key, &c, t) || memcmp(t, "TEXT", 4)) return false;
	uint32_t n = u32(&c);
	if (!need(&c, (size_t)n * 2)) return false;
	wchar_t w[128];
	uint32_t k = 0;
	for (uint32_t i = 0; i < n; i++) {
		uint16_t ch = (uint16_t)(c.p[c.at + i * 2] << 8 | c.p[c.at + i * 2 + 1]);
		if (ch == 0) break;
		if (k < 127) w[k++] = (wchar_t)ch;
	}
	w[k] = 0;
	plat_utf16_to_utf8(w, out, cap);
	return true;
}

int psd_desc_list(PsdBytes d, const char *key, PsdBytes *items, int max) {
	Cur c;
	char t[4];
	if (!find(d, key, &c, t) || memcmp(t, "VlLs", 4)) return -1;
	uint32_t n = u32(&c);
	if (n > (1u << 20)) return -1;
	int k = 0;
	for (uint32_t i = 0; i < n; i++) {
		char it[4];
		if (!need(&c, 4)) return -1;
		memcpy(it, c.p + c.at, 4);
		c.at += 4;
		if (!memcmp(it, "Objc", 4) || !memcmp(it, "GlbO", 4)) {
			if (k < max) { items[k].p = c.p + c.at; items[k].n = c.n - c.at; }
			k++;
			skip_descriptor(&c, 0);
			if (!c.ok) return -1;
		} else if (!skip_value(&c, it, 0)) {
			return -1;
		}
	}
	return k;
}

int psd_desc_count(PsdBytes d) {
	Cur c = { d.p, d.n, 0, true };
	unicode(&c);
	char cls[64];
	id(&c, cls, sizeof cls);
	uint32_t n = u32(&c);
	return c.ok ? (int)n : -1;
}

/* A versioned descriptor: a 4-byte version (16), then the descriptor. */
bool psd_versioned(const uint8_t *p, size_t n, PsdBytes *out) {
	if (n < 4) return false;
	*out = (PsdBytes){ p + 4, n - 4 };
	return psd_desc_count(*out) >= 0;
}
