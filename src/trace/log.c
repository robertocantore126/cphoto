/* Switchable subsystem log domains (CPHOTO_LOG, CPHOTO_LOG_FILE) and --dump-config. */
#include "log.h"
#include "alloc.h"
#include "../plat.h"
#include "../base.h"
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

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

void pc_log_dump_config(FILE *out) {
	if (!out) out = stdout;
	static const char *const switches[] = {
		"CPHOTO_GRAPH", "CPHOTO_LIVE_XF", "CPHOTO_RENDER_THREAD",
		"CPHOTO_RAM_TIER", "CPHOTO_GPU_LAYER_MIPS", "CPHOTO_ZOOM_PREFETCH",
		"CPHOTO_MOVE_BG_GROUP_FX", "CPHOTO_LIVE_MOVE", "CPHOTO_LAZY_PCC",
		"CPHOTO_NO_SIMD", "CPHOTO_PCC_PYR", "CPHOTO_PCC_PAR_SAVE",
		"CPHOTO_GPU_PER_LAYER_FB", "CPHOTO_CPU_PYR", "CPHOTO_LOG", "CPHOTO_LOG_FILE"
	};
	fprintf(out, "cphoto config:\n");
	fprintf(out, "  cpus=%d threads=%d avx2=%d simd_disabled=%d\n",
		plat_cpu_count(), par_threads(), cpu_has_avx2() ? 1 : 0,
		cphoto_env_opt_in("CPHOTO_NO_SIMD") ? 1 : 0);
	fprintf(out, "  log_flags=0x%x\n", g_pc_log_flags);
	for (size_t i = 0; i < sizeof switches / sizeof switches[0]; i++) {
		const char *v = getenv(switches[i]);
		fprintf(out, "  %-26s = %s\n", switches[i], v ? v : "(unset)");
	}
	fflush(out);
}
