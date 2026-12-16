/* The bench runner. Each step is measured as the operation plus the composite catch-up it causes
 * (cache_update until no tile is dirty), which is the work the user actually waits for
 * (docs/RULES.md 2.3, LEZIONI P1/P5). Counters come from the tracer, so the bench measures the
 * real executable's accounting, not a copy of it. */
#define PC_MEM_TAG MEM_MISC
#include "bench.h"
#include "plat.h"
#include "trace/trace.h"
#include <stdio.h>
#include <wchar.h>
#include <ctype.h>
#include <string.h>

/* ---- helpers ---- */

static void settle(Session *s) {
	int guard = 0;
	while (s->doc && !rect_is_empty(cache_update(&s->cache, s->doc)) && guard++ < 200000) { }
}

double bench_pct(const double *v, int n, double p) {
	if (n <= 0) return 0.0;
	double tmp[BENCH_MAX_REPS];
	n = imin(n, BENCH_MAX_REPS);
	for (int i = 0; i < n; i++) tmp[i] = v[i];
	for (int i = 1; i < n; i++) { /* insertion sort: a handful of values */
		double x = tmp[i];
		int j = i - 1;
		while (j >= 0 && tmp[j] > x) { tmp[j + 1] = tmp[j]; j--; }
		tmp[j + 1] = x;
	}
	int k = (int)(p / 100.0 * (n - 1) + 0.5);
	return tmp[iclamp(k, 0, n - 1)];
}

/* The counters a step produced, read after trace_frame_end moved them to "last". */
static void take_counters(BenchStep *st) {
	st->calls += trace_counter_last(C_COMMANDS) + trace_counter_last(C_DABS);
	st->tiles_composed += trace_counter_last(C_TILES_COMPOSED);
	st->pixels_composed += trace_counter_last(C_PIXELS_COMPOSED);
	/* pooled per-worker scratch/arena blocks depend on how the pool divides a job, not on the
	 * step: the ratchet counts only the allocations the step itself causes */
	st->allocs += trace_counter_last(C_ALLOCS) - trace_counter_last(C_SCRATCH_ALLOCS);
	st->alloc_bytes += trace_counter_last(C_ALLOC_BYTES) - trace_counter_last(C_SCRATCH_ALLOC_BYTES);
}

/* ---- one line of the script ---- */

static bool fail(char *err, size_t cap, int line, const char *what) {
	snprintf(err, cap, "line %d: %s", line, what);
	return false;
}

static bool setup_verb(Session *s, const char *verb, const char *rest) {
	if (!strcmp(verb, "new")) {
		int w = 0, h = 0, bg = 0;
		if (sscanf(rest, " %d %d %d", &w, &h, &bg) < 2) return false;
		if (w < 1 || h < 1 || w > 30000 || h > 30000) return false;
		session_new_document(s, w, h, bg, "bench");
		return true;
	}
	if (!strcmp(verb, "color")) {
		float r, g, b;
		if (sscanf(rest, " %f %f %f", &r, &g, &b) != 3) return false;
		s->fg[0] = fclamp(r, 0, 1); s->fg[1] = fclamp(g, 0, 1); s->fg[2] = fclamp(b, 0, 1); s->fg[3] = 1;
		return true;
	}
	if (!strcmp(verb, "size")) {
		float v;
		if (sscanf(rest, " %f", &v) != 1) return false;
		s->brush.size = fclamp(v, 1, 5000);
		return true;
	}
	return false;
}

static bool stroke_verb(Session *s, const char *verb, const char *rest) {
	if (!strcmp(verb, "stroke")) {
		double x0, y0, x1, y1;
		float size = 0;
		if (sscanf(rest, " %lf %lf %lf %lf %f", &x0, &y0, &x1, &y1, &size) < 4) return false;
		if (size > 0) s->brush.size = size;
		session_set_tool(s, TOOL_BRUSH);
		tool_down(s, x0, y0, 1.0f, 0);
		for (int i = 1; i <= 16; i++) tool_move(s, x0 + (x1 - x0) * i / 16.0, y0 + (y1 - y0) * i / 16.0, 1.0f, 0);
		tool_up(s, x1, y1, 0);
		return true;
	}
	if (!strcmp(verb, "dab")) {
		double x, y;
		float size = 0;
		if (sscanf(rest, " %lf %lf %f", &x, &y, &size) < 2) return false;
		if (size > 0) s->brush.size = size;
		session_set_tool(s, TOOL_BRUSH);
		tool_down(s, x, y, 1.0f, 0);
		tool_up(s, x, y, 0);
		return true;
	}
	if (!strcmp(verb, "select")) {
		double x0, y0, x1, y1;
		if (sscanf(rest, " %lf %lf %lf %lf", &x0, &y0, &x1, &y1) != 4) return false;
		session_set_tool(s, TOOL_RECT_MARQUEE);
		tool_down(s, x0, y0, 1.0f, 0);
		tool_move(s, x1, y1, 1.0f, 0);
		tool_up(s, x1, y1, 0);
		return true;
	}
	if (!strcmp(verb, "move")) {
		double dx, dy;
		if (sscanf(rest, " %lf %lf", &dx, &dy) != 2 || !s->doc) return false;
		double cx = s->doc->w / 2.0, cy = s->doc->h / 2.0;
		session_set_tool(s, TOOL_MOVE);
		tool_down(s, cx, cy, 1.0f, 0);
		tool_move(s, cx + dx, cy + dy, 1.0f, 0);
		tool_up(s, cx + dx, cy + dy, 0);
		return true;
	}
	return false;
}

/* Runs one measured line; false with err set. */
static bool run_step(Session *s, const char *verb, const char *rest, int line, char *err, size_t cap) {
	if (!strcmp(verb, "cmd")) {
		char id[96];
		if (sscanf(rest, " %95s", id) != 1) return fail(err, cap, line, "cmd needs a command id");
		if (!cmd_find(id)) return fail(err, cap, line, "unknown command id (the ids are stable, see COMMANDS)");
		if (!cmd_enabled(s, id)) return fail(err, cap, line, "the command is disabled in this state");
		if (!cmd_run(s, id)) return fail(err, cap, line, "the command did not run");
		return true;
	}
	if (stroke_verb(s, verb, rest)) return true;
	return fail(err, cap, line, "unknown verb (see src/bench.h for the script format)");
}

/* ---- the run ---- */

bool bench_run(Session *s, const char *text, int reps, BenchResult *r) {
	memset(r, 0, sizeof *r);
	r->reps = iclamp(reps < 1 ? 1 : reps, 1, BENCH_MAX_REPS);
	for (int rep = 0; rep < r->reps; rep++) {
		int nsteps = 0, line = 0;
		double total = 0;
		const char *p = text;
		while (*p) {
			const char *e = strchr(p, '\n');
			size_t len = e ? (size_t)(e - p) : strlen(p);
			char buf[512];
			len = (size_t)imin((int)len, (int)sizeof buf - 1);
			memcpy(buf, p, len);
			buf[len] = 0;
			p = e ? e + 1 : p + len;
			line++;
			size_t l = strlen(buf);
			while (l && (buf[l - 1] == '\r' || buf[l - 1] == ' ' || buf[l - 1] == '\t')) buf[--l] = 0;
			size_t skip = 0;
			while (buf[skip] == ' ' || buf[skip] == '\t') skip++;
			memmove(buf, buf + skip, l - skip + 1);
			if (!buf[0] || buf[0] == '#') continue;
			char verb[32];
			int off = 0;
			if (sscanf(buf, "%31s%n", verb, &off) != 1) continue;
			while (buf[off] == ' ' || buf[off] == '\t') off++; /* the rest without its separator */
			const char *rest = buf + off;
			bool setup = !strcmp(verb, "new") || !strcmp(verb, "color") || !strcmp(verb, "size");
			if (setup) { /* not a step: it prepares the document the measured lines run on */
				if (!setup_verb(s, verb, rest)) { snprintf(r->error, sizeof r->error, "line %d: bad arguments for %s", line, verb); return false; }
				settle(s); /* the document's first composite is setup, not the first step's work */
				trace_frame_end();
				continue;
			}
			if (nsteps >= BENCH_MAX_STEPS) { snprintf(r->error, sizeof r->error, "line %d: more than %d steps", line, BENCH_MAX_STEPS); return false; }
			trace_frame_end(); /* clear the frame counters: this step owns what follows */
			uint64_t t0 = plat_ticks();
			bool ok = run_step(s, verb, rest, line, r->error, sizeof r->error);
			if (ok) { settle(s); } /* the composite catch-up the step causes */
			uint64_t t1 = plat_ticks();
			trace_frame_end();
			if (!ok) return false;
			BenchStep *st = &r->step[nsteps];
			if (rep == 0) {
				char name[72];
				snprintf(name, sizeof name, "%s%s%s", verb, *rest ? " " : "", rest);
				snprintf(st->name, sizeof st->name, "%s", name);
				take_counters(st);
			}
			st->ms[rep] = trace_ticks_ms((int64_t)(t1 - t0));
			total += st->ms[rep];
			nsteps++;
		}
		r->total_ms[rep] = total;
		if (rep == 0) r->nsteps = nsteps;
		else if (nsteps != r->nsteps) { snprintf(r->error, sizeof r->error, "the steps differ between repetitions (a command's state depends on the run)"); return false; }
		if (nsteps == 0) { snprintf(r->error, sizeof r->error, "the script has no steps (only setup lines)"); return false; }
	}
	return true;
}

bool bench_run_file(Session *s, const wchar_t *path, int reps, BenchResult *r) {
	FILE *f = _wfopen(path, L"rb");
	if (!f) {
		memset(r, 0, sizeof *r);
		snprintf(r->error, sizeof r->error, "could not open the script");
		return false;
	}
	fseek(f, 0, SEEK_END);
	long n = ftell(f);
	fseek(f, 0, SEEK_SET);
	if (n < 0 || n > 4 * 1024 * 1024) { fclose(f); memset(r, 0, sizeof *r); snprintf(r->error, sizeof r->error, "the script is not a reasonable size"); return false; }
	char *text = xmalloc((size_t)n + 1);
	bool ok = fread(text, 1, (size_t)n, f) == (size_t)n;
	fclose(f);
	if (!ok) { xfree(text); memset(r, 0, sizeof *r); snprintf(r->error, sizeof r->error, "could not read the script"); return false; }
	text[n] = 0;
	ok = bench_run(s, text, reps, r);
	xfree(text);
	char label[260];
	plat_utf16_to_utf8(path, label, sizeof label);
	snprintf(r->script, sizeof r->script, "%s", label);
	return ok;
}

/* ---- output ---- */

bool bench_write_json(const BenchResult *r, const wchar_t *path) {
	FILE *f = _wfopen(path, L"wb");
	if (!f) return false;
	PlatMemory mem;
	plat_process_memory(&mem);
	fprintf(f, "{\n  \"script\": \"%s\",\n  \"reps\": %d,\n  \"steps\": [\n", r->script, r->reps);
	for (int i = 0; i < r->nsteps; i++) {
		const BenchStep *st = &r->step[i];
		fprintf(f, "    { \"name\": \"%s\", \"calls\": %lld, \"tiles_composed\": %lld, \"pixels_composed\": %lld, "
			"\"allocs\": %lld, \"alloc_bytes\": %lld, \"ms_p50\": %.3f, \"ms_p95\": %.3f }%s\n",
			st->name, (long long)st->calls, (long long)st->tiles_composed, (long long)st->pixels_composed,
			(long long)st->allocs, (long long)st->alloc_bytes, bench_pct(st->ms, r->reps, 50), bench_pct(st->ms, r->reps, 95),
			i + 1 < r->nsteps ? "," : "");
	}
	fprintf(f, "  ],\n  \"total\": { \"ms_p50\": %.3f, \"ms_p95\": %.3f },\n"
		"  \"process_private_bytes\": %llu, \"peak_private_bytes\": %llu\n}\n",
		bench_pct(r->total_ms, r->reps, 50), bench_pct(r->total_ms, r->reps, 95),
		(unsigned long long)mem.private_bytes, (unsigned long long)mem.peak_private_bytes);
	return fclose(f) == 0;
}

#define BENCH_BASE_MAX 128

int bench_check_baseline(const BenchResult *r, const wchar_t *path, char *report, size_t cap) {
	FILE *f = _wfopen(path, L"rb");
	if (!f) {
		snprintf(report, cap, "bench: could not open the baseline");
		return 1;
	}
	char names[BENCH_BASE_MAX][72];
	long long tiles[BENCH_BASE_MAX], allocs[BENCH_BASE_MAX];
	int nb = 0;
	char line[256];
	while (nb < BENCH_BASE_MAX && fgets(line, sizeof line, f)) {
		long long t, a;
		int off = 0;
		/* "<tiles> <allocs> <step name>": step names contain spaces */
		if (line[0] == '#' || sscanf(line, " %lld %lld %n", &t, &a, &off) != 2) continue;
		size_t l = strlen(line + off);
		memmove(line, line + off, l + 1);
		while (l && (line[l - 1] == '\n' || line[l - 1] == '\r' || line[l - 1] == ' ' || line[l - 1] == '\t')) line[--l] = 0;
		if (!l) continue;
		snprintf(names[nb], sizeof names[nb], "%s", line);
		tiles[nb] = t;
		allocs[nb] = a;
		nb++;
	}
	fclose(f);
	int regressions = 0;
	size_t used = 0;
	report[0] = 0;
	/* compared line by line, in the script's order: a step that moved or appeared is NEW, a line the
	 * script no longer has is STALE, and both need an explicit edit of the file */
	int n = imax(r->nsteps, nb);
	for (int i = 0; i < n; i++) {
		char line_name[80];
		long long base_t = 0, base_a = 0;
		int wrote = 0;
		size_t left = used < cap ? cap - used : 0;
		if (i >= r->nsteps) {
			snprintf(line_name, sizeof line_name, "%s", names[i]);
			wrote = snprintf(report + used, left, "bench: STALE %s  (the script no longer has this step)\n", line_name);
			regressions++;
		} else if (i >= nb || strcmp(names[i], r->step[i].name) != 0) {
			wrote = snprintf(report + used, left, "bench: NEW %s  tiles %lld  allocs %lld  (add a baseline line)\n",
				r->step[i].name, (long long)r->step[i].tiles_composed, (long long)r->step[i].allocs);
			regressions++;
		} else {
			const BenchStep *st = &r->step[i];
			base_t = tiles[i];
			base_a = allocs[i];
			if (st->tiles_composed > base_t || st->allocs > base_a) {
				wrote = snprintf(report + used, left, "bench: WORSE %s  tiles %lld -> %lld  allocs %lld -> %lld\n",
					st->name, base_t, (long long)st->tiles_composed, base_a, (long long)st->allocs);
				regressions++;
			} else if (st->tiles_composed < base_t || st->allocs < base_a) {
				wrote = snprintf(report + used, left, "bench: better %s  tiles %lld -> %lld  allocs %lld -> %lld  (tighten its line)\n",
					st->name, base_t, (long long)st->tiles_composed, base_a, (long long)st->allocs);
			}
		}
		if (wrote > 0 && left > 0) used += (size_t)imin(wrote, (int)(cap - used - 1));
	}
	if (!report[0]) snprintf(report, cap, "bench: baseline matches (%d step(s))", r->nsteps);
	return regressions;
}

static bool headless_line(Session *s, const char *verb, const char *rest, int line, char *err, size_t cap) {
	if (!strcmp(verb, "cmd")) {
		char id[96];
		if (sscanf(rest, " %95s", id) != 1) return fail(err, cap, line, "cmd needs a command id");
		if (!cmd_find(id) || !cmd_enabled(s, id) || !cmd_run(s, id)) return fail(err, cap, line, "command failed");
		return true;
	}
	if (!strcmp(verb, "quick")) {
		double x0, y0, x1, y1;
		float sz = 0;
		if (sscanf(rest, " %lf %lf %lf %lf %f", &x0, &y0, &x1, &y1, &sz) < 4) return fail(err, cap, line, "quick needs x0 y0 x1 y1");
		if (sz > 0) s->quick_size = sz;
		session_set_tool(s, TOOL_QUICK_SELECT);
		tool_down(s, x0, y0, 1.0f, 0);
		for (int i = 1; i <= 8; i++) tool_move(s, x0 + (x1 - x0) * i / 8.0, y0 + (y1 - y0) * i / 8.0, 1.0f, 0);
		tool_up(s, x1, y1, 0);
		return true;
	}
	if (!strcmp(verb, "save")) {
		char p8[512] = "";
		if (sscanf(rest, " %511[^\r\n]", p8) != 1) return fail(err, cap, line, "save needs a path");
		wchar_t wp[520];
		mbstowcs(wp, p8, 519);
		wp[519] = 0;
		if (!session_save_path(s, wp)) return fail(err, cap, line, "save failed");
		return true;
	}
	if (setup_verb(s, verb, rest) || stroke_verb(s, verb, rest)) return true;
	if (cmd_find(verb)) {
		if (!cmd_enabled(s, verb) || !cmd_run(s, verb)) return fail(err, cap, line, "command failed");
		return true;
	}
	return fail(err, cap, line, "unknown verb or command");
}

bool headless_run_file(Session *s, const wchar_t *script, const wchar_t *doc_path, const wchar_t *out_path, char *err, size_t cap) {
	if (err && cap) err[0] = 0;
	if (doc_path && doc_path[0] && !session_open_path(s, doc_path)) {
		if (err && cap) snprintf(err, cap, "could not open document");
		return false;
	}
	FILE *f = _wfopen(script, L"rb");
	if (!f) {
		if (err && cap) snprintf(err, cap, "could not read script");
		return false;
	}
	fseek(f, 0, SEEK_END);
	long n = ftell(f);
	fseek(f, 0, SEEK_SET);
	if (n < 0 || n > 4 * 1024 * 1024) { fclose(f); if (err && cap) snprintf(err, cap, "script too large"); return false; }
	char *text = xmalloc((size_t)n + 1);
	bool rd_ok = fread(text, 1, (size_t)n, f) == (size_t)n;
	fclose(f);
	if (!rd_ok) { xfree(text); if (err && cap) snprintf(err, cap, "could not read script"); return false; }
	text[n] = 0;
	bool ok = true;
	int line = 0;
	const char *p = text;
	while (*p && ok) {
		const char *e = strchr(p, '\n');
		size_t len = e ? (size_t)(e - p) : strlen(p);
		char buf[512];
		if (len >= sizeof buf) len = sizeof buf - 1;
		memcpy(buf, p, len);
		buf[len] = 0;
		p = e ? e + 1 : p + strlen(p);
		line++;
		const char *q = buf;
		while (*q == ' ' || *q == '\t' || *q == '\r') q++;
		if (!*q || *q == '#') continue;
		char verb[96] = "";
		int off = 0;
		sscanf(q, "%95s%n", verb, &off);
		if (!headless_line(s, verb, q + off, line, err, cap)) ok = false;
	}
	xfree(text);
	const wchar_t *save_to = out_path; /* only --out saves: the input stays as it was */
	if (ok && save_to && save_to[0] && s->doc) {
		if (!session_save_path(s, save_to)) {
			if (err && cap) snprintf(err, cap, "could not save document");
			ok = false;
		}
	}
	return ok;
}
