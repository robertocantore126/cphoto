/* Persistent gradient preset library (%LOCALAPPDATA%\cphoto\gradients.dat) + converters. */
#define PC_MEM_TAG MEM_UI
#include "gui_grad_presets.h"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shlobj.h>
#include <stdio.h>
#include <string.h>

#define GRAD_FILE_MAGIC "CPGRAD01"
#define GRAD_BUILTIN_N 10

static GradPreset g_presets[GRAD_PRESET_MAX];
static int g_npresets;
static bool g_inited;

static void make_2stop(GradPreset *p, const char *name, uint32_t c0, uint32_t c1, float a0, float a1) {
	memset(p, 0, sizeof *p);
	snprintf(p->name, sizeof p->name, "%s", name);
	p->builtin = true;
	FxGradient *g = &p->grad;
	g->nc = 2; g->na = 2;
	g->cat[0] = 0.0f; g->cat[1] = 1.0f;
	g->aat[0] = 0.0f; g->aat[1] = 1.0f;
	g->aalpha[0] = a0; g->aalpha[1] = a1;
	for (int i = 0; i < FX_MAX_STOPS; i++) { g->cmid[i] = 0.5f; g->amid[i] = 0.5f; }
	g->method = GRAD_METHOD_PERCEPTUAL;
	g->smoothness = 1.0f;
	g->scale = 1.0f;
	g->crgb[0][0] = ((c0 >> 16) & 255) / 255.0f;
	g->crgb[0][1] = ((c0 >> 8) & 255) / 255.0f;
	g->crgb[0][2] = (c0 & 255) / 255.0f;
	g->crgb[1][0] = ((c1 >> 16) & 255) / 255.0f;
	g->crgb[1][1] = ((c1 >> 8) & 255) / 255.0f;
	g->crgb[1][2] = (c1 & 255) / 255.0f;
}

static void init_builtins(void) {
	g_npresets = 0;
	make_2stop(&g_presets[g_npresets++], "Foreground to Background", 0x000000, 0xFFFFFF, 1.0f, 1.0f);
	g_presets[0].grad.ckind[0] = GRAD_STOP_FG;
	g_presets[0].grad.ckind[1] = GRAD_STOP_BG;
	make_2stop(&g_presets[g_npresets++], "Foreground to Transparent", 0x000000, 0x000000, 1.0f, 0.0f);
	g_presets[1].grad.ckind[0] = GRAD_STOP_FG;
	g_presets[1].grad.ckind[1] = GRAD_STOP_FG;
	make_2stop(&g_presets[g_npresets++], "Black, White", 0x000000, 0xFFFFFF, 1.0f, 1.0f);
	make_2stop(&g_presets[g_npresets++], "Warm Sunset", 0xFF512F, 0xF09819, 1.0f, 1.0f);
	make_2stop(&g_presets[g_npresets++], "Ocean Blue", 0x1A2980, 0x26D0CE, 1.0f, 1.0f);
	make_2stop(&g_presets[g_npresets++], "Emerald Meadow", 0x11998E, 0x38EF7D, 1.0f, 1.0f);
	make_2stop(&g_presets[g_npresets++], "Royal Violet", 0x4776E6, 0x8E54E9, 1.0f, 1.0f);
	make_2stop(&g_presets[g_npresets++], "Crimson Night", 0x33001B, 0xFF0084, 1.0f, 1.0f);
	make_2stop(&g_presets[g_npresets++], "Neutral Metallic", 0x434343, 0xE8E8E8, 1.0f, 1.0f);

	GradPreset *sp = &g_presets[g_npresets++];
	make_2stop(sp, "Spectrum", 0xFF0000, 0xFF0000, 1.0f, 1.0f);
	static const float cols[7][3] = {
		{ 1, 0, 0 }, { 1, 1, 0 }, { 0, 1, 0 }, { 0, 1, 1 }, { 0, 0, 1 }, { 1, 0, 1 }, { 1, 0, 0 }
	};
	sp->grad.nc = 7;
	for (int i = 0; i < 7; i++) {
		sp->grad.cat[i] = (float)i / 6.0f;
		memcpy(sp->grad.crgb[i], cols[i], 12);
	}
}

static void presets_path(wchar_t *out, size_t cap) {
	wchar_t dir[MAX_PATH];
	if (SUCCEEDED(SHGetFolderPathW(NULL, CSIDL_LOCAL_APPDATA, NULL, 0, dir))) {
		wchar_t sub[MAX_PATH];
		_snwprintf(sub, MAX_PATH, L"%s\\cphoto", dir);
		CreateDirectoryW(sub, NULL);
		_snwprintf(out, cap, L"%s\\gradients.dat", sub);
	} else {
		wcsncpy(out, L"cphoto_gradients.dat", cap - 1);
		out[cap - 1] = 0;
	}
}

static void presets_save(void) {
	wchar_t path[520], tmp[528];
	presets_path(path, 520);
	_snwprintf(tmp, 528, L"%s.tmp", path);
	FILE *f = _wfopen(tmp, L"wb");
	if (!f) return;
	int32_t nu = g_npresets - GRAD_BUILTIN_N;
	bool ok = fwrite(GRAD_FILE_MAGIC, 8, 1, f) == 1 && fwrite(&nu, 4, 1, f) == 1;
	for (int i = GRAD_BUILTIN_N; i < g_npresets && ok; i++) {
		ok = fwrite(g_presets[i].name, sizeof g_presets[i].name, 1, f) == 1
			&& fwrite(&g_presets[i].grad, sizeof g_presets[i].grad, 1, f) == 1;
	}
	fclose(f);
	if (ok) MoveFileExW(tmp, path, MOVEFILE_REPLACE_EXISTING);
	else DeleteFileW(tmp);
}

void grad_presets_init(void) {
	if (g_inited) return;
	g_inited = true;
	init_builtins();
	wchar_t path[520];
	presets_path(path, 520);
	FILE *f = _wfopen(path, L"rb");
	if (!f) return;
	char magic[8];
	int32_t nu = 0;
	if (fread(magic, 8, 1, f) == 1 && memcmp(magic, GRAD_FILE_MAGIC, 8) == 0 && fread(&nu, 4, 1, f) == 1) {
		for (int i = 0; i < nu && g_npresets < GRAD_PRESET_MAX; i++) {
			GradPreset p = { 0 };
			if (fread(p.name, sizeof p.name, 1, f) != 1 || fread(&p.grad, sizeof p.grad, 1, f) != 1) break;
			p.name[sizeof p.name - 1] = 0;
			p.builtin = false;
			g_presets[g_npresets++] = p;
		}
	}
	fclose(f);
}

int grad_presets_count(void) {
	if (!g_inited) grad_presets_init();
	return g_npresets;
}

const GradPreset *grad_presets_get(int idx) {
	if (!g_inited) grad_presets_init();
	if (idx < 0 || idx >= g_npresets) return NULL;
	return &g_presets[idx];
}

void grad_presets_resolve(const App *a, int idx, FxGradient *out) {
	if (!out) return;
	const GradPreset *p = grad_presets_get(idx);
	if (!p) return;
	*out = p->grad;
	if (a) op_gradient_resolve_fg_bg(out, a->s.fg, a->s.bg);
}

int grad_presets_add(const char *name, const FxGradient *g) {
	if (!g_inited) grad_presets_init();
	if (!g || g_npresets >= GRAD_PRESET_MAX) return -1;
	GradPreset *p = &g_presets[g_npresets];
	memset(p, 0, sizeof *p);
	snprintf(p->name, sizeof p->name, "%s", (name && name[0]) ? name : "Custom Gradient");
	p->grad = *g;
	p->grad.has_vec = false;
	p->builtin = false;
	int idx = g_npresets++;
	presets_save();
	return idx;
}

bool grad_presets_rename(int idx, const char *name) {
	if (!g_inited) grad_presets_init();
	if (idx < GRAD_BUILTIN_N || idx >= g_npresets || !name || !name[0]) return false;
	snprintf(g_presets[idx].name, sizeof g_presets[idx].name, "%s", name);
	presets_save();
	return true;
}

bool grad_presets_delete(int idx) {
	if (!g_inited) grad_presets_init();
	if (idx < GRAD_BUILTIN_N || idx >= g_npresets) return false;
	for (int i = idx; i + 1 < g_npresets; i++) g_presets[i] = g_presets[i + 1];
	g_npresets--;
	presets_save();
	return true;
}

bool grad_presets_update(int idx, const FxGradient *g) {
	if (!g_inited) grad_presets_init();
	if (idx < GRAD_BUILTIN_N || idx >= g_npresets || !g) return false;
	g_presets[idx].grad = *g;
	g_presets[idx].grad.has_vec = false;
	presets_save();
	return true;
}

void grad_draw_ramp_rect(Ui *u, Rect r, const FxGradient *g, bool selected) {
	int w = rect_w(r), h = rect_h(r);
	if (w <= 2 || h <= 2 || !g) return;
	FxGradLut lut;
	op_gradient_lut_build(g, &lut);
	int chk = imax(1, S(u, 4));
	for (int y = r.y0 + 1; y < r.y1 - 1; y++) {
		int cy = (y - r.y0) / chk;
		uint32_t *row = u->fb.px + (size_t)y * u->fb.w;
		for (int x = r.x0 + 1; x < r.x1 - 1; x++) {
			float t = (float)(x - r.x0 - 1) / (float)imax(1, w - 3);
			float col[4];
			op_gradient_lut_sample(&lut, g->reverse ? 1.0f - t : t, col);
			float bgv = (((x - r.x0) / chk + cy) & 1) ? 0.72f : 0.50f;
			float al = col[3];
			uint8_t cr = (uint8_t)lroundf(fclamp(col[0] * al + bgv * (1.0f - al), 0, 1) * 255.0f);
			uint8_t cg = (uint8_t)lroundf(fclamp(col[1] * al + bgv * (1.0f - al), 0, 1) * 255.0f);
			uint8_t cb = (uint8_t)lroundf(fclamp(col[2] * al + bgv * (1.0f - al), 0, 1) * 255.0f);
			row[x] = rgb(cr, cg, cb);
		}
	}
	stroke_rrect(&u->fb, r, u->t.radius_sm, selected ? 2.0f : fmax2(1.0f, u->sc), selected ? u->t.accent : u->t.field_border);
}

void grad_from_adjust(const Adjust *adj, FxGradient *g) {
	memset(g, 0, sizeof *g);
	g->na = 2; g->aat[0] = 0.0f; g->aat[1] = 1.0f; g->aalpha[0] = g->aalpha[1] = 1.0f;
	for (int i = 0; i < FX_MAX_STOPS; i++) { g->cmid[i] = 0.5f; g->amid[i] = 0.5f; }
	g->scale = 1.0f;
	if (!adj) { g->nc = 2; g->cat[1] = 1.0f; return; }
	if (adj->grad_n >= 2) {
		g->nc = iclamp(adj->grad_n, 2, imin(FX_MAX_STOPS, 16));
		for (int i = 0; i < g->nc; i++) {
			g->cat[i] = adj->grad_pos[i];
			memcpy(g->crgb[i], adj->grad_stops[i], 12);
			g->cmid[i] = adj->grad_mid[i] > 0.0f ? adj->grad_mid[i] : 0.5f;
		}
	} else {
		g->nc = 2;
		g->cat[0] = 0.0f; g->cat[1] = 1.0f;
		memcpy(g->crgb[0], adj->grad_stop[0], 12);
		memcpy(g->crgb[1], adj->grad_stop[1], 12);
	}
	g->smoothness = fclamp(adj->grad_smooth, 0.0f, 1.0f);
	g->method = iclamp(adj->grad_method, 0, 2);
	g->reverse = adj->grad_reverse;
	g->dither = adj->grad_dither;
	op_gradient_sort_color_stops(g, 0);
}

void grad_to_adjust(const FxGradient *g, Adjust *adj) {
	if (!g || !adj) return;
	int n = iclamp(g->nc, 2, 16);
	adj->grad_n = n;
	for (int i = 0; i < n; i++) {
		adj->grad_pos[i] = fclamp(g->cat[i], 0.0f, 1.0f);
		memcpy(adj->grad_stops[i], g->crgb[i], 12);
		adj->grad_mid[i] = g->cmid[i] > 0.0f ? fclamp(g->cmid[i], 0.05f, 0.95f) : 0.5f;
	}
	memcpy(adj->grad_stop[0], adj->grad_stops[0], 12);
	memcpy(adj->grad_stop[1], adj->grad_stops[n - 1], 12);
	adj->grad_smooth = fclamp(g->smoothness, 0.0f, 1.0f);
	adj->grad_method = iclamp(g->method, 0, 3);
	adj->grad_reverse = g->reverse;
	adj->grad_dither = g->dither;
	adj_grad_bake(adj);
}

void grad_apply_to_active_target(App *a, const FxGradient *src, bool commit) {
	if (!a || !src) return;
	Document *d = a->s.doc;
	const Layer *l = d ? doc_active(d) : NULL;
	if (l && l->kind == LAYER_ADJUSTMENT && l->adjust.kind == ADJ_GRADIENT_MAP) {
		Adjust next = l->adjust;
		grad_to_adjust(src, &next);
		layer_adjust_set(&a->s, d->active, &next, commit);
		return;
	}
	if (l && l->kind == LAYER_FILL && l->fill_kind == FILL_GRADIENT && cphoto_env_on("CPHOTO_FILL_LAYERS")) {
		Layer next = *l;
		FxGradient *dst = &next.fill_grad;
		int style = dst->style;
		float angle = dst->angle, scale = dst->scale;
		bool align = dst->align, has_vec = dst->has_vec;
		float x0 = dst->x0, y0 = dst->y0, x1 = dst->x1, y1 = dst->y1;
		*dst = *src;
		dst->style = style; dst->angle = angle; dst->scale = scale;
		dst->align = align; dst->has_vec = has_vec;
		dst->x0 = x0; dst->y0 = y0; dst->x1 = x1; dst->y1 = y1;
		op_gradient_resolve_fg_bg(dst, a->s.fg, a->s.bg);
		layer_fill_set(&a->s, d->active, &next, commit);
		a->s.grad.custom = *dst;
		a->s.grad.has_custom = true;
		return;
	}
	a->s.grad.custom = *src;
	op_gradient_resolve_fg_bg(&a->s.grad.custom, a->s.fg, a->s.bg);
	a->s.grad.has_custom = true;
}
