/* Switchable subsystem log domains (CPHOTO_LOG, CPHOTO_LOG_FILE) and --dump-config. */
#include "log.h"
#include "trace.h"
#include "alloc.h"
#include "../plat.h"
#include "../base.h"
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#ifndef CPHOTO_GIT_REV
#define CPHOTO_GIT_REV "dev"
#endif

uint32_t g_pc_log_flags = 0;

static FILE *g_log_fp = NULL;
static PlatRw g_log_lock;
static uint64_t g_log_t0 = 0;
static bool g_log_inited = false;

typedef struct { const char *name; uint32_t bit; } DomainDef;
static const DomainDef DOMAINS[] = {
	{ "tiles",      PC_LOG_TILES },
	{ "cache",      PC_LOG_CACHE },
	{ "spill",      PC_LOG_SPILL },
	{ "projection", PC_LOG_PROJECTION },
	{ "gpu",        PC_LOG_GPU },
	{ "graph",      PC_LOG_GRAPH },
	{ "pcc",        PC_LOG_PCC },
	{ "history",    PC_LOG_HISTORY },
	{ "paint",      PC_LOG_PAINT },
	{ "select",     PC_LOG_SELECT },
	{ "filter",     PC_LOG_FILTER },
	{ "bench",      PC_LOG_BENCH },
	{ "leaks",      PC_LOG_LEAKS },
	{ "all",        PC_LOG_ALL },
};

static const char *domain_name(uint32_t bit) {
	for (size_t i = 0; i < sizeof DOMAINS / sizeof DOMAINS[0] - 1; i++)
		if (DOMAINS[i].bit & bit) return DOMAINS[i].name;
	return "log";
}

void pc_log_print_help(FILE *out) {
	if (!out) out = stderr;
	fprintf(out, "CPHOTO_LOG domains (comma-separated): ");
	for (size_t i = 0; i < sizeof DOMAINS / sizeof DOMAINS[0]; i++)
		fprintf(out, "%s%s", i ? "," : "", DOMAINS[i].name);
	fprintf(out, "\nSet CPHOTO_LOG_FILE=<path> to write logs to a file.\n");
}

uint32_t pc_log_parse(const char *spec) {
	if (!spec || !spec[0]) return 0;
	uint32_t flags = 0;
	const char *p = spec;
	while (*p) {
		while (*p == ',' || *p == ' ' || *p == ';' || *p == ':') p++;
		if (!*p) break;
		const char *s = p;
		while (*p && *p != ',' && *p != ' ' && *p != ';' && *p != ':') p++;
		size_t len = (size_t)(p - s);
		if (len == 4 && strncmp(s, "help", 4) == 0) {
			pc_log_print_help(stderr);
			continue;
		}
		bool matched = false;
		for (size_t i = 0; i < sizeof DOMAINS / sizeof DOMAINS[0]; i++) {
			if (strlen(DOMAINS[i].name) == len && strncmp(s, DOMAINS[i].name, len) == 0) {
				flags |= DOMAINS[i].bit;
				matched = true;
				break;
			}
		}
		if (!matched) fprintf(stderr, "cphoto: unknown CPHOTO_LOG domain '%.*s' (use CPHOTO_LOG=help)\n", (int)len, s);
	}
	return flags;
}

static void pc_log_atexit(void) {
	if (g_pc_log_flags & PC_LOG_LEAKS)
		pc_track_report(g_log_fp ? g_log_fp : stderr);
	if (g_log_fp && g_log_fp != stderr) {
		fclose(g_log_fp);
		g_log_fp = NULL;
	}
}

void pc_log_init(void) {
	if (g_log_inited) return;
	g_log_inited = true;
	g_log_t0 = plat_ticks();
	const char *env = getenv("CPHOTO_LOG");
	g_pc_log_flags = pc_log_parse(env);
	const char *fpath = getenv("CPHOTO_LOG_FILE");
	if (fpath && fpath[0]) {
		g_log_fp = fopen(fpath, "a");
		if (!g_log_fp) fprintf(stderr, "cphoto: cannot open CPHOTO_LOG_FILE '%s'\n", fpath);
	}
	if (g_pc_log_flags & PC_LOG_LEAKS)
		pc_track_set_enabled(true);
	if (g_pc_log_flags || g_log_fp)
		atexit(pc_log_atexit);
}

void pc_log_write(uint32_t domain, const char *func, int line, const char *fmt, ...) {
	uint64_t freq = plat_tick_freq();
	double ms = freq ? (double)(plat_ticks() - g_log_t0) * 1000.0 / (double)freq : 0.0;
	uint32_t tid = plat_thread_id();
	char buf[512];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof buf, fmt, ap);
	va_end(ap);
	plat_rw_exclusive(&g_log_lock);
	FILE *out = g_log_fp ? g_log_fp : stderr;
	fprintf(out, "[%9.2f ms][t=%u][%s] %s(%d): %s\n", ms, (unsigned)tid, domain_name(domain), func, line, buf);
	fflush(out);
	plat_rw_exclusive_done(&g_log_lock);
}

static const char *const TRACKED_SWITCHES[] = {
	"CPHOTO_GRAPH", "CPHOTO_LIVE_XF", "CPHOTO_RENDER_THREAD",
	"CPHOTO_RAM_TIER", "CPHOTO_GPU_LAYER_MIPS", "CPHOTO_ZOOM_PREFETCH",
	"CPHOTO_MOVE_BG_GROUP_FX", "CPHOTO_LIVE_MOVE", "CPHOTO_LAZY_PCC",
	"CPHOTO_NO_SIMD", "CPHOTO_SMART_TILES", "CPHOTO_NO_CHUNKED_FILTER",
	"CPHOTO_CPU_PYR", "CPHOTO_LOG", "CPHOTO_LOG_FILE"
};

void pc_log_dump_config(FILE *out) {
	if (!out) out = stdout;
	fprintf(out, "cphoto config (git=%s built=%s %s):\n", CPHOTO_GIT_REV, __DATE__, __TIME__);
	fprintf(out, "  cpus=%d threads=%d avx2=%d simd_disabled=%d\n",
		plat_cpu_count(), par_threads(), cpu_has_avx2() ? 1 : 0,
		cphoto_env_opt_in("CPHOTO_NO_SIMD") ? 1 : 0);
	fprintf(out, "  log_flags=0x%x\n", g_pc_log_flags);
	for (size_t i = 0; i < sizeof TRACKED_SWITCHES / sizeof TRACKED_SWITCHES[0]; i++) {
		const char *v = getenv(TRACKED_SWITCHES[i]);
		fprintf(out, "  %-26s = %s\n", TRACKED_SWITCHES[i], v ? v : "(unset)");
	}
	fflush(out);
}

void pc_log_write_provenance_json(FILE *out) {
	fprintf(out, "\"build\":{\"git\":\"%s\",\"date\":\"%s %s\",\"cpus\":%d,\"threads\":%d,\"avx2\":%d},\"switches\":{",
		CPHOTO_GIT_REV, __DATE__, __TIME__, plat_cpu_count(), par_threads(), cpu_has_avx2() ? 1 : 0);
	bool first = true;
	for (size_t i = 0; i < sizeof TRACKED_SWITCHES / sizeof TRACKED_SWITCHES[0]; i++) {
		const char *v = getenv(TRACKED_SWITCHES[i]);
		if (!v) continue;
		if (!first) fputc(',', out);
		first = false;
		fprintf(out, "\"%s\":\"%s\"", TRACKED_SWITCHES[i], v);
	}
	fputc('}', out);
}

static int cmp_dbl(const void *a, const void *b) {
	double x = *(const double *)a, y = *(const double *)b;
	return x < y ? -1 : x > y ? 1 : 0;
}

static int pct_i64(int64_t hit, int64_t miss) {
	return (hit + miss) > 0 ? (int)((100 * hit) / (hit + miss)) : 100;
}

void pc_log_write_digest(FILE *out, const double *frame_ms, int nframes) {
	if (!out) return;
	fprintf(out, "# cphoto bottleneck digest\n");
	fprintf(out, "build: git=%s date=\"%s %s\" cpus=%d threads=%d avx2=%d\n",
		CPHOTO_GIT_REV, __DATE__, __TIME__, plat_cpu_count(), par_threads(), cpu_has_avx2() ? 1 : 0);
	fprintf(out, "switches:");
	bool any_sw = false;
	for (size_t i = 0; i < sizeof TRACKED_SWITCHES / sizeof TRACKED_SWITCHES[0]; i++) {
		const char *v = getenv(TRACKED_SWITCHES[i]);
		if (v) { fprintf(out, " %s=%s", TRACKED_SWITCHES[i], v); any_sw = true; }
	}
	if (!any_sw) fprintf(out, " (defaults)");
	fputc('\n', out);

	double p50 = 0, p95 = 0, p99 = 0, fmax_ms = 0;
	int over16 = 0, over33 = 0;
	if (frame_ms && nframes > 0) {
		double *sorted = pc_alloc((size_t)nframes * sizeof(double), MEM_TRACE);
		memcpy(sorted, frame_ms, (size_t)nframes * sizeof(double));
		qsort(sorted, (size_t)nframes, sizeof(double), cmp_dbl);
		p50 = sorted[(nframes - 1) * 50 / 100];
		p95 = sorted[(nframes - 1) * 95 / 100];
		p99 = sorted[(nframes - 1) * 99 / 100];
		fmax_ms = sorted[nframes - 1];
		for (int i = 0; i < nframes; i++) {
			if (sorted[i] > 16.67) over16++;
			if (sorted[i] > 33.33) over33++;
		}
		pc_free(sorted);
	}
	fprintf(out, "frames: n=%d p50=%.2fms p95=%.2fms p99=%.2fms max=%.2fms (>16.6ms:%d >33ms:%d)\n",
		nframes, p50, p95, p99, fmax_ms, over16, over33);

	/* Top 12 zones by total_ms */
	ZoneSite *top[12]; int nt = 0;
	for (ZoneSite *s = trace_sites(); s; s = s->next) {
		if (s->total_count <= 0) continue;
		if (nt < 12) top[nt++] = s;
		else if (s->total_ticks > top[11]->total_ticks) top[11] = s;
		for (int i = nt - 1; i > 0 && top[i]->total_ticks > top[i - 1]->total_ticks; i--) {
			ZoneSite *t = top[i]; top[i] = top[i - 1]; top[i - 1] = t;
		}
	}
	fprintf(out, "\ntop_zones_by_total:\n");
	for (int i = 0; i < nt; i++) {
		double tot_ms = trace_ticks_ms(top[i]->total_ticks);
		fprintf(out, "  %-24s total=%8.2fms calls=%7lld avg=%6.2fms peak=%7.2fms\n",
			top[i]->name, tot_ms, (long long)top[i]->total_count,
			tot_ms / (double)top[i]->total_count, trace_ticks_ms(top[i]->peak_ticks));
	}

	int64_t ch = trace_counter_total(C_COMP_CACHE_HIT), cm = trace_counter_total(C_COMP_CACHE_MISS);
	int64_t sh = trace_counter_total(C_SMART_TILE_HIT), sm = trace_counter_total(C_SMART_TILE_MISS);
	int64_t th = trace_counter_total(C_TEXT_HIT), tm = trace_counter_total(C_TEXT_MISS);
	int64_t sw = trace_counter_total(C_SPILL_WAIT);
	int64_t fb = trace_counter_total(C_GPU_FB_KO) + trace_counter_total(C_GPU_FB_BIF) + trace_counter_total(C_GPU_FB_BI) +
		trace_counter_total(C_GPU_FB_ADJ) + trace_counter_total(C_GPU_FB_GFX) + trace_counter_total(C_GPU_FB_GPT);
	fprintf(out, "\ncaches: comp=%d%%(%lld/%lld) smart_tile=%d%%(%lld/%lld) text=%d%%(%lld/%lld)\n",
		pct_i64(ch, cm), (long long)ch, (long long)(ch + cm),
		pct_i64(sh, sm), (long long)sh, (long long)(sh + sm),
		pct_i64(th, tm), (long long)th, (long long)(th + tm));
	fprintf(out, "spill: evict=%lld reload=%lld waits=%lld | gpu_fb=%lld (ko=%lld bif=%lld bi=%lld adj=%lld gfx=%lld gpt=%lld)\n",
		(long long)trace_counter_total(C_SPILL_EVICT), (long long)trace_counter_total(C_SPILL_RELOAD), (long long)sw,
		(long long)fb, (long long)trace_counter_total(C_GPU_FB_KO), (long long)trace_counter_total(C_GPU_FB_BIF),
		(long long)trace_counter_total(C_GPU_FB_BI), (long long)trace_counter_total(C_GPU_FB_ADJ),
		(long long)trace_counter_total(C_GPU_FB_GFX), (long long)trace_counter_total(C_GPU_FB_GPT));
	PlatMemory pm; plat_process_memory(&pm);
	fprintf(out, "memory: process_private=%.1fMB working_set=%.1fMB history=%.1fMB(expired=%lld)\n",
		pm.private_bytes / 1048576.0, pm.working_set / 1048576.0,
		trace_gauge_last(G_HISTORY_BYTES) / 1048576.0, (long long)trace_counter_total(C_HIST_EXPIRED));
	fprintf(out, "flags:");
	bool flagged = false;
	if (over33 > 0) { fprintf(out, " SLOW_FRAMES(>33ms:%d)", over33); flagged = true; }
	if (sw > 10) { fprintf(out, " SPILL_WAITS(%lld)", (long long)sw); flagged = true; }
	if (fb > 0) { fprintf(out, " GPU_FALLBACK(%lld)", (long long)fb); flagged = true; }
	if (ch + cm > 32 && pct_i64(ch, cm) < 70) { fprintf(out, " LOW_COMP_CACHE(%d%%)", pct_i64(ch, cm)); flagged = true; }
	if (!flagged) fprintf(out, " NONE");
	fputc('\n', out);
	fflush(out);
}
