/* Gate: the scratch disk. The same document is built twice through
 * the real commands, first with every tile in memory, then with a tile budget a third of its size:
 *
 *   identical   the composite after building, after a stroke on a spilled layer, and after undo is
 *               byte for byte the composite of the in-memory run
 *   budget      resident tile bytes never exceed the hard ceiling (budget + 25%, where every
 *               allocating thread helps) plus the tiles pinned by the workers at that moment
 *   exercised   tiles were evicted, read back, and the in-memory run really was over 3x the budget
 *   failure     a scratch folder that cannot be created is refused with a reason, nothing spills
 *
 * Self-check (docs/RULES.md 6): the budget check must fail on the in-memory run, and the
 * comparison must fail on a composite with one byte changed. Content is gradients with dither
 * at 60% opacity, so every tile differs and every layer shows (docs/RULES.md 3.3). */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "filters.h"
#include "spill.h"
#include "plat.h"
#include "trace/trace.h"
#include <stdio.h>
#include <string.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#define W 2048
#define H 2048
#define LAYERS 9
#define BUDGET (48ll << 20)  /* 9 layers x 16 MB = 144 MB of tiles, 3x the budget, plus history */

static int g_fail;

static void check(bool ok, const char *what) {
	printf("  %-74s %s\n", what, ok ? "ok" : "FAIL");
	if (!ok) g_fail++;
}

static void settle(Session *s) {
	cache_invalidate_all(&s->cache);
	while (!rect_is_empty(cache_update(&s->cache, s->doc))) {}
}

static uint8_t *snapshot(Session *s) {
	settle(s);
	size_t n = (size_t)W * H * 4;
	uint8_t *p = xmalloc(n);
	memcpy(p, s->cache.lvl[0], n);
	return p;
}

/* Builds the document and records three composites: built, stroked, undone. */
static void run(uint8_t *out[3]) {
	Session s;
	session_init(&s, (Services){ 0 });
	session_new_document(&s, W, H, 0, "spill");
	s.grad.dither = true;
	for (int n = 0; n < LAYERS; n++) {
		cmd_run(&s, "layer.new");
		layer_set_opacity(&s, s.doc->active, 0.6f, true);
		session_set_tool(&s, TOOL_GRADIENT);
		s.grad.non_destructive = false; /* painted pixels: the tiles this gate spills */
		s.fg[0] = (float)(n % 7) / 7.0f; s.fg[1] = (float)(n % 5) / 5.0f; s.fg[2] = (float)(n % 3) / 3.0f; s.fg[3] = 1;
		double a = n * 0.37;
		tool_down(&s, W / 2.0 - cos(a) * W / 2, H / 2.0 - sin(a) * H / 2, 1.0f, 0);
		tool_up(&s, W / 2.0 + cos(a) * W / 2, H / 2.0 + sin(a) * H / 2, 0);
		if (n % 2) continue;
		FilterExParams noise; /* gradients alone pack so small that they never need the disk */
		filter_ex_defaults(FILTER_ADD_NOISE, &noise);
		engine_filter_apply(&s, &noise, true, NULL, 0);
	}
	out[0] = snapshot(&s);
	/* a stroke on the first layer, whose tiles went to disk long ago in the budgeted run */
	layer_select(&s, 1);
	session_set_tool(&s, TOOL_BRUSH);
	s.fg[0] = 1; s.fg[1] = 0.2f; s.fg[2] = 0.1f;
	tool_down(&s, 100, 100, 1.0f, 0);
	for (int i = 1; i <= 40; i++) tool_move(&s, 100 + i * 45, 100 + i * 40, 1.0f, 0);
	tool_up(&s, 1900, 1700, 0);
	out[1] = snapshot(&s);
	for (int i = 0; i < 3; i++) cmd_run(&s, "edit.undo");
	out[2] = snapshot(&s);
	session_close_document(&s);
}

static bool same(const uint8_t *a, const uint8_t *b) { return memcmp(a, b, (size_t)W * H * 4) == 0; }

/* Hard ceiling plus what the pool may hold pinned at once (a few tiles per worker). */
static bool within_budget(int64_t peak) {
	int64_t slack = (int64_t)par_threads() * 4 * TILE_SIZE * TILE_SIZE * 4;
	return peak <= BUDGET + BUDGET / 4 + slack;
}

int main(void) {
	par_init();
	trace_init();
	printf("test_spill: scratch disk, %dx%d, %d layers, budget %lld MB\n", W, H, LAYERS, BUDGET >> 20);

	check(!spill_configure(L"Q:\\no-such-volume\\cphoto", BUDGET), "a scratch folder that cannot be created is refused");
	SpillStats st;
	spill_stats(&st);
	check(st.last_error[0] != 0 && !st.active, "with a reason, and nothing spills");

	uint8_t *ref[3], *got[3];
	run(ref);
	spill_stats(&st);
	int64_t ref_peak = st.peak_resident;
	check(st.resident == 0, "closing the in-memory document frees every tile");
	check(ref_peak > 3 * BUDGET, "the in-memory run holds over 3x the budget");

	const wchar_t *dir = plat_dir_exists(L"E:\\") ? L"E:\\cphoto-scratch-test" : L".\\obj\\tests";
	CreateDirectoryW(dir, NULL); /* may exist already; spill_configure reports a real failure */
	bool on = spill_configure(dir, BUDGET);
	if (!on) { spill_stats(&st); printf("  scratch: %s\n", st.last_error); }
	check(on, "the scratch file opens");
	spill_reset_peak();
	run(got);
	spill_stats(&st);
	printf("  peak resident %lld MB, %lld evictions, %lld packed in memory (%lld unpacked), %lld disk reloads,\n"
		"  %lld MB written, %lld MB read, %lld helps\n", st.peak_resident >> 20, st.evictions, st.packs, st.unpacks,
		st.reloads, st.written_bytes >> 20, st.read_bytes >> 20, st.waits);
	check(same(ref[0], got[0]), "the built composite is identical to the in-memory run");
	check(same(ref[1], got[1]), "after a stroke on a spilled layer, identical");
	check(same(ref[2], got[2]), "after undo, identical");
	check(within_budget(st.peak_resident), "resident tiles stay within the budget's hard ceiling");
	check(st.evictions > 0 && st.reloads > 0, "tiles went to disk and came back");
	check(st.packs > 0 && st.unpacks > 0, "tiles were packed in memory and unpacked (E2)");
	check(st.failed == 0 && st.last_error[0] == 0, "no read failed and spilling never paused");
	check(st.resident == 0 && st.scratch_used == 0 && st.packed_bytes == 0, "closing the document frees memory and scratch space");

	/* self-check: each check above must be able to fail */
	check(!within_budget(ref_peak), "self-check: the budget check fails on the in-memory run");
	got[0][(size_t)W * H * 2 + 1] ^= 1;
	check(!same(ref[0], got[0]), "self-check: the comparison catches one changed byte");

	for (int i = 0; i < 3; i++) { xfree(ref[i]); xfree(got[i]); }
	if (g_fail) { printf("test_spill: %d failure(s)\n", g_fail); return 1; }
	printf("test_spill: OK\n");
	return 0;
}
