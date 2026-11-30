/* Review probe: what the resident GPU view writes into the texture the presenter shows
 * (plat_gpu_view_srv), read back and compared with the reference composite over the checkerboard.
 * The replays only hash the CPU cache; this is the check that the canvas is actually on screen. */
#include "compose.h"
#include "../../tests/compose_ref.h"
#include "engine.h"
#include "plat.h"
#include "trace/trace.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define W 600
#define H 420

static int check_view(PlatGpu *g, CompGpu *cg, const Document *d, double pan_x, double pan_y, double inv_zoom,
                      int vw, int vh, const float *ref) {
	PlatGpuViewParams vp = { vw, vh, d->w, d->h, pan_x, pan_y, inv_zoom, 0xFF303030u, 8, 0, true };
	if (!compose_gpu_present(cg, g, &vp)) { printf("  present failed\n"); return -1; }
	float *out = malloc((size_t)vw * vh * 4 * sizeof(float));
	if (!plat_gpu_read_view_rgba(g, vw, vh, out)) { printf("  read of the presenter's view failed\n"); free(out); return -1; }
	int maxd = 0; long over = 0;
	for (int y = 0; y < vh; y++)
		for (int x = 0; x < vw; x++) {
			double dx = pan_x + (x + 0.5) * inv_zoom, dy = pan_y + (y + 0.5) * inv_zoom;
			float e[3];
			if (dx < 0 || dy < 0 || dx >= d->w || dy >= d->h) { e[0] = 0x30 / 255.0f; e[1] = 0x30 / 255.0f; e[2] = 0x30 / 255.0f; }
			else {
				int ix = (int)dx, iy = (int)dy;
				const float *p = ref + ((size_t)iy * d->w + ix) * 4;
				float a = fclamp(p[3], 0, 1), chk = (((ix / 8) + (iy / 8)) & 1) ? 0.80f : 0.96f;
				for (int c = 0; c < 3; c++) e[c] = fclamp(p[c], 0, 1) * a + chk * (1 - a);
			}
			const float *o = out + ((size_t)y * vw + x) * 4;
			int m = 0;
			for (int c = 0; c < 3; c++) { int dd = abs((int)lroundf(o[c] * 255) - (int)lroundf(e[c] * 255)); if (dd > m) m = dd; }
			if (m > maxd) maxd = m;
			if (m > 2) over++;
		}
	free(out);
	printf("  view %dx%d pan %.0f,%.0f zoom 1/%.2f: max %d/255, %ld px over 2/255  %s\n", vw, vh, pan_x, pan_y, inv_zoom,
		maxd, over, over ? "WRONG" : "ok");
	return over ? 1 : 0;
}

int main(void) {
	setvbuf(stdout, NULL, _IONBF, 0);
	trace_init();
	PlatGpu *g = plat_gpu_create();
	if (!g) { printf("no D3D11\n"); return 0; }
	Session s;
	session_init(&s, (Services){ 0 });
	session_new_document(&s, W, H, 0, "view");
	for (int i = 0; i < 4; i++) {
		cmd_run(&s, "layer.new");
		float col[4] = { 0.2f + 0.2f * i, 0.8f - 0.15f * i, 0.4f, 0.5f + 0.15f * i };
		surface_fill_rect(&doc_layer_mut(s.doc, s.doc->active)->pixels, rect_make(40 + i * 90, 30 + i * 60, 300 + i * 70, 260 + i * 40), col);
	}
	cmd_run(&s, "layer.delete"); /* not needed: keep the background transparent-free check simple */
	CompGpu *cg = compose_gpu_create(g);
	int nt = ((W + 255) / 256) * ((H + 255) / 256);
	uint32_t tiles[16];
	for (int i = 0; i < nt; i++) tiles[i] = (uint32_t)i;
	if (!compose_gpu_sync(cg, s.doc, tiles, nt)) { printf("sync failed\n"); return 1; }
	float *ref = malloc((size_t)W * H * 4 * sizeof(float));
	compose_ref_region(s.doc, rect_make(0, 0, W, H), 0, ref);
	int bad = 0;
	bad += check_view(g, cg, s.doc, 0, 0, 1.0, W, H, ref) != 0;
	bad += check_view(g, cg, s.doc, -50, -30, 1.0, 800, 500, ref) != 0;
	bad += check_view(g, cg, s.doc, 100, 80, 0.5, 640, 480, ref) != 0;
	bad += check_view(g, cg, s.doc, -100, -40, 2.0, 500, 300, ref) != 0;
	printf("probe_res_view: %s\n", bad ? "WRONG" : "OK");
	return bad;
}
