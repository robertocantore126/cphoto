#define PC_MEM_TAG MEM_TRACE
#include "trace.h"
#include "../switches.h"
#include "../plat.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

volatile long g_trace_on;
static _Thread_local TraceCaller t_caller;

TraceCaller trace_caller_push(const char *caller, int64_t id) {
	TraceCaller prev = t_caller;
	t_caller.caller = caller; t_caller.id = id;
	return prev;
}
void trace_caller_pop(TraceCaller prev) { t_caller = prev; }
TraceCaller trace_caller_get(void) { return t_caller; }

/* ---- zone sites ---- */

static ZoneSite *volatile g_sites;
static volatile long g_sites_lock;

static void register_site(ZoneSite *s) {
	while (plat_xchg(&g_sites_lock, 1)) { /* spin: registration happens once per site */ }
	if (!s->registered) {
		s->fine = strncmp(s->name, "gfx.", 4) == 0;
		s->next = g_sites;
		g_sites = s;
		s->registered = 1;
	}
	plat_xchg(&g_sites_lock, 0);
}

ZoneSite *trace_sites(void) { return g_sites; }

/* ---- capture: one ring of finished zones per thread ---- */

typedef struct { uint64_t t0, t1; ZoneSite *site; } ZoneEvent;

#define RING_SHIFT 16 /* 65536 zones per thread (1.5 MB), allocated when a thread first records */
#define RING_SIZE (1u << RING_SHIFT)
#define MAX_THREADS 64

typedef struct {
	uint32_t tid;
	char name[32];
	ZoneEvent *ev;
	uint64_t written; /* never reset: a zone's index identifies it (the slow keeper relies on it) */
	uint64_t base;    /* written at the start of the capture */
} ThreadRing;

/* ---- slow zones kept apart (UI thread only, so no locking) ---- */

typedef struct { ZoneEvent e; const ThreadRing *ring; uint64_t seq; } KeptEvent;
#define KEEP_SIZE (1u << 16) /* 2 MB: allocated on the first slow zone */
#define KEEP_MAX_CHILDREN 4096
static KeptEvent *g_kept;
static uint64_t g_nkept, g_kept_upto;
static int64_t g_slow_ticks; /* 0: keeping is off (CPHOTO_TRACE_KEEP_SLOW=0, or before trace_init) */
static bool g_fine_sum;      /* CPHOTO_TRACE_FINE_SUM=0 records every gfx.* zone again */

/* the slow zone just written to r and every zone that ran inside it (they ended before it, so they
 * are the ring's last entries that started after it); zones a slow parent already kept are not
 * copied twice */
static void keep_slow(ThreadRing *r, uint64_t t0) {
	if (!g_kept) g_kept = pc_alloc(sizeof(KeptEvent) * KEEP_SIZE, MEM_TRACE);
	uint64_t lo = r->written > RING_SIZE ? r->written - RING_SIZE : 0;
	if (g_kept_upto > lo) lo = g_kept_upto;
	if (r->written - lo > KEEP_MAX_CHILDREN) lo = r->written - KEEP_MAX_CHILDREN;
	uint64_t k = r->written;
	while (k > lo && r->ev[(k - 1) & (RING_SIZE - 1)].t0 >= t0) k--;
	for (; k < r->written; k++) {
		KeptEvent *ke = &g_kept[g_nkept++ & (KEEP_SIZE - 1)];
		ke->e = r->ev[k & (RING_SIZE - 1)];
		ke->ring = r;
		ke->seq = k;
	}
	g_kept_upto = r->written;
}

/* ---- zone notes: context text matched to its zone by thread, site and start ---- */

#define MAX_NOTES 4096
typedef struct { uint64_t t0; const ZoneSite *site; uint32_t tid; char text[120]; } ZoneNote;
static ZoneNote g_notes[MAX_NOTES];
static volatile long g_nnotes;

void trace_zone_note(const ZoneSite *site, uint64_t t0, const char *fmt, ...) {
	if (!t0) return;
	long idx = plat_inc(&g_nnotes) - 1;
	ZoneNote *n = &g_notes[(uint32_t)idx & (MAX_NOTES - 1)];
	n->t0 = t0;
	n->site = site;
	n->tid = plat_thread_id();
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(n->text, sizeof n->text, fmt, ap);
	va_end(ap);
}

#define MAX_INSTANTS 2048
typedef struct {
	uint64_t t;
	uint32_t tid;
	int cat;
	char name[48];
	char detail[96];
} InstantEvent;

static InstantEvent g_instants[MAX_INSTANTS];
static volatile long g_ninstants;

static ThreadRing *g_rings[MAX_THREADS];
static volatile long g_nrings;
static volatile long g_capturing;
static uint64_t g_capture_t0;
static __declspec(thread) ThreadRing *t_ring;
static __declspec(thread) char t_name[32];
static __declspec(thread) bool t_is_ui;

void trace_thread_name(const char *name) {
	snprintf(t_name, sizeof t_name, "%s", name);
	t_is_ui = strcmp(name, "ui") == 0;
}

void trace_mark(const char *name, TraceCat cat, const char *detail) {
	if (!g_trace_on && !g_capturing) return;
	long idx = plat_inc(&g_ninstants) - 1;
	InstantEvent *e = &g_instants[(uint32_t)idx & (MAX_INSTANTS - 1)];
	e->t = plat_ticks();
	e->tid = plat_thread_id();
	e->cat = (int)cat;
	snprintf(e->name, sizeof e->name, "%s", name ? name : "");
	snprintf(e->detail, sizeof e->detail, "%s", detail ? detail : "");
}

static ThreadRing *my_ring(void) {
	if (t_ring) return t_ring;
	long i = plat_inc(&g_nrings) - 1;
	if (i >= MAX_THREADS) return NULL;
	ThreadRing *r = pc_calloc(1, sizeof *r, MEM_TRACE);
	r->tid = plat_thread_id();
	snprintf(r->name, sizeof r->name, "%s", t_name[0] ? t_name : "thread");
	r->ev = pc_calloc(RING_SIZE, sizeof(ZoneEvent), MEM_TRACE);
	plat_barrier();
	g_rings[i] = r;
	t_ring = r;
	return r;
}

/* ---- zones ---- */

uint64_t trace_zone_begin(ZoneSite *s) {
	if (!g_trace_on) return 0;
	if (!s->registered) register_site(s);
	return plat_ticks();
}

void trace_zone_end(ZoneSite *s, uint64_t t0) {
	if (!t0) return;
	uint64_t t1 = plat_ticks();
	int64_t d = (int64_t)(t1 - t0);
	plat_add64(&s->frame_ticks, d);
	plat_add64(&s->frame_count, 1);
	plat_max64(&s->max_ticks, d);
	bool slow = g_slow_ticks > 0 && d >= g_slow_ticks;
	if (s->fine && g_fine_sum && !slow) return; /* summed per frame (FrameSample.fine), not one event each */
	if (g_capturing || g_trace_on) {
		ThreadRing *r = my_ring();
		if (r) {
			ZoneEvent *e = &r->ev[r->written & (RING_SIZE - 1)];
			e->t0 = t0;
			e->t1 = t1;
			e->site = s;
			plat_barrier();
			r->written++;
			if (slow && t_is_ui) keep_slow(r, t0);
		}
	}
}

/* ---- counters and gauges ---- */

static volatile int64_t g_count_frame[C_COUNT];
static int64_t g_count_last[C_COUNT], g_count_total[C_COUNT];
static double g_gauge[G_COUNT];

static const char *COUNTER_NAMES[C_COUNT] = {
	"frames", "input events", "commands", "history pushes",
	"tiles composed", "layers covered", "pixels composed", "mip tiles", "tiles created", "tile COW copies", "tiles freed", "spill evict", "spill reload", "spill wait",
	"comp cache hit", "comp cache miss", "adjusted pixels", "adjust LUT hit", "adjust LUT miss", "masked pixels", "icon hit", "icon miss", "icon evict",
	"dabs", "stroke pixels", "canvas pixels", "thumb pixels", "preview hit", "preview miss", "preview evict",
	"text hit", "text miss", "text evict", "text fallback", "canvas full", "canvas partial", "canvas mismatch",
	"allocs", "frees", "alloc bytes",
	"layer-tile visits", "pixels blended",
	"chunk hit", "chunk miss", "chunk put",
	"tree evict full", "tree evict below", "tree evict above", "tree evict chunk",
	"refine tiles", "refine layers",
	"kind raster ticks", "kind fill ticks", "kind text ticks", "kind shape ticks",
	"kind smart ticks", "kind adj ticks", "kind group ticks", "kind fx ticks",
	"uniform tiles",
	"io decode batches",
	"gallery thumb hit",
	"gallery thumb miss",
	"gallery thumb evict",
	"bounds scan",
	"subrect copy bytes", "prune scanned", "intern memcmp", "pin_mut loads",
	"gpu fb knockout", "gpu fb blend-if", "gpu fb blend-int", "gpu fb adj", "gpu fb group-fx", "gpu fb pass-base",
	"history expired", "smart stage hit", "smart stage miss", "smart stage evict",
	"gpu cpu tile", "gpu cpu prefix tile", "gpu cpu late tile",
	"scratch allocs", "scratch alloc bytes",
	"tile deferred", "tile computed", "tile recompute drop",
	"vpool hit", "vpool miss", "vpool evict",
	"cp hit", "cp miss", "cp evict",
	"recipe hit", "recipe miss", "recipe evict",
};

void trace_count(CounterId c, int64_t n) { plat_add64(&g_count_frame[c], n); }
void trace_gauge(GaugeId g, double v) { g_gauge[g] = v; }
int64_t trace_counter_last(CounterId c) { return g_count_last[c]; }
int64_t trace_counter_total(CounterId c) { return g_count_total[c]; }
const char *trace_counter_name(CounterId c) { return COUNTER_NAMES[c]; }
double trace_gauge_last(GaugeId g) { return g_gauge[g]; }
double trace_ticks_ms(int64_t ticks) { return (double)ticks * 1000.0 / (double)plat_tick_freq(); }

/* per-frame samples recorded during a capture (UI thread only) */
#define MAX_FINE 12
typedef struct { const ZoneSite *site; float ms; int32_t n; } FineTotal;
typedef struct {
	uint64_t t;
	int64_t counters[C_COUNT];
	double gauges[G_COUNT];
	int64_t mem_live[MEM_COUNT];
	uint64_t process_private;
	FineTotal fine[MAX_FINE]; /* the gfx.* zones of the frame: time and calls per site */
	int nfine;
} FrameSample;

static FineTotal g_fine_last[MAX_FINE];
static int g_nfine_last;

#define ROLLING_FRAMES 512
static FrameSample *g_samples;
static int g_nsamples, g_capsamples;
static FrameSample g_roll[ROLLING_FRAMES];
static uint64_t g_nroll;

static double g_zone_cost_ns;
double trace_zone_cost_ns(void) { return g_zone_cost_ns; }

void trace_init(void) {
	pc_log_init();
	trace_thread_name("ui");
	g_capture_t0 = plat_ticks();
	g_slow_ticks = CPHOTO_SW(CPHOTO_TRACE_KEEP_SLOW) ? (int64_t)plat_tick_freq() * TRACE_SLOW_MS / 1000 : 0;
	g_fine_sum = CPHOTO_SW(CPHOTO_TRACE_FINE_SUM);
	/* calibrate the cost of an enabled zone, so the HUD can state the tracer's own overhead */
	static ZoneSite cal = { "trace.calibrate", CAT_CPU };
	long was = g_trace_on;
	g_trace_on = 1;
	const int N = 20000;
	uint64_t t0 = plat_ticks();
	for (int i = 0; i < N; i++) trace_zone_end(&cal, trace_zone_begin(&cal));
	uint64_t t1 = plat_ticks();
	g_zone_cost_ns = (double)(t1 - t0) * 1e9 / (double)plat_tick_freq() / N;
	cal.frame_ticks = cal.frame_count = cal.max_ticks = 0;
	g_trace_on = was;
}

void trace_set_enabled(bool on) {
	if (on && !g_trace_on && g_capture_t0 == 0) g_capture_t0 = plat_ticks();
	/* the slow keeper's buffer now, not inside the first slow zone (where it was one more
	 * allocation charged to whatever step that was) */
	if (on && g_slow_ticks && !g_kept) g_kept = pc_alloc(sizeof(KeptEvent) * KEEP_SIZE, MEM_TRACE);
	g_trace_on = on ? 1 : 0;
}
bool trace_enabled(void) { return g_trace_on != 0; }

static void sample_frame(FrameSample *f) {
	f->t = plat_ticks();
	memcpy(f->counters, g_count_last, sizeof f->counters);
	memcpy(f->gauges, g_gauge, sizeof f->gauges);
	for (int m = 0; m < MEM_COUNT; m++) {
		MemStats st;
		pc_mem_stats((MemTag)m, &st);
		f->mem_live[m] = st.live;
	}
	PlatMemory pm;
	plat_process_memory(&pm);
	f->process_private = pm.private_bytes;
	memcpy(f->fine, g_fine_last, sizeof f->fine);
	f->nfine = g_nfine_last;
}

void trace_frame_end(void) {
	if (!g_trace_on) return;
	PC_ZONE_BEGIN("trace.frame_end", CAT_UI);
	for (int c = 0; c < C_COUNT; c++) {
		int64_t v = g_count_frame[c];
		plat_add64(&g_count_frame[c], -v);
		g_count_last[c] = v;
		g_count_total[c] += v;
	}
	g_nfine_last = 0;
	for (ZoneSite *s = g_sites; s; s = s->next) {
		int64_t t = s->frame_ticks, n = s->frame_count, mx = s->max_ticks;
		if (s->fine && n > 0 && g_nfine_last < MAX_FINE)
			g_fine_last[g_nfine_last++] = (FineTotal){ s, (float)trace_ticks_ms(t), (int32_t)n };
		plat_add64(&s->frame_ticks, -t);
		plat_add64(&s->frame_count, -n);
		s->max_ticks = 0;
		s->last_ticks = t;
		s->last_count = n;
		s->last_max_ticks = mx;
		if (mx > s->peak_ticks) s->peak_ticks = mx;
		s->total_ticks += t;
		s->total_count += n;
		double ms = trace_ticks_ms(t);
		s->avg_ms = s->avg_ms * 0.9 + ms * 0.1;
	}
	sample_frame(&g_roll[g_nroll & (ROLLING_FRAMES - 1)]);
	g_nroll++;
	if (g_capturing) {
		if (g_nsamples == g_capsamples) {
			g_capsamples = g_capsamples ? g_capsamples * 2 : 1024;
			g_samples = xrealloc(g_samples, sizeof(FrameSample) * g_capsamples);
		}
		sample_frame(&g_samples[g_nsamples++]);
	}
	PC_ZONE_END();
}

/* ---- capture & JSON export ---- */

void trace_capture_start(void) {
	for (long i = 0; i < g_nrings && i < MAX_THREADS; i++) if (g_rings[i]) g_rings[i]->base = g_rings[i]->written;
	g_nsamples = 0;
	g_ninstants = 0;
	g_capture_t0 = plat_ticks();
	g_trace_on = 1;
	g_capturing = 1;
}

bool trace_capture_active(void) { return g_capturing != 0; }

static const char *CAT_NAMES[CAT_COUNT] = { "cpu", "gpu", "io", "ui", "worker" };

static double us_of(uint64_t t, uint64_t t0) { return (double)(int64_t)(t - t0) * 1e6 / (double)plat_tick_freq(); }

static void write_json_string(FILE *f, const char *s) {
	fputc('"', f);
	for (; s && *s; s++) {
		unsigned char ch = (unsigned char)*s;
		if (ch == '"' || ch == '\\') { fputc('\\', f); fputc(ch, f); }
		else if (ch == '\n') fputs("\\n", f);
		else if (ch == '\r') fputs("\\r", f);
		else if (ch == '\t') fputs("\\t", f);
		else if (ch >= 32) fputc(ch, f);
	}
	fputc('"', f);
}

static void write_sample_events(FILE *f, const FrameSample *s, uint64_t t0) {
	double ts = us_of(s->t, t0);
	fprintf(f, ",\n{\"ph\":\"C\",\"pid\":1,\"name\":\"frame time ms\",\"ts\":%.3f,\"args\":{\"ms\":%.3f}}", ts, s->gauges[G_FRAME_MS]);
	fprintf(f, ",\n{\"ph\":\"C\",\"pid\":1,\"name\":\"tiles\",\"ts\":%.3f,\"args\":{\"composed\":%lld,\"mip\":%lld,\"created\":%lld,\"cow\":%lld,\"freed\":%lld}}",
		ts, s->counters[C_TILES_COMPOSED], s->counters[C_MIP_TILES], s->counters[C_TILE_CREATED], s->counters[C_TILE_COW_COPY], s->counters[C_TILE_FREED]);
	fprintf(f, ",\n{\"ph\":\"C\",\"pid\":1,\"name\":\"cache\",\"ts\":%.3f,\"args\":{\"comp hit\":%lld,\"comp miss\":%lld,\"icon hit\":%lld,\"icon miss\":%lld}}",
		ts, s->counters[C_COMP_CACHE_HIT], s->counters[C_COMP_CACHE_MISS], s->counters[C_ICON_HIT], s->counters[C_ICON_MISS]);
	fprintf(f, ",\n{\"ph\":\"C\",\"pid\":1,\"name\":\"canvas\",\"ts\":%.3f,\"args\":{\"full\":%lld,\"partial\":%lld,\"mismatch px\":%lld,\"px drawn\":%lld}}",
		ts, s->counters[C_CANVAS_FULL], s->counters[C_CANVAS_PARTIAL], s->counters[C_CANVAS_MISMATCH], s->counters[C_CANVAS_PIXELS]);
	fprintf(f, ",\n{\"ph\":\"C\",\"pid\":1,\"name\":\"paint & adjust\",\"ts\":%.3f,\"args\":{\"dabs\":%lld,\"stroke px\":%lld,\"adj px\":%lld,\"lut hit\":%lld,\"lut miss\":%lld}}",
		ts, s->counters[C_DABS], s->counters[C_STROKE_PIXELS], s->counters[C_ADJUST_PIXELS], s->counters[C_ADJ_LUT_HIT], s->counters[C_ADJ_LUT_MISS]);
	fprintf(f, ",\n{\"ph\":\"C\",\"pid\":1,\"name\":\"spill\",\"ts\":%.3f,\"args\":{\"evict\":%lld,\"reload\":%lld,\"wait\":%lld}}",
		ts, s->counters[C_SPILL_EVICT], s->counters[C_SPILL_RELOAD], s->counters[C_SPILL_WAIT]);
	fprintf(f, ",\n{\"ph\":\"C\",\"pid\":1,\"name\":\"text cache\",\"ts\":%.3f,\"args\":{\"hit\":%lld,\"miss\":%lld,\"evict\":%lld,\"fallback\":%lld}}",
		ts, s->counters[C_TEXT_HIT], s->counters[C_TEXT_MISS], s->counters[C_TEXT_EVICT], s->counters[C_TEXT_FALLBACK]);
	fprintf(f, ",\n{\"ph\":\"C\",\"pid\":1,\"name\":\"allocations\",\"ts\":%.3f,\"args\":{\"allocs\":%lld,\"frees\":%lld,\"bytes\":%lld}}",
		ts, s->counters[C_ALLOCS], s->counters[C_FREES], s->counters[C_ALLOC_BYTES]);
	fprintf(f, ",\n{\"ph\":\"C\",\"pid\":1,\"name\":\"compose work\",\"ts\":%.3f,\"args\":{\"layer visits\":%lld,\"px blended\":%lld,\"chunk hit\":%lld,\"chunk miss\":%lld,\"chunk put\":%lld,\"refine tiles\":%lld,\"refine layers\":%lld}}",
		ts, s->counters[C_LAYER_TILE_VISITS], s->counters[C_PIXELS_BLENDED], s->counters[C_CHUNK_HIT], s->counters[C_CHUNK_MISS], s->counters[C_CHUNK_PUT], s->counters[C_REFINE_TILES], s->counters[C_REFINE_LAYERS]);
	fprintf(f, ",\n{\"ph\":\"C\",\"pid\":1,\"name\":\"tree cache\",\"ts\":%.3f,\"args\":{\"bytes\":%.0f,\"evict full\":%lld,\"evict below\":%lld,\"evict above\":%lld,\"evict chunk\":%lld}}",
		ts, s->gauges[G_TREE_CACHE_BYTES], s->counters[C_TREE_EVICT_FULL], s->counters[C_TREE_EVICT_BELOW], s->counters[C_TREE_EVICT_ABOVE], s->counters[C_TREE_EVICT_CHUNK]);
	fprintf(f, ",\n{\"ph\":\"C\",\"pid\":1,\"name\":\"history\",\"ts\":%.3f,\"args\":{\"bytes\":%.0f,\"expired\":%lld}}",
		ts, s->gauges[G_HISTORY_BYTES], s->counters[C_HIST_EXPIRED]);
	fprintf(f, ",\n{\"ph\":\"C\",\"pid\":1,\"name\":\"memory MB\",\"ts\":%.3f,\"args\":{", ts);
	for (int m = 0; m < MEM_COUNT; m++) fprintf(f, "\"%s\":%.2f,", mem_tag_name((MemTag)m), s->mem_live[m] / 1048576.0);
	fprintf(f, "\"process private\":%.2f}}", s->process_private / 1048576.0);
	fprintf(f, ",\n{\"ph\":\"C\",\"pid\":1,\"name\":\"input latency ms\",\"ts\":%.3f,\"args\":{\"ms\":%.3f}}", ts, s->gauges[G_INPUT_LATENCY_MS]);
	if (s->nfine > 0) { /* the gfx.* zones, summed per frame instead of one event each */
		fprintf(f, ",\n{\"ph\":\"C\",\"pid\":1,\"name\":\"ui drawing ms\",\"ts\":%.3f,\"args\":{", ts);
		for (int i = 0; i < s->nfine; i++) {
			if (i) fputc(',', f);
			write_json_string(f, s->fine[i].site->name);
			fprintf(f, ":%.3f", s->fine[i].ms);
		}
		fprintf(f, "}},\n{\"ph\":\"C\",\"pid\":1,\"name\":\"ui drawing calls\",\"ts\":%.3f,\"args\":{", ts);
		for (int i = 0; i < s->nfine; i++) {
			if (i) fputc(',', f);
			write_json_string(f, s->fine[i].site->name);
			fprintf(f, ":%d", s->fine[i].n);
		}
		fputs("}}", f);
	}
}

/* ---- notes lookup at export: (thread, site, start) -> note ---- */

#define NOTE_TABLE 8192
static int g_note_table[NOTE_TABLE];

static uint32_t note_hash(uint32_t tid, const ZoneSite *site, uint64_t t0) {
	uint64_t h = (t0 ^ ((uint64_t)(uintptr_t)site << 7) ^ tid) * 0x9E3779B97F4A7C15ull;
	return (uint32_t)(h >> 40) & (NOTE_TABLE - 1);
}

static void build_note_table(void) {
	for (int i = 0; i < NOTE_TABLE; i++) g_note_table[i] = -1;
	long total = g_nnotes;
	plat_barrier();
	if (total <= 0) return;
	long nn = total < MAX_NOTES ? total : MAX_NOTES;
	for (long k = total - nn; k < total; k++) {
		int idx = (int)((uint32_t)k & (MAX_NOTES - 1));
		const ZoneNote *n = &g_notes[idx];
		if (!n->site) continue;
		uint32_t h = note_hash(n->tid, n->site, n->t0);
		while (g_note_table[h] >= 0) h = (h + 1) & (NOTE_TABLE - 1); /* at most half full */
		g_note_table[h] = idx;
	}
}

static const ZoneNote *find_note(uint32_t tid, const ZoneEvent *e) {
	for (uint32_t h = note_hash(tid, e->site, e->t0);; h = (h + 1) & (NOTE_TABLE - 1)) {
		int idx = g_note_table[h];
		if (idx < 0) return NULL;
		const ZoneNote *n = &g_notes[idx];
		if (n->tid == tid && n->site == e->site && n->t0 == e->t0) return n;
	}
}

static void write_zone(FILE *f, uint32_t tid, const ZoneEvent *e, uint64_t base, bool kept) {
	fprintf(f, ",\n{\"ph\":\"X\",\"pid\":1,\"tid\":%u,\"ts\":%.3f,\"dur\":%.3f,\"cat\":\"%s\",\"name\":", tid,
		us_of(e->t0, base), us_of(e->t1, e->t0), CAT_NAMES[e->site->cat % CAT_COUNT]);
	write_json_string(f, e->site->name);
	const ZoneNote *n = find_note(tid, e);
	if (n || kept) {
		fputs(",\"args\":{", f);
		if (kept) fputs("\"kept\":\"slow\"", f);
		if (n) {
			if (kept) fputc(',', f);
			fputs("\"detail\":", f);
			write_json_string(f, n->text);
		}
		fputc('}', f);
	}
	fputc('}', f);
}

typedef struct {
	FILE *f;
	uint64_t win;  /* window start: ring zones and instants before it are not written */
	uint64_t base; /* time origin of the file: the window, or the oldest kept slow zone if earlier */
	bool capture;
	uint64_t zones, dropped, kept;
	int short_threads;
} Export;

static void write_other_data(FILE *f, const Export *x, int nframes, bool rolling) {
	PlatMemory pm;
	plat_process_memory(&pm);
	/* window: what the events and counter tracks cover; zone_summary, counters and memory are
	 * totals since the start of the session, not of the window */
	fprintf(f, "\n],\"otherData\":{");
	pc_log_write_provenance_json(f);
	fprintf(f, ",\"window\":\"%s\",\"zones\":%llu,\"dropped_zones\":%llu,\"threads_missing_window_start\":%d,"
		"\"frames\":%d,\"zone_cost_ns\":%.1f,\"process_private_mb\":%.2f,\"working_set_mb\":%.2f,"
		"\"slow_ms\":%d,\"kept_slow_zones\":%llu,\"fine_zones\":\"%s\","
		"\"zone_summary_scope\":\"session\",\n\"zone_summary\":[",
		rolling ? "last frames" : "capture", x->zones, x->dropped, x->short_threads, nframes, g_zone_cost_ns,
		pm.private_bytes / 1048576.0, pm.working_set / 1048576.0, g_slow_ticks ? TRACE_SLOW_MS : 0, x->kept,
		g_fine_sum ? "gfx.* summed per frame: tracks 'ui drawing ms' and 'ui drawing calls'" : "every zone recorded");
	bool first = true;
	for (ZoneSite *s = g_sites; s; s = s->next) {
		if (!s->total_count && !s->last_count) continue;
		if (!first) fputc(',', f);
		first = false;
		fputs("\n  {\"name\":", f);
		write_json_string(f, s->name);
		fprintf(f, ",\"cat\":\"%s\",\"calls\":%lld,\"total_ms\":%.3f,\"avg_ms\":%.3f,\"last_ms\":%.3f,\"peak_ms\":%.3f}",
			CAT_NAMES[s->cat % CAT_COUNT], s->total_count, trace_ticks_ms(s->total_ticks), s->avg_ms,
			trace_ticks_ms(s->last_ticks), trace_ticks_ms(s->peak_ticks));
	}
	fprintf(f, "\n],\"counters\":{");
	for (int c = 0; c < C_COUNT; c++) {
		if (c) fputc(',', f);
		write_json_string(f, COUNTER_NAMES[c]);
		fprintf(f, ":{\"last\":%lld,\"total\":%lld}", g_count_last[c], g_count_total[c]);
	}
	fprintf(f, "},\"memory\":{");
	for (int m = 0; m < MEM_COUNT; m++) {
		MemStats st;
		pc_mem_stats((MemTag)m, &st);
		if (m) fputc(',', f);
		write_json_string(f, mem_tag_name((MemTag)m));
		fprintf(f, ":{\"live_mb\":%.3f,\"peak_mb\":%.3f,\"allocs\":%lld,\"frees\":%lld}",
			st.live / 1048576.0, st.peak / 1048576.0, st.allocs, st.frees);
	}
	fprintf(f, "}}}\n");
}

static void export_ring(Export *x, const ThreadRing *r) {
	fprintf(x->f, ",\n{\"ph\":\"M\",\"name\":\"thread_name\",\"pid\":1,\"tid\":%u,\"args\":{\"name\":", r->tid);
	write_json_string(x->f, r->name);
	fprintf(x->f, "}}");
	uint64_t wr = r->written;
	plat_barrier();
	uint64_t start = x->capture ? r->base : 0, span = wr - start;
	uint64_t n = span < RING_SIZE ? span : RING_SIZE;
	if (span > RING_SIZE) {
		x->dropped += span - RING_SIZE; /* overwritten, before or inside the window */
		if (r->ev[(wr - n) & (RING_SIZE - 1)].t0 > x->win) x->short_threads++; /* lost part of the window */
	}
	for (uint64_t k = wr - n; k < wr; k++) {
		const ZoneEvent *e = &r->ev[k & (RING_SIZE - 1)];
		if (!e->site || e->t0 < x->win) continue;
		write_zone(x->f, r->tid, e, x->base, false);
		x->zones++;
	}
}

/* the kept slow zones the rings no longer hold (overwritten, or before the window) */
static void export_kept(Export *x) {
	uint64_t nk = g_nkept < KEEP_SIZE ? g_nkept : KEEP_SIZE;
	for (uint64_t k = g_nkept - nk; k < g_nkept; k++) {
		const KeptEvent *ke = &g_kept[k & (KEEP_SIZE - 1)];
		const ThreadRing *r = ke->ring;
		uint64_t start = x->capture ? r->base : 0, span = r->written - start;
		uint64_t live = r->written - (span < RING_SIZE ? span : RING_SIZE);
		if (ke->seq >= live && ke->e.t0 >= x->win) continue; /* export_ring wrote it */
		write_zone(x->f, r->tid, &ke->e, x->base, true);
		x->kept++;
	}
}

static bool write_trace_file(const wchar_t *path, bool use_capture, char *summary, size_t cap) {
	FILE *f = _wfopen(path, L"wb");
	if (!f) { snprintf(summary, cap, "Could not write the trace file."); return false; }
	Export x = { f, g_capture_t0 ? g_capture_t0 : plat_ticks() };
	/* without a capture the window is the rolling frame samples: start the events there too, or
	 * a quiet thread's ring (workers) spans the whole session while the UI's covers seconds */
	bool rolling = !(use_capture && g_nsamples > 0);
	x.capture = !rolling;
	uint64_t nroll = g_nroll < ROLLING_FRAMES ? g_nroll : ROLLING_FRAMES;
	if (rolling && nroll > 0) x.win = g_roll[(g_nroll - nroll) & (ROLLING_FRAMES - 1)].t;
	x.base = x.win;
	uint64_t nk = g_nkept < KEEP_SIZE ? g_nkept : KEEP_SIZE;
	for (uint64_t k = g_nkept - nk; k < g_nkept; k++)
		if (g_kept[k & (KEEP_SIZE - 1)].e.t0 < x.base) x.base = g_kept[k & (KEEP_SIZE - 1)].e.t0;
	build_note_table();
	long nrings = g_nrings < MAX_THREADS ? g_nrings : MAX_THREADS;
	fprintf(f, "{\"displayTimeUnit\":\"ms\",\"traceEvents\":[\n");
	fprintf(f, "{\"ph\":\"M\",\"name\":\"process_name\",\"pid\":1,\"tid\":0,\"args\":{\"name\":\"cphoto\"}}");
	for (long i = 0; i < nrings; i++) if (g_rings[i]) export_ring(&x, g_rings[i]);
	export_kept(&x);
	long total_i = g_ninstants;
	plat_barrier();
	if (total_i > 0) {
		long ni = total_i < MAX_INSTANTS ? total_i : MAX_INSTANTS;
		for (long k = total_i - ni; k < total_i; k++) {
			const InstantEvent *e = &g_instants[(uint32_t)k & (MAX_INSTANTS - 1)];
			if (e->t < x.win) continue;
			fprintf(f, ",\n{\"ph\":\"i\",\"s\":\"g\",\"pid\":1,\"tid\":%u,\"ts\":%.3f,\"cat\":\"%s\",\"name\":", e->tid,
				us_of(e->t, x.base), CAT_NAMES[e->cat % CAT_COUNT]);
			write_json_string(f, e->name);
			if (e->detail[0]) { fputs(",\"args\":{\"detail\":", f); write_json_string(f, e->detail); fputc('}', f); }
			fputc('}', f);
		}
	}
	int nframes = 0;
	if (!rolling) {
		nframes = g_nsamples;
		for (int i = 0; i < g_nsamples; i++) write_sample_events(f, &g_samples[i], x.base);
	} else {
		nframes = (int)nroll;
		for (uint64_t k = g_nroll - nroll; k < g_nroll; k++) write_sample_events(f, &g_roll[k & (ROLLING_FRAMES - 1)], x.base);
	}
	write_other_data(f, &x, nframes, rolling);
	bool ok = fclose(f) == 0;
	if (ok) {
		wchar_t sum_path[520];
		swprintf(sum_path, 520, L"%s.summary.txt", path);
		FILE *sf = _wfopen(sum_path, L"wb");
		if (sf) {
			double *fms = nframes > 0 ? pc_alloc((size_t)nframes * sizeof(double), MEM_TRACE) : NULL;
			if (fms) {
				if (!rolling) { for (int i = 0; i < nframes; i++) fms[i] = g_samples[i].gauges[G_FRAME_MS]; }
				else { int j = 0; for (uint64_t k = g_nroll - nroll; k < g_nroll; k++) fms[j++] = g_roll[k & (ROLLING_FRAMES - 1)].gauges[G_FRAME_MS]; }
			}
			pc_log_write_digest(sf, fms, nframes);
			pc_free(fms);
			fclose(sf);
		}
	}
	snprintf(summary, cap, "Trace: %llu zones, %d frames, %llu slow zones kept%s", x.zones, nframes, x.kept,
		x.dropped ? " (oldest zones dropped)" : "");
	return ok;
}

bool trace_capture_stop(const wchar_t *path, char *summary, size_t cap) {
	g_capturing = 0;
	plat_barrier();
	return write_trace_file(path, true, summary, cap);
}

bool trace_export_json(const wchar_t *path, char *summary, size_t cap) {
	if (g_capturing) return trace_capture_stop(path, summary, cap);
	plat_barrier();
	return write_trace_file(path, false, summary, cap);
}
