/* Matrix document generator (A0): builds P1..P8 through real engine commands.
 * Usage: gen_comp.exe [out_dir] [P1|P2|...|all] */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "spill.h"
#include "io.h"
#include "plat.h"
#include "trace/trace.h"
#include "doc_text.h"
#include "filters.h"
#include "plat_dwrite_win32.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

typedef struct {
	const char *id;
	int w, h, layers;
	int group_depth;
	float passthrough_share;
	float adj_share;
	float text_share;
	float fx_share;
	float full_cov_share;
	float mask_share;
	float clip_share;
	float opacity_lt1_share;
	float hidden_share;
} MatrixSpec;

static const MatrixSpec SPECS[] = {
	{ "P1", 8000, 11000, 300, 2, 0.7f, 0.08f, 0.12f, 0.30f, 0.40f, 0.15f, 0.10f, 0.25f, 0.05f },
	{ "P2", 12000, 8000, 1500, 6, 0.5f, 0.10f, 0.05f, 0.15f, 0.05f, 0.45f, 0.20f, 0.30f, 0.08f },
	{ "P3", 6000, 4000, 7900, 3, 0.6f, 0.08f, 0.04f, 0.12f, 0.15f, 0.20f, 0.10f, 0.25f, 0.10f },
	{ "P4", 20000, 20000, 120, 1, 0.8f, 0.05f, 0.05f, 0.10f, 0.85f, 0.10f, 0.05f, 0.15f, 0.02f },
	{ "P5", 30000, 30000, 5, 0, 0.0f, 0.00f, 0.00f, 0.00f, 1.00f, 0.00f, 0.00f, 0.20f, 0.00f },
	{ "P6", 4096, 4096, 4096, 2, 0.5f, 0.02f, 0.01f, 0.05f, 0.20f, 0.10f, 0.05f, 0.30f, 0.05f },
	{ "P7", 10000, 7000, 800, 3, 0.6f, 0.06f, 0.06f, 0.70f, 0.25f, 0.15f, 0.10f, 0.35f, 0.05f },
	{ "P8", 9000, 6000, 2000, 5, 0.85f, 0.20f, 0.05f, 0.15f, 0.20f, 0.20f, 0.15f, 0.25f, 0.05f },
};

static uint32_t g_rng = 0x9e3779b9u;
static double rnd(void) {
	g_rng ^= g_rng << 13; g_rng ^= g_rng >> 17; g_rng ^= g_rng << 5;
	return (g_rng & 0xFFFFFF) / 16777216.0;
}

static bool probe_rasterize(void *app, const TextData *td, float dpi, uint8_t **rgba, int *w, int *h, int *x, int *y) {
	(void)app;
	return plat_text_rasterize(td, dpi, rgba, w, h, x, y);
}

static void add_raster_content(Session *s, int w, int h, bool full_cov, int idx) {
	cmd_run(s, "layer.new");
	s->fg[0] = (float)rnd(); s->fg[1] = (float)rnd(); s->fg[2] = (float)rnd(); s->fg[3] = 1.0f;
	int sw = full_cov ? w : imax(64, (int)(w * (0.04 + 0.18 * rnd())));
	int sh = full_cov ? h : imax(64, (int)(h * (0.04 + 0.18 * rnd())));
	double x0 = full_cov ? 0.0 : rnd() * (w - sw);
	double y0 = full_cov ? 0.0 : rnd() * (h - sh);
	if (!full_cov && (idx % 11 == 0)) {
		session_set_tool(s, TOOL_BRUSH);
		s->brush.size = (float)fmax(8.0, sw * 0.12);
		tool_down(s, x0, y0, 1.0f, 0);
		for (int k = 1; k <= 8; k++)
			tool_move(s, x0 + sw * k / 8.0, y0 + sh * (0.5 + 0.4 * sin(k * 0.8)), 0.7f, 0);
		tool_up(s, x0 + sw, y0 + sh, 0);
	} else {
		session_set_tool(s, TOOL_RECT_MARQUEE);
		tool_down(s, x0, y0, 1.0f, 0);
		tool_move(s, x0 + sw, y0 + sh, 1.0f, 0);
		tool_up(s, x0 + sw, y0 + sh, 0);
		session_set_tool(s, TOOL_GRADIENT);
		s->grad.preset = (idx % 3 == 0) ? 1 : 0;
		tool_down(s, x0, y0, 1.0f, 0);
		tool_up(s, x0 + sw, y0 + sh, 0);
		cmd_run(s, "select.deselect");
	}
}

static void add_fx_to_active(Session *s, int idx) {
	Fx fx = { 0 };
	fx.on = true;
	int k = idx % 4;
	if (k == 0 || k == 3) {
		fx.e[fx.n].kind = FX_DROP_SHADOW; fx.e[fx.n].enabled = true;
		fx.e[fx.n].opacity = 0.65f; fx.e[fx.n].size = 12; fx.e[fx.n].distance = 8; fx.e[fx.n].angle = 120;
		fx.n++;
	}
	if (k == 1 || k == 3) {
		fx.e[fx.n].kind = FX_STROKE; fx.e[fx.n].enabled = true;
		fx.e[fx.n].opacity = 0.9f; fx.e[fx.n].size = 4;
		fx.n++;
	}
	if (k == 2 || k == 3) {
		fx.e[fx.n].kind = FX_BEVEL; fx.e[fx.n].enabled = true;
		fx.e[fx.n].opacity = 0.7f; fx.e[fx.n].size = 8;
		fx.n++;
	}
	if (fx.n > 0) layer_fx_set(s, s->doc->active, &fx, true);
}

static void build_spec(const MatrixSpec *sp, const wchar_t *out_dir) {
	Session s = { 0 };
	Services svc = { .rasterize_text = probe_rasterize };
	session_init(&s, svc);
	g_rng = 0x9e3779b9u ^ (uint32_t)sp->layers ^ ((uint32_t)sp->w << 8);
	session_new_document(&s, sp->w, sp->h, 0, sp->id);

	static const BlendMode modes[] = {
		BLEND_NORMAL, BLEND_MULTIPLY, BLEND_SCREEN, BLEND_OVERLAY,
		BLEND_SOFT_LIGHT, BLEND_LINEAR_DODGE, BLEND_DARKEN, BLEND_LIGHTEN
	};

	int group_open = 0;
	for (int i = 0; i < sp->layers; i++) {
		double r = rnd();
		if (sp->group_depth > 0 && i > 2 && i % 40 == 0 && group_open < sp->group_depth) {
			cmd_run(&s, "layer.new.group");
			if (rnd() > sp->passthrough_share) layer_set_blend(&s, s.doc->active, BLEND_NORMAL);
			group_open++;
		} else if (group_open > 0 && i % 45 == 25) {
			/* step out by selecting parent's sibling */
			group_open--;
		}

		if (r < sp->adj_share) {
			static const char *adjs[] = {
				"layer.adjustment.levels", "layer.adjustment.curves",
				"layer.adjustment.hueSaturation", "layer.adjustment.brightnessContrast"
			};
			cmd_run(&s, adjs[i % 4]);
			if (rnd() < sp->clip_share && s.doc->active > 0) cmd_run(&s, "layer.clippingMask");
		} else if (r < sp->adj_share + sp->text_share) {
			char txt[64];
			snprintf(txt, sizeof txt, "Poster %s #%d", sp->id, i);
			TextData td = { 0 };
			td.text = txt;
			td.text_len = strlen(txt);
			snprintf(td.font_family, sizeof td.font_family, "Segoe UI");
			td.font_size = 48.0f + (float)(rnd() * 72.0);
			td.leading = 1.2f;
			td.mat[0] = 1.0; td.mat[3] = 1.0;
			td.x = (float)(rnd() * (sp->w * 0.6));
			td.y = (float)(rnd() * (sp->h * 0.8));
			td.color[0] = td.color[1] = td.color[2] = td.color[3] = 1.0f;
			layer_new_text(&s, &td);
		} else {
			add_raster_content(&s, sp->w, sp->h, rnd() < sp->full_cov_share, i);
			if (rnd() < sp->fx_share) add_fx_to_active(&s, i);
			if (rnd() < sp->mask_share) layer_add_mask(&s, false);
			if (rnd() < sp->clip_share && s.doc->active > 0) cmd_run(&s, "layer.clippingMask");
		}

		if (rnd() < sp->opacity_lt1_share)
			layer_set_opacity(&s, s.doc->active, 0.35f + 0.60f * (float)rnd(), true);
		if (rnd() < 0.30)
			layer_set_blend(&s, s.doc->active, modes[i % (sizeof modes / sizeof modes[0])]);
		if (rnd() < sp->hidden_share)
			layer_set_visible(&s, s.doc->active, false);
	}

	wchar_t path[512];
	swprintf(path, 512, L"%ls\\%hs.pcc", out_dir, sp->id);
	double t0 = (double)plat_ticks() * 1000.0 / (double)plat_tick_freq();
	char err[256] = { 0 };
	bool ok = io_save(s.doc, path, 90, err, sizeof err);
	double ms = (double)plat_ticks() * 1000.0 / (double)plat_tick_freq() - t0;
	printf("%-3s %dx%d layers=%d -> %s (save %.0f ms)\n", sp->id, sp->w, sp->h, s.doc->nlayers, ok ? "OK" : "FAIL", ms);
	session_close_document(&s);
}

int main(int argc, char **argv) {
	trace_init();
	spill_configure(L"E:\\cphoto-scratch", 6144LL << 20);
	wchar_t out_dir[256] = L"E:\\cphoto-stress\\matrix";
	const char *target = "all";
	if (argc >= 2) MultiByteToWideChar(CP_UTF8, 0, argv[1], -1, out_dir, 256);
	if (argc >= 3) target = argv[2];
	CreateDirectoryW(L"E:\\cphoto-stress", NULL);
	CreateDirectoryW(out_dir, NULL);

	for (size_t i = 0; i < sizeof SPECS / sizeof SPECS[0]; i++) {
		if (strcmp(target, "all") != 0 && strcmp(target, SPECS[i].id) != 0) continue;
		build_spec(&SPECS[i], out_dir);
	}
	return 0;
}
