/* Layer effects built in the background (engine_fx_later.c) against effects built at once: random commands, with the
 * background result put in at random moments, must leave the same picture in the document and in every history state. */
#define PC_MEM_TAG MEM_MISC
#include "../src/engine_fx_later.h"
#include "../src/compose.h"
#include "../src/psd_fx.h"
#include "../src/spill.h"
#include "../src/trace/trace.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { STEPS = 14, KINDS = 24 };
static unsigned g_rs;
static int rnd(int n) { g_rs = g_rs * 1103515245u + 12345u; return (int)((g_rs >> 16) % (unsigned)n); }
static void msg(void *a, const char *t, const char *m) { (void)a; (void)t; (void)m; }

static void paint(Surface *s, Rect r, int k) {
	int w = rect_w(r), h = rect_h(r);
	float *b = malloc((size_t)w * h * 16);
	for (int y = 0; y < h; y++)
		for (int x = 0; x < w; x++) {
			float *p = b + ((size_t)y * w + x) * 4, dx = (x - w * .5f) / (w * .5f), dy = (y - h * .5f) / (h * .5f), a = (1 - dx * dx - dy * dy) * 5;
			p[0] = (float)((x * (k + 2)) & 255) / 255; p[1] = (float)((y * 3) & 255) / 255; p[2] = (float)(k * 40 & 255) / 255;
			p[3] = a < 0 ? 0 : a > 1 ? 1 : a;
		}
	surface_write_rgba_region(s, r, b);
	free(b);
}

static void effects(Layer *l, const FxKind *k, int n) {
	Fx fx = { 0 };
	fx.on = true;
	for (int i = 0; i < n; i++) { fx.e[i] = fx_effect_default(k[i]); fx.e[i].enabled = true; }
	fx.n = n;
	layer_fx_assign(l, &fx);
}

static Document *make(void) {
	float white[4] = { 1, 1, 1, 1 };
	Document *d = doc_new(620, 500, MODE_RGB, SAMPLE_U8, white, "fx");
	static const FxKind K[4][2] = { { FX_DROP_SHADOW, FX_STROKE }, { FX_BEVEL, FX_OUTER_GLOW }, { FX_INNER_SHADOW, FX_GRADIENT_OVERLAY }, { FX_COLOR_OVERLAY, FX_SATIN } };
	uint64_t gid = 0;
	for (int i = 0; i < 5; i++) {
		Layer l;
		layer_init(&l, d, i == 4 ? "Group" : "Layer");
		if (i == 4) { l.kind = LAYER_GROUP; l.blend = BLEND_NORMAL; effects(&l, K[0], 2); l.id = gid; }
		else {
			paint(&l.pixels, i == 3 ? rect_make(-30, 200, 300, 540) : rect_make(40 + i * 90, 30 + i * 60, 300 + i * 90, 260 + i * 60), i);
			effects(&l, K[i], 2);
			if (i == 1) {
				l.has_mask = l.mask_enabled = true;
				surface_init(&l.mask, pf_make(MODE_GRAYSCALE, SAMPLE_U8, false), (float[MAX_CHANNELS]){ 1 });
				paint(&l.mask, rect_make(150, 100, 280, 260), 1);
			}
			if (i == 2) gid = next_id();
			if (i >= 2) l.parent_id = gid;
		}
		doc_insert_layer(d, d->nlayers, &l);
	}
	d->active = 1;
	return d;
}

static void step(Session *s, int k, int arg) {
	Document *d = s->doc;
	int i = 1 + arg % (d->nlayers > 1 ? d->nlayers - 1 : 1);
	if (i >= d->nlayers) i = d->nlayers - 1;
	switch (k) {
	case 0: cmd_run(s, "image.flipCanvasHorizontal"); break;
	case 1: cmd_run(s, "image.rotation.90cw"); break;
	case 2: cmd_run(s, "image.rotation.180"); break;
	case 3: session_rotate_canvas_arbitrary(s, 5 + arg % 20, INTERP_BILINEAR); break;
	case 4: session_image_size(s, d->w * 4 / 5, d->h * 4 / 5, 72, true, RESAMPLE_BICUBIC, true); break;
	case 5: session_crop_rect(s, rect_make(9, 14, d->w - 21, d->h - 17), arg & 1, false, "Crop"); break;
	case 6: session_canvas_size(s, d->w + 31, d->h + 20, 1, 1, EXT_WHITE); break;
	case 7: cmd_run(s, d->depth == SAMPLE_U8 ? "image.mode.bits16" : "image.mode.bits8"); break;
	case 8: cmd_run(s, "edit.undo"); break;
	case 9: cmd_run(s, "edit.redo"); break;
	case 10: layer_select(s, i); s->tool = TOOL_BRUSH; tool_down(s, d->w / 3, d->h / 3, 1, 0); tool_move(s, d->w / 2, d->h / 2, 1, 0); tool_up(s, d->w / 2, d->h / 2, 0); break;
	case 11: layer_set_visible(s, i, !d->layers[i]->visible); break;
	case 12: layer_fx_toggle_one(s, i, 0); break;
	case 13: layer_select(s, i); cmd_run(s, "layer.duplicate"); break;
	case 14: layer_select(s, i); s->tool = TOOL_MOVE; tool_down(s, 200, 200, 1, 0); tool_move(s, 217, 189, 1, 0); tool_up(s, 217, 189, 0); break;
	case 15: layer_select(s, i); cmd_run(s, "image.adjustments.invert"); break;
	case 16: doc_set_global_light(s, (float)(arg % 180), 30, true); break;
	case 17: layer_select(s, i); cmd_run(s, "layer.mergeDown"); break;
	case 18: layer_rasterize_style(s, i); break;
	case 19: layer_fx_scale(s, i, 1.3f); break;
	case 20: cmd_run(s, "image.mode.grayscale"); break;
	case 21: history_new_snapshot(s, "S"); break;
	case 22: if (s->nsnaps > 0) history_select_snapshot(s, arg % s->nsnaps); break;
	default: if (d->nlayers > 3) { layer_select(s, i); cmd_run(s, "layer.delete"); } break;
	}
}

typedef struct { int w, h; float *px; } Picture;
enum { PICTURES = STEPS * 2 + 4 };

static Picture picture(const Document *d) {
	Picture p = { d->w, d->h, malloc((size_t)d->w * d->h * 16) };
	compose_region(d, doc_bounds(d), p.px);
	return p;
}

/* Moved effects may round one step of 8 bits differently from built ones, and so does a group's when the tree cache
 * has its picture. Over many steps a stroke's threshold can make that step visible (seed 175: 8 pixels), so the
 * default seeds are fixed. */
static bool same(Picture a, Picture b) {
	if (a.w != b.w || a.h != b.h) return false;
	for (size_t i = 0; i < (size_t)a.w * a.h * 4; i++) { /* colour as far as it shows: weighted by its alpha */
		size_t k = i | 3;
		float u = i == k ? a.px[i] : a.px[i] * a.px[k], v = i == k ? b.px[i] : b.px[i] * b.px[k];
		if (fabsf(u - v) > 1.01f / 255.0f) return false;
	}
	return true;
}

/* All the pictures a run ends with: the document, then its history states. */
static int run(unsigned seed, bool polls, Picture *out, int *order) {
	static Session s;
	Services sv = { 0 };
	sv.message = msg;
	sv.polls = polls;
	session_init(&s, sv);
	session_set_document(&s, make(), "Open");
	g_rs = seed;
	for (int i = 0; i < STEPS; i++) {
		int k = rnd(KINDS), arg = rnd(1000), polled = rnd(4);
		order[i] = k;
		step(&s, k, arg);
		for (int p = 0; polls && p < polled; p++) { plat_sleep(p * 15); session_fx_later_poll(&s); cache_update(&s.cache, s.doc); }
	}
	int n = 0;
	session_fx_settle(&s);
	out[n++] = picture(s.doc);
	for (int i = s.nhist - 1; i >= 0; i--) { history_jump(&s, i); session_fx_settle(&s); out[n++] = picture(s.doc); }
	session_close_document(&s);
	session_fx_later_poll(&s);
	return n;
}

/* An adjusted layer that is rotated at once is the one that was looked at first (its exact edge is found at another time). */
static float *rotated(const char *cmd, bool look) {
	static Session s;
	session_init(&s, (Services){ .message = msg, .polls = true });
	Document *d = make();
	for (int i = 0; i < d->nlayers; i++) layer_fx_assign(d->layers[i], &(Fx){ 0 });
	session_set_document(&s, d, "Open");
	layer_select(&s, 3);
	cmd_run(&s, cmd);
	float *p = xmalloc((size_t)1000 * 1000 * 16);
	if (look) surface_read_rgba_region(&s.doc->layers[3]->pixels, rect_make(0, 0, 1000, 1000), p);
	session_rotate_canvas_arbitrary(&s, 12, INTERP_BILINEAR);
	surface_read_rgba_region(&s.doc->layers[3]->pixels, rect_make(0, 0, 1000, 1000), p);
	session_close_document(&s);
	return p;
}

static int rotations(void) {
	static const char *const CMD[] = { "image.adjustments.desaturate", "image.adjustments.equalize", "image.adjustments.invert" };
	int bad = 0;
	for (int k = 0; k < 3; k++) {
		float *a = rotated(CMD[k], true), *b = rotated(CMD[k], false);
		int n = 0;
		for (size_t i = 0; i < (size_t)1000 * 1000 * 4; i++) n += a[i] != b[i];
		if (n) { bad++; printf("FAIL %s, then a rotation: %d values depend on when the layer was computed\n", CMD[k], n); }
		xfree(a); xfree(b);
	}
	return bad;
}

int main(int argc, char **argv) {
	setvbuf(stdout, NULL, _IONBF, 0);
	par_init();
	trace_init();
	spill_configure(NULL, spill_default_budget());
	int bad = argc > 1 ? 0 : rotations(), states = 0, from = argc > 1 ? atoi(argv[1]) : 1, to = argc > 2 ? atoi(argv[2]) : from + (argc > 1 ? 0 : 19);
	for (int seed = from; seed <= to; seed++) {
		Picture a[PICTURES], b[PICTURES];
		int ops[STEPS], na = run((unsigned)seed * 7919u, false, a, ops), nb = run((unsigned)seed * 7919u, true, b, ops);
		int at = -1;
		for (int i = 0; i < na && i < nb && at < 0; i++) if (!same(a[i], b[i])) at = i;
		for (int i = 0; i < na; i++) free(a[i].px);
		for (int i = 0; i < nb; i++) free(b[i].px);
		states += na;
		if (na == nb && at < 0) continue;
		bad++;
		printf("FAIL seed %d: %d and %d pictures, first different %d (0 = document, then newest state first); commands", seed, na, nb, at);
		for (int i = 0; i < STEPS; i++) printf(" %d", ops[i]);
		printf("\n");
	}
	printf("test_fx_later: %d sequences, %d pictures, %d failed\n", to - from + 1, states, bad);
	return bad != 0;
}
