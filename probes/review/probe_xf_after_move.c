/* Review probe: Move (kept offset, CPHOTO_LIVE_MOVE) then a GPU-canvas Free Transform commit
 * (live Layer.xf, CPHOTO_LIVE_XF) baked in the background. The picture before the bake (CPU live
 * xf) must equal the picture after it. Mirrors app_transform.c's live-xf commit; arg "fix" puts
 * the offset into the pixels first, as the fixed app does. */
#define PC_MEM_TAG MEM_MISC
#include "compose.h"
#include "doc.h"
#include "engine.h"
#include "ops.h"
#include "plat.h"
#include "trace/trace.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint64_t g_ids = 1u << 30;

static float *comp(Session *s) {
	float *out = xmalloc((size_t)s->doc->w * s->doc->h * 4u * sizeof(float));
	compose_region(s->doc, doc_bounds(s->doc), out);
	return out;
}

int main(int argc, char **argv) {
	bool fix = argc > 1 && strcmp(argv[1], "fix") == 0;
	_putenv_s("CPHOTO_LIVE_MOVE", "1");
	_putenv_s("CPHOTO_LIVE_XF", "1");
	par_init();
	trace_init();
	Session s;
	session_init(&s, (Services){ 0 });
	session_set_document(&s, doc_new(400, 300, MODE_RGB, SAMPLE_U8, NULL, "p"), "p");
	Layer l;
	layer_init(&l, s.doc, "box");
	int li = doc_insert_layer(s.doc, s.doc->nlayers, &l);
	float red[4] = { 1, 0, 0, 1 };
	surface_fill_rect(&doc_layer_mut(s.doc, li)->pixels, rect_make(40, 40, 100, 90), red);
	s.doc->active = li;
	layer_select(&s, li);
	history_push(&s, "base");
	session_set_tool(&s, TOOL_MOVE);
	s.move_auto_select = false;
	tool_down(&s, 60, 60, 1, 0); tool_move(&s, 90, 80, 1, 0); tool_move(&s, 120, 100, 1, 0); tool_up(&s, 120, 100, 0);
	Layer *ml = doc_layer_mut(s.doc, li);
	printf("after move: ox %d oy %d (fix=%d)\n", ml->ox, ml->oy, (int)fix);
	/* the app's commit: transform rect = shown bounds (doc coords), quad = that rect scaled 1.5x about its corner */
	Rect b = engine_transform_bounds(s.doc, ml);
	double sr[4] = { b.x0, b.y0, b.x1, b.y1 };
	double q[4][2] = { { b.x0, b.y0 }, { b.x0 + 1.5 * (b.x1 - b.x0), b.y0 }, { b.x0 + 1.5 * (b.x1 - b.x0), b.y0 + 1.5 * (b.y1 - b.y0) }, { b.x0, b.y0 + 1.5 * (b.y1 - b.y0) } };
	Homography h, inv;
	if (!homography_rect_to_quad(sr, q, &h) || !homography_inverse(&h, &inv)) { printf("no homography\n"); return 2; }
	if (fix) engine_bake_offset(s.doc, ml);
	Rect sbb = surface_content_bounds(&ml->pixels);
	ml->xf.active = true;
	memcpy(ml->xf.m, h.m, sizeof h.m); memcpy(ml->xf.inv, inv.m, sizeof inv.m);
	ml->xf.front = 1.0f; ml->xf.interp = INTERP_NEAREST; ml->xf.src_bb = sbb;
	ml->xf.dst_bb = rect_isect(rect_make(b.x0 - 2, b.y0 - 2, (int)ceil(q[2][0]) + 2, (int)ceil(q[2][1]) + 2), doc_bounds(s.doc));
	ml->xf.rev = g_ids++;
	float *before = comp(&s);
	engine_xf_bake_start(&s, li);
	engine_xf_bake_wait(&s);
	float *after = comp(&s);
	long long diff = 0;
	for (size_t i = 0; i < (size_t)s.doc->w * s.doc->h; i++)
		if (fabsf(before[i * 4 + 3] - after[i * 4 + 3]) > 0.5f) diff++;
	Rect cb = surface_content_bounds(&s.doc->layers[li]->pixels);
	printf("baked layer content %d %d %d %d (expected about %d %d %d %d)\n", cb.x0, cb.y0, cb.x1, cb.y1, b.x0, b.y0, (int)q[2][0], (int)q[2][1]);
	printf("pixels whose coverage changed when the bake landed: %lld -> %s\n", diff, diff == 0 ? "OK" : "BUG");
	xfree(before); xfree(after);
	session_close_document(&s);
	return diff != 0;
}
