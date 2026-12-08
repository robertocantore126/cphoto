/* Additional Layer Style pages (FX2 Blending Options, FX3 Pattern/Texture/Contour,
 * FX5 Global Light, FX6 Scale Effects). */
#define PC_MEM_TAG MEM_UI
#include "app.h"
#include "gui_dialog.h"
#include "psd_fx.h"
#include "ops.h"
#include <shlobj.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static const char *PAT_NAMES[6] = {
	"Checkerboard", "Diagonal Stripes", "Dots", "Crosshatch", "Brick", "Hex Grid",
};

/* The Pattern dropdown: the document's own patterns (from the PSD it was opened from) first, by
 * name, then the built-in tiles. A built-in clears pat_id; a document pattern sets it. */
#define PAT_ROW_DOC 32
static bool pattern_row(App *a, uint32_t id, int x, int *y, char pat_id[FX_PAT_ID], int *builtin, bool *link) {
	const Document *d = a->s.doc;
	int nd = d ? imin(d->npatterns, PAT_ROW_DOC) : 0;
	const char *items[PAT_ROW_DOC + 6];
	char names[PAT_ROW_DOC][64];
	for (int i = 0; i < nd; i++) {
		snprintf(names[i], sizeof names[i], "%s", d->patterns[i]->name[0] ? d->patterns[i]->name : d->patterns[i]->id);
		items[i] = names[i];
	}
	for (int k = 0; k < 6; k++) items[nd + k] = PAT_NAMES[k];
	int sel = nd + iclamp(*builtin, 0, 5);
	for (int i = 0; i < nd; i++) if (pat_id[0] && !strcmp(pat_id, d->patterns[i]->id)) sel = i;
	if (!app_fx_drop_row(&a->ui, id, "Pattern", x, y, items, nd + 6, &sel)) return false;
	if (sel < nd) {
		if (!pat_id[0]) *link = true; /* Photoshop's default: Link with Layer */
		snprintf(pat_id, FX_PAT_ID, "%s", d->patterns[sel]->id);
	} else {
		pat_id[0] = 0;
		*builtin = sel - nd;
	}
	return true;
}

static bool blend_if_range_row(Ui *u, uint32_t id, const char *label, int x, int *y, int w, uint8_t v[4]) {
	int fh = S(u, 22), lw = S(u, 105);
	draw_text(&u->fb, rect_xywh(x, *y, lw, fh), label, FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	int gx = x + lw, gw = imax(S(u, 80), w - lw), gh = S(u, 12);
	Rect bar = rect_xywh(gx, *y + S(u, 4), gw, gh);
	int seg = 32;
	for (int s = 0; s < seg; s++) {
		int x0 = bar.x0 + s * gw / seg, x1 = bar.x0 + (s + 1) * gw / seg;
		int lum = (s * 255) / (seg - 1);
		fill_rect(&u->fb, rect_make(x0, bar.y0, x1, bar.y1), rgb(lum, lum, lum));
	}
	stroke_rrect(&u->fb, bar, 0, 1.0f, u->t.field_border);
	for (int h = 0; h < 4; h++) {
		int px = bar.x0 + (int)v[h] * gw / 255;
		Color col = (h < 2) ? rgb(30, 30, 30) : rgb(240, 240, 240);
		fill_rect(&u->fb, rect_make(px - 2, bar.y0 - 2, px + 3, bar.y1 + 2), col);
		stroke_rrect(&u->fb, rect_make(px - 2, bar.y0 - 2, px + 3, bar.y1 + 2), 0, 1.0f, u->t.accent);
	}
	*y += fh;
	bool ch = false;
	int fw = imax(S(u, 44), (gw - S(u, 12)) / 4);
	for (int h = 0; h < 4; h++) {
		float fv = (float)v[h];
		float lo = h == 0 ? 0.0f : (float)v[h - 1];
		float hi = h == 3 ? 255.0f : (float)v[h + 1];
		Rect fr = rect_xywh(gx + h * (fw + S(u, 4)), *y, fw, fh);
		if (ui_number(u, id + (uint32_t)h, fr, &fv, lo, hi, 1.0f, NULL, 0)) {
			int iv = iclamp((int)lroundf(fv), (int)lo, (int)hi);
			if (iv != (int)v[h]) { v[h] = (uint8_t)iv; ch = true; }
		}
	}
	*y += fh + S(u, 6);
	return ch;
}

bool app_fx_draw_advanced_blending(App *a, Layer *l, int rx, int *ry, int rw) {
	Ui *u = &a->ui;
	bool ch = false;
	static const char *ko_items[] = { "None", "Shallow", "Deep" };
	static const char *ch_items[] = { "Gray", "Red", "Green", "Blue" };
	ch |= app_fx_drop_row(u, uid("fx.bo.ko", 0), "Knockout", rx, ry, ko_items, 3, &l->knockout);
	int fh = S(u, 22), hw = (rw - S(u, 8)) / 2;
	ch |= ui_checkbox(u, uid("fx.bo.bi", 0), rect_xywh(rx, *ry, hw, fh), "Blend Interior Effects", &l->blend_interior);
	ch |= ui_checkbox(u, uid("fx.bo.bc", 0), rect_xywh(rx + hw + S(u, 8), *ry, hw, fh), "Blend Clipped as Group", &l->blend_clipped);
	*ry += fh + S(u, 2);
	ch |= ui_checkbox(u, uid("fx.bo.ts", 0), rect_xywh(rx, *ry, hw, fh), "Transparency Shapes", &l->trans_shapes);
	ch |= ui_checkbox(u, uid("fx.bo.mh", 0), rect_xywh(rx + hw + S(u, 8), *ry, hw, fh), "Mask Hides Effects", &l->mask_hides_fx);
	*ry += fh + S(u, 6);
	a->fx_blend_if_ch = iclamp(a->fx_blend_if_ch, 0, 3);
	app_fx_drop_row(u, uid("fx.bo.bch", 0), "Blend If", rx, ry, ch_items, 4, &a->fx_blend_if_ch);
	ch |= blend_if_range_row(u, uid("fx.bo.bit", a->fx_blend_if_ch), "This Layer", rx, ry, rw, l->blend_if[a->fx_blend_if_ch]);
	ch |= blend_if_range_row(u, uid("fx.bo.biu", a->fx_blend_if_ch), "Underlying", rx, ry, rw, l->blend_if[a->fx_blend_if_ch] + 4);
	return ch;
}

bool app_fx_draw_pattern_overlay(App *a, FxEffect *e, int x, int *y, int w) {
	Ui *u = &a->ui;
	if (false) {
		draw_text(&u->fb, rect_xywh(x, *y, w, S(u, 24)), "Pattern Overlay off (CPHOTO_PATTERN_OVERLAY=0).", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
		return false;
	}
	bool ch = false;
	ch |= app_fx_blend_row(u, uid("fx.po.bm", 0), "Blend Mode", x, y, w, &e->blend);
	ch |= app_fx_pct_row(u, uid("fx.po.op", 0), "Opacity", x, y, w, &e->opacity, 100.0f);
	ch |= pattern_row(a, uid("fx.po.pat", 0), x, y, e->pat_id, &e->pat_kind, &e->pat_link);
	float sc = fclamp(e->pat_scale * 100.0f, 1.0f, 1000.0f);
	if (app_fx_slider_row(u, uid("fx.po.sc", 0), "Scale", x, y, w, &sc, 1.0f, 1000.0f, 100.0f, "%", 0)) {
		e->pat_scale = sc / 100.0f;
		ch = true;
	}
	ch |= app_fx_slider_row(u, uid("fx.po.an", 0), "Angle", x, y, w, &e->pat_angle, -180.0f, 180.0f, 0.0f, "\xC2\xB0", 0);
	ch |= app_fx_slider_row(u, uid("fx.po.ox", 0), "Off X", x, y, w, &e->pat_phase[0], -400.0f, 400.0f, 0.0f, "px", 0);
	ch |= app_fx_slider_row(u, uid("fx.po.oy", 0), "Off Y", x, y, w, &e->pat_phase[1], -400.0f, 400.0f, 0.0f, "px", 0);
	return ch;
}

bool app_fx_draw_stroke_fill(App *a, FxEffect *e, int x, int *y, int w) {
	Ui *u = &a->ui;
	bool ch = false;
	if (false) {
		if (app_fx_color_row(a, uid("fx.st.cl", 0), "Color", x, y, w, e->rgb)) { e->has_grad = false; e->fill_type = 0; ch = true; }
		return ch;
	}
	static const char *fills[] = { "Color", "Gradient", "Pattern" };
	int ft = iclamp(e->fill_type, 0, 2);
	if (app_fx_drop_row(u, uid("fx.st.ft", 0), "Fill Type", x, y, fills, 3, &ft)) {
		e->fill_type = ft;
		e->has_grad = (ft == 1);
		ch = true;
	}
	if (e->fill_type == 1) {
		static const char *gstyles[] = { "Linear", "Radial", "Angle", "Reflected", "Diamond", "Shape Burst" };
		if (e->grad.nc < 2) {
			FxEffect def = fx_effect_default(FX_GRADIENT_OVERLAY);
			e->grad = def.grad;
		}
		e->has_grad = true;
		ch |= app_fx_gradient_swatch_row(a, uid("fx.st.gsw", 0), "Gradient", x, y, w, &e->grad);
		ch |= ui_checkbox(u, uid("fx.st.grv", 0), rect_xywh(x + S(u, 105), *y, S(u, 90), S(u, 24)), "Reverse", &e->grad.reverse);
		ch |= ui_checkbox(u, uid("fx.st.gdt", 0), rect_xywh(x + S(u, 200), *y, S(u, 90), S(u, 24)), "Dither", &e->grad.dither);
		*y += S(u, 30);
		ch |= app_fx_drop_row(u, uid("fx.st.gs", 0), "Style", x, y, gstyles, 6, &e->grad.style);
		ch |= app_fx_slider_row(u, uid("fx.st.ga", 0), "Angle", x, y, w, &e->grad.angle, -180.0f, 180.0f, 90.0f, "\xC2\xB0", 0);
	} else if (e->fill_type == 2) {
		e->has_grad = false;
		ch |= pattern_row(a, uid("fx.st.pt", 0), x, y, e->pat_id, &e->pat_kind, &e->pat_link);
		float sc = fclamp(e->pat_scale * 100.0f, 1.0f, 1000.0f);
		if (app_fx_slider_row(u, uid("fx.st.ps2", 0), "Scale", x, y, w, &sc, 1.0f, 1000.0f, 100.0f, "%", 0)) {
			e->pat_scale = sc / 100.0f;
			ch = true;
		}
		ch |= app_fx_slider_row(u, uid("fx.st.pa", 0), "Angle", x, y, w, &e->pat_angle, -180.0f, 180.0f, 0.0f, "\xC2\xB0", 0);
	} else {
		e->has_grad = false;
		ch |= app_fx_color_row(a, uid("fx.st.cl", 0), "Color", x, y, w, e->rgb);
	}
	return ch;
}

static void apply_contour_preset(FxContour *c, int preset) {
	static const char *NAMES[5] = { "Linear", "Cone", "Gaussian", "Ring", "Double Ring" };
	static const int NP[5] = { 2, 3, 5, 5, 7 };
	static const float PI[5][7] = {
		{ 0, 255 },
		{ 0, 128, 255 },
		{ 0, 64, 128, 192, 255 },
		{ 0, 64, 128, 192, 255 },
		{ 0, 42, 85, 128, 170, 212, 255 },
	};
	static const float PO[5][7] = {
		{ 0, 255 },
		{ 0, 255, 0 },
		{ 0, 92, 255, 92, 0 },
		{ 0, 255, 0, 255, 0 },
		{ 0, 255, 0, 255, 0, 255, 0 },
	};
	static const uint8_t PC[5][7] = {
		{ 0, 0 },
		{ 0, 1, 0 },
		{ 0, 0, 0, 0, 0 },
		{ 0, 1, 1, 1, 0 },
		{ 0, 1, 1, 1, 1, 1, 0 },
	};
	int p = iclamp(preset, 0, 4);
	memset(c, 0, sizeof *c);
	c->n = NP[p];
	snprintf(c->name, sizeof c->name, "%s", NAMES[p]);
	for (int i = 0; i < c->n; i++) {
		c->in[i] = PI[p][i] / 255.0f;
		c->out[i] = PO[p][i] / 255.0f;
		c->corner[i] = PC[p][i];
	}
}

bool app_fx_contour_row(Ui *u, uint32_t id, const char *label, int x, int *y, FxContour *c) {
	static const char *contours[] = { "Linear", "Cone", "Gaussian", "Ring", "Double Ring" };
	int cs = c->n == 3 ? 1 : (c->n == 5 ? (c->out[1] > 0.7f ? 3 : 2) : (c->n >= 7 ? 4 : 0));
	if (app_fx_drop_row(u, id, label, x, y, contours, 5, &cs)) {
		apply_contour_preset(c, cs);
		return true;
	}
	return false;
}

bool app_fx_contour_aa_row(Ui *u, uint32_t id, const char *label, int x, int *y, FxContour *c, bool *aa) {
	int row_y = *y;
	bool ch = app_fx_contour_row(u, id, label, x, y, c);
	if (aa) ch |= ui_checkbox(u, id ^ 0x4444u, rect_xywh(x + S(u, 274), row_y, S(u, 110), S(u, 24)), "Anti-aliased", aa);
	return ch;
}

bool app_fx_draw_shadow_tail(Ui *u, FxEffect *e, int x, int *y, int w, bool inner) {
	bool ch = app_fx_contour_aa_row(u, uid("fx.sh.cnt", inner), "Contour", x, y, &e->contour, &e->anti_alias);
	ch |= app_fx_pct_row(u, uid("fx.sh.ns", inner), "Noise", x, y, w, &e->noise, 0.0f);
	if (!inner) {
		int fh = S(u, 24);
		ch |= ui_checkbox(u, uid("fx.sh.ko", 0), rect_xywh(x, *y, w, fh), "Layer Knocks Out Drop Shadow", &e->knocks_out);
		*y += fh + S(u, 6);
	}
	return ch;
}

bool app_fx_draw_bevel_extra(App *a, FxEffect *e, int x, int *y, int w) {
	Ui *u = &a->ui;
	bool ch = false;
	ch |= app_fx_contour_row(u, uid("fx.bv.cnt", 0), "Gloss Contour", x, y, &e->gloss);
	ch |= app_fx_contour_row(u, uid("fx.bv.scnt", 0), "Contour", x, y, &e->contour);
	int fh = S(u, 22);
	if (ui_checkbox(u, uid("fx.bv.tex", 0), rect_xywh(x, *y, w, fh), "Texture", &e->bevel_tex)) ch = true;
	*y += fh + S(u, 4);
	if (e->bevel_tex) {
		ch |= pattern_row(a, uid("fx.bv.tpt", 0), x, y, e->tex_id, &e->tex_pat, &e->tex_link);
		float sc = fclamp(e->tex_scale * 100.0f, 1.0f, 1000.0f);
		if (app_fx_slider_row(u, uid("fx.bv.tsc", 0), "Scale", x, y, w, &sc, 1.0f, 1000.0f, 100.0f, "%", 0)) {
			e->tex_scale = sc / 100.0f;
			ch = true;
		}
		float dp = fclamp(e->tex_depth * 100.0f, -1000.0f, 1000.0f);
		if (app_fx_slider_row(u, uid("fx.bv.tdp", 0), "Depth", x, y, w, &dp, -1000.0f, 1000.0f, 100.0f, "%", 0)) {
			e->tex_depth = dp / 100.0f;
			ch = true;
		}
		if (ui_checkbox(u, uid("fx.bv.tiv", 0), rect_xywh(x, *y, w, fh), "Invert Texture", &e->tex_invert)) ch = true;
		*y += fh + S(u, 4);
		ch |= app_fx_slider_row(u, uid("fx.bv.tox", 0), "Off X", x, y, w, &e->tex_phase[0], -400.0f, 400.0f, 0.0f, "px", 0);
		ch |= app_fx_slider_row(u, uid("fx.bv.toy", 0), "Off Y", x, y, w, &e->tex_phase[1], -400.0f, 400.0f, 0.0f, "px", 0);
	}
	return ch;
}

bool app_fx_draw_global_light_chk(App *a, FxEffect *e, int x, int *y, int w) {
	if (!a->s.doc) return false;
	Ui *u = &a->ui;
	int fh = S(u, 22);
	bool ch = ui_checkbox(u, uid("fx.gl.use", e->kind), rect_xywh(x, *y, w, fh), "Use Global Light", &e->use_global_light);
	if (ch && e->use_global_light) {
		e->angle = a->s.doc->global_light_angle;
		e->altitude = a->s.doc->global_light_altitude;
	}
	*y += fh + S(u, 4);
	return ch;
}

void app_draw_global_light_dialog(App *a) {
	static int prev_dlg = 0;
	static float ang = 120.0f, alt = 30.0f, sv_ang = 120.0f, sv_alt = 30.0f;
	Document *d = a->s.doc;
	if (!d) { a->dialog = 0; return; }
	if (prev_dlg != a->dialog) {
		prev_dlg = a->dialog;
		sv_ang = ang = d->global_light_angle;
		sv_alt = alt = d->global_light_altitude;
	}
	Ui *u = &a->ui;
	int y = 0;
	Rect c = gui_dialog_begin(a, "Global Light", S(u, 360), S(u, 200), &y);
	int pad = S(u, 18), rw = rect_w(c) - pad * 2;
	bool ch = app_fx_slider_row(u, uid("gl.ang", 0), "Angle", c.x0 + pad, &y, rw, &ang, -180.0f, 180.0f, 120.0f, "\xC2\xB0", 0);
	ch |= app_fx_slider_row(u, uid("gl.alt", 0), "Altitude", c.x0 + pad, &y, rw, &alt, 0.0f, 90.0f, 30.0f, "\xC2\xB0", 0);
	if (ch) doc_set_global_light(&a->s, ang, alt, false);
	int res = gui_dialog_buttons(a, c, uid("gl.btn", 0));
	if (res > 0) { doc_set_global_light(&a->s, ang, alt, true); a->dialog = 0; prev_dlg = 0; }
	else if (res < 0) { doc_set_global_light(&a->s, sv_ang, sv_alt, false); a->dialog = 0; prev_dlg = 0; }
}

void app_draw_scale_fx_dialog(App *a) {
	static int prev_dlg = 0;
	static float pct = 100.0f;
	if (!a->s.doc) { a->dialog = 0; return; }
	if (prev_dlg != a->dialog) { prev_dlg = a->dialog; pct = 100.0f; }
	Ui *u = &a->ui;
	int y = 0;
	Rect c = gui_dialog_begin(a, "Scale Effects", S(u, 360), S(u, 170), &y);
	int pad = S(u, 18), rw = rect_w(c) - pad * 2;
	app_fx_slider_row(u, uid("sfx.pct", 0), "Scale", c.x0 + pad, &y, rw, &pct, 1.0f, 1000.0f, 100.0f, "%", 0);
	int res = gui_dialog_buttons(a, c, uid("sfx.btn", 0));
	if (res > 0) { layer_fx_scale(&a->s, a->s.doc->active, pct * 0.01f); a->dialog = 0; prev_dlg = 0; }
	else if (res < 0) { a->dialog = 0; prev_dlg = 0; }
}

/* ---- Remembered last-used FX defaults (persisted across sessions) ---- */

#define FX_LAST_MAGIC 0x58465043u
#define FX_LAST_VER   1u

typedef struct {
	uint32_t magic, version, elem_size, count;
} FxLastHeader;

static FxEffect g_fx_last[FX_KIND_COUNT];
static bool g_fx_has_last[FX_KIND_COUNT];
static bool g_fx_last_loaded;

static void fx_last_path(wchar_t *out, size_t cap) {
	wchar_t dir[480];
	if (SUCCEEDED(SHGetFolderPathW(NULL, CSIDL_LOCAL_APPDATA, NULL, 0, dir))) {
		_snwprintf(out, cap, L"%s\\cphoto", dir);
		CreateDirectoryW(out, NULL);
		_snwprintf(out, cap, L"%s\\cphoto\\fx_last.bin", dir);
	} else {
		wcsncpy(out, L"cphoto_fx_last.bin", cap - 1);
		out[cap - 1] = 0;
	}
}

static void fx_last_load(void) {
	if (g_fx_last_loaded) return;
	g_fx_last_loaded = true;
	wchar_t p[520];
	fx_last_path(p, 520);
	FILE *f = _wfopen(p, L"rb");
	if (!f) return;
	FxLastHeader hdr = { 0 };
	uint8_t has[FX_KIND_COUNT] = { 0 };
	FxEffect eff[FX_KIND_COUNT];
	bool ok = fread(&hdr, sizeof hdr, 1, f) == 1 &&
		hdr.magic == FX_LAST_MAGIC && hdr.version == FX_LAST_VER &&
		hdr.elem_size == (uint32_t)sizeof(FxEffect) && hdr.count == (uint32_t)FX_KIND_COUNT &&
		fread(has, sizeof has, 1, f) == 1 &&
		fread(eff, sizeof eff, 1, f) == 1;
	fclose(f);
	if (!ok) return;
	for (int k = 0; k < FX_KIND_COUNT; k++) {
		if (has[k]) {
			g_fx_has_last[k] = true;
			g_fx_last[k] = eff[k];
		}
	}
}

static void fx_last_save(void) {
	wchar_t p[520], tmp[600];
	fx_last_path(p, 520);
	if (!plat_atomic_temp_path(p, tmp, 600)) return;
	FILE *f = _wfopen(tmp, L"wb");
	if (!f) return;
	FxLastHeader hdr = { FX_LAST_MAGIC, FX_LAST_VER, (uint32_t)sizeof(FxEffect), (uint32_t)FX_KIND_COUNT };
	uint8_t has[FX_KIND_COUNT] = { 0 };
	for (int k = 0; k < FX_KIND_COUNT; k++) has[k] = g_fx_has_last[k] ? 1 : 0;
	bool ok = fwrite(&hdr, sizeof hdr, 1, f) == 1 &&
		fwrite(has, sizeof has, 1, f) == 1 &&
		fwrite(g_fx_last, sizeof g_fx_last, 1, f) == 1;
	if (ok) plat_atomic_commit_file(f, tmp, p);
	else plat_atomic_abort_file(f, tmp);
}

FxEffect app_fx_initial_effect(const Document *d, FxKind kind) {
	fx_last_load();
	if (kind >= 0 && kind < FX_KIND_COUNT && g_fx_has_last[kind]) {
		FxEffect e = g_fx_last[kind];
		e.kind = kind;
		e.enabled = true;
		if (e.pat_id[0] && (!d || !doc_pattern_find(d, e.pat_id))) e.pat_id[0] = 0;
		if (e.tex_id[0] && (!d || !doc_pattern_find(d, e.tex_id))) e.tex_id[0] = 0;
		return e;
	}
	return fx_effect_default(kind);
}

FxEffect *app_fx_ensure_kind(const Document *d, Fx *fx, FxKind kind) {
	if (!fx) return NULL;
	fx->on = true;
	int idx = fx_find_kind(fx, kind);
	if (idx >= 0) {
		fx->e[idx].enabled = true;
		return &fx->e[idx];
	}
	if (fx->n >= FX_MAX_EFFECTS) return NULL;
	fx->e[fx->n] = app_fx_initial_effect(d, kind);
	return &fx->e[fx->n++];
}

void app_fx_remember_fx(const Fx *fx) {
	if (!fx || fx->n <= 0) return;
	fx_last_load();
	bool dirty = false;
	for (int i = 0; i < fx->n; i++) {
		const FxEffect *e = &fx->e[i];
		if (!e->enabled || e->kind < 0 || e->kind >= FX_KIND_COUNT) continue;
		int k = (int)e->kind;
		if (!g_fx_has_last[k] || memcmp(&g_fx_last[k], e, sizeof *e) != 0) {
			g_fx_last[k] = *e;
			g_fx_has_last[k] = true;
			dirty = true;
		}
	}
	if (dirty) fx_last_save();
}
