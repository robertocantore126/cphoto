/* Scratch disk (see spill.h). Lock order: a tile's lock, then the allocator lock; the registry lock
 * is never held while taking a tile lock or doing I/O, so tile_release (which takes it) is safe
 * from anywhere. */
#define PC_MEM_TAG MEM_TILE
#include "spill.h"
#include "lz4.h"
#include "job.h"
#include "trace/trace.h"
#include <stdio.h>
#include <wchar.h>
#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
#include <immintrin.h>
#define TILE_PAUSE() _mm_pause()
#else
#define TILE_PAUSE() ((void)0)
#endif
#define PIN_LOCKED 0x40000000L
#define UNIT 4096u
#define NCLASS 1024                 /* extents up to 4 MB; a tile is at most 1.25 MB + LZ4 overhead */
#define RESERVE_MIN (1ll << 30)     /* leave at least 1 GiB free on the scratch volume */
#define RETRY_FIRST_MS 1000
#define RETRY_MAX_MS 60000
#define PLACEHOLDER_BYTES ((size_t)TILE_SIZE * TILE_SIZE * 5 * 4)
static volatile int64_t g_resident, g_peak, g_live, g_active, g_budget;
static volatile int64_t g_evictions, g_reloads, g_written, g_read, g_waits, g_failed;
static volatile int64_t g_packed, g_packs, g_unpacks;
static volatile long g_paused, g_sweeping;
/* clock registry */
static Tile **g_reg;
static int g_nreg, g_nhot, g_capreg, g_hand; /* [0, g_nhot): tiles with bytes in memory (the sweep drops the others from it) */
static PlatRw g_reg_lock;
/* configuration and the scratch file */
static PlatRw g_cfg_lock;
static PlatFile *g_file;
static wchar_t g_dir[260];
static char g_err[256];
static uint64_t g_retry_at;
static uint32_t g_backoff_ms = RETRY_FIRST_MS;
static void *g_wake;
static bool g_thread;
static uint8_t g_placeholder[PLACEHOLDER_BYTES]; /* zeros pinned for a tile that cannot be read */
/* Writes to such a tile go nowhere. One buffer per thread (a shared one was a data race), made the
 * first time the thread meets such a tile: as a thread-local array its 1.25 MB went to every thread
 * of the process. */
static _Thread_local uint8_t *t_sink;
static uint8_t *sink_buf(void) {
	if (!t_sink) t_sink = pc_calloc(PLACEHOLDER_BYTES, 1, MEM_SCRATCH);
	return t_sink;
}
static _Thread_local uint8_t *t_buf;
static _Thread_local size_t t_cap;
enum { SHUF_RGBA8_LEN = TILE_SIZE * TILE_SIZE * 4 };
static _Thread_local uint8_t *t_shuf, *t_peek;
static _Thread_local size_t t_peek_cap;
static uint8_t *shuf_buf(void) { if (!t_shuf) t_shuf = pc_alloc(SHUF_RGBA8_LEN, MEM_SCRATCH); return t_shuf; }
static _Thread_local uint8_t *t_look[PEEKS]; static _Thread_local size_t t_look_cap[PEEKS]; /* 1 to 4; 0 is t_peek */
static uint8_t *peek_buf(int i, size_t n) { uint8_t **b = i ? &t_look[i] : &t_peek; size_t *cap = i ? &t_look_cap[i] : &t_peek_cap; if (*cap < n) { pc_free(*b); *b = pc_alloc(n, MEM_SCRATCH); *cap = n; } return *b; }
static bool spill_decompress_tile(const Tile *t, const uint8_t *in, size_t in_len, uint8_t *out) {
	if (t->packed_fmt == PACK_CELLS) return cells_unpack(in, in_len, out, t->len);
	if (t->packed_fmt == PACK_PLANES && t->len == SHUF_RGBA8_LEN) {
		uint8_t *sb = shuf_buf();
		if (lz4_decompress(in, in_len, sb, t->len) != t->len) return false;
		spill_unshuffle_rgba8(sb, out);
		return true;
	}
	return lz4_decompress(in, in_len, out, t->len) == t->len;
}
static uint8_t *work_buf(size_t n) {
	if (t_cap < n) {
		pc_free(t_buf);
		t_buf = pc_alloc(n, MEM_SCRATCH);
		t_cap = n;
	}
	return t_buf;
}
/* ---- errors and pauses ---- */
static void set_error(const char *msg) {
	plat_rw_exclusive(&g_cfg_lock);
	snprintf(g_err, sizeof g_err, "%s", msg);
	plat_rw_exclusive_done(&g_cfg_lock);
}
/* Spilling stops (every tile stays in memory) and is retried with exponential backoff. */
static void pause_spill(const char *reason) {
	char m[256];
	plat_rw_exclusive(&g_cfg_lock);
	snprintf(m, sizeof m, "%s; spilling is paused (tiles stay in memory), retrying in %u s", reason, g_backoff_ms / 1000);
	snprintf(g_err, sizeof g_err, "%s", m);
	g_retry_at = plat_ticks() + (uint64_t)g_backoff_ms * plat_tick_freq() / 1000;
	g_backoff_ms = g_backoff_ms * 2 > RETRY_MAX_MS ? RETRY_MAX_MS : g_backoff_ms * 2;
	g_paused = 1;
	g_active = 0;
	plat_rw_exclusive_done(&g_cfg_lock);
}
static bool volume_has_room(void) {
	uint64_t avail = plat_disk_free(g_dir);
	return avail == UINT64_MAX || avail > (uint64_t)RESERVE_MIN;
}
static void retry_if_due(void) {
	if (!g_paused || plat_ticks() < g_retry_at) return;
	plat_rw_exclusive(&g_cfg_lock);
	bool due = g_paused && plat_ticks() >= g_retry_at;
	if (due) g_retry_at = plat_ticks() + (uint64_t)g_backoff_ms * plat_tick_freq() / 1000;
	plat_rw_exclusive_done(&g_cfg_lock);
	if (!due) return;
	if (!g_file || !volume_has_room()) { pause_spill("the scratch volume is still low on space"); return; }
	plat_rw_exclusive(&g_cfg_lock);
	g_err[0] = 0;
	g_paused = 0;
	g_active = g_budget;
	plat_rw_exclusive_done(&g_cfg_lock);
}
static void extent_free(uint64_t off, uint32_t alloc) { if (!spill_extent_give(g_file, off, alloc)) set_error("could not shrink the scratch file"); }
/* ---- registry ---- */
/* Tile headers come from slabs kept under the registry lock: one allocation per tile (its bytes),
 * as before the scratch disk, not two. Slabs are never returned. */
#define SLAB_TILES 4096
static Tile *g_free_headers;
static Tile *header_take(void) {
	if (!g_free_headers) {
		Tile *slab = (Tile *)plat_alloc_large(sizeof(Tile) * SLAB_TILES);
		for (int i = 0; i < SLAB_TILES; i++) {
			slab[i].data = (uint8_t *)g_free_headers; /* free-list link while unused */
			g_free_headers = &slab[i];
		}
	}
	Tile *t = g_free_headers;
	g_free_headers = (Tile *)t->data;
	memset(t, 0, sizeof *t);
	return t;
}
static void reg_swap(int a, int b) {
	Tile *x = g_reg[a], *y = g_reg[b];
	g_reg[a] = y; y->reg = a;
	g_reg[b] = x; x->reg = b;
}
/* t has bytes again. Call it after setting t->data. */
static void reg_hot(Tile *t) {
	plat_rw_exclusive(&g_reg_lock);
	if (t->reg >= g_nhot) reg_swap(t->reg, g_nhot++);
	plat_rw_exclusive_done(&g_reg_lock);
}
static Tile *reg_new(void) { /* the caller holds g_reg_lock */
	Tile *t = header_take();
	if (g_nreg == g_capreg) {
		g_capreg = g_capreg ? g_capreg * 2 : 4096;
		g_reg = pc_realloc(g_reg, sizeof(Tile *) * g_capreg, MEM_TILE);
	}
	t->reg = g_nreg;
	g_reg[g_nreg++] = t;
	return t;
}
/* Without bytes, thousands are made at once on every core: a thread takes some ahead, in the registry already, where a
 * tile with no references is passed over. */
static Tile *reg_add(uint8_t *data) {
	enum { AHEAD = 32 };
	static _Thread_local Tile *t_new[AHEAD]; static _Thread_local int t_nnew;
	if (!data && t_nnew > 0) return t_new[--t_nnew];
	plat_rw_exclusive(&g_reg_lock);
	Tile *t = reg_new();
	if (data) { t->data = data; reg_swap(t->reg, g_nhot++); }
	else while (t_nnew < AHEAD) t_new[t_nnew++] = reg_new();
	plat_rw_exclusive_done(&g_reg_lock);
	return t;
}
static void reg_remove(Tile *t) {
	plat_rw_exclusive(&g_reg_lock);
	if (t->reg < g_nhot) reg_swap(t->reg, --g_nhot);
	reg_swap(t->reg, --g_nreg);
	t->data = (uint8_t *)g_free_headers;
	g_free_headers = t;
	plat_rw_exclusive_done(&g_reg_lock);
}
/* ---- cells ---- */
static void resident_add(int64_t n) { plat_max64(&g_peak, plat_add64(&g_resident, n)); }
enum { SWEEP_HOLD = 512, SWEEP_HELP_SCAN = 4096 };
enum { SWEEP_BG, SWEEP_FULL = 2, SWEEP_UI, SWEEP_HELP }; /* evictor thread; explicit; 2 ms cap; a few tiles by whoever allocates */
static int64_t sweep_ex(int64_t target, int64_t max_scan, int mode); static int64_t sweep(int64_t target, int64_t max_scan) { return sweep_ex(target, max_scan, SWEEP_BG); }

static int64_t ram_tier_cap(void) {
	uint64_t p = plat_physical_memory();
	int64_t cap = p ? (int64_t)(p / 4) : (1LL << 30);
	int64_t b = g_active > 0 ? g_active : g_budget;
	if (b > 0 && cap > b / 2) cap = b / 2;
	if (cap < (1LL << 20)) cap = 1LL << 20;
	return cap;
}
static int64_t tier_held(void) {
	if (!CPHOTO_SW(CPHOTO_RAM_TIER)) return 0;
	int64_t cap = ram_tier_cap(), p = g_packed;
	return p < 0 ? 0 : (p < cap ? p : cap);
}
/* tile bytes in RAM, raw and packed (the tier moved packed out of g_resident only for the evictor's raw budget) */
static int64_t ram_resident(void) { return g_resident + spill_pooled() + (CPHOTO_SW(CPHOTO_RAM_TIER) ? g_packed : 0); }
int64_t spill_budgeted(void) { return g_resident + spill_pooled(); } /* with the tier on, raw bytes only; off, packed bytes are in g_resident as before */
static void packed_add(int64_t n) { plat_add64(&g_packed, n); if (!CPHOTO_SW(CPHOTO_RAM_TIER)) { if (n > 0) resident_add(n); else plat_add64(&g_resident, n); } }
static int64_t raw_budget(int64_t b) {
	if (!CPHOTO_SW(CPHOTO_RAM_TIER)) return b;
	int64_t rb = b - tier_held(); /* lower the raw budget by what the tier holds */
	return rb < 0 ? 0 : rb;
}
static bool tier_over(void) { return CPHOTO_SW(CPHOTO_RAM_TIER) && g_packed > ram_tier_cap(); }
static bool tier_hard_over(void) { int64_t cap = ram_tier_cap(); return CPHOTO_SW(CPHOTO_RAM_TIER) && g_packed > cap + cap / 8; }

static uint32_t g_ui_tid;
static uint64_t g_ui_swept; /* the UI thread's own */
enum { UI_REST_MS = 16 };
void spill_set_ui_thread(void) { g_ui_tid = plat_thread_id(); }

static void maybe_evict(void) {
	if (!g_active) { retry_if_due(); return; }
	int64_t b = raw_budget(g_active), r = spill_budgeted();
	bool over = tier_over();
	if (r <= b && !over) return;
	if (g_wake) plat_event_set(g_wake);
	if (r > b + b / 16 || tier_hard_over()) {
		/* hard ceiling: every thread that adds a tile evicts a few itself (all cores compress, none
		 * sleeps while another does it alone); the UI thread stops after 2 ms */
		bool is_ui = (g_ui_tid != 0 && plat_thread_id() == g_ui_tid);
		if (is_ui) { /* once in UI_REST_MS: 2 ms for every tile made kept the window waiting for minutes */
			uint64_t now = plat_ticks();
			if (now - g_ui_swept < plat_tick_freq() * UI_REST_MS / 1000) return;
			g_ui_swept = now;
		}
		plat_add64(&g_waits, 1);
		sweep_ex(b, is_ui || r > b + b / 8 ? 2 * (int64_t)g_nreg + 64 : SWEEP_HELP_SCAN, is_ui ? SWEEP_UI : SWEEP_HELP);
	}
}

static volatile int64_t g_tile_seq = 1;

static uint8_t *tile_buf_alloc(size_t len) { return spill_pool_take(len); }
static int64_t pool_least(void) { int64_t b = g_active; return b > 0 && b / 8 < (64LL << 20) ? b / 8 : 64LL << 20; } /* freed buffers kept even when memory is short: what is evicted makes room for the next */
static void tile_buf_free(uint8_t *p, size_t len) { spill_pool_give(p, len, !g_active || spill_pooled() < pool_least() || spill_budgeted() < raw_budget(g_active)); }

Tile *tile_new(size_t len) {
	uint8_t *data = tile_buf_alloc(len);
	Tile *t = reg_add(data);
	t->len = (uint32_t)len; t->seq = (uint64_t)plat_add64(&g_tile_seq, 1); t->referenced = 1;
	plat_barrier(); t->refs = 1; /* last: a sweep reading the registry skips a tile with no references */
	PC_COUNT(C_TILE_CREATED, 1); plat_add64(&g_live, 1); resident_add((int64_t)len); maybe_evict();
	return t;
}

Tile *tile_new_packed(size_t len, const uint8_t *lz4_bytes, uint32_t lz4_len) {
	uint8_t *packed = pc_alloc(lz4_len, MEM_TILE); memcpy(packed, lz4_bytes, lz4_len);
	Tile *t = reg_add(NULL);
	t->len = (uint32_t)len; t->packed = packed; t->packed_len = lz4_len;
	t->seq = (uint64_t)plat_add64(&g_tile_seq, 1); t->referenced = 0;
	plat_barrier(); t->refs = 1;
	PC_COUNT(C_TILE_CREATED, 1); plat_add64(&g_live, 1); packed_add((int64_t)lz4_len); maybe_evict();
	return t;
}

static void recipe_drop(Tile *t);
void tile_retain(Tile *t) { plat_inc(&t->refs); }

void tile_release(Tile *t) {
	if (plat_dec(&t->refs) != 0) return;
	recipe_drop(t);
	if (t->data) { tile_buf_free(t->data, t->len); plat_add64(&g_resident, -(int64_t)t->len); }
	if (t->packed) { pc_free(t->packed); packed_add(-(int64_t)t->packed_len); }
	tile_mini_drop(t);
	if (t->ext_alloc) extent_free(t->ext_off, t->ext_alloc);
	if (t->failed) plat_add64(&g_failed, -1);
	plat_add64(&g_live, -1); PC_COUNT(C_TILE_FREED, 1);
	reg_remove(t); /* last: returns the header to the free list */
}

void tile_set_cost(Tile *t, uint8_t cost) {
	if (t) t->cost = cost;
}

void spill_account_external(int64_t delta_bytes) {
	if (delta_bytes == 0) return;
	int64_t r = plat_add64(&g_resident, delta_bytes);
	if (delta_bytes > 0) {
		plat_max64(&g_peak, r);
		if (g_active && r > raw_budget(g_active) && g_wake) plat_event_set(g_wake); /* the evictor's own threshold */
	}
}

int64_t spill_room(void) { int64_t b = g_active; return b ? b - g_resident - spill_pooled() - tier_held() : INT64_MAX; }
int64_t spill_active_budget(void) { return g_active; }
int64_t spill_configured_budget(void) { return g_budget; }
int64_t spill_ram_resident(void) { return ram_resident(); }

/* Unpack t's in-memory copy (the caller holds t's lock exclusively). */
static bool unpack(Tile *t) {
	uint8_t *d = tile_buf_alloc(t->len);
	if (!spill_decompress_tile(t, t->packed, t->packed_len, d)) {
		tile_buf_free(d, t->len);
		set_error("a tile packed in memory did not decode to its size; editing and saving are blocked");
		if (!t->failed) { t->failed = 1; plat_add64(&g_failed, 1); }
		return false;
	}
	t->data = d; reg_hot(t);
	pc_free(t->packed);
	resident_add((int64_t)t->len);
	packed_add(-(int64_t)t->packed_len);
	t->packed = NULL;
	t->packed_len = 0;
	if (!t->ext_alloc) t->packed_fmt = 0;
	plat_add64(&g_unpacks, 1);
	return true;
}

/* ---- deferred tiles (see TileRecipe in spill.h) ---- */
static volatile int64_t g_deferred, g_recipe_runs, g_recipe_drops;
static _Thread_local uint8_t *t_peek_spare;
static _Thread_local size_t t_peek_spare_cap;

void tile_recipe_release(TileRecipe *r) {
	if (!r || plat_dec(&r->refs) != 0) return;
	if (r->free_ctx) r->free_ctx(r->ctx);
	if (r->over) tile_recipe_release(r->over);
	pc_free(r);
}

Tile *tile_new_deferred(size_t len, TileRecipe *r, int tx, int ty) {
	Tile *t = reg_add(NULL);
	t->len = (uint32_t)len; t->seq = (uint64_t)plat_add64(&g_tile_seq, 1); t->rx = tx; t->ry = ty;
	plat_inc(&r->refs); t->recipe = r;
	plat_barrier(); t->refs = 1;
	PC_COUNT(C_TILE_CREATED, 1); PC_COUNT(C_TILE_DEFERRED, 1); plat_add64(&g_live, 1); plat_add64(&g_deferred, 1);
	return t;
}

bool tile_recipe_is_cheap(Tile *t) {
	if (!plat_rw_try_exclusive(&t->lock)) return false; /* someone is computing it: do not wait to find out */
	bool c = t->recipe && t->recipe->cheap;
	plat_rw_exclusive_done(&t->lock);
	return c;
}
bool tile_is_deferred(const Tile *t) { return t->recipe && !t->data; }

/* The tile's bytes no longer come from its recipe (the caller holds its lock exclusively, or its last reference). */
static void recipe_drop(Tile *t) {
	TileRecipe *r = t->recipe;
	if (!r) return;
	if (!t->data) plat_add64(&g_deferred, -1);
	t->recipe = NULL;
	tile_recipe_release(r);
}

/* Compute t's bytes. The recipe may read packed tiles while a caller up the stack still reads this
 * thread's peek buffer (tile_peek_ro), so it gets another one. */
uint8_t *tile_recipe_bytes(TileRecipe *r, const Tile *t) {
	uint8_t *d = tile_buf_alloc(t->len), *peek = t_peek; size_t cap = t_peek_cap;
	t_peek = t_peek_spare; t_peek_cap = t_peek_spare_cap; t_peek_spare = NULL; t_peek_spare_cap = 0;
	par_serial_nested_begin();
	r->fn(r->fn_self ? r : r->ctx, t->rx, t->ry, d);
	par_serial_nested_end();
	pc_free(t_peek_spare); t_peek_spare = t_peek; t_peek_spare_cap = t_peek_cap; t_peek = peek; t_peek_cap = cap;
	return d;
}
void tile_recipe_bytes_free(uint8_t *d, const Tile *t) { tile_buf_free(d, t->len); }
static void recipe_run(Tile *t) {
	TileRecipe *r = t->recipe;
	uint8_t *d = tile_recipe_bytes(r, t); if (r->rough) tile_mini_keep(t, d);
	t->data = d; plat_barrier(); reg_hot(t);
	tile_mini_refine(t, d, r->rough != ROUGH_OWN); /* after data is there: tile_mini looks at it after it has put a rough one in */
	plat_add64(&g_deferred, -1); plat_add64(&g_recipe_runs, 1); PC_COUNT(C_TILE_RECIPE_RUN, 1);
	resident_add((int64_t)t->len);
	if (!r->cheap) recipe_drop(t);
}

/* Fill t->data from memory or the scratch file (the caller holds t's lock exclusively). */
static bool load(Tile *t) {
	if (t->data) return true;
	if (t->is_uniform) { uint32_t *d = (uint32_t *)tile_buf_alloc(t->len); for (size_t i = 0; i < t->len / 4u; i++) d[i] = t->uniform_px; t->data = (uint8_t *)d; t->is_uniform = 0; reg_hot(t); resident_add((int64_t)t->len); return true; }
	if (t->packed) return unpack(t);
	if (t->recipe) { recipe_run(t); return true; }
	char msg[160] = "a spilled tile has no scratch copy";
	bool ok = false;
	uint8_t *d = NULL;
	if (t->ext_alloc && g_file) {
		uint8_t *buf = work_buf(t->ext_len);
		ok = plat_file_read_at(g_file, t->ext_off, buf, t->ext_len, msg, sizeof msg);
		if (ok && crc32_ieee(buf, t->ext_len) != t->ext_crc) { ok = false; snprintf(msg, sizeof msg, "scratch tile failed its CRC check"); }
		if (ok) {
			d = tile_buf_alloc(t->len);
			if (!spill_decompress_tile(t, buf, t->ext_len, d)) { ok = false; snprintf(msg, sizeof msg, "scratch tile did not decode to its size"); tile_buf_free(d, t->len); }
		}
	}
	if (!ok) {
		char m[256];
		snprintf(m, sizeof m, "%s; editing and saving are blocked until the tile is readable", msg);
		set_error(m);
		if (!t->failed) { t->failed = 1; plat_add64(&g_failed, 1); }
		return false;
	}
	t->data = d; reg_hot(t);
	if (t->failed) { t->failed = 0; plat_add64(&g_failed, -1); }
	resident_add((int64_t)t->len);
	plat_add64(&g_reloads, 1);
	plat_add64(&g_read, t->ext_len);
	PC_COUNT(C_SPILL_RELOAD, 1);
	return true;
}

static volatile long g_spill_frame = 1;
void spill_frame_begin(void) { plat_inc(&g_spill_frame); }

const uint8_t *tile_pin(Tile *t) {
	if (!t->referenced) t->referenced = 1;
	uint32_t fg = (uint32_t)g_spill_frame;
	if (t->frame_gen != fg) t->frame_gen = fg;
	for (;;) {
		long s = t->pin_state;
		if ((s & PIN_LOCKED) == 0 && t->data != NULL) {
			if (plat_cas(&t->pin_state, s + 1, s) == s) {
				uint8_t *d = t->data;
				if (d) return d;
				plat_dec(&t->pin_state);
			} else continue;
		}
		PC_COUNT(C_SPILL_WAIT, 1);
		plat_rw_exclusive(&t->lock);
		bool loaded = false;
		bool ok = true;
		if (!t->data) { ok = load(t); loaded = ok; }
		uint8_t *d = t->data;
		plat_inc(&t->pin_state);
		plat_rw_exclusive_done(&t->lock);
		if (loaded) maybe_evict();
		return d ? d : g_placeholder;
	}
}

void tile_unpin(Tile *t) { plat_dec(&t->pin_state); }

/* Without the tile's own copy: from its packed bytes or the scratch file. NULL: tile_pin does it, or says what is wrong. */
static const uint8_t *decode_to(Tile *t, int buf) {
	uint8_t *d = NULL;
	plat_rw_shared(&t->lock);
	if (!t->data && (t->packed || (t->ext_alloc && !t->is_uniform && g_file && buf))) {
		const uint8_t *in = t->packed; size_t n = t->packed ? t->packed_len : t->ext_len;
		char msg[160];
		if (!in) {
			uint8_t *b = work_buf(n);
			if (plat_file_read_at(g_file, t->ext_off, b, n, msg, sizeof msg) && crc32_ieee(b, n) == t->ext_crc) in = b;
		}
		if (in) { d = peek_buf(buf, t->len); if (!spill_decompress_tile(t, in, n, d)) d = NULL; }
	}
	plat_rw_shared_done(&t->lock);
	return d;
}

const uint8_t *tile_look(Tile *t, int buf, bool *out_pinned) {
	bool room = !g_active || spill_budgeted() + (int64_t)t->len <= raw_budget(g_active);
	const uint8_t *d = room || t->data ? NULL : decode_to(t, buf);
	*out_pinned = !d;
	return d ? d : tile_pin(t);
}

const uint8_t *tile_peek_ro(Tile *t, bool *out_pinned) {
	long s = t->pin_state;
	if ((s & PIN_LOCKED) == 0 && t->data != NULL && plat_cas(&t->pin_state, s + 1, s) == s) {
		uint8_t *d = t->data;
		if (d) { if (t->idle_gen) t->idle_gen = 0; *out_pinned = true; return d; }
		plat_dec(&t->pin_state);
	}
	plat_rw_shared(&t->lock);
	if (t->data) { uint8_t *d = t->data; plat_inc(&t->pin_state); plat_rw_shared_done(&t->lock); *out_pinned = true; return d; }
	if (t->is_uniform) {
		uint32_t v = t->uniform_px, *d = (uint32_t *)peek_buf(0, t->len);
		plat_rw_shared_done(&t->lock);
		for (size_t i = 0, n = t->len / 4u; i < n; i++) d[i] = v;
		*out_pinned = false; return (const uint8_t *)d;
	}
	if (t->packed && t->packed_fmt != PACK_CELLS) { /* cells: in use again, and back at once */
		uint8_t *d = peek_buf(0, t->len);
		bool ok = spill_decompress_tile(t, t->packed, t->packed_len, d);
		plat_rw_shared_done(&t->lock);
		if (ok) { *out_pinned = false; return d; }
	} else {
		plat_rw_shared_done(&t->lock);
	}
	*out_pinned = true;
	return tile_pin(t);
}

uint8_t *tile_pin_mut(Tile *t) {
	if (!t->referenced) t->referenced = 1;
	uint32_t fg = (uint32_t)g_spill_frame;
	if (t->frame_gen != fg) t->frame_gen = fg;
	plat_rw_exclusive(&t->lock);
	for (;;) {
		long s = t->pin_state;
		if (plat_cas(&t->pin_state, s | PIN_LOCKED, s) == s) break;
	}
	while ((t->pin_state & ~PIN_LOCKED) != 0) TILE_PAUSE();
	bool was_spilled = !t->data;
	if (was_spilled) {
		PC_COUNT(C_PIN_MUT_LOADS, 1);
		if (!load(t)) return sink_buf();
		plat_xchg(&t->pin_state, 0);
		plat_rw_exclusive_done(&t->lock);
		maybe_evict();
		if (!t->referenced) t->referenced = 1;
		plat_rw_exclusive(&t->lock);
		for (;;) {
			long s = t->pin_state;
			if (plat_cas(&t->pin_state, s | PIN_LOCKED, s) == s) break;
		}
		while ((t->pin_state & ~PIN_LOCKED) != 0) TILE_PAUSE();
		if (!t->data && !load(t)) return sink_buf();
	}
	recipe_drop(t); /* the bytes are the tile's own from here on */
	tile_mini_drop(t);
	if (t->ext_alloc) { /* the disk copy is about to stop matching */
		extent_free(t->ext_off, t->ext_alloc);
		t->ext_alloc = 0; t->packed_fmt = 0;
	}
	t->seq = (uint64_t)plat_add64(&g_tile_seq, 1);
	return t->data;
}

uint8_t *tile_pin_mut_discard(Tile *t) {
	if (!t->referenced) t->referenced = 1;
	uint32_t fg = (uint32_t)g_spill_frame;
	if (t->frame_gen != fg) t->frame_gen = fg;
	plat_rw_exclusive(&t->lock);
	for (;;) { long s = t->pin_state; if (plat_cas(&t->pin_state, s | PIN_LOCKED, s) == s) break; }
	while ((t->pin_state & ~PIN_LOCKED) != 0) TILE_PAUSE();
	recipe_drop(t); tile_mini_drop(t);
	if (t->ext_alloc) { extent_free(t->ext_off, t->ext_alloc); t->ext_alloc = 0; }
	t->packed_fmt = 0; t->is_uniform = 0; t->uniform_px = 0;
	if (t->packed) {
		pc_free(t->packed);
		packed_add(-(int64_t)t->packed_len);
		t->packed = NULL; t->packed_len = 0;
	}
	if (!t->data) {
		t->data = tile_buf_alloc(t->len); reg_hot(t);
		if (t->failed) { t->failed = 0; plat_add64(&g_failed, -1); }
		resident_add((int64_t)t->len);
		if (g_active && spill_budgeted() > raw_budget(g_active) && g_wake) plat_event_set(g_wake);
	}
	t->seq = (uint64_t)plat_add64(&g_tile_seq, 1);
	return t->data;
}

void tile_unpin_mut(Tile *t) { plat_xchg(&t->pin_state, 0); plat_rw_exclusive_done(&t->lock); }

void tile_mark_cold(Tile *t) { t->referenced = 0; if (CPHOTO_SW(CPHOTO_RAM_TIER)) t->frame_gen = 0; }

/* Write n packed bytes as t's disk copy. On failure msg says why (the caller pauses spilling). */
static bool write_extent(Tile *t, const uint8_t *buf, size_t n, char *msg, size_t cap) {
	uint32_t units = (uint32_t)((n + UNIT - 1) / UNIT);
	if (units > NCLASS) { snprintf(msg, cap, "a tile is too large for the scratch file"); return false; }
	if (spill_extent_check_due() && !volume_has_room()) { snprintf(msg, cap, "the scratch volume has less than 1 GB free"); return false; }
	uint64_t off = spill_extent_take(units * UNIT);
	if (!plat_file_write_at(g_file, off, buf, n, msg, cap)) {
		extent_free(off, units * UNIT);
		return false;
	}
	t->ext_off = off; t->ext_len = (uint32_t)n; t->ext_alloc = units * UNIT; t->ext_crc = crc32_ieee(buf, n);
	if (g_backoff_ms != RETRY_FIRST_MS) { plat_rw_exclusive(&g_cfg_lock); g_backoff_ms = RETRY_FIRST_MS; plat_rw_exclusive_done(&g_cfg_lock); }
	plat_add64(&g_written, (int64_t)n);
	return true;
}

static void drop_data(Tile *t) {
	tile_buf_free(t->data, t->len);
	t->data = NULL;
	plat_add64(&g_resident, -(int64_t)t->len);
	plat_add64(&g_evictions, 1);
	PC_COUNT(C_SPILL_EVICT, 1);
}

/* One step down for t if nobody is using it: raw -> packed in memory (or straight to disk when it
 * does not shrink, or when a clean disk copy exists) -> disk. Returns the bytes freed. */
static int64_t evict(Tile *t) {
	if (!plat_rw_try_exclusive(&t->lock)) return 0;
	if (plat_cas(&t->pin_state, PIN_LOCKED, 0) != 0) { plat_rw_exclusive_done(&t->lock); return 0; }
	char msg[160];
	int64_t freed = 0;
	if (!g_active || t->is_uniform || (!t->data && !t->packed)) goto done;
	if (t->data) tile_mini_keep(t, t->data);
	if (t->data && t->recipe) { drop_data(t); freed = t->len; plat_add64(&g_deferred, 1); plat_add64(&g_recipe_drops, 1); PC_COUNT(C_TILE_RECIPE_DROP, 1); }
	else if (t->data && t->ext_alloc) { drop_data(t); freed = t->len; }
	else if (t->data) {
		if (CPHOTO_SW(CPHOTO_RAM_TIER) && t->len == SHUF_RGBA8_LEN) { const uint32_t *p = (const uint32_t *)t->data; uint32_t v = p[0]; size_t i = 1; while (i < 65536u && p[i] == v) i++; if (i == 65536u) { t->uniform_px = v; plat_barrier(); t->is_uniform = 1; drop_data(t); /* readers check is_uniform without the lock: value first */ freed = t->len; goto done; } }
		uint8_t *buf = work_buf(lz4_bound(t->len));
		const uint8_t *src = t->data; uint8_t fmt = PACK_LZ4;
		if (t->len == SHUF_RGBA8_LEN && !CPHOTO_SW(CPHOTO_NO_SHUFFLE_SPILL)) {
			uint8_t *sb = shuf_buf(); spill_shuffle_rgba8(t->data, sb); src = sb; fmt = PACK_PLANES;
		}
		size_t n = lz4_compress(src, t->len, buf);
		t->packed_fmt = fmt;
		if (n <= (size_t)t->len / 4 * 3) {
			bool tier_full = CPHOTO_SW(CPHOTO_RAM_TIER) && g_packed + (int64_t)n > ram_tier_cap();
			if (tier_full) { /* the tier is full: write it out instead of overfilling RAM */
				if (!write_extent(t, buf, n, msg, sizeof msg)) { t->packed_fmt = 0; plat_xchg(&t->pin_state, 0); plat_rw_exclusive_done(&t->lock); pause_spill(msg); return 0; }
				drop_data(t); freed = t->len;
			} else {
			t->packed = pc_alloc(n, MEM_TILE);
			memcpy(t->packed, buf, n);
			t->packed_len = (uint32_t)n;
			drop_data(t);
			packed_add((int64_t)n);
			plat_add64(&g_packs, 1);
			freed = (int64_t)t->len - (int64_t)n;
			}
		} else {
			if (!write_extent(t, buf, n, msg, sizeof msg)) { t->packed_fmt = 0; plat_xchg(&t->pin_state, 0); plat_rw_exclusive_done(&t->lock); pause_spill(msg); return 0; }
			drop_data(t);
			freed = t->len;
		}
	} else { /* packed: keep in LZ4-in-RAM tier while under 25% RAM cap (S4: CPHOTO_RAM_TIER) */
		if (CPHOTO_SW(CPHOTO_RAM_TIER) && g_packed <= ram_tier_cap()) goto done;
		if (!write_extent(t, t->packed, t->packed_len, msg, sizeof msg)) { plat_xchg(&t->pin_state, 0); plat_rw_exclusive_done(&t->lock); pause_spill(msg); return 0; }
		pc_free(t->packed);
		freed = t->packed_len;
		packed_add(-(int64_t)t->packed_len);
		plat_add64(&g_evictions, 1);
		PC_COUNT(C_SPILL_EVICT, 1);
		t->packed = NULL;
		t->packed_len = 0;
	}
done:
	plat_xchg(&t->pin_state, 0);
	plat_rw_exclusive_done(&t->lock);
	return freed;
}

/* Nobody reads t and it is used in part: only that stays. False: it was in use, or it is dense. */
static volatile int64_t g_thinned;
static bool thin(Tile *t) {
	bool done = false;
	if (!plat_rw_try_exclusive(&t->lock)) return false;
	if (plat_cas(&t->pin_state, PIN_LOCKED, 0) != 0) { plat_rw_exclusive_done(&t->lock); return false; }
	if (t->data && !t->recipe && !t->ext_alloc) {
		uint8_t *buf = work_buf(cells_most(t->len));
		size_t n = cells_pack(t->data, t->len, buf);
		if (n == 0) t->dense_seq = (uint32_t)t->seq;
		else {
			uint32_t v;
			tile_mini_keep(t, t->data);
			if (cells_uniform(buf, &v)) { t->uniform_px = v; plat_barrier(); t->is_uniform = 1; } /* readers check is_uniform without the lock: value first */
			else { t->packed = memcpy(pc_alloc(n, MEM_TILE), buf, n); t->packed_len = (uint32_t)n; t->packed_fmt = PACK_CELLS; packed_add((int64_t)n); }
			spill_pool_give(t->data, t->len, spill_pooled() < pool_least()); t->data = NULL;
			plat_add64(&g_resident, -(int64_t)t->len);
			plat_add64(&g_thinned, 1);
			done = true;
		}
	}
	plat_xchg(&t->pin_state, 0);
	plat_rw_exclusive_done(&t->lock);
	return done;
}

/* Goes on from where it was, for ms at most; true: that was the end of a round over every tile with bytes. */
static int g_thin_at;
static bool thin_some(double ms) {
	enum { HOLD = 512, BATCH = 32 };
	uint64_t end = plat_ticks() + (uint64_t)(ms * (double)plat_tick_freq() / 1000.0);
	for (;;) {
		Tile *batch[BATCH]; int nb = 0;
		plat_rw_exclusive(&g_reg_lock);
		for (int k = 0; k < HOLD && nb < BATCH && g_thin_at < g_nhot; k++) {
			Tile *t = g_reg[g_thin_at++];
			if (!t->data) { reg_swap(--g_thin_at, --g_nhot); continue; } /* it left memory */
			if (t->is_uniform || t->recipe || t->ext_alloc || t->dense_seq == (uint32_t)t->seq) continue;
			if (t->idle_gen != t->frame_gen + 1) { t->idle_gen = t->frame_gen + 1; continue; }
			long r = t->refs;
			if (r > 0 && plat_cas(&t->refs, r + 1, r) == r) batch[nb++] = t;
		}
		bool round = g_thin_at >= g_nhot;
		plat_rw_exclusive_done(&g_reg_lock);
		for (int i = 0; i < nb; i++) { thin(batch[i]); tile_release(batch[i]); }
		if (round) { g_thin_at = 0; return true; }
		if (plat_ticks() >= end) return false;
	}
}
void spill_thin_round(void) { while (plat_cas(&g_sweeping, 1, 0) != 0) plat_sleep(1); g_thin_at = 0; while (!thin_some(1000.0)) {} plat_xchg(&g_sweeping, 0); }

/* One bounded clock pass: evicts external caches (display tiles) first by rebuild cost,
 * then unreferenced resident tiles until resident <= target. */
static int64_t sweep_ex(int64_t target, int64_t max_scan, int mode) {
	if (mode == SWEEP_FULL || spill_pooled() > pool_least()) spill_pool_drain();
	int64_t freed = 0, scanned = 0; bool full = (mode == SWEEP_FULL), ui_cap = (mode == SWEEP_UI), help = (mode == SWEEP_HELP), inc = ui_cap || ((mode == SWEEP_BG) && !CPHOTO_SW(CPHOTO_SPILL_FULL_SWEEP));
	uint64_t t0 = inc ? plat_ticks() : 0, tlim = inc ? (plat_tick_freq() * (ui_cap ? 2ULL : 4ULL)) / 1000ULL : 0;
	if (spill_budgeted() > target) freed += spill_evictors_run(target, !(help || ui_cap), inc ? t0 + tlim : 0, inc ? 32LL << 20 : INT64_MAX);
	Tile *batch[32]; int ev_cnt = 0, want = help ? 4 : 32;
#define SWEEP_CUR() (full ? ram_resident() : spill_budgeted()) /* explicit: the target counts packed RAM too */
	while ((SWEEP_CUR() > target || tier_over()) && scanned < max_scan && g_active) {
		if (help && ev_cnt >= want) break;
		if (inc && (ev_cnt >= 256 || (ev_cnt >= 1 && tlim && plat_ticks() - t0 >= tlim))) break;
		int nb = 0;
		/* every new tile needs this lock: a helper leaves the search to whoever holds it while memory is
		 * not badly short, and nobody walks more than SWEEP_HOLD tiles in one go */
		if (ui_cap || (help && spill_budgeted() < target + target / 8)) { if (!plat_rw_try_exclusive(&g_reg_lock)) break; }
		else plat_rw_exclusive(&g_reg_lock);
		bool all = full || tier_over(); /* packed tiles are wanted too */
		int n = all ? g_nreg : g_nhot;
		if (max_scan > 3 * (int64_t)n + 64) max_scan = 3 * (int64_t)n + 64;
		int64_t hold = scanned + SWEEP_HOLD;
		while (nb < want && scanned < max_scan && scanned < hold && n > 0) {
			if (g_hand >= n) g_hand = 0;
			Tile *t = g_reg[g_hand++];
			scanned++;
			if (!all && !t->data) { reg_swap(--g_hand, --g_nhot); n = g_nhot; continue; } /* it left memory since the last pass */
			if (t->is_uniform) continue; /* no heap bytes to free */
			if (!t->data && (!t->packed || (!full && CPHOTO_SW(CPHOTO_RAM_TIER) && g_packed <= ram_tier_cap()))) continue;
			if (t->frame_gen == (uint32_t)g_spill_frame && scanned < n) continue;
			if (t->referenced > 0) { t->referenced--; continue; }
			if (t->cost >= 2 && scanned < n) { t->cost--; continue; }
			long r = t->refs;
			if (r <= 0 || plat_cas(&t->refs, r + 1, r) != r) continue; /* dying, or raced */
			batch[nb++] = t;
		}
		plat_rw_exclusive_done(&g_reg_lock);
		if (n == 0 && nb == 0) break; /* the list can run empty after some were taken: those are still to be released */
		for (int i = 0; i < nb; i++) {
			if ((SWEEP_CUR() > target || tier_over()) && !(inc && (ev_cnt >= 256 || (ev_cnt >= 1 && tlim && plat_ticks() - t0 >= tlim)))) { int64_t f = evict(batch[i]); freed += f; if (f > 0) ev_cnt++; }
			tile_release(batch[i]);
		}
	}
	return freed;
}

void spill_evict_to(int64_t target) { while (plat_cas(&g_sweeping, 1, 0) != 0) plat_sleep(1); sweep_ex(target, 2 * (int64_t)g_nreg + 64, SWEEP_FULL); plat_xchg(&g_sweeping, 0); }

static void follow_free_memory(void) {
	if (!plat_rw_try_exclusive(&g_cfg_lock)) return;
	if (g_active > 0) g_active = spill_follow(g_active, g_budget, ram_resident(), plat_available_memory(), plat_physical_memory());
	plat_rw_exclusive_done(&g_cfg_lock);
}

static void evictor(void *ctx) {
	(void)ctx;
	uint64_t next_round = 0;
	for (;;) {
		plat_event_wait(g_wake, 250); retry_if_due(); follow_free_memory();
		int64_t b = g_active; if (!b) continue;
		if (plat_ticks() >= next_round && spill_budgeted() <= raw_budget(b) && plat_cas(&g_sweeping, 1, 0) == 0) {
			if (thin_some(3.0)) next_round = plat_ticks() + plat_tick_freq(); /* a round begins a second after the last: a tile read in between is not idle */
			plat_xchg(&g_sweeping, 0);
		}
		while (g_active && (spill_budgeted() > raw_budget(b) || tier_over())) {
			if (plat_cas(&g_sweeping, 1, 0) != 0) { plat_sleep(1); continue; }
			PC_ZONE_BEGIN("spill.sweep", CAT_IO);
			int64_t freed = sweep(raw_budget(b) * 9 / 10, 2 * (int64_t)g_nreg + 64);
			PC_ZONE_END(); plat_xchg(&g_sweeping, 0);
			if (!freed) break; /* everything pinned or referenced twice over: next wake */
			if (!CPHOTO_SW(CPHOTO_SPILL_FULL_SWEEP) && spill_budgeted() <= g_active + g_active / 16) plat_sleep(1); /* a nap only while nobody is short of memory */
		}
	}
}

bool spill_configure(const wchar_t *dir, int64_t budget) {
	char msg[200] = "";
	if (!g_file) {
		g_file = plat_scratch_create(dir, msg, sizeof msg);
		if (!g_file) {
			char m[256];
			snprintf(m, sizeof m, "%s; tiles stay in memory", msg);
			set_error(m);
			return false;
		}
		wcsncpy(g_dir, dir, 259);
		set_error(""); /* an earlier refused folder no longer applies */
	}
	if (!g_thread) {
		g_wake = plat_event_create();
		g_thread = g_wake && plat_thread_start(evictor, NULL, "spill");
		if (!g_thread) set_error("could not start the spill thread; the allocating thread evicts on its own");
	}
	spill_set_budget(budget);
	return true;
}

void spill_set_budget(int64_t budget) {
	plat_rw_exclusive(&g_cfg_lock);
	g_budget = budget;
	if (!g_paused) g_active = g_file ? budget : 0;
	plat_rw_exclusive_done(&g_cfg_lock);
	maybe_evict();
}

void spill_stats(SpillStats *o) {
	memset(o, 0, sizeof *o);
	o->resident = ram_resident(); o->peak_resident = g_peak; o->live = g_live; o->budget = g_budget;
	o->active = g_active != 0; o->paused = g_paused != 0; o->evictions = g_evictions; o->reloads = g_reloads;
	o->written_bytes = g_written; o->read_bytes = g_read; o->waits = g_waits; o->packed_bytes = g_packed;
	o->deferred = g_deferred; o->recipe_runs = g_recipe_runs; o->recipe_drops = g_recipe_drops;
	o->packs = g_packs; o->unpacks = g_unpacks; o->scratch_used = spill_extents_used(); o->thinned = g_thinned; o->failed = g_failed;
	plat_rw_shared(&g_cfg_lock); snprintf(o->last_error, sizeof o->last_error, "%s", g_err); plat_rw_shared_done(&g_cfg_lock);
}

void spill_reset_peak(void) { g_peak = g_resident; }
