/* The only file allowed to call malloc/calloc/realloc/free (docs/RULES.md 4.3). */
#include "alloc.h"
#include "trace.h"
#include "../plat.h"
#include <stdlib.h>
#include <string.h>

/* 16-byte header in front of every block: keeps the payload 16-byte aligned. */
typedef struct {
	uint64_t size;
	uint32_t tag;
	uint32_t magic;
} Header;
#define MAGIC 0x50434D41u /* "PCMA" */

typedef struct {
	volatile int64_t live, peak, allocs, frees, bytes;
} Slot;

static Slot g_slots[MEM_COUNT];
static Slot g_total;

static const char *TAG_NAMES[MEM_COUNT] = { "tile", "cache", "scratch", "stroke", "doc", "ui", "io", "trace", "misc" };
const char *mem_tag_name(MemTag tag) { return (unsigned)tag < MEM_COUNT ? TAG_NAMES[tag] : "?"; }

static void account_alloc(MemTag tag, int64_t n) {
	Slot *s = &g_slots[tag];
	plat_max64(&s->peak, plat_add64(&s->live, n));
	plat_add64(&s->allocs, 1);
	plat_add64(&s->bytes, n);
	plat_max64(&g_total.peak, plat_add64(&g_total.live, n));
	plat_add64(&g_total.allocs, 1);
	plat_add64(&g_total.bytes, n);
	PC_COUNT(C_ALLOCS, 1);
	PC_COUNT(C_ALLOC_BYTES, n);
}

static void account_free(MemTag tag, int64_t n) {
	plat_add64(&g_slots[tag].live, -n);
	plat_add64(&g_slots[tag].frees, 1);
	plat_add64(&g_total.live, -n);
	plat_add64(&g_total.frees, 1);
	PC_COUNT(C_FREES, 1);
}

static void *finish(Header *h, size_t n, MemTag tag) {
	if (!h) plat_fatal("Out of memory");
	h->size = n;
	h->tag = (uint32_t)tag;
	h->magic = MAGIC;
	account_alloc(tag, (int64_t)n);
	return h + 1;
}

void *pc_try_alloc(size_t n, MemTag tag) {
	if (n > SIZE_MAX - sizeof(Header)) return NULL;
	if ((unsigned)tag >= MEM_COUNT) tag = MEM_MISC;
	Header *h = malloc(sizeof(Header) + (n ? n : 1));
	return h ? finish(h, n, tag) : NULL;
}

void *pc_alloc(size_t n, MemTag tag) {
	if (n > SIZE_MAX - sizeof(Header)) plat_fatal("Allocation too large");
	if ((unsigned)tag >= MEM_COUNT) tag = MEM_MISC;
	return finish(malloc(sizeof(Header) + (n ? n : 1)), n, tag);
}

void *pc_calloc(size_t n, size_t size, MemTag tag) {
	if (size && n > (SIZE_MAX - sizeof(Header)) / size) plat_fatal("Allocation too large");
	size_t bytes = n * size;
	if ((unsigned)tag >= MEM_COUNT) tag = MEM_MISC;
	return finish(calloc(1, sizeof(Header) + (bytes ? bytes : 1)), bytes, tag);
}

static Header *header_of(void *p) {
	Header *h = (Header *)p - 1;
	if (h->magic != MAGIC) plat_fatal("pc_free/pc_realloc on a block not from pc_alloc (or freed twice)");
	return h;
}

void pc_free(void *p) {
	if (!p) return;
	Header *h = header_of(p);
	account_free((MemTag)h->tag, (int64_t)h->size);
	h->magic = 0;
	free(h);
}

void *pc_realloc(void *p, size_t n, MemTag tag) {
	if (!p) return pc_alloc(n, tag);
	if (n > SIZE_MAX - sizeof(Header)) plat_fatal("Allocation too large");
	Header *h = header_of(p);
	MemTag old = (MemTag)h->tag;
	int64_t old_size = (int64_t)h->size;
	Header *g = realloc(h, sizeof(Header) + (n ? n : 1));
	if (!g) plat_fatal("Out of memory");
	account_free(old, old_size);
	return finish(g, n, old); /* a block keeps its first category */
}

char *pc_strdup(const char *s, MemTag tag) {
	size_t n = strlen(s) + 1;
	char *d = pc_alloc(n, tag);
	memcpy(d, s, n);
	return d;
}

static void copy_slot(const Slot *s, MemStats *o) {
	o->live = s->live;
	o->peak = s->peak;
	o->allocs = s->allocs;
	o->frees = s->frees;
	o->bytes_allocated = s->bytes;
}

void pc_mem_stats(MemTag tag, MemStats *out) { copy_slot(&g_slots[(unsigned)tag < MEM_COUNT ? tag : MEM_MISC], out); }
void pc_mem_total(MemStats *out) { copy_slot(&g_total, out); }

#define ENV_CACHE_MAX 128
typedef struct { const char *name; bool on; bool eq1; } EnvEntry;
static EnvEntry g_env[ENV_CACHE_MAX];
static int g_env_n;
static PlatRw g_env_lock;

static EnvEntry env_lookup(const char *name) {
	plat_rw_shared(&g_env_lock);
	for (int i = 0; i < g_env_n; i++) {
		if (g_env[i].name == name || strcmp(g_env[i].name, name) == 0) {
			EnvEntry e = g_env[i];
			plat_rw_shared_done(&g_env_lock);
			return e;
		}
	}
	plat_rw_shared_done(&g_env_lock);
	const char *v = getenv(name);
	EnvEntry e = { name, !v || strcmp(v, "0") != 0, v && strcmp(v, "1") == 0 };
	plat_rw_exclusive(&g_env_lock);
	for (int i = 0; i < g_env_n; i++) {
		if (strcmp(g_env[i].name, name) == 0) {
			e = g_env[i];
			plat_rw_exclusive_done(&g_env_lock);
			return e;
		}
	}
	if (g_env_n < ENV_CACHE_MAX) g_env[g_env_n++] = (EnvEntry){ name, e.on, e.eq1 };
	plat_rw_exclusive_done(&g_env_lock);
	return e;
}

bool cphoto_env_on_cached(const char *name) { return env_lookup(name).on; }
bool cphoto_env_opt_in(const char *name) { return env_lookup(name).eq1; }
