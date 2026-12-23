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
	uint16_t tag, heap; /* heap: 0 the C runtime's, else a big block's own + 1 */
	uint32_t magic;
} Header;
#define MAGIC 0x50434D41u /* "PCMA" */
#define FREED 0x46524545u

/* Behind every block stand 8 known bytes, looked at when it is freed: code that wrote past the end is
 * found out, and a small overrun has hurt nothing but them. AddressSanitizer needs the space itself. */
#ifdef __SANITIZE_ADDRESS__
enum { GUARD = 0 };
#else
enum { GUARD = 8 };
#endif
static const uint8_t GUARD_BYTES[8] = { 0xC5, 0x3A, 0x5C, 0xA3, 0xC5, 0x3A, 0x5C, 0xA3 };

static const char *TAG_NAMES[MEM_COUNT] = { "tile", "cache", "scratch", "stroke", "doc", "history", "ui", "io", "trace", "misc" };
const char *mem_tag_name(MemTag tag) { return (unsigned)tag < MEM_COUNT ? TAG_NAMES[tag] : "?"; }

static volatile long g_faults;
#ifdef NDEBUG
static bool g_faults_stop = false;
#else
static bool g_faults_stop = true;
#endif
static char g_first_fault[160];
/* A fault found in Rob's session is not worth his unsaved work: the block is left alone (a small leak),
 * the window says so once (app.c). In every other build it stops the program where it was found. */
static void fault(const char *what, const Header *h) {
	char msg[160];
	bool known = h->magic == MAGIC && h->tag < MEM_COUNT;
	snprintf(msg, sizeof msg, "%s (%s block of %llu bytes)", what, known ? mem_tag_name((MemTag)h->tag) : "unknown", known ? (unsigned long long)h->size : 0ull);
	if (plat_inc(&g_faults) == 1) memcpy(g_first_fault, msg, sizeof msg);
	fprintf(stderr, "cphoto memory fault: %s\n", msg);
	fflush(stderr);
	if (g_faults_stop) plat_fatal(msg);
}
void pc_mem_faults_stop(bool on) { g_faults_stop = on; }
int pc_mem_faults(const char **first) { if (first) *first = g_first_fault; return (int)g_faults; }

typedef struct {
	volatile int64_t live, peak, allocs, frees, bytes;
} Slot;

static Slot g_slots[MEM_COUNT];
static Slot g_total;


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

/* Windows' heap hands out small blocks on every core at once, the others behind one lock: small copies, tiles and
 * working memory made all threads stand in line. Those come from several heaps, each thread using its own. */
enum { BIG = 16 << 10 };
static volatile long g_threads_seen;
static _Thread_local int t_heap;

static Header *raw_alloc(size_t n, bool zero) {
	if (n > SIZE_MAX - sizeof(Header) - GUARD - 1) return NULL;
	size_t all = sizeof(Header) + (n ? n : 1) + GUARD;
	int heap = 0;
#ifndef __SANITIZE_ADDRESS__ /* it watches the C runtime's */
	if (all >= BIG) {
		if (!t_heap) t_heap = (int)((unsigned)plat_inc(&g_threads_seen) % PLAT_HEAPS) + 1;
		heap = t_heap;
	}
#endif
	Header *h = heap ? plat_heap_alloc(heap - 1, all, zero) : zero ? calloc(1, all) : malloc(all);
	if (h) h->heap = (uint16_t)heap;
	return h;
}

static void *finish(Header *h, size_t n, MemTag tag) {
	if (!h) plat_fatal("Out of memory");
	h->size = n;
	h->tag = (uint16_t)tag;
	h->magic = MAGIC;
	memcpy((uint8_t *)(h + 1) + n, GUARD_BYTES, GUARD);
	account_alloc(tag, (int64_t)n);
	return h + 1;
}

void *pc_try_alloc(size_t n, MemTag tag) {
	if ((unsigned)tag >= MEM_COUNT) tag = MEM_MISC;
	Header *h = raw_alloc(n, false);
	return h ? finish(h, n, tag) : NULL;
}

void *pc_alloc(size_t n, MemTag tag) {
	if (n > SIZE_MAX - sizeof(Header) - GUARD - 1) plat_fatal("Allocation too large");
	if ((unsigned)tag >= MEM_COUNT) tag = MEM_MISC;
	return finish(raw_alloc(n, false), n, tag);
}

void *pc_calloc(size_t n, size_t size, MemTag tag) {
	if (size && n > (SIZE_MAX - sizeof(Header) - GUARD - 1) / size) plat_fatal("Allocation too large");
	size_t bytes = n * size;
	if ((unsigned)tag >= MEM_COUNT) tag = MEM_MISC;
	return finish(raw_alloc(bytes, true), bytes, tag);
}

static bool block_ok(const Header *h) {
	if (h->magic != MAGIC) { fault(h->magic == FREED ? "a block was freed twice" : "a block was freed that pc_alloc did not make", h); return false; }
	if (memcmp((const uint8_t *)(h + 1) + h->size, GUARD_BYTES, GUARD)) fault("something wrote past the end of a block", h);
	return true;
}

void pc_free(void *p) {
	if (!p) return;
	Header *h = (Header *)p - 1;
	if (!block_ok(h)) return;
	account_free((MemTag)h->tag, (int64_t)h->size);
#if !defined NDEBUG && !defined __SANITIZE_ADDRESS__
	if (h->size <= 64 << 10) memset(p, 0xDD, h->size); /* whoever still reads it gets nonsense at once, not by chance */
#endif
	h->magic = FREED;
	if (h->heap) plat_heap_free(h->heap - 1, h); else free(h);
}

void *pc_realloc(void *p, size_t n, MemTag tag) {
	if (!p) return pc_alloc(n, tag);
	if (n > SIZE_MAX - sizeof(Header) - GUARD - 1) plat_fatal("Allocation too large");
	Header *h = (Header *)p - 1;
	if (!block_ok(h)) return pc_calloc(1, n, tag); /* nothing of the old block can be trusted */
	MemTag old = (MemTag)h->tag;
	int64_t old_size = (int64_t)h->size;
	size_t all = sizeof(Header) + (n ? n : 1) + GUARD;
	Header *g = h->heap ? plat_heap_realloc(h->heap - 1, h, all) : realloc(h, all);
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

CphotoSwitches g_pc_sw;
volatile long g_pc_sw_loaded;

void cphoto_switches_reload(void) {
	CphotoSwitches s;
#define PC_SW_LOAD(n, def) do { const char *v = getenv(#n); s.n = (def) ? (!v || strcmp(v, "0") != 0) : (v && strcmp(v, "1") == 0); } while (0);
	PC_SWITCH_LIST(PC_SW_LOAD)
#undef PC_SW_LOAD
	g_pc_sw = s;
	plat_barrier();
	plat_xchg(&g_pc_sw_loaded, 1);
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
