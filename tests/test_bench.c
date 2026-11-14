/* Gate: the command-line bench (docs/RULES.md 2.3, P5). The bench must replay a script, count the
 * work of every step, report times as p50/p95, write the JSON summary, refuse an unknown command
 * loudly instead of skipping it (RULES 5.1), and enforce tools/bench-baseline.txt as a ratchet that
 * can only shrink. Every check that could pass blind carries an injected bug it must catch. */
#define PC_MEM_TAG MEM_MISC
#include "bench.h"
#include "plat.h"
#include "trace/trace.h"
#include <stdio.h>

static Session g_s;
static int g_fail;

static void check(bool ok, const char *what) {
	printf("  %-66s %s\n", what, ok ? "ok" : "FAIL");
	if (!ok) g_fail++;
}

static const char *SCRIPT =
	"# smoke script\n"
	"new 600 400 0\n"
	"color 0.9 0.2 0.1\n"
	"size 60\n"
	"cmd layer.new\n"
	"cmd edit.fillForeground\n"
	"stroke 40 40 560 360\n"
	"cmd layer.duplicate\n"
	"cmd layer.mergeDown\n";

static bool read_whole(const wchar_t *path, char *out, size_t cap) {
	FILE *f = _wfopen(path, L"rb");
	if (!f) return false;
	size_t n = fread(out, 1, cap - 1, f);
	fclose(f);
	out[n] = 0;
	return true;
}

static bool write_whole(const wchar_t *path, const char *text) {
	FILE *f = _wfopen(path, L"wb");
	if (!f) return false;
	size_t n = strlen(text);
	bool ok = fwrite(text, 1, n, f) == n;
	return fclose(f) == 0 && ok;
}

int main(void) {
	par_init();
	trace_init();
	trace_set_enabled(true);
	_wsystem(L"mkdir obj 2>nul");
	session_init(&g_s, (Services){ 0 });
	printf("test_bench: the command-line bench\n");
	BenchResult *r = xmalloc(sizeof *r);

	/* a valid script runs, every step is counted and timed, and nothing is reported as an error */
	bool ok = bench_run(&g_s, SCRIPT, 3, r);
	check(ok && !r->error[0], "a valid script runs without an error");
	check(r->nsteps == 5, "the five measured lines are five steps");
	check(!strcmp(r->step[0].name, "cmd layer.new"), "a step is named by its line");
	check(!strcmp(r->step[2].name, "stroke 40 40 560 360"), "the gesture keeps its arguments in the name");
	check(r->step[1].tiles_composed > 0, "filling the canvas composes tiles (the counter is wired)");
	check(r->step[2].calls > 0, "a stroke counts its dabs");
	bool ordered = true;
	for (int i = 0; i < r->nsteps; i++) {
		double p50 = bench_pct(r->step[i].ms, r->reps, 50), p95 = bench_pct(r->step[i].ms, r->reps, 95);
		if (p50 > p95 || p50 < 0.0) ordered = false;
	}
	check(ordered, "p50 never exceeds p95 and no time is negative");
	check(r->total_ms[0] > 0.0, "the total of a repetition is measured");

	/* the JSON summary is written and carries the steps */
	check(bench_write_json(r, L"obj/test_bench.json"), "the JSON summary is written");
	char json[8192];
	check(read_whole(L"obj/test_bench.json", json, sizeof json), "and can be read back");
	check(strstr(json, "\"steps\":") != NULL, "it has a steps array");
	check(strstr(json, "\"cmd layer.new\"") != NULL, "it contains the step names");
	check(strstr(json, "\"ms_p95\"") != NULL, "it reports p50 and p95");

	/* injected bug: an unknown command must fail loudly, not be skipped */
	BenchResult *bad = xmalloc(sizeof *bad);
	check(!bench_run(&g_s, "new 100 100 0\ncmd no.such.command\n", 1, bad), "an unknown command fails the run");
	check(strstr(bad->error, "unknown command") != NULL, "and says which line and why");
	check(!bench_run(&g_s, "new 100 100 0\nwobble 1 2\n", 1, bad), "an unknown verb fails the run");
	check(!bench_run(&g_s, "new 100 100 0\n", 1, bad), "a script with no measured step fails");
	check(bench_run(&g_s, SCRIPT, 1, bad) && !bad->error[0], "the detector can fail: a good script passes");

	/* the baseline is a ratchet: a step above its line is a regression, below is reported */
	char base[2048], report[2048];
	size_t at = (size_t)snprintf(base, sizeof base, "# smoke\n");
	for (int i = 0; i < bad->nsteps; i++)
		at += (size_t)snprintf(base + at, sizeof base - at, "%lld %lld %s\n",
			(long long)bad->step[i].tiles_composed, (long long)bad->step[i].allocs, bad->step[i].name);
	check(write_whole(L"obj/test_bench_base.txt", base), "a matching baseline is written");
	check(bench_check_baseline(bad, L"obj/test_bench_base.txt", report, sizeof report) == 0, "a matching baseline has no regression");
	check(strstr(report, "matches") != NULL, "and is reported as matching");
	snprintf(base, sizeof base, "# smoke\n0 0 cmd layer.new\n");
	write_whole(L"obj/test_bench_base.txt", base);
	check(bench_check_baseline(bad, L"obj/test_bench_base.txt", report, sizeof report) > 0, "a step missing from the baseline is a regression");
	check(strstr(report, "NEW") != NULL, "and is reported as NEW");
	snprintf(base, sizeof base, "# smoke\n99999 99999 %s\n", bad->step[0].name);
	write_whole(L"obj/test_bench_base.txt", base);
	check(bench_check_baseline(bad, L"obj/test_bench_base.txt", report, sizeof report) > 0, "a step the baseline does not list is NEW (the ratchet can fail)");
	check(strstr(report, "better cmd layer.new") != NULL, "a step under its line is reported so the line can tighten");
	check(strstr(report, "NEW cmd edit.fillForeground") != NULL, "the report names a step the baseline lacks");

	/* the committed baseline is enforced by the gate itself */
	if (!bench_run_file(&g_s, L"tools/bench.txt", 1, r)) {
		printf("  tools/bench.txt: %s\n", r->error);
		check(false, "tools/bench.txt runs");
	} else {
		char committed[8192];
		if (!read_whole(L"tools/bench-baseline.txt", committed, sizeof committed)) {
			check(false, "tools/bench-baseline.txt exists (generate it with --baseline)");
		} else {
			write_whole(L"obj/bench_check.txt", committed);
			int reg = bench_check_baseline(r, L"obj/bench_check.txt", report, sizeof report);
			if (reg) printf("%s", report);
			char what[160];
			snprintf(what, sizeof what, "tools/bench.txt stays within tools/bench-baseline.txt (%d step(s))", r->nsteps);
			check(reg == 0, what);
		}
	}

	session_close_document(&g_s);
	xfree(bad);
	xfree(r);
	printf("test_bench: %s\n", g_fail ? "FAILED" : "OK");
	return g_fail ? 1 : 0;
}
