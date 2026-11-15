/* Command-line bench (docs/RULES.md 2.3 and P5): replays a script of commands and gestures headless,
 * measures the work each one causes (tiles composed, pixels, allocations) and the time of the
 * composite catch-up they need, and writes a JSON summary. Times are p50/p95 over repetitions;
 * the counters of the first repetition feed tools/bench-baseline.txt, which may only shrink.
 *
 * A script is one verb per line:
 *   # comment
 *   new <w> <h> [bg]             document setup (not measured; bg: 0 white, 1 black, 2 transparent)
 *   color <r> <g> <b>            foreground colour, 0..1 (not measured)
 *   size <px>                    brush diameter (not measured)
 *   cmd <command-id>             a command by its stable id
 *   dab <x> <y> [size]           one brush dab
 *   stroke <x0> <y0> <x1> <y1> [size]
 *   select <x0> <y0> <x1> <y1>   rectangular marquee
 *   move <dx> <dy>               a Move Tool drag from the middle of the document
 */
#ifndef PC_BENCH_H
#define PC_BENCH_H

#include "engine.h"

#define BENCH_MAX_REPS 32
#define BENCH_MAX_STEPS 256

typedef struct {
	char name[72];
	int64_t calls, tiles_composed, pixels_composed, allocs, alloc_bytes;
	double ms[BENCH_MAX_REPS];
} BenchStep;

typedef struct {
	char script[260];
	int reps;
	int nsteps;
	BenchStep step[BENCH_MAX_STEPS];
	double total_ms[BENCH_MAX_REPS];
	char error[256]; /* empty when the script ran to the end */
} BenchResult;

/* Runs the script text `reps` times, each from the document the script itself creates. */
bool bench_run(Session *s, const char *text, int reps, BenchResult *r);
/* Reads and runs a script file (UTF-8). */
bool bench_run_file(Session *s, const wchar_t *path, int reps, BenchResult *r);
/* Headless command runner (--run file.txt [doc.psd] [--out out.psd]). */
bool headless_run_file(Session *s, const wchar_t *script, const wchar_t *doc_path, const wchar_t *out_path, char *err, size_t cap);
/* Writes the summary; false if the file cannot be written. */
bool bench_write_json(const BenchResult *r, const wchar_t *path);
/* The p-th percentile (0..100) of the first n values, after sorting a copy. */
double bench_pct(const double *v, int n, double p);
/* Compares the first repetition's counters with a baseline of "<tiles> <allocs> <step>" lines,
 * one per step in the script's order (the name is the rest of the line, since a gesture's name has
 * spaces):
 * a value above the line is a regression, a new step is a regression too (the list only grows by
 * an explicit edit), a lower value is reported so its line can be tightened. Returns regressions
 * and fills report with one line per finding. */
int bench_check_baseline(const BenchResult *r, const wchar_t *path, char *report, size_t cap);

#endif
