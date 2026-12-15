/* Gate: randomised differential cache fuzzer + shrinking + date-sliced long sweeps + 3 properties
 * (M0 P0.4, PhotoCraft crates/testkit/src/sweep.rs).
 *
 * Usage:
 *   test_cache_fuzz.exe                          (default: today's UTC sweep slice + 3 properties)
 *   CPHOTO_FULL_SWEEP=1 test_cache_fuzz.exe      (run all long-set seeds)
 *   CPHOTO_SWEEP_PART=<n> test_cache_fuzz.exe    (replay slice n)
 *   test_cache_fuzz.exe --seeds N --steps M [--seed S] [--layers L] */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "io.h"
#include "job.h"
#include "plat.h"
#include "filters.h"
#include "trace/trace.h"
#include "compose_ref.h"
#include "fixture_large.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef enum {
	ACT_BRUSH, ACT_ERASER, ACT_MOVE, ACT_HIDE_SHOW, ACT_OPACITY, ACT_BLEND,
	ACT_MASK, ACT_CLIP, ACT_REORDER, ACT_GROUP, ACT_DUP_DEL, ACT_ADJUST,
	ACT_UNDO, ACT_REDO, ACT_ZOOM, ACT_PAN, ACT_FILTER, ACT_COUNT
} ActKind;

static const char *ACT_NAMES[ACT_COUNT] = {
	"brush", "eraser", "move", "hide_show", "opacity", "blend",
	"mask", "clip", "reorder", "group", "dup_del", "adjust",
	"undo", "redo", "zoom", "pan", "filter"
};

typedef struct {
	ActKind kind;
	uint32_t layer_pick;
	int x0, y0, x1, y1;
	int steps;
	uint32_t val;
	int sleep_ms;
} FuzzStep;

/* ---- PhotoCraft sweep.rs port ---- */

typedef struct { uint64_t part, parts; } Sweep;

static uint64_t sweep_mix(uint64_t x) {
	x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
	x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
	return x ^ (x >> 31);
}

static Sweep sweep_new(uint64_t parts) {
	const char *full = getenv("CPHOTO_FULL_SWEEP");
	if (full && strcmp(full, "1") == 0) {
		printf("test_cache_fuzz: full sweep (CPHOTO_FULL_SWEEP=1)\n");
		return (Sweep){ 0, 1 };
	}
	if (parts < 1) parts = 1;
	uint64_t part = 0;
	const char *env = getenv("CPHOTO_SWEEP_PART");
	if (env && env[0]) {
		part = (uint64_t)strtoull(env, NULL, 10) % parts;
	} else {
		time_t now = time(NULL);
		part = (now > 0 ? (uint64_t)now / 86400ULL : 0ULL) % parts;
	}
	printf("test_cache_fuzz: sweep part %llu of %llu (replay: CPHOTO_SWEEP_PART=%llu, all: CPHOTO_FULL_SWEEP=1)\n",
		(unsigned long long)part, (unsigned long long)parts, (unsigned long long)part);
	return (Sweep){ part, parts };
}

static bool sweep_includes(Sweep sw, uint64_t i) {
	return sw.parts == 1 || (sweep_mix(i) % sw.parts) == sw.part;
}

/* ---- RNG & document hash ---- */

static uint32_t rng_next(uint32_t *st) {
	uint32_t x = *st;
	x ^= x << 13; x ^= x >> 17; x ^= x << 5;
	*st = x;
	return x;
}

static uint64_t hash_bytes(uint64_t h, const void *p, size_t n) {
	const uint8_t *b = (const uint8_t *)p;
	for (size_t i = 0; i < n; i++) { h ^= b[i]; h *= 1099511628211ULL; }
	return h;
}

static uint64_t hash_surface(uint64_t h, const Surface *s, int w, int ht, bool mask) {
	h = hash_bytes(h, &s->fmt, sizeof s->fmt);
	h = hash_bytes(h, s->def, sizeof s->def);
	Rect r = rect_make(0, 0, w, ht);
	size_t n = (size_t)w * ht;
	if (mask) {
		float *buf = pc_alloc(n * sizeof(float), MEM_SCRATCH);
		surface_read_mask_region(s, r, buf);
		h = hash_bytes(h, buf, n * sizeof(float));
		pc_free(buf);
	} else {
		float *buf = pc_alloc(n * 4 * sizeof(float), MEM_SCRATCH);
		surface_read_rgba_region(s, r, buf);
		h = hash_bytes(h, buf, n * 4 * sizeof(float));
		pc_free(buf);
	}
	return h;
}

static uint64_t doc_hash(const Document *d) {
	uint64_t h = 14695981039346656037ULL;
	h = hash_bytes(h, &d->w, sizeof d->w);
	h = hash_bytes(h, &d->h, sizeof d->h);
	h = hash_bytes(h, &d->nlayers, sizeof d->nlayers);
	if (d->has_selection) h = hash_surface(h, &d->selection, d->w, d->h, true);
	for (int i = 0; i < d->nlayers; i++) {
		const Layer *l = d->layers[i];
		h = hash_bytes(h, &l->id, sizeof l->id);
		h = hash_bytes(h, &l->visible, sizeof l->visible);
		h = hash_bytes(h, &l->blend, sizeof l->blend);
		h = hash_bytes(h, &l->opacity, sizeof l->opacity);
		h = hash_bytes(h, &l->fill_opacity, sizeof l->fill_opacity);
		h = hash_bytes(h, &l->clipped, sizeof l->clipped);
		h = hash_bytes(h, &l->parent_id, sizeof l->parent_id);
		h = hash_surface(h, &l->pixels, d->w, d->h, false);
		if (l->has_mask) h = hash_surface(h, &l->mask, d->w, d->h, true);
	}
	return h;
}

/* ---- Differential check against compose_ref_region (levels 0 and 1) ---- */

static long long verify_cache_vs_ref(Session *s) {
	cache_async_wait(&s->cache);
	while (!rect_is_empty(cache_update(&s->cache, s->doc))) {}
	cache_refine_all(&s->cache, s->doc);
	const Document *d = s->doc;
	int w = d->w, h = d->h;
	float *buf = pc_alloc((size_t)w * h * 4 * sizeof(float), MEM_SCRATCH);
	uint8_t *ref0 = pc_alloc((size_t)w * h * 4, MEM_SCRATCH);
	compose_ref_region(d, rect_make(0, 0, w, h), 0, buf);
	compose_store_premul_rgba8(ref0, w, 0, 0, w, h, buf);

	long long diff = 0;
	if (s->cache.lvl[0]) {
		size_t n = (size_t)w * h * 4;
		for (size_t i = 0; i < n; i++)
			if (abs((int)s->cache.lvl[0][i] - (int)ref0[i]) > 1) diff++;
	}
	if (s->cache.levels > 1 && s->cache.lvl[1]) {
		int w1 = s->cache.lw[1], h1 = s->cache.lh[1];
		for (int y = 0; y < h1; y++) {
			int y0 = y * 2, y1 = imin(y0 + 1, h - 1);
			for (int x = 0; x < w1; x++) {
				int x0 = x * 2, x1 = imin(x0 + 1, w - 1);
				const uint8_t *a = ref0 + ((size_t)y0 * w + x0) * 4;
				const uint8_t *b = ref0 + ((size_t)y0 * w + x1) * 4;
				const uint8_t *c = ref0 + ((size_t)y1 * w + x0) * 4;
				const uint8_t *e = ref0 + ((size_t)y1 * w + x1) * 4;
				const uint8_t *got = s->cache.lvl[1] + ((size_t)y * w1 + x) * 4;
				for (int ch = 0; ch < 4; ch++) {
					int exp = (a[ch] + b[ch] + c[ch] + e[ch] + 2) >> 2;
					if (abs((int)got[ch] - exp) > 2) diff++;
				}
			}
		}
	}
	pc_free(ref0);
	pc_free(buf);
	return diff;
}

/* ---- Step generation and execution ---- */

static FuzzStep gen_step(uint32_t *rng, int w, int h) {
	FuzzStep st;
	memset(&st, 0, sizeof st);
	st.kind = (ActKind)(rng_next(rng) % ACT_COUNT);
	st.layer_pick = rng_next(rng);
	st.x0 = (int)(rng_next(rng) % (uint32_t)w);
	st.y0 = (int)(rng_next(rng) % (uint32_t)h);
	st.x1 = (int)(rng_next(rng) % (uint32_t)w);
	st.y1 = (int)(rng_next(rng) % (uint32_t)h);
	st.steps = 1 + (int)(rng_next(rng) % 4);
	st.val = rng_next(rng);
	st.sleep_ms = (int)(rng_next(rng) % 12); /* 0..11 ms async worker window */
	return st;
}

static int pick_layer(const Document *d, uint32_t pick, bool raster_only) {
	if (d->nlayers <= 1) return 0;
	int start = 1 + (int)(pick % (uint32_t)(d->nlayers - 1));
	if (!raster_only) return start;
	for (int k = 0; k < d->nlayers - 1; k++) {
		int i = 1 + (start - 1 + k) % (d->nlayers - 1);
		const Layer *l = d->layers[i];
		if (l->kind == LAYER_RASTER && !l->locks.pixels && !l->locks.all) return i;
	}
	return 0;
}

static void exec_step(Session *s, const FuzzStep *st) {
	Document *d = s->doc;
	int li = pick_layer(d, st->layer_pick, st->kind == ACT_BRUSH || st->kind == ACT_ERASER || st->kind == ACT_FILTER);
	d->active = li;
	layer_select(s, li);
	switch (st->kind) {
	case ACT_BRUSH: case ACT_ERASER:
		session_set_tool(s, st->kind == ACT_BRUSH ? TOOL_BRUSH : TOOL_ERASER);
		s->brush.size = 18.0f;
		s->fg[0] = (st->val & 255) / 255.0f;
		s->fg[1] = ((st->val >> 8) & 255) / 255.0f;
		s->fg[2] = ((st->val >> 16) & 255) / 255.0f;
		s->fg[3] = 1.0f;
		tool_down(s, st->x0, st->y0, 1.0f, 0);
		for (int k = 1; k <= st->steps; k++) {
			double t = (double)k / st->steps;
			tool_move(s, st->x0 + (st->x1 - st->x0) * t, st->y0 + (st->y1 - st->y0) * t, 1.0f, 0);
			cache_update(&s->cache, s->doc);
		}
		tool_up(s, st->x1, st->y1, 0);
		break;
	case ACT_MOVE:
		s->move_auto_select = false;
		session_set_tool(s, TOOL_MOVE);
		tool_down(s, st->x0, st->y0, 1.0f, 0);
		for (int k = 1; k <= st->steps; k++) {
			double t = (double)k / st->steps;
			tool_move(s, st->x0 + (st->x1 - st->x0) * t * 0.25, st->y0 + (st->y1 - st->y0) * t * 0.25, 1.0f, 0);
			cache_update(&s->cache, s->doc);
		}
		tool_up(s, st->x0 + (st->x1 - st->x0) * 0.25, st->y0 + (st->y1 - st->y0) * 0.25, 0);
		break;
	case ACT_HIDE_SHOW:
		layer_set_visible(s, li, !d->layers[li]->visible);
		break;
	case ACT_OPACITY:
		layer_set_opacity(s, li, 0.2f + 0.8f * ((st->val & 255) / 255.0f), true);
		break;
	case ACT_BLEND: {
		static const BlendMode ms[] = { BLEND_NORMAL, BLEND_MULTIPLY, BLEND_SCREEN, BLEND_OVERLAY, BLEND_DIFFERENCE };
		layer_set_blend(s, li, ms[st->val % 5]);
		break;
	}
	case ACT_MASK:
		if (!d->layers[li]->has_mask) layer_add_mask(s, (st->val & 1) != 0);
		else cmd_run(s, "layer.mask.toggle");
		s->mask_edit = false;
		break;
	case ACT_CLIP:
		cmd_run(s, "layer.clippingMask");
		break;
	case ACT_REORDER:
		cmd_run(s, (st->val & 1) ? "layer.bringForward" : "layer.sendBackward");
		break;
	case ACT_GROUP:
		if (d->layers[li]->kind == LAYER_GROUP) cmd_run(s, "layer.ungroup");
		else if (li + 1 < d->nlayers && d->layers[li]->parent_id == d->layers[li + 1]->parent_id) {
			layer_select(s, li);
			layer_select_toggle(s, li + 1);
			layer_group_selected(s);
		}
		break;
	case ACT_DUP_DEL:
		if ((st->val & 1) || d->nlayers <= 4) cmd_run(s, "layer.duplicate");
		else cmd_run(s, "layer.delete");
		break;
	case ACT_ADJUST:
		if (d->layers[li]->kind == LAYER_ADJUSTMENT && d->nlayers > 4) cmd_run(s, "layer.delete");
		else layer_new_adjustment(s, (st->val & 1) ? ADJ_INVERT : ADJ_DESATURATE);
		break;
	case ACT_UNDO:
		cmd_run(s, "edit.undo");
		break;
	case ACT_REDO:
		cmd_run(s, "edit.redo");
		break;
	case ACT_ZOOM:
		s->cache.preview_level = (int)(st->val % (uint32_t)imin(3, s->cache.levels));
		break;
	case ACT_PAN: {
		int vw = imin(d->w, 256), vh = imin(d->h, 256);
		int ox = st->x0 % imax(1, d->w - vw + 1), oy = st->y0 % imax(1, d->h - vh + 1);
		s->cache.view_rect = rect_make(ox, oy, ox + vw, oy + vh);
		break;
	}
	case ACT_FILTER: {
		FilterExParams ep;
		filter_ex_defaults(FILTER_GAUSSIAN_BLUR, &ep);
		ep.base.radius = 2.0f;
		char err[64] = { 0 };
		engine_filter_apply(s, &ep, true, err, sizeof err);
		break;
	}
	default: break;
	}
	cache_update(&s->cache, s->doc);
	if (st->sleep_ms > 0) {
		cache_async_kick(&s->cache, s->doc);
		plat_sleep((uint32_t)st->sleep_ms);
	}
}

static bool replay_fails(int w, int h, int nlayers, uint32_t doc_seed, const FuzzStep *seq, int nsteps, int check_every) {
	Session s;
	session_init(&s, (Services){ .rasterize_text = fix_rasterize_text });
	fixture_build_mixed(&s, w, h, nlayers, doc_seed);
	s.cache.progressive = true;
	while (!rect_is_empty(cache_update(&s.cache, s.doc))) {}
	cache_refine_all(&s.cache, s.doc);
	bool failed = false;
	for (int i = 0; i < nsteps; i++) {
		exec_step(&s, &seq[i]);
		if (check_every > 0 && ((i + 1) % check_every == 0 || i + 1 == nsteps)) {
			if (verify_cache_vs_ref(&s) > 0) { failed = true; break; }
		}
	}
	cache_async_wait(&s.cache);
	session_close_document(&s);
	return failed;
}

static void shrink_and_report(int w, int h, int nlayers, uint32_t doc_seed, FuzzStep *seq, int nsteps) {
	FuzzStep cur[256], tmp[256];
	int n = nsteps > 256 ? 256 : nsteps;
	memcpy(cur, seq, (size_t)n * sizeof(FuzzStep));
	/* 1. Binary drop halves */
	for (int chunk = n / 2; chunk >= 1; chunk /= 2) {
		for (int pos = 0; pos < n; ) {
			int end = imin(pos + chunk, n);
			int m = n - (end - pos);
			if (m <= 0) break;
			memcpy(tmp, cur, (size_t)pos * sizeof(FuzzStep));
			memcpy(tmp + pos, cur + end, (size_t)(n - end) * sizeof(FuzzStep));
			if (replay_fails(w, h, nlayers, doc_seed, tmp, m, m)) {
				memcpy(cur, tmp, (size_t)m * sizeof(FuzzStep));
				n = m;
			} else {
				pos += chunk;
			}
		}
	}
	/* 2. Simplify drag steps */
	for (int i = 0; i < n; i++) {
		if (cur[i].steps > 1) {
			FuzzStep saved = cur[i];
			cur[i].steps = 1;
			if (!replay_fails(w, h, nlayers, doc_seed, cur, n, n)) cur[i] = saved;
		}
	}
	printf("  SHRUNK REPRO (%d -> %d steps, doc_seed=0x%08x, %dx%d, %d layers):\n", nsteps, n, doc_seed, w, h, nlayers);
	for (int i = 0; i < n; i++)
		printf("    [%d] %-10s pick=%u (%d,%d)->(%d,%d) steps=%d val=%u sleep=%dms\n",
			i, ACT_NAMES[cur[i].kind], cur[i].layer_pick, cur[i].x0, cur[i].y0, cur[i].x1, cur[i].y1, cur[i].steps, cur[i].val, cur[i].sleep_ms);
}

/* ---- Three cheaper properties (run on every gate run) ---- */

static int check_properties(void) {
	int fail = 0;
	/* Property 1: .pcc round-trip composite equality.
	 * Session holds 50 history Documents (~316 KB), so keep them on the heap: the stack
	 * cannot hold two Sessions plus lz4_compress's 64 KB table. */
	{
		Session *s1 = xcalloc(1, sizeof *s1), *s2 = xcalloc(1, sizeof *s2);
		session_init(s1, (Services){ .rasterize_text = fix_rasterize_text });
		fixture_build_mixed(s1, 256, 256, 32, 0x70ccu);
		while (!rect_is_empty(cache_update(&s1->cache, s1->doc))) {}
		cache_refine_all(&s1->cache, s1->doc);
		bool saved = session_save_path(s1, L"obj\\fuzz_rt.pcc");
		session_init(s2, (Services){ .rasterize_text = fix_rasterize_text });
		bool loaded = saved && session_open_path(s2, L"obj\\fuzz_rt.pcc");
		long long diff = -1;
		if (loaded) {
			while (!rect_is_empty(cache_update(&s2->cache, s2->doc))) {}
			cache_refine_all(&s2->cache, s2->doc);
			diff = 0;
			size_t n = (size_t)s1->doc->w * s1->doc->h * 4;
			for (size_t i = 0; i < n; i++)
				if (abs((int)s1->cache.lvl[0][i] - (int)s2->cache.lvl[0][i]) > 0) diff++;
		}
		printf("  %-58s %s\n", "property: .pcc round-trip composite equality", (loaded && diff == 0) ? "ok" : "FAIL");
		if (!loaded || diff != 0) fail++;
		session_close_document(s1);
		session_close_document(s2);
		xfree(s1); xfree(s2);
	}
	/* Property 2: undo restores document hash */
	{
		Session *s = xcalloc(1, sizeof *s);
		session_init(s, (Services){ .rasterize_text = fix_rasterize_text });
		fixture_build_mixed(s, 256, 256, 24, 0x09d0u);
		bool ok = true;
		ActKind acts[] = { ACT_BRUSH, ACT_OPACITY, ACT_BLEND, ACT_HIDE_SHOW, ACT_DUP_DEL, ACT_ADJUST, ACT_MOVE, ACT_FILTER };
		uint32_t rng = 0x12345u;
		for (int i = 0; i < 8; i++) {
			uint64_t h0 = doc_hash(s->doc);
			FuzzStep st = gen_step(&rng, 256, 256);
			st.kind = acts[i];
			st.sleep_ms = 0;
			exec_step(s, &st);
			cmd_run(s, "edit.undo");
			if (doc_hash(s->doc) != h0) { printf("    undo mismatch on %s\n", ACT_NAMES[acts[i]]); ok = false; }
		}
		printf("  %-58s %s\n", "property: undo restores document hash (8 actions)", ok ? "ok" : "FAIL");
		if (!ok) fail++;
		session_close_document(s);
		xfree(s);
	}
	/* Property 3: tile-parallel equals serial */
	{
		Session *sp = xcalloc(1, sizeof *sp), *ss = xcalloc(1, sizeof *ss);
		session_init(sp, (Services){ .rasterize_text = fix_rasterize_text });
		session_init(ss, (Services){ .rasterize_text = fix_rasterize_text });
		fixture_build_mixed(sp, 512, 512, 48, 0x5e71a1u);
		fixture_build_mixed(ss, 512, 512, 48, 0x5e71a1u);
		par_set_serial(false);
		while (!rect_is_empty(cache_update(&sp->cache, sp->doc))) {}
		cache_refine_all(&sp->cache, sp->doc);
		FilterExParams ep;
		filter_ex_defaults(FILTER_GAUSSIAN_BLUR, &ep);
		ep.base.radius = 4.0f;
		char err[64] = { 0 };
		int li = pick_layer(sp->doc, 7, true);
		sp->doc->active = li; ss->doc->active = li;
		engine_filter_apply(sp, &ep, true, err, sizeof err);
		while (!rect_is_empty(cache_update(&sp->cache, sp->doc))) {}

		par_set_serial(true);
		while (!rect_is_empty(cache_update(&ss->cache, ss->doc))) {}
		cache_refine_all(&ss->cache, ss->doc);
		engine_filter_apply(ss, &ep, true, err, sizeof err);
		while (!rect_is_empty(cache_update(&ss->cache, ss->doc))) {}
		par_set_serial(false);

		long long diff = 0;
		size_t n = (size_t)sp->doc->w * sp->doc->h * 4;
		for (size_t i = 0; i < n; i++)
			if (sp->cache.lvl[0][i] != ss->cache.lvl[0][i]) diff++;
		printf("  %-58s %s\n", "property: tile-parallel compose + blur equals serial", diff == 0 ? "ok" : "FAIL");
		if (diff != 0) fail++;
		session_close_document(sp);
		session_close_document(ss);
		xfree(sp); xfree(ss);
	}
	return fail;
}

int main(int argc, char **argv) {
	int nseeds = 8, nsteps = 20, force_seed = -1, force_layers = 0;
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--seeds") && i + 1 < argc) nseeds = atoi(argv[++i]);
		else if (!strcmp(argv[i], "--steps") && i + 1 < argc) nsteps = atoi(argv[++i]);
		else if (!strcmp(argv[i], "--seed") && i + 1 < argc) force_seed = atoi(argv[++i]);
		else if (!strcmp(argv[i], "--layers") && i + 1 < argc) force_layers = atoi(argv[++i]);
	}
	par_init(); io_init(); trace_init();
	printf("test_cache_fuzz: differential cache fuzzer & properties\n");
	int fail = check_properties();

	/* Fixed shrunk regression (2026-11-21): adjust + move during edit_active left stale TREE_TILE_CHUNK above edit_lo. */
	{
		FuzzStep reg[2] = {
			{ ACT_ADJUST, 131770203u, 163, 175, 137, 464, 1, 4040382377u, 2 },
			{ ACT_MOVE,  1778750800u, 231, 241,  45, 375, 1, 1544958270u, 2 },
		};
		bool bad = replay_fails(256, 512, 200, 0xc1002bdeu, reg, 2, 2);
		printf("  %-58s %s\n", "regression: adjust + move chunk invalidation (2 steps)", bad ? "FAIL" : "ok");
		if (bad) fail++;
	}

	/* C0 gate: with all manual invalidation disabled, identity validation alone keeps 0 stale bytes. */
	{
		FuzzStep seq[24];
		uint32_t rng = 0xC01DE001u;
		for (int k = 0; k < 20; k++) seq[k] = gen_step(&rng, 256, 512);
		cache_set_skip_manual_inval(true);
		bool bad = replay_fails(256, 512, 200, 0xC01DE001u, seq, 20, 5);
		cache_set_skip_manual_inval(false);
		printf("  %-58s %s\n", "C0: identity check with manual invalidation disabled", bad ? "FAIL" : "ok");
		if (bad) {
			cache_set_skip_manual_inval(true);
			shrink_and_report(256, 512, 200, 0xC01DE001u, seq, 20);
			cache_set_skip_manual_inval(false);
			fail++;
		}
	}

	Sweep sw = (force_seed >= 0 || argc > 1) ? (Sweep){ 0, 1 } : sweep_new(4);
	int ran = 0;
	for (int s_idx = 0; s_idx < nseeds; s_idx++) {
		if (force_seed >= 0 && s_idx != 0) break;
		if (force_seed < 0 && !sweep_includes(sw, (uint64_t)s_idx)) continue;
		uint32_t seed = force_seed >= 0 ? (uint32_t)force_seed : (uint32_t)(0xC0FFEE00u + s_idx * 7919u);
		/* Seed 0 (or every 4th) uses the full 1200-layer fixture; others use 200 layers (>128 chunk threshold). */
		int nlayers = force_layers > 0 ? force_layers : ((s_idx % 4 == 0) ? 1200 : 200);
		int w = 256, h = 512;
		FuzzStep seq[256];
		int steps = nsteps > 256 ? 256 : nsteps;
		uint32_t rng = seed;
		for (int k = 0; k < steps; k++) seq[k] = gen_step(&rng, w, h);
		bool bad = replay_fails(w, h, nlayers, seed, seq, steps, 5);
		printf("  seed 0x%08x (%d layers, %d steps)%*s %s\n", seed, nlayers, steps, 24, "", bad ? "FAIL" : "ok");
		if (bad) {
			shrink_and_report(w, h, nlayers, seed, seq, steps);
			fail++;
		}
		ran++;
	}
	printf("test_cache_fuzz: %s (%d seed(s) run)\n", fail ? "FAILED" : "OK", ran);
	return fail ? 1 : 0;
}
