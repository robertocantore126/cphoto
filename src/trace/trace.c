#define PC_MEM_TAG MEM_TRACE
#include "trace.h"
#include "../plat.h"
#include <stdio.h>
#include <string.h>

volatile long g_trace_on;

/* ---- zone sites ---- */

static ZoneSite *volatile g_sites;
static volatile long g_sites_lock;

static void register_site(ZoneSite *s) {
	while (plat_xchg(&g_sites_lock, 1)) { /* spin: registration happens once per site */ }
	if (!s->registered) {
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
	uint64_t written;
} ThreadRing;

static ThreadRing *g_rings[MAX_THREADS];
static volatile long g_nrings;
static volatile long g_capturing;
static uint64_t g_capture_t0;
static __declspec(thread) ThreadRing *t_ring;
static __declspec(thread) char t_name[32];

void trace_thread_name(const char *name) { snprintf(t_name, sizeof t_name, "%s", name); }

static ThreadRing *my_ring(void) {
	if (t_ring) return t_ring;
	long i = plat_inc(&g_nrings) - 1;
	if (i >= MAX_THREADS) return NULL;
	ThreadRing *r = pc_calloc(1, sizeof *r, MEM_TRACE);
	r->tid = plat_thread_id();
	snprintf(r->name, sizeof r->name, "%s", t_name[0] ? t_name : "thread");
	r->ev = pc_alloc(sizeof(ZoneEvent) * RING_SIZE, MEM_TRACE);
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
	if (g_capturing) {
		ThreadRing *r = my_ring();
		if (r) {
			ZoneEvent *e = &r->ev[r->written & (RING_SIZE - 1)];
			e->t0 = t0;
			e->t1 = t1;
			e->site = s;
			r->written++;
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
	"dabs", "stroke pixels", "canvas pixels", "thumb pixels",
	"text hit", "text miss", "text evict", "text fallback", "canvas full", "canvas partial", "canvas mismatch",
	"allocs", "frees", "alloc bytes",
};

void trace_count(CounterId c, int64_t n) { plat_add64(&g_count_frame[c], n); }
void trace_gauge(GaugeId g, double v) { g_gauge[g] = v; }
int64_t trace_counter_last(CounterId c) { return g_count_last[c]; }
int64_t trace_counter_total(CounterId c) { return g_count_total[c]; }
const char *trace_counter_name(CounterId c) { return COUNTER_NAMES[c]; }
double trace_gauge_last(GaugeId g) { return g_gauge[g]; }
double trace_ticks_ms(int64_t ticks) { return (double)ticks * 1000.0 / (double)plat_tick_freq(); }

/* per-frame samples recorded during a capture (UI thread only) */
typedef struct {
	uint64_t t;
	int64_t counters[C_COUNT];
	double gauges[G_COUNT];
	int64_t mem_live[MEM_COUNT];
	uint64_t process_private;
} FrameSample;

static FrameSample *g_samples;
static int g_nsamples, g_capsamples;

static double g_zone_cost_ns;
double trace_zone_cost_ns(void) { return g_zone_cost_ns; }

void trace_init(void) {
	trace_thread_name("ui");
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

void trace_set_enabled(bool on) { g_trace_on = on ? 1 : 0; }
bool trace_enabled(void) { return g_trace_on != 0; }

void trace_frame_end(void) {
	if (!g_trace_on) return;
	PC_ZONE_BEGIN("trace.frame_end", CAT_UI);
	for (int c = 0; c < C_COUNT; c++) {
		int64_t v = g_count_frame[c];
		plat_add64(&g_count_frame[c], -v);
		g_count_last[c] = v;
		g_count_total[c] += v;
	}
	for (ZoneSite *s = g_sites; s; s = s->next) {
		int64_t t = s->frame_ticks, n = s->frame_count, mx = s->max_ticks;
		plat_add64(&s->frame_ticks, -t);
		plat_add64(&s->frame_count, -n);
		s->max_ticks = 0;
		s->last_ticks = t;
		s->last_count = n;
		s->last_max_ticks = mx;
		s->total_count += n;
		double ms = trace_ticks_ms(t);
		s->avg_ms = s->avg_ms * 0.9 + ms * 0.1;
	}
	if (g_capturing) {
		if (g_nsamples == g_capsamples) {
			g_capsamples = g_capsamples ? g_capsamples * 2 : 1024;
			g_samples = xrealloc(g_samples, sizeof(FrameSample) * g_capsamples);
		}
		FrameSample *f = &g_samples[g_nsamples++];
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
	}
	PC_ZONE_END();
}

/* ---- capture ---- */

void trace_capture_start(void) {
	for (long i = 0; i < g_nrings && i < MAX_THREADS; i++) if (g_rings[i]) g_rings[i]->written = 0;
	g_nsamples = 0;
	g_capture_t0 = plat_ticks();
	g_trace_on = 1;
	g_capturing = 1;
}

bool trace_capture_active(void) { return g_capturing != 0; }

static const char *CAT_NAMES[CAT_COUNT] = { "cpu", "gpu", "io", "ui", "worker" };

static double us_of(uint64_t t, uint64_t t0) { return (double)(int64_t)(t - t0) * 1e6 / (double)plat_tick_freq(); }

static void write_json_string(FILE *f, const char *s) {
	fputc('"', f);
	for (; *s; s++) {
		if (*s == '"' || *s == '\\') fputc('\\', f);
		if ((unsigned char)*s >= 32) fputc(*s, f);
	}
	fputc('"', f);
}

bool trace_capture_stop(const wchar_t *path, char *summary, size_t cap) {
	g_capturing = 0;
	plat_barrier();
	FILE *f = _wfopen(path, L"wb");
	if (!f) {
		snprintf(summary, cap, "Could not write the trace file.");
		return false;
	}
	uint64_t t0 = g_capture_t0;
	long nrings = g_nrings < MAX_THREADS ? g_nrings : MAX_THREADS;
	uint64_t zones = 0, dropped = 0;
	fprintf(f, "{\"displayTimeUnit\":\"ms\",\"traceEvents\":[\n");
	fprintf(f, "{\"ph\":\"M\",\"name\":\"process_name\",\"pid\":1,\"tid\":0,\"args\":{\"name\":\"cphoto\"}}");
	for (long i = 0; i < nrings; i++) {
		ThreadRing *r = g_rings[i];
		if (!r) continue;
		fprintf(f, ",\n{\"ph\":\"M\",\"name\":\"thread_name\",\"pid\":1,\"tid\":%u,\"args\":{\"name\":", r->tid);
		write_json_string(f, r->name);
		fprintf(f, "}}");
		uint64_t n = r->written < RING_SIZE ? r->written : RING_SIZE;
		if (r->written > RING_SIZE) dropped += r->written - RING_SIZE;
		for (uint64_t k = r->written - n; k < r->written; k++) {
			const ZoneEvent *e = &r->ev[k & (RING_SIZE - 1)];
			if (e->t0 < t0) continue;
			fprintf(f, ",\n{\"ph\":\"X\",\"pid\":1,\"tid\":%u,\"ts\":%.3f,\"dur\":%.3f,\"cat\":\"%s\",\"name\":", r->tid,
				us_of(e->t0, t0), us_of(e->t1, e->t0), CAT_NAMES[e->site->cat % CAT_COUNT]);
			write_json_string(f, e->site->name);
			fprintf(f, "}");
			zones++;
		}
	}
	for (int i = 0; i < g_nsamples; i++) {
		const FrameSample *s = &g_samples[i];
		double ts = us_of(s->t, t0);
		fprintf(f, ",\n{\"ph\":\"C\",\"pid\":1,\"name\":\"tiles\",\"ts\":%.3f,\"args\":{\"composed\":%lld,\"mip\":%lld,\"created\":%lld,\"cow\":%lld,\"freed\":%lld}}",
			ts, s->counters[C_TILES_COMPOSED], s->counters[C_MIP_TILES], s->counters[C_TILE_CREATED], s->counters[C_TILE_COW_COPY], s->counters[C_TILE_FREED]);
		fprintf(f, ",\n{\"ph\":\"C\",\"pid\":1,\"name\":\"cache\",\"ts\":%.3f,\"args\":{\"comp hit\":%lld,\"comp miss\":%lld,\"icon hit\":%lld,\"icon miss\":%lld}}",
			ts, s->counters[C_COMP_CACHE_HIT], s->counters[C_COMP_CACHE_MISS], s->counters[C_ICON_HIT], s->counters[C_ICON_MISS]);
		fprintf(f, ",\n{\"ph\":\"C\",\"pid\":1,\"name\":\"canvas\",\"ts\":%.3f,\"args\":{\"full\":%lld,\"partial\":%lld,\"mismatch px\":%lld,\"px drawn\":%lld}}",
			ts, s->counters[C_CANVAS_FULL], s->counters[C_CANVAS_PARTIAL], s->counters[C_CANVAS_MISMATCH], s->counters[C_CANVAS_PIXELS]);
		fprintf(f, ",\n{\"ph\":\"C\",\"pid\":1,\"name\":\"text cache\",\"ts\":%.3f,\"args\":{\"hit\":%lld,\"miss\":%lld,\"evict\":%lld,\"fallback\":%lld}}",
			ts, s->counters[C_TEXT_HIT], s->counters[C_TEXT_MISS], s->counters[C_TEXT_EVICT], s->counters[C_TEXT_FALLBACK]);
		fprintf(f, ",\n{\"ph\":\"C\",\"pid\":1,\"name\":\"allocations\",\"ts\":%.3f,\"args\":{\"allocs\":%lld,\"frees\":%lld}}",
			ts, s->counters[C_ALLOCS], s->counters[C_FREES]);
		fprintf(f, ",\n{\"ph\":\"C\",\"pid\":1,\"name\":\"memory MB\",\"ts\":%.3f,\"args\":{", ts);
		for (int m = 0; m < MEM_COUNT; m++) fprintf(f, "\"%s\":%.2f,", mem_tag_name((MemTag)m), s->mem_live[m] / 1048576.0);
		fprintf(f, "\"process private\":%.2f}}", s->process_private / 1048576.0);
		fprintf(f, ",\n{\"ph\":\"C\",\"pid\":1,\"name\":\"input latency ms\",\"ts\":%.3f,\"args\":{\"ms\":%.3f}}", ts, s->gauges[G_INPUT_LATENCY_MS]);
	}
	fprintf(f, "\n],\"otherData\":{\"zones\":%llu,\"dropped_zones\":%llu,\"frames\":%d}}\n", zones, dropped, g_nsamples);
	bool ok = fclose(f) == 0;
	snprintf(summary, cap, "Trace: %llu zones, %d frames%s", zones, g_nsamples, dropped ? " (oldest zones dropped)" : "");
	return ok;
}
