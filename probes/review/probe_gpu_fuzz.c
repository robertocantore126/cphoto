/* Review probe: random layer stacks, GPU resident compositor vs compose_ref_region, on the full
 * route and on a forced partial route (VRAM shrunk so the bottom layers are CPU-composed). */
#include "compose.h"
#include "../../tests/compose_ref.h"
#include "engine.h"
#include "plat.h"
#include "trace/trace.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define W 768
#define H 512


static uint32_t g_r;
static double rnd(void) { g_r ^= g_r << 13; g_r ^= g_r >> 17; g_r ^= g_r << 5; return (g_r & 0xFFFFFF) / 16777216.0; }
static int rint_(int n) { return (int)(rnd() * n) % n; }

static const BlendMode BL[] = { BLEND_NORMAL, BLEND_MULTIPLY, BLEND_SCREEN, BLEND_OVERLAY, BLEND_SOFT_LIGHT,
	BLEND_DIFFERENCE, BLEND_HUE, BLEND_COLOR, BLEND_LINEAR_DODGE, BLEND_DARKEN };
static const char *ADJ[] = { "brightnessContrast", "hueSaturation", "threshold", "posterize", "invert",
	"photoFilter", "blackWhite", "gradientMap", "desaturate", "levels", "curves", "exposure" };

static void build(Session *s, uint32_t seed, char *desc, size_t cap) {
	g_r = seed * 2654435761u + 1;
	session_init(s, (Services){ 0 });
	session_new_document(s, W, H, 0, "fuzz");
	int n = 6 + rint_(9);
	desc[0] = 0;
	for (int i = 0; i < n; i++) {
		int what = rint_(10);
		char tag[32];
		if (what < 6) {
			cmd_run(s, "layer.new");
			Layer *l = doc_layer_mut(s->doc, s->doc->active);
			float col[4] = { (float)rnd(), (float)rnd(), (float)rnd(), 0.4f + 0.6f * (float)rnd() };
			int x0 = rint_(W - 100), y0 = rint_(H - 100);
			surface_fill_rect(&l->pixels, rect_make(x0, y0, x0 + 60 + rint_(W - x0 - 60), y0 + 60 + rint_(H - y0 - 60)), col);
			layer_set_blend(s, s->doc->active, BL[rint_(10)]);
			layer_set_opacity(s, s->doc->active, 0.3f + 0.7f * (float)rnd(), true);
			snprintf(tag, sizeof tag, "R");
			if (rnd() < 0.3) {
				layer_add_mask(s, false);
				float mv[1] = { (float)rnd() };
				surface_fill_rect(&doc_layer_mut(s->doc, s->doc->active)->mask, rect_make(rint_(W / 2), rint_(H / 2), W, H), mv);
				strcat(tag, "m");
			}
			if (rnd() < 0.35) {
				Fx fx; memset(&fx, 0, sizeof fx);
				fx_ensure_kind(&fx, (FxKind)rint_(FX_KIND_COUNT));
				layer_fx_set(s, s->doc->active, &fx, true);
				strcat(tag, "f");
			}
			if (i > 1 && rnd() < 0.2) { cmd_run(s, "layer.clippingMask"); strcat(tag, "c"); }
		} else if (what < 8) {
			char id[64]; snprintf(id, sizeof id, "layer.adjustment.%s", ADJ[rint_(12)]);
			cmd_run(s, id);
			Layer *l = doc_layer_mut(s->doc, s->doc->active);
			l->adjust.hue = 30.0f; l->adjust.saturation = 25.0f; l->adjust.brightness = 15.0f; l->adjust.contrast = 10.0f;
			l->gen++;
			snprintf(tag, sizeof tag, "A:%s", id + 17);
		} else if (what < 9) {
			cmd_run(s, "layer.groupLayers");
			int gi = -1;
			for (int k = s->doc->nlayers - 1; k >= 0; k--) if (s->doc->layers[k]->kind == LAYER_GROUP) { gi = k; break; }
			if (gi >= 0) {
				BlendMode gb = rnd() < 0.5 ? BLEND_PASS_THROUGH : BL[rint_(10)];
				layer_set_blend(s, gi, gb);
				layer_set_opacity(s, gi, 0.4f + 0.6f * (float)rnd(), true);
			}
			snprintf(tag, sizeof tag, "G");
		} else {
			cmd_run(s, rnd() < 0.5 ? "layer.newFillLayer.solidColor" : "layer.newFillLayer.gradient");
			snprintf(tag, sizeof tag, "F");
		}
		if (strlen(desc) + strlen(tag) + 2 < cap) { strcat(desc, tag); strcat(desc, " "); }
	}
}

static int compare(PlatGpu *g, Session *s, bool partial, int *over_out) {
	CompGpu *cg = compose_gpu_create(g);
	if (partial) {
		size_t bytes = compose_gpu_census(s->doc, NULL);
		compose_gpu_set_vram_for_test(cg, (uint64_t)bytes); /* 70 % of it < census: partial */
	}
	int nt = ((W + 255) / 256) * ((H + 255) / 256);
	uint32_t tiles[64];
	for (int i = 0; i < nt; i++) tiles[i] = (uint32_t)i;
	bool ok = compose_gpu_sync(cg, s->doc, tiles, nt);
	uint8_t *gq = calloc((size_t)W * H, 4);
	float *rf = malloc((size_t)W * H * 4 * sizeof(float));
	if (ok) ok = compose_gpu_read_rect(cg, s->doc, rect_make(0, 0, W, H), gq, W);
	GpuRoute rt = compose_gpu_route(cg);
	compose_ref_region(s->doc, rect_make(0, 0, W, H), 0, rf);
	int maxd = 0, over = 0;
	for (int i = 0; ok && i < W * H; i++) {
		int m = 0;
		for (int c = 0; c < 4; c++) {
			int r = iclamp((int)(fclamp(rf[i * 4 + c], 0.0f, 1.0f) * 255.0f + 0.5f), 0, 255);
			int d = abs(r - (int)gq[i * 4 + c]);
			if (d > m) m = d;
		}
		if (m > maxd) maxd = m;
		if (m > 2) over++;
	}
	free(gq); free(rf);
	compose_gpu_destroy(cg);
	*over_out = over;
	if (!ok) return -1;
	if (partial && rt != GPU_ROUTE_PARTIAL) return -2;
	return maxd;
}

int main(int argc, char **argv) {
	setvbuf(stdout, NULL, _IONBF, 0);
	trace_init();
	PlatGpu *g = plat_gpu_create();
	if (!g) { printf("no D3D11\n"); return 0; }
	if (argc > 2) { /* dump one seed's stack and the partial split */
		Session s; char desc[512];
		build(&s, (uint32_t)atoi(argv[2]), desc, sizeof desc);
		size_t bytes = compose_gpu_census(s.doc, NULL);
		int pe = -1;
		compose_gpu_choose_route(s.doc, (uint64_t)bytes, &pe);
		printf("prefix_end %d of %d\n", pe, s.doc->nlayers);
		for (int i = 0; i < s.doc->nlayers; i++) {
			const Layer *l = s.doc->layers[i];
			printf("%2d id %3llu parent %3llu kind %d blend %2d op %.2f fill %.2f clip %d vis %d mask %d fx %d\n", i,
				(unsigned long long)l->id, (unsigned long long)l->parent_id, (int)l->kind, (int)l->blend, l->opacity,
				l->fill_opacity, l->clipped, l->visible, l->has_mask, l->fx && l->fx->on);
		}
		int of = 0, op = 0;
		printf("full %d (%d)  partial %d (%d)\n", compare(g, &s, false, &of), of, compare(g, &s, true, &op), op);
		/* the CPU part alone: compose_range_bits(0, pe) vs the reference with the layers above hidden */
		float *a = malloc((size_t)W * H * 4 * sizeof(float)), *b = malloc((size_t)W * H * 4 * sizeof(float));
		float *ba = malloc((size_t)W * H * sizeof(float));
		memset(a, 0, (size_t)W * H * 4 * sizeof(float));
		compose_range_bits(s.doc, 0, pe, rect_make(0, 0, W, H), a, ba, NULL, 0);
		for (int i = pe; i < s.doc->nlayers; i++) doc_layer_mut(s.doc, i)->visible = false;
		compose_ref_region(s.doc, rect_make(0, 0, W, H), 0, b);
		float md = 0; int worst = -1;
		for (int i = 0; i < W * H * 4; i++) { float dd = fabsf(fclamp(a[i], 0, 1) - fclamp(b[i], 0, 1)); if (dd > md) { md = dd; worst = i; } }
		float *c = malloc((size_t)W * H * 4 * sizeof(float));
		compose_region(s.doc, rect_make(0, 0, W, H), c);
		float mc = 0; for (int i = 0; i < W * H * 4; i++) { float dd = fabsf(fclamp(c[i], 0, 1) - fclamp(b[i], 0, 1)); if (dd > mc) mc = dd; }
		float mr = 0; for (int i = 0; i < W * H * 4; i++) { float dd = fabsf(fclamp(c[i], 0, 1) - fclamp(a[i], 0, 1)); if (dd > mr) mr = dd; }
		printf("compose_region (top hidden) vs ref: max %.1f/255; vs CPU range: %.1f/255\n", mc * 255, mr * 255);
		{
			const Layer *l1 = s.doc->layers[1];
			for (int k = 0; l1->fx && k < l1->fx->n; k++) printf("layer 1 effect kind %d\n", (int)l1->fx->e[k].kind);
			printf("layer 1 fx_stack next %d nover %d, mask_hides_fx %d knockout %d\n", l1->fx_stack ? l1->fx_stack->next : -1,
				l1->fx_stack ? l1->fx_stack->nover : -1, l1->mask_hides_fx, l1->knockout);
		}
		{
			void (*hooks[6])(bool) = { compose_set_cover_skip, compose_set_layer_subrect, compose_set_fast_normal,
				compose_set_layer_batch, compose_set_uniform_areas, compose_set_tile_bands };
			const char *names[6] = { "cover_skip", "layer_subrect", "fast_normal", "layer_batch", "uniform_areas", "tile_bands" };
			compose_ref_region(s.doc, rect_make(0, 0, W, H), 0, b);
			for (int k = 0; k <= 6; k++) {
				if (k < 6) hooks[k](false); else for (int j = 0; j < 6; j++) hooks[j](false);
				compose_region(s.doc, rect_make(0, 0, W, H), c);
				float m3 = 0; for (int i = 0; i < W * H * 4; i++) { float dd = fabsf(fclamp(c[i], 0, 1) - fclamp(b[i], 0, 1)); if (dd > m3) m3 = dd; }
				printf("  %s off: app vs ref max %.1f/255\n", k < 6 ? names[k] : "all six", m3 * 255);
				for (int j = 0; j < 6; j++) hooks[j](true);
			}
		}
		for (int h = 0; h < pe; h++) {
			Layer *lh = doc_layer_mut(s.doc, h);
			bool was = lh->visible; lh->visible = false; lh->gen++;
			compose_region(s.doc, rect_make(0, 0, W, H), c);
			compose_ref_region(s.doc, rect_make(0, 0, W, H), 0, b);
			float m2 = 0; for (int i = 0; i < W * H * 4; i++) { float dd = fabsf(fclamp(c[i], 0, 1) - fclamp(b[i], 0, 1)); if (dd > m2) m2 = dd; }
			printf("  hide layer %d: app vs ref max %.1f/255\n", h, m2 * 255);
			lh->visible = was; lh->gen++;
		}
		compose_ref_region(s.doc, rect_make(0, 0, W, H), 0, b);
		printf("CPU range vs ref: max %.1f/255 at px %d ch %d (range %.3f ref %.3f, alpha range %.3f ref %.3f)\n", md * 255, worst / 4, worst % 4,
			a[worst], b[worst], a[worst / 4 * 4 + 3], b[worst / 4 * 4 + 3]);
		return 0;
	}
	int nseeds = argc > 1 ? atoi(argv[1]) : 60;
	int bad_full = 0, bad_part = 0;
	for (int sd = 1; sd <= nseeds; sd++) {
		Session s; char desc[512];
		build(&s, (uint32_t)sd, desc, sizeof desc);
		int of = 0, op = 0;
		int mf = compare(g, &s, false, &of);
		int mp = compare(g, &s, true, &op);
		bool wf = mf < 0 || of > 0, wp = mp < 0 || op > 0;
		bad_full += wf; bad_part += wp;
		if (wf || wp)
			printf("seed %2d  full max %4d over %6d | partial max %4d over %6d | %s\n", sd, mf, of, mp, op, desc);
		session_close_document(&s);
	}
	printf("seeds %d: full route wrong in %d, partial route wrong in %d (over 2/255; -1 sync failed, -2 not partial)\n",
		nseeds, bad_full, bad_part);
	plat_gpu_destroy(g);
	return 0;
}
