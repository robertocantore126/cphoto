/* Persistent gradient preset library (%LOCALAPPDATA%\cphoto\gradients.dat) + converters. */
#define PC_MEM_TAG MEM_UI
#include "gui_grad_presets.h"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shlobj.h>
#include <stdio.h>
#include <string.h>

#define GRAD_FILE_MAGIC "CPGRAD01"

static GradPreset g_presets[GRAD_PRESET_MAX];
static int g_npresets;
static int g_builtin_n;
static bool g_inited;

static const char *GRAD_GROUPS[14] = {
	"Basics", "Blues", "Purples", "Pinks", "Reds", "Oranges", "Greens",
	"Grays", "Chrome", "Cloud", "Iridescent", "Pastels", "Neutrals", "Custom"
};

static void make_stops(const char *group, const char *name, const uint32_t *cols, int nc, float a0, float a1) {
	if (g_npresets >= GRAD_PRESET_MAX) return;
	GradPreset *p = &g_presets[g_npresets++];
	memset(p, 0, sizeof *p);
	snprintf(p->name, sizeof p->name, "%s", name);
	snprintf(p->group, sizeof p->group, "%s", group);
	p->builtin = true;
	FxGradient *g = &p->grad;
	g->nc = iclamp(nc, 2, FX_MAX_STOPS);
	g->na = 2;
	g->aat[0] = 0.0f; g->aat[1] = 1.0f;
	g->aalpha[0] = a0; g->aalpha[1] = a1;
	for (int i = 0; i < FX_MAX_STOPS; i++) { g->cmid[i] = 0.5f; g->amid[i] = 0.5f; }
	g->method = GRAD_METHOD_PERCEPTUAL;
	g->smoothness = 1.0f;
	g->scale = 1.0f;
	for (int i = 0; i < g->nc; i++) {
		g->cat[i] = (float)i / (float)(g->nc - 1);
		g->crgb[i][0] = (float)((cols[i] >> 16) & 255u) / 255.0f;
		g->crgb[i][1] = (float)((cols[i] >> 8) & 255u) / 255.0f;
		g->crgb[i][2] = (float)(cols[i] & 255u) / 255.0f;
	}
}

static void add_seed_group(const char *group, const char *prefix, const uint32_t (*rows)[4], const uint8_t *lens, int n) {
	for (int i = 0; i < n; i++) {
		char nm[48];
		snprintf(nm, sizeof nm, "%s_%02d", prefix, i + 1);
		make_stops(group, nm, rows[i], lens[i], 1.0f, 1.0f);
	}
}

static void init_builtins(void) {
	g_npresets = 0;
	static const uint32_t fgbg[2] = { 0x000000, 0xFFFFFF }, bw[2] = { 0x000000, 0xFFFFFF };
	make_stops("Basics", "Foreground to Background", fgbg, 2, 1.0f, 1.0f);
	g_presets[0].grad.ckind[0] = GRAD_STOP_FG; g_presets[0].grad.ckind[1] = GRAD_STOP_BG;
	make_stops("Basics", "Foreground to Transparent", fgbg, 2, 1.0f, 0.0f);
	g_presets[1].grad.ckind[0] = GRAD_STOP_FG; g_presets[1].grad.ckind[1] = GRAD_STOP_FG;
	make_stops("Basics", "Black, White", bw, 2, 1.0f, 1.0f);

	static const uint32_t BLUES[6][4] = {
		{0x0b3d91,0x4fa3e0}, {0x1c2a5a,0x3f6fd8,0xa8d4ff}, {0x00b4d8,0x03045e},
		{0x5ec8f2,0xe6f6ff}, {0x253b80,0x20b2aa}, {0x89c2ff,0x1d4ed8,0x0a1a40}
	};
	static const uint8_t BLEN[6] = { 2, 3, 2, 2, 2, 3 };
	add_seed_group("Blues", "Blue", BLUES, BLEN, 6);

	static const uint32_t PURPLES[6][4] = {
		{0x3c096c,0xc77dff}, {0x5a189a,0xe0aaff}, {0x240046,0x7b2cbf,0xf3d9ff},
		{0x9d4edd,0x4361ee}, {0x6a0572,0xab83a1}, {0x2d0b59,0xff6fd8}
	};
	static const uint8_t PLEN[6] = { 2, 2, 3, 2, 2, 2 };
	add_seed_group("Purples", "Purple", PURPLES, PLEN, 6);

	static const uint32_t PINKS[6][4] = {
		{0xff4d8d,0xffd1e1}, {0xc9184a,0xff8fab}, {0xff70a6,0xffd670},
		{0x8e2c5a,0xf7a1c4,0xfff0f5}, {0xff5fa2,0xa855f7}, {0xffc2d6,0xff2e63}
	};
	static const uint8_t PKLEN[6] = { 2, 2, 2, 3, 2, 2 };
	add_seed_group("Pinks", "Pink", PINKS, PKLEN, 6);

	static const uint32_t REDS[6][4] = {
		{0x7f0000,0xff3b30}, {0xd00000,0xffba08}, {0x370617,0x9d0208,0xf48c06},
		{0xe5383b,0xf5f3f4}, {0xa4161a,0x0b090a}, {0xff595e,0xffca3a}
	};
	static const uint8_t RLEN[6] = { 2, 2, 3, 2, 2, 2 };
	add_seed_group("Reds", "Red", REDS, RLEN, 6);

	static const uint32_t ORANGES[6][4] = {
		{0xff6d00,0xffd60a}, {0xe85d04,0xffba08}, {0x9c3d0b,0xff9e40,0xfff1d6},
		{0xff7b00,0xff0054}, {0xfb8500,0x023047}, {0xffb703,0xfb5607}
	};
	static const uint8_t OLEN[6] = { 2, 2, 3, 2, 2, 2 };
	add_seed_group("Oranges", "Orange", ORANGES, OLEN, 6);

	static const uint32_t GREENS[6][4] = {
		{0x004b23,0x70e000}, {0x2d6a4f,0xb7e4c7}, {0x1b4332,0x40916c,0xd8f3dc},
		{0x38b000,0xccff33}, {0x0b6e4f,0x08a0a8}, {0x606c38,0xdda15e}
	};
	static const uint8_t GLEN[6] = { 2, 2, 3, 2, 2, 2 };
	add_seed_group("Greens", "Green", GREENS, GLEN, 6);

	static const uint32_t GRAYS[6][4] = {
		{0x212529,0xf8f9fa}, {0x495057,0xdee2e6}, {0x000000,0x6c757d,0xffffff},
		{0x343a40,0xadb5bd,0x343a40}, {0x8d99ae,0x2b2d42}, {0xe9ecef,0xced4da,0x868e96}
	};
	static const uint8_t GYLEN[6] = { 2, 2, 3, 3, 2, 3 };
	add_seed_group("Grays", "Gray", GRAYS, GYLEN, 6);

	/* hard light and dark bands, as polished metal has them */
	static const uint32_t steel[8] = { 0xf4f7fb, 0x9aa7bd, 0xffffff, 0x5d6880, 0xdfe6f2, 0x39415a, 0xc3cde0, 0xffffff };
	static const uint32_t gold[7] = { 0xfff6cf, 0xc98f2b, 0xfff9e3, 0x8a5716, 0xf7d774, 0xb87a1f, 0xfff1b8 };
	static const uint32_t rose[7] = { 0xfff0f4, 0xe59ab4, 0xffffff, 0xb4607f, 0xffd3df, 0xd98aa6, 0xfff7fa };
	static const uint32_t oil[8] = { 0xffd6f5, 0x9ec5ff, 0xe6fff4, 0xb59cff, 0xffffff, 0x7fe3e0, 0xffc2e0, 0xd9c8ff };
	static const uint32_t pearl[7] = { 0xffffff, 0xffe3f1, 0xdff3ff, 0xfffbe0, 0xe8dcff, 0xe0fff3, 0xffffff };
	make_stops("Chrome", "Steel", steel, 8, 1.0f, 1.0f);
	make_stops("Chrome", "Gold", gold, 7, 1.0f, 1.0f);
	make_stops("Chrome", "Rose gold", rose, 7, 1.0f, 1.0f);
	make_stops("Chrome", "Oil", oil, 8, 1.0f, 1.0f);
	make_stops("Chrome", "Pearl", pearl, 7, 1.0f, 1.0f);

	static const uint32_t CLOUD[4][4] = {
		{0x7a99b8,0xedf2f7}, {0x4d708c,0xb7c9db,0xf2f5fa},
		{0xa0b8c9,0x6e90ab,0xe6edf5}, {0x364d63,0x90b0c9,0xdde5ed,0xfafbfc}
	};
	static const uint8_t CLEN[4] = { 2, 3, 3, 4 };
	add_seed_group("Cloud", "Cloud", CLOUD, CLEN, 4);

	static const uint32_t SPEC[7] = { 0xFF0000, 0xFFFF00, 0x00FF00, 0x00FFFF, 0x0000FF, 0xFF00FF, 0xFF0000 };
	static const uint32_t IRID[5][4] = {
		{0xd93870,0xf2cc50,0x38d9a1}, {0x4a1d6e,0x38b6b6,0x7ce092,0x4c4ca8},
		{0xd9ba8c,0x38b878,0x87c8d9}, {0x52184a,0x9e3232,0x9ec945,0x329e70},
		{0x7ed97e,0x8c287e}
	};
	static const uint8_t ILEN[5] = { 3, 4, 3, 4, 2 };
	make_stops("Iridescent", "Spectrum", SPEC, 7, 1.0f, 1.0f);
	add_seed_group("Iridescent", "Iridescent", IRID, ILEN, 5);
	static const uint32_t candy[6] = { 0xff9ecf, 0xc7a6ff, 0x8fd8ff, 0xa9ffd9, 0xfff3a6, 0xffb3a7 };
	static const uint32_t lagoon[5] = { 0x5b5bff, 0x4fd0ff, 0xc9fff4, 0xff9df0, 0x7a4dff };
	make_stops("Iridescent", "Candy", candy, 6, 1.0f, 1.0f);
	make_stops("Iridescent", "Lagoon", lagoon, 5, 1.0f, 1.0f);

	static const uint32_t PASTELS[4][4] = {
		{0xe8c4c4,0xf5e6d8}, {0xd6e6f2,0xe6d6f2,0xf5edf7},
		{0xcde8d5,0xf2e2ba,0xf7f0e6}, {0xf2d5e5,0xc9e4f2,0xe8f5e9}
	};
	static const uint8_t PSLEN[4] = { 2, 3, 3, 3 };
	add_seed_group("Pastels", "Pastels", PASTELS, PSLEN, 4);

	static const uint32_t ow1[2] = { 0xf7f4ef, 0xe8e2d6 }, ow2[3] = { 0xf2efe8, 0xd9d2c5, 0xfaf8f4 };
	static const uint32_t sd1[2] = { 0xc4a882, 0xe8d5b7 }, sd2[3] = { 0xa89070, 0xd4c4a8, 0xf0e6d2 };
	make_stops("Neutrals", "Off white_01", ow1, 2, 1.0f, 1.0f);
	make_stops("Neutrals", "Off white_02", ow2, 3, 1.0f, 1.0f);
	make_stops("Neutrals", "Sand_01", sd1, 2, 1.0f, 1.0f);
	make_stops("Neutrals", "Sand_02", sd2, 3, 1.0f, 1.0f);
	g_builtin_n = g_npresets;
}

static void presets_path(wchar_t *out, size_t cap) {
	wchar_t dir[MAX_PATH];
	if (SUCCEEDED(SHGetFolderPathW(NULL, CSIDL_LOCAL_APPDATA, NULL, 0, dir))) {
		wchar_t sub[MAX_PATH];
		if (plat_wfmt(sub, MAX_PATH, L"%s\\cphoto", dir)) {
			CreateDirectoryW(sub, NULL);
			if (plat_wfmt(out, cap, L"%s\\gradients.dat", sub)) return;
		}
	}
	wcsncpy(out, L"cphoto_gradients.dat", cap - 1);
	out[cap - 1] = 0;
}

static void presets_save(void) {
	wchar_t path[520], tmp[528];
	presets_path(path, 520);
	if (!plat_wfmt(tmp, 528, L"%s.tmp", path)) return;
	FILE *f = _wfopen(tmp, L"wb");
	if (!f) return;
	int32_t nu = g_npresets - g_builtin_n;
	bool ok = fwrite(GRAD_FILE_MAGIC, 8, 1, f) == 1 && fwrite(&nu, 4, 1, f) == 1;
	for (int i = g_builtin_n; i < g_npresets && ok; i++) {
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
			snprintf(p.group, sizeof p.group, "Custom");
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

int grad_presets_group_count(void) { return (int)(sizeof GRAD_GROUPS / sizeof *GRAD_GROUPS); }

const char *grad_presets_group_name(int gi) {
	int n = grad_presets_group_count();
	return (gi >= 0 && gi < n) ? GRAD_GROUPS[gi] : "";
}

int grad_presets_add(const char *name, const FxGradient *g) {
	if (!g_inited) grad_presets_init();
	if (!g || g_npresets >= GRAD_PRESET_MAX) return -1;
	GradPreset *p = &g_presets[g_npresets];
	memset(p, 0, sizeof *p);
	snprintf(p->name, sizeof p->name, "%s", (name && name[0]) ? name : "Custom Gradient");
	snprintf(p->group, sizeof p->group, "Custom");
	p->grad = *g;
	p->grad.has_vec = false;
	p->builtin = false;
	int idx = g_npresets++;
	presets_save();
	return idx;
}

bool grad_presets_rename(int idx, const char *name) {
	if (!g_inited) grad_presets_init();
	if (idx < g_builtin_n || idx >= g_npresets || !name || !name[0]) return false;
	snprintf(g_presets[idx].name, sizeof g_presets[idx].name, "%s", name);
	presets_save();
	return true;
}

bool grad_presets_delete(int idx) {
	if (!g_inited) grad_presets_init();
	if (idx < g_builtin_n || idx >= g_npresets) return false;
	for (int i = idx; i + 1 < g_npresets; i++) g_presets[i] = g_presets[i + 1];
	g_npresets--;
	presets_save();
	return true;
}

bool grad_presets_update(int idx, const FxGradient *g) {
	if (!g_inited) grad_presets_init();
	if (idx < g_builtin_n || idx >= g_npresets || !g) return false;
	g_presets[idx].grad = *g;
	g_presets[idx].grad.has_vec = false;
	presets_save();
	return true;
}

void grad_draw_ramp_rect_ex(Ui *u, Rect r, const FxGradient *g, bool selected, bool show_reverse) {
	int w = rect_w(r), h = rect_h(r);
	if (w <= 2 || h <= 2 || !g) return;
	FxGradLut lut;
	op_gradient_lut_build(g, &lut);
	int chk = imax(1, S(u, 4));
	bool rev = show_reverse && g->reverse;
	/* direct pixel writes: stay inside the clip (and so the framebuffer) like the fb_ calls do */
	Rect wr = rect_isect(rect_make(r.x0 + 1, r.y0 + 1, r.x1 - 1, r.y1 - 1), u->fb.clip);
	for (int y = wr.y0; y < wr.y1; y++) {
		int cy = (y - r.y0) / chk;
		uint32_t *row = u->fb.px + (size_t)y * u->fb.w;
		for (int x = wr.x0; x < wr.x1; x++) {
			float t = (float)(x - r.x0 - 1) / (float)imax(1, w - 3);
			float col[4];
			op_gradient_lut_sample(&lut, rev ? 1.0f - t : t, col);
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

void grad_draw_ramp_rect(Ui *u, Rect r, const FxGradient *g, bool selected) {
	grad_draw_ramp_rect_ex(u, r, g, selected, true);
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
	if (l && l->kind == LAYER_FILL && l->fill_kind == FILL_GRADIENT) {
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
