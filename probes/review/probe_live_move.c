/* Review probe (perf/next-engine-steps): Move with retained offsets (CPHOTO_LIVE_MOVE) must give
 * the same pixels as the baking Move. Run once with CPHOTO_LIVE_MOVE=1 and once with =0 and
 * compare the printed hashes; absolute expectations are checked too. */
#define PC_MEM_TAG MEM_MISC
#include "compose.h"
#include "doc.h"
#include "engine.h"
#include "io.h"
#include "ops.h"
#include "plat.h"
#include "trace/trace.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

static int g_fail;
static void check(bool ok, const char *what) {
	printf("  %-70s %s\n", what, ok ? "ok" : "FAIL");
	if (!ok) g_fail++;
}

static uint64_t comp_hash(Session *s, float *px_out, int qx, int qy) {
	Document *d = s->doc;
	float *out = xmalloc((size_t)d->w * d->h * 4u * sizeof(float));
	compose_region(d, doc_bounds(d), out);
	uint64_t h = 1469598103934665603ULL;
	for (size_t i = 0; i < (size_t)d->w * d->h * 4u; i++) {
		int v = (int)(out[i] * 255.0f + 0.5f);
		h = (h ^ (uint64_t)v) * 1099511628211ULL;
	}
	if (px_out) memcpy(px_out, out + ((size_t)qy * d->w + qx) * 4u, 4 * sizeof(float));
	/* also the cache must agree with a fresh composite */
	cache_update(&s->cache, d);
	long long diff = 0;
	for (size_t i = 0; i < (size_t)d->w * d->h; i++) {
		const uint8_t *c = s->cache.lvl[0] + i * 4;
		const float *f = out + i * 4;
		/* lvl0 is over transparent; compare alpha only as a cheap staleness check */
		int a = (int)(f[3] * 255.0f + 0.5f);
		if (abs((int)c[3] - a) > 1) diff++;
	}
	if (diff) printf("    (cache vs fresh: %lld px differ in alpha)\n", diff);
	xfree(out);
	return h;
}

static void new_doc(Session *s) {
	session_init(s, (Services){ 0 });
	session_set_document(s, doc_new(512, 384, MODE_RGB, SAMPLE_U8, NULL, "probe"), "probe");
	Layer l;
	layer_init(&l, s->doc, "box");
	int i = doc_insert_layer(s->doc, s->doc->nlayers, &l);
	float red[4] = { 1, 0, 0, 1 }, green[4] = { 0, 1, 0, 1 };
	surface_fill_rect(&doc_layer_mut(s->doc, i)->pixels, rect_make(40, 40, 120, 100), red);
	surface_fill_rect(&doc_layer_mut(s->doc, i)->pixels, rect_make(60, 60, 70, 70), green);
	layer_init(&l, s->doc, "box2");
	int j = doc_insert_layer(s->doc, s->doc->nlayers, &l);
	float blue[4] = { 0, 0, 1, 1 };
	surface_fill_rect(&doc_layer_mut(s->doc, j)->pixels, rect_make(300, 200, 360, 260), blue);
	s->doc->active = i;
	layer_select(s, i);
	history_push(s, "base");
	session_set_tool(s, TOOL_MOVE);
	s->move_auto_select = false;
	cache_update(&s->cache, s->doc);
}

static void drag(Session *s, int x, int y, int dx, int dy, int mods) {
	tool_down(s, x, y, 1.0f, mods);
	tool_move(s, x + dx / 2, y + dy / 2, 1.0f, mods);
	tool_move(s, x + dx, y + dy, 1.0f, mods);
	tool_up(s, x + dx, y + dy, mods);
}

static bool is_col(const float *p, float r, float g, float b) {
	return p[3] > 0.95f && fabsf(p[0] - r) < 0.05f && fabsf(p[1] - g) < 0.05f && fabsf(p[2] - b) < 0.05f;
}

int main(void) {
	par_init();
	trace_init();
	io_init();
	const char *lm = getenv("CPHOTO_LIVE_MOVE");
	printf("probe_live_move CPHOTO_LIVE_MOVE=%s\n", lm ? lm : "(unset)");
	Session s;
	float p[4];

	/* 1: two drags in a row */
	new_doc(&s);
	drag(&s, 80, 70, 37, 11, 0);
	drag(&s, 120, 80, 5, 3, 0);
	printf("1 two drags: ox %d oy %d hash %016llx\n", doc_active(s.doc)->ox, doc_active(s.doc)->oy, (unsigned long long)comp_hash(&s, p, 40 + 42 + 1, 40 + 14 + 1));
	check(is_col(p, 1, 0, 0), "1 box corner at +42,+14");
	/* undo one, then cancel a drag */
	history_undo(&s);
	comp_hash(&s, p, 40 + 37 + 1, 40 + 11 + 1);
	check(is_col(p, 1, 0, 0), "1 undo: box corner at +37,+11");
	tool_down(&s, 100, 80, 1.0f, 0); tool_move(&s, 150, 90, 1.0f, 0); tool_cancel(&s);
	printf("1 after cancel: ox %d oy %d hash %016llx\n", doc_active(s.doc)->ox, doc_active(s.doc)->oy, (unsigned long long)comp_hash(&s, p, 40 + 37 + 1, 40 + 11 + 1));
	check(is_col(p, 1, 0, 0), "1 cancel: box back at +37,+11");
	session_close_document(&s);

	/* 2: drag, then a selection move of the green square (at its shown place) */
	new_doc(&s);
	drag(&s, 80, 70, 37, 11, 0);
	sel_rect(s.doc, rect_make(60 + 37, 60 + 11, 70 + 37, 70 + 11), SEL_NEW);
	drag(&s, 65 + 37, 65 + 11, 100, 0, 0);
	printf("2 sel move: hash %016llx\n", (unsigned long long)comp_hash(&s, p, 65 + 37 + 100, 65 + 11));
	check(is_col(p, 0, 1, 0), "2 green square moved +100 by the selection move");
	comp_hash(&s, p, 65 + 37, 65 + 11);
	check(p[3] < 0.05f, "2 hole left where the green square was");
	session_close_document(&s);

	/* 3: drag, then Free Transform scale x2 about the layer's shown bounds */
	new_doc(&s);
	drag(&s, 80, 70, 37, 11, 0);
	{
		Rect b = engine_transform_bounds(s.doc, doc_active(s.doc));
		printf("3 bounds after drag: %d %d %d %d\n", b.x0, b.y0, b.x1, b.y1);
		check(b.x0 == 77 && b.y0 == 51, "3 transform bounds follow the move");
		double src[4] = { b.x0, b.y0, b.x1, b.y1 };
		double q[4][2] = { { b.x0, b.y0 }, { b.x0 + 2 * (b.x1 - b.x0), b.y0 }, { b.x0 + 2 * (b.x1 - b.x0), b.y0 + 2 * (b.y1 - b.y0) }, { b.x0, b.y0 + 2 * (b.y1 - b.y0) } };
		engine_transform_apply_quad(&s, src, q, INTERP_NEAREST, "Free Transform");
	}
	printf("3 transform: hash %016llx\n", (unsigned long long)comp_hash(&s, p, 77 + 2 * 20 + 5, 51 + 2 * 20 + 5));
	check(is_col(p, 0, 1, 0), "3 green square scaled about the shown bounds");
	session_close_document(&s);

	/* 4: two layers selected, two drags */
	new_doc(&s);
	layer_select_toggle(&s, 2);
	drag(&s, 80, 70, 20, 10, 0);
	drag(&s, 80, 70, 20, 10, 0);
	printf("4 set twice: ox %d/%d hash %016llx\n", s.doc->layers[1]->ox, s.doc->layers[2]->ox, (unsigned long long)comp_hash(&s, p, 300 + 40 + 1, 200 + 20 + 1));
	check(is_col(p, 0, 0, 1), "4 blue box at +40,+20");
	session_close_document(&s);

	/* 5: drag, brush stroke at the shown place, magic wand at the shown place */
	new_doc(&s);
	drag(&s, 80, 70, 37, 11, 0);
	session_set_tool(&s, TOOL_WAND);
	tool_down(&s, 65 + 37, 65 + 11, 1.0f, 0); tool_up(&s, 65 + 37, 65 + 11, 0);
	Rect sb = s.doc->has_selection ? sel_bounds(s.doc) : rect_make(0, 0, 0, 0);
	printf("5 wand: sel %d %d %d %d\n", sb.x0, sb.y0, sb.x1, sb.y1);
	check(sb.x0 == 97 && sb.y0 == 71 && sb.x1 == 107 && sb.y1 == 81, "5 magic wand selects the green square where it is shown");
	session_close_document(&s);

	/* 6: drag, save .pcc, reopen */
	new_doc(&s);
	drag(&s, 80, 70, 37, 11, 0);
	uint64_t h6 = comp_hash(&s, NULL, 0, 0);
	{
		wchar_t path[MAX_PATH], file[MAX_PATH];
		GetTempPathW(MAX_PATH, path);
		_snwprintf(file, MAX_PATH, L"%sprobe_live_move_%lu.pcc", path, (unsigned long)GetCurrentProcessId());
		check(session_save_path(&s, file), "6 save");
		char err[256] = { 0 };
		Document *re = io_open(file, err, sizeof err);
		check(re != NULL, "6 reopen");
		if (re) {
			Session s2;
			session_init(&s2, (Services){ 0 });
			session_set_document(&s2, re, "re");
			check(comp_hash(&s2, NULL, 0, 0) == h6, "6 reopened composite equals the saved one");
			session_close_document(&s2);
		}
		DeleteFileW(file);
	}
	session_close_document(&s);

	/* 7: drag, merge down / flatten */
	new_doc(&s);
	drag(&s, 80, 70, 37, 11, 0);
	uint64_t h7 = comp_hash(&s, NULL, 0, 0);
	cmd_run(&s, "layer.mergeDown");
	check(comp_hash(&s, NULL, 0, 0) == h7, "7 merge down keeps the picture");
	session_close_document(&s);

	printf("probe_live_move: %s (%d fails)\n", g_fail ? "FAILED" : "OK", g_fail);
	return g_fail != 0;
}
