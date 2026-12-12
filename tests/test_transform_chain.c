/* Gate: auto-committed transforms chain on the originals (engine_transform.c TfChain).
 * Each drag release commits Free Transform; reopening must warp the pixels from before the first
 * commit, so the result equals ONE transform from the original (no resample of a resample), and a
 * box moved by whole pixels must commit as an offset, without any resample. */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "plat.h"
#include "trace/trace.h"
#include <stdio.h>
#include <string.h>
#include <math.h>

static int g_fail;

static void check(bool ok, const char *what) {
	printf("  %-66s %s\n", what, ok ? "ok" : "FAIL");
	if (!ok) g_fail++;
}

static const double R[4] = { 100, 100, 300, 260 };

static void quad_of(double scale, double deg, double sx, double sy, double q[4][2]) {
	double cx = (R[0] + R[2]) * 0.5, cy = (R[1] + R[3]) * 0.5, a = deg * 3.14159265358979323846 / 180.0;
	double c[4][2] = { { R[0], R[1] }, { R[2], R[1] }, { R[2], R[3] }, { R[0], R[3] } };
	for (int i = 0; i < 4; i++) {
		double dx = (c[i][0] - cx) * scale, dy = (c[i][1] - cy) * scale;
		q[i][0] = cx + dx * cos(a) - dy * sin(a) + sx;
		q[i][1] = cy + dx * sin(a) + dy * cos(a) + sy;
	}
}

/* A document whose layer holds high-frequency noise: a second resample changes it visibly. */
static int setup(Session *s, bool with_sel) {
	session_init(s, (Services){ 0 });
	session_new_document(s, 512, 512, 2, "chain");
	cmd_run(s, "layer.new");
	Layer *l = doc_active_mut(s->doc);
	for (int y = (int)R[1]; y < (int)R[3]; y++)
		for (int x = (int)R[0]; x < (int)R[2]; x++) {
			uint32_t h = (uint32_t)(x * 73856093u) ^ (uint32_t)(y * 19349663u);
			h ^= h >> 13; h *= 0x5bd1e995u; h ^= h >> 15;
			float px[4] = { (h & 255) / 255.0f, ((h >> 8) & 255) / 255.0f, ((h >> 16) & 255) / 255.0f, 1.0f };
			surface_write_pixel(&l->pixels, x, y, px);
		}
	if (with_sel) {
		session_set_tool(s, TOOL_RECT_MARQUEE);
		tool_down(s, 120, 110, 1.0f, 0);
		tool_move(s, 260, 240, 1.0f, 0);
		tool_up(s, 260, 240, 0);
	}
	return s->doc->active;
}

/* The layer's pixels over a fixed doc rect, offsets applied. */
static float *grab(const Session *s, int idx) {
	const Layer *l = s->doc->layers[idx];
	Rect r = rect_make(-l->ox, -l->oy, 512 - l->ox, 512 - l->oy);
	float *buf = xmalloc((size_t)512 * 512 * 4 * sizeof(float));
	surface_read_rgba_region(&l->pixels, r, buf);
	return buf;
}

static long diff(const float *a, const float *b, int shx, int shy) {
	long n = 0;
	for (int y = 0; y < 512; y++)
		for (int x = 0; x < 512; x++) {
			int bx = x - shx, by = y - shy;
			for (int c = 0; c < 4; c++) {
				float vb = (bx >= 0 && by >= 0 && bx < 512 && by < 512) ? b[((size_t)by * 512 + bx) * 4 + c] : 0.0f;
				if (a[((size_t)y * 512 + x) * 4 + c] != vb) n++;
			}
		}
	return n;
}

static int64_t warps(void) {
	for (ZoneSite *z = trace_sites(); z; z = z->next)
		if (!strcmp(z->name, "ops.transform")) return z->frame_count;
	return 0;
}

static void run(bool with_sel) {
	const char *tag = with_sel ? "selection" : "layer";
	static Session s, r;
	int idx = setup(&s, with_sel), ridx = setup(&r, with_sel);
	float *orig = grab(&s, idx);
	double qa[4][2], qb[4][2], qc[4][2], rect[4], quad[4][2];
	quad_of(0.55, 12.0, 0, 0, qa);
	quad_of(0.85, -27.0, 6.5, 3.25, qb);

	int nh = s.nhist;
	check(engine_transform_apply_quad_layers(&s, &idx, 1, R, qa, INTERP_BICUBIC, "Free Transform"), "first commit runs");
	check(s.nhist == nh + 1, "it is one history step");
	char what[96];
	snprintf(what, sizeof what, "%s: reopening resumes the chain", tag);
	check(engine_transform_chain_resume(&s, &idx, 1, rect, quad), what);
	check(!memcmp(rect, R, sizeof rect) && !memcmp(quad, qa, sizeof quad), "  ...framed at the first frame and the committed quad");
	float *now = grab(&s, idx);
	check(diff(now, orig, 0, 0) == 0, "  ...with the original pixels back in the layer");
	xfree(now);

	check(engine_transform_apply_quad_layers(&s, &idx, 1, rect, qb, INTERP_BICUBIC, "Free Transform"), "second commit runs");
	check(engine_transform_apply_quad_layers(&r, &ridx, 1, R, qb, INTERP_BICUBIC, "Free Transform"), "the reference transforms once");
	float *got = grab(&s, idx), *ref = grab(&r, ridx);
	long d = diff(got, ref, 0, 0);
	snprintf(what, sizeof what, "%s: two chained commits == one transform (%ld values differ)", tag, d);
	check(d == 0, what);
	ref[((size_t)180 * 512 + 200) * 4] += 0.5f;
	check(diff(got, ref, 0, 0) != 0, "  self-check: one changed value is caught");
	xfree(ref);

	/* a whole-pixel move of the box: an offset, no resample */
	check(engine_transform_chain_resume(&s, &idx, 1, rect, quad), "reopening again resumes");
	for (int i = 0; i < 4; i++) { qc[i][0] = qb[i][0] + 13; qc[i][1] = qb[i][1] - 7; }
	int64_t w0 = warps();
	check(engine_transform_apply_quad_layers(&s, &idx, 1, rect, qc, INTERP_BICUBIC, "Free Transform"), "a moved box commits");
	float *moved = grab(&s, idx);
	if (!with_sel) {
		check(warps() == w0, "  ...without a resample");
		d = diff(moved, got, 13, -7);
		snprintf(what, sizeof what, "  ...as the committed result moved by (13, -7) (%ld values differ)", d);
		check(d == 0, what);
	} else {
		check(warps() > w0, "  ...a lifted selection is warped again (the rest stays)");
	}

	/* reopen and cancel: the committed result comes back, no history */
	nh = s.nhist;
	check(engine_transform_chain_resume(&s, &idx, 1, rect, quad), "reopening once more resumes");
	engine_transform_chain_abort(&s);
	now = grab(&s, idx);
	check(diff(now, moved, 0, 0) == 0 && s.nhist == nh, "cancel puts the committed result back, no history step");
	xfree(now);

	/* any other step ends the chain; so does undo */
	cmd_run(&s, "layer.new");
	s.doc->active = idx;
	check(!engine_transform_chain_resume(&s, &idx, 1, rect, quad), "another history step ends the chain");
	check(engine_transform_apply_quad_layers(&s, &idx, 1, R, qa, INTERP_BICUBIC, "Free Transform"), "a new chain starts");
	cmd_run(&s, "edit.undo");
	check(!engine_transform_chain_resume(&s, &idx, 1, rect, quad), "undo ends the chain");
	xfree(orig); xfree(got); xfree(moved);
	engine_transform_chain_drop(&s);
	engine_transform_chain_drop(&r);
}

/* The app commits off the UI thread (engine_transform_bg_*): the chain must end where the
 * synchronous commit leaves it, or the next reopen puts back an older result. */
static bool bg_commit(Session *s, int *idx, const double rect[4], double q[4][2]) {
	TfBgWork *w = engine_transform_bg_prepare(s, idx, 1, rect, q, INTERP_BICUBIC, "Free Transform");
	if (!w) return false;
	engine_transform_bg_run(w);
	bool ok = engine_transform_bg_finish(s, w);
	engine_transform_bg_free(w);
	return ok;
}

static void run_bg(void) {
	static Session s, r;
	int idx = setup(&s, false), ridx = setup(&r, false);
	double qa[4][2], qb[4][2], qc[4][2], rect[4], quad[4][2];
	quad_of(0.55, 12.0, 0, 0, qa);
	quad_of(0.85, -27.0, 6.5, 3.25, qb);
	check(bg_commit(&s, &idx, R, qa), "background: first commit runs");
	check(engine_transform_chain_resume(&s, &idx, 1, rect, quad), "  ...reopening resumes the chain");
	check(bg_commit(&s, &idx, rect, qb), "  ...a second commit runs off the UI thread");
	check(engine_transform_apply_quad_layers(&r, &ridx, 1, R, qb, INTERP_BICUBIC, "Free Transform"), "  ...the reference transforms once");
	float *got = grab(&s, idx), *ref = grab(&r, ridx);
	long d = diff(got, ref, 0, 0);
	char what[96];
	snprintf(what, sizeof what, "  ...two chained commits == one transform (%ld values differ)", d);
	check(d == 0, what);
	check(engine_transform_chain_resume(&s, &idx, 1, rect, quad), "  ...the next reopen resumes again");
	engine_transform_chain_abort(&s);
	float *now = grab(&s, idx);
	d = diff(now, got, 0, 0);
	snprintf(what, sizeof what, "  ...and cancel keeps the last commit (%ld values differ)", d);
	check(d == 0, what);
	check(engine_transform_chain_resume(&s, &idx, 1, rect, quad), "  ...reopened once more");
	for (int i = 0; i < 4; i++) { qc[i][0] = qb[i][0] + 9; qc[i][1] = qb[i][1] + 4; }
	TfBgWork *w = engine_transform_bg_prepare(&s, &idx, 1, rect, qc, INTERP_BICUBIC, "Free Transform");
	check(w == NULL, "  ...a whole-pixel move stays an offset (no background warp)");
	engine_transform_bg_free(w);
	engine_transform_chain_abort(&s);
	xfree(got); xfree(ref); xfree(now);
	engine_transform_chain_drop(&s);
	engine_transform_chain_drop(&r);
}

static void run_h4_4k_and_shift(void) {
	/* H4 gate 1: 4096x4096 background Free Transform commit == synchronous commit byte-for-byte */
	static Session sa, sb;
	session_init(&sa, (Services){ 0 });
	session_init(&sb, (Services){ 0 });
	session_new_document(&sa, 4096, 4096, 2, "h4_4k_bg");
	session_new_document(&sb, 4096, 4096, 2, "h4_4k_sync");
	float col1[4] = { 0.8f, 0.2f, 0.3f, 1.0f }, col2[4] = { 0.2f, 0.7f, 0.9f, 0.8f };
	surface_fill_rect(&doc_layer_mut(sa.doc, 0)->pixels, rect_make(500, 500, 3500, 3500), col1);
	surface_fill_rect(&doc_layer_mut(sa.doc, 0)->pixels, rect_make(1200, 1200, 2600, 2600), col2);
	surface_fill_rect(&doc_layer_mut(sb.doc, 0)->pixels, rect_make(500, 500, 3500, 3500), col1);
	surface_fill_rect(&doc_layer_mut(sb.doc, 0)->pixels, rect_make(1200, 1200, 2600, 2600), col2);
	double sr[4] = { 500, 500, 3000, 3000 };
	double q[4][2] = { { 620, 480 }, { 3420, 610 }, { 3310, 3490 }, { 540, 3380 } };
	int idx = 0;
	check(bg_commit(&sa, &idx, sr, q), "H4: 4096x4096 background Free Transform commits");
	check(engine_transform_apply_quad_layers(&sb, &idx, 1, sr, q, INTERP_BICUBIC, "Free Transform"),
		"H4: 4096x4096 synchronous Free Transform commits");
	long diffs = 0;
	const Surface *pa = &sa.doc->layers[0]->pixels, *pb = &sb.doc->layers[0]->pixels;
	for (int ty = 0; ty < 16; ty++)
		for (int tx = 0; tx < 16; tx++) {
			Tile *ta = surface_tile_get(pa, tx, ty), *tb = surface_tile_get(pb, tx, ty);
			if (!ta && !tb) continue;
			if (!ta || !tb) { diffs++; continue; }
			const uint8_t *ba = tile_pin(ta), *bb = tile_pin(tb);
			if (memcmp(ba, bb, (size_t)TILE_SIZE * TILE_SIZE * 4) != 0) diffs++;
			tile_unpin(ta); tile_unpin(tb);
		}
	check(diffs == 0, "H4: 4096x4096 background vs synchronous Free Transform byte-equal");
	session_close_document(&sa);
	session_close_document(&sb);

	/* H4 gate 2: PhotoCraft shift.rs tile-parallel surface_translated_par == serial byte-for-byte */
	Surface src, dst_par, dst_ser;
	float zero[4] = { 0, 0, 0, 0 };
	surface_init(&src, pf_make(MODE_RGB, SAMPLE_U8, true), zero);
	surface_fill_rect(&src, rect_make(0, 0, 1024, 1024), col1);      /* uniform solid interior tiles */
	surface_fill_rect(&src, rect_make(120, 140, 600, 520), col2);    /* mixed non-uniform tiles */
	surface_translated_par(&dst_par, &src, 37, -53);
	surface_prune(&dst_par);
	void surface_translated_serial_for_test(Surface *dst, const Surface *src, int dx, int dy);
	surface_translated_serial_for_test(&dst_ser, &src, 37, -53);
	surface_prune(&dst_ser);
	long sdiff = 0;
	for (int ty = -1; ty <= 5; ty++)
		for (int tx = -1; tx <= 5; tx++) {
			Tile *ta = surface_tile_get(&dst_par, tx, ty), *tb = surface_tile_get(&dst_ser, tx, ty);
			if (!ta && !tb) continue;
			if (!ta || !tb) { sdiff++; continue; }
			const uint8_t *ba = tile_pin(ta), *bb = tile_pin(tb);
			if (memcmp(ba, bb, (size_t)TILE_SIZE * TILE_SIZE * 4) != 0) sdiff++;
			tile_unpin(ta); tile_unpin(tb);
		}
	check(sdiff == 0, "H4: tile-parallel shift.rs surface_translated_par == serial byte-equal");
	surface_free(&dst_par); surface_free(&dst_ser);
	/* Regression: negative top-left shift covering both tile (-2,-1) and (-1,-1) must not drop (-1,-1) */
	surface_translated_par(&dst_par, &src, -300, -100);
	surface_translated_serial_for_test(&dst_ser, &src, -300, -100);
	long ndiff = 0;
	for (int ty = -2; ty <= 4; ty++)
		for (int tx = -2; tx <= 4; tx++) {
			Tile *ta = surface_tile_get(&dst_par, tx, ty), *tb = surface_tile_get(&dst_ser, tx, ty);
			if (!ta && !tb) continue;
			if (!ta || !tb) { ndiff++; continue; }
			const uint8_t *ba = tile_pin(ta), *bb = tile_pin(tb);
			if (memcmp(ba, bb, (size_t)TILE_SIZE * TILE_SIZE * 4) != 0) ndiff++;
			tile_unpin(ta); tile_unpin(tb);
		}
	check(ndiff == 0 && surface_tile_get(&dst_par, -1, -1) != NULL, "off-canvas (-1,-1) tile preserved in surface_translated_par");
	surface_free(&src); surface_free(&dst_par); surface_free(&dst_ser);
}

int main(void) {
	par_init();
	trace_init();
	trace_set_enabled(true);
	printf("test_transform_chain: auto-committed transforms resample the originals once\n");
	run(false);
	run(true);
	run_bg();
	run_h4_4k_and_shift();
	printf("test_transform_chain: %s\n", g_fail ? "FAIL" : "OK");
	return g_fail ? 1 : 0;
}
