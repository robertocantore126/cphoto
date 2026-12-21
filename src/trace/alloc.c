/* The only file allowed to call malloc/calloc/realloc/free (docs/RULES.md 4.3). */
#include "alloc.h"
#include "../switches.h"
#include "trace.h"
#include "../plat.h"
#include <stdio.h>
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

static const char *TAG_NAMES[MEM_COUNT] = { "tile", "cache", "scratch", "stroke", "doc", "history", "ui", "io", "trace", "misc" };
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
	if (tag == MEM_SCRATCH) { PC_COUNT(C_SCRATCH_ALLOCS, 1); PC_COUNT(C_SCRATCH_ALLOC_BYTES, n); }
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

CphotoSwitches g_pc_sw;
volatile long g_pc_sw_loaded;

void cphoto_switches_reload(void) {
	CphotoSwitches s;
#define PC_SW_LOAD(n, def) do { const char *v = getenv(#n); s.n = (def) ? (!v || strcmp(v, "0") != 0) : (v && strcmp(v, "1") == 0); } while (0);
	PC_SWITCH_LIST(PC_SW_LOAD)
#undef PC_SW_LOAD
	plat_rw_exclusive(&g_env_lock);
	g_pc_sw = s;
	g_env_n = 0;
	plat_barrier();
	plat_xchg(&g_pc_sw_loaded, 1);
	plat_rw_exclusive_done(&g_env_lock);
}

bool cphoto_env_on_cached(const char *name) {
	if (!g_pc_sw_loaded) cphoto_switches_reload();
#define PC_SW_ON(n, def) if ((def) && strcmp(name, #n) == 0) return g_pc_sw.n;
	PC_SWITCH_LIST(PC_SW_ON)
#undef PC_SW_ON
	return env_lookup(name).on;
}
bool cphoto_env_opt_in_cached(const char *name) {
	if (!g_pc_sw_loaded) cphoto_switches_reload();
#define PC_SW_OPT(n, def) if (!(def) && strcmp(name, #n) == 0) return g_pc_sw.n;
	PC_SWITCH_LIST(PC_SW_OPT)
#undef PC_SW_OPT
	return env_lookup(name).eq1;
}

/* ---- Optional live-object instance leak tracker (CPHOTO_LOG=leaks) ---- */
typedef struct {
	const void *ptr;
	const char *kind;
	uint64_t id;
	char name[48];
	uint8_t state; /* 0=empty, 1=live, 2=tombstone */
} TrackSlot;

static volatile long g_track_on = 0;
static PlatRw g_track_lock;
static TrackSlot *g_track_tab = NULL;
static size_t g_track_cap = 0;
static size_t g_track_live = 0;
static size_t g_track_used = 0;

static size_t track_hash(const void *p) {
	uintptr_t v = (uintptr_t)p;
	v ^= v >> 16;
	v *= 0x9E3779B97F4A7C15ULL;
	v ^= v >> 16;
	return (size_t)v;
}

static void track_grow_locked(size_t new_cap) {
	TrackSlot *nt = calloc(new_cap, sizeof(TrackSlot));
	if (!nt) return;
	size_t mask = new_cap - 1;
	for (size_t i = 0; i < g_track_cap; i++) {
		if (g_track_tab[i].state != 1) continue;
		size_t h = track_hash(g_track_tab[i].ptr) & mask;
		while (nt[h].state == 1) h = (h + 1) & mask;
		nt[h] = g_track_tab[i];
	}
	free(g_track_tab);
	g_track_tab = nt;
	g_track_cap = new_cap;
	g_track_used = g_track_live;
}

void pc_track_set_enabled(bool on) { plat_xchg(&g_track_on, on ? 1 : 0); }
bool pc_track_enabled(void) { return g_track_on != 0; }

void pc_track_add(const void *ptr, const char *kind, uint64_t id, const char *name) {
	if (!g_track_on || !ptr) return;
	plat_rw_exclusive(&g_track_lock);
	if (g_track_cap == 0 || (g_track_used + 1) * 2 >= g_track_cap)
		track_grow_locked(g_track_cap ? g_track_cap * 2 : 1024);
	if (g_track_tab) {
		size_t mask = g_track_cap - 1;
		size_t h = track_hash(ptr) & mask;
		size_t first_tomb = (size_t)-1;
		while (g_track_tab[h].state != 0) {
			if (g_track_tab[h].state == 1 && g_track_tab[h].ptr == ptr) {
				g_track_tab[h].kind = kind;
				g_track_tab[h].id = id;
				snprintf(g_track_tab[h].name, sizeof g_track_tab[h].name, "%s", name ? name : "");
				plat_rw_exclusive_done(&g_track_lock);
				return;
			}
			if (g_track_tab[h].state == 2 && first_tomb == (size_t)-1) first_tomb = h;
			h = (h + 1) & mask;
		}
		size_t dst = first_tomb != (size_t)-1 ? first_tomb : h;
		if (g_track_tab[dst].state == 0) g_track_used++;
		g_track_tab[dst].ptr = ptr;
		g_track_tab[dst].kind = kind;
		g_track_tab[dst].id = id;
		snprintf(g_track_tab[dst].name, sizeof g_track_tab[dst].name, "%s", name ? name : "");
		g_track_tab[dst].state = 1;
		g_track_live++;
	}
	plat_rw_exclusive_done(&g_track_lock);
}

void pc_track_del(const void *ptr) {
	if (!ptr) return;
	if (!g_track_on && g_track_live == 0) return;
	plat_rw_exclusive(&g_track_lock);
	if (g_track_tab && g_track_cap > 0) {
		size_t mask = g_track_cap - 1;
		size_t h = track_hash(ptr) & mask;
		while (g_track_tab[h].state != 0) {
			if (g_track_tab[h].state == 1 && g_track_tab[h].ptr == ptr) {
				g_track_tab[h].state = 2;
				g_track_live--;
				break;
			}
			h = (h + 1) & mask;
		}
	}
	plat_rw_exclusive_done(&g_track_lock);
}

int pc_track_live_count(void) {
	plat_rw_shared(&g_track_lock);
	int n = (int)g_track_live;
	plat_rw_shared_done(&g_track_lock);
	return n;
}

int pc_track_report(void *stdio_file) {
	FILE *out = stdio_file ? (FILE *)stdio_file : stderr;
	plat_rw_shared(&g_track_lock);
	int leaks = (int)g_track_live;
	if (leaks > 0) {
		fprintf(out, "cphoto: %d leaked tracked instance(s):\n", leaks);
		int shown = 0;
		for (size_t i = 0; i < g_track_cap && shown < 64; i++) {
			if (g_track_tab[i].state != 1) continue;
			fprintf(out, "  leak: %s id=%llu name=\"%s\" ptr=%p\n",
				g_track_tab[i].kind ? g_track_tab[i].kind : "?",
				(unsigned long long)g_track_tab[i].id,
				g_track_tab[i].name, g_track_tab[i].ptr);
			shown++;
		}
		if (leaks > shown) fprintf(out, "  ... and %d more\n", leaks - shown);
		fflush(out);
	}
	plat_rw_shared_done(&g_track_lock);
	return leaks;
}
