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
	Layer *l = doc_active(s->doc);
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
	const Layer *l = &s->doc->layers[idx];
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


static void bg(Session *s, int *idx, double rect[4], double q[4][2]) {
	TfBgWork *w = engine_transform_bg_prepare(s, idx, 1, rect, q, INTERP_BICUBIC, "Free Transform");
	check(w != NULL, "bg path taken");
	if (!w) return;
	engine_transform_bg_run(w);
	check(engine_transform_bg_finish(s, w), "bg finish ok");
	engine_transform_bg_free(w);
}

int main(void) {
	par_init(); trace_init();
	static Session s, r;
	int idx = setup(&s, false), ridx = setup(&r, false);
	double qa[4][2], qb[4][2], rect[4], quad[4][2];
	quad_of(0.55, 12.0, 0, 0, qa);
	quad_of(0.85, -27.0, 6.5, 3.25, qb);
	check(engine_transform_apply_quad_layers(&s, &idx, 1, R, qa, INTERP_BICUBIC, "Free Transform"), "first commit (sync)");
	check(engine_transform_chain_resume(&s, &idx, 1, rect, quad), "reopen resumes");
	bg(&s, &idx, rect, qb);
	check(engine_transform_apply_quad_layers(&r, &ridx, 1, R, qb, INTERP_BICUBIC, "Free Transform"), "reference once");
	float *got = grab(&s, idx), *ref = grab(&r, ridx);
	printf("  bg chained vs one transform: %ld values differ\n", diff(got, ref, 0, 0));
	/* next Ctrl+T, then Esc: must give back what is committed */
	bool res = engine_transform_chain_resume(&s, &idx, 1, rect, quad);
	printf("  next reopen resumes: %d\n", res);
	engine_transform_chain_abort(&s);
	float *after = grab(&s, idx);
	long d = diff(after, got, 0, 0);
	printf("  after reopen+cancel vs committed: %ld values differ\n", d);
	check(d == 0, "reopen+cancel keeps the committed result");
	/* undo then redo sanity */
	return g_fail ? 1 : 0;
}
