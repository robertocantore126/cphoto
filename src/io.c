#define PC_MEM_TAG MEM_IO
#include "io.h"
#include "io_tiles.h"
#include "psd.h"
#include "psd_fx.h"
#include "compose.h"
#include "plat.h"
#include "trace/trace.h"
#include <stdio.h>
#include <wchar.h>

void io_init(void) { plat_image_init(); }

static const wchar_t *ext_of(const wchar_t *p) {
	const wchar_t *dot = wcsrchr(p, L'.');
	return dot ? dot + 1 : L"";
}

bool io_is_native(const wchar_t *path) { return _wcsicmp(ext_of(path), L"pcc") == 0; }

static void base_name(const wchar_t *path, char *out, size_t cap) {
	const wchar_t *s = wcsrchr(path, L'\\');
	const wchar_t *f = wcsrchr(path, L'/');
	if (f > s) s = f;
	s = s ? s + 1 : path;
	plat_utf16_to_utf8(s, out, cap);
}

/* ---- native .pcc ---- */

/* 11 = 10 plus Smart Objects, Type layers, Shape layers, and Document Paths;
 * 10 = 09 plus Color Lookup LUT and Fill layer content;
 * 09 = 08 plus layer groups, advanced blend options, and global light;
 * 08 = 07 plus alpha channels; 07 = 06 plus layer effects (Layer.fx); 06 compresses tiles (io_tiles.h). */
#define PCC_MAGIC "PCCDOC11"
#define PCC_MAGIC_V3 "PCCDOC03"
#define PCC_MAGIC_V2 "PCCDOC02"
#define PCC_MAGIC_V1 "PCCDOC01"

static bool wr(FILE *f, const void *p, size_t n) { return fwrite(p, 1, n, f) == n; }
static bool rd(FILE *f, void *p, size_t n) { return fread(p, 1, n, f) == n; }

/* An adjustment layer's parameters: the kind, then every float the evaluation reads. Integers and
 * floats only, so the record does not depend on the compiler's struct layout. */
static bool wr_adjust(FILE *f, const Adjust *a) {
	int32_t kind = (int32_t)a->kind;
	float v[5 + 4 * 5] = { a->brightness, a->contrast, a->hue, a->saturation, a->lightness };
	for (int i = 0; i < 4; i++) {
		float *o = v + 5 + i * 5;
		o[0] = a->levels[i].in_black; o[1] = a->levels[i].in_white; o[2] = a->levels[i].gamma;
		o[3] = a->levels[i].out_black; o[4] = a->levels[i].out_white;
	}
	return wr(f, &kind, 4) && wr(f, v, sizeof v);
}

/* Format 04 appends the parameters of Exposure, Vibrance, Color Balance, Black & White,
 * Posterize and Threshold, in this order. */
#define ADJ_EXTRA 23
static void adjust_extra(const Adjust *a, float *x) {
	x[0] = a->exposure; x[1] = a->exposure_offset; x[2] = a->exposure_gamma;
	x[3] = a->vibrance; x[4] = a->vibrance_saturation;
	memcpy(x + 5, a->balance, 9 * sizeof(float));
	x[14] = a->balance_preserve ? 1.0f : 0.0f;
	memcpy(x + 15, a->bw, 6 * sizeof(float));
	x[21] = a->posterize; x[22] = a->threshold;
}

static void adjust_from_extra(Adjust *a, const float *x) {
	a->exposure = x[0]; a->exposure_offset = x[1]; a->exposure_gamma = x[2];
	a->vibrance = x[3]; a->vibrance_saturation = x[4];
	memcpy(a->balance, x + 5, 9 * sizeof(float));
	a->balance_preserve = x[14] != 0.0f;
	memcpy(a->bw, x + 15, 6 * sizeof(float));
	a->posterize = x[21]; a->threshold = x[22];
}

static bool wr_adjust_extra(FILE *f, const Adjust *a) {
	float x[ADJ_EXTRA];
	adjust_extra(a, x);
	return wr(f, x, sizeof x);
}

/* Format 05 appends the parameters of the adjustments added in November 2026, in this order:
 * Curves (four channels: a count and 16 input/output pairs, master then red, green, blue) and
 * Photo Filter (colour, density, Preserve Luminosity), Channel Mixer (three rows of four and
 * Monochrome), Black & White's Tint (colour and switch), Hue/Saturation's Colorize and six ranges
 * (a shift and a saturation and lightness change each), Selective Color (four inks for each of the
 * nine ranges and the method) and Gradient Map (two stops, Reverse, Dither). */
#define ADJ5_PER_CURVE (1 + ADJ_CURVE_MAX * 2)
#define ADJ5_PER_FILTER 5
#define ADJ5_PER_MIXER 13
#define ADJ5_PER_TINT 4
#define ADJ5_PER_HS 19
#define ADJ5_PER_SEL 37
#define ADJ5_PER_GRAD 8
#define ADJ5_FILTER_AT (4 * ADJ5_PER_CURVE)
#define ADJ5_MIXER_AT (ADJ5_FILTER_AT + ADJ5_PER_FILTER)
#define ADJ5_TINT_AT (ADJ5_MIXER_AT + ADJ5_PER_MIXER)
#define ADJ5_HS_AT (ADJ5_TINT_AT + ADJ5_PER_TINT)
#define ADJ5_SEL_AT (ADJ5_HS_AT + ADJ5_PER_HS)
#define ADJ5_GRAD_AT (ADJ5_SEL_AT + ADJ5_PER_SEL)
#define ADJ_EXTRA5 (ADJ5_GRAD_AT + ADJ5_PER_GRAD)
static void adjust_extra5(const Adjust *a, float *x) {
	for (int i = 0; i < 4; i++) {
		float *o = x + i * ADJ5_PER_CURVE;
		o[0] = (float)a->curve[i].n;
		for (int k = 0; k < ADJ_CURVE_MAX; k++) {
			o[1 + k * 2] = a->curve[i].p[k].input;
			o[2 + k * 2] = a->curve[i].p[k].output;
		}
	}
	float *f = x + ADJ5_FILTER_AT;
	memcpy(f, a->filter_color, 3 * sizeof(float));
	f[3] = a->filter_density;
	f[4] = a->filter_preserve ? 1.0f : 0.0f;
	float *m = x + ADJ5_MIXER_AT;
	memcpy(m, a->mixer, sizeof a->mixer);
	m[12] = a->mixer_mono ? 1.0f : 0.0f;
	float *t = x + ADJ5_TINT_AT;
	memcpy(t, a->bw_tint, 3 * sizeof(float));
	t[3] = a->bw_tint_on ? 1.0f : 0.0f;
	float *h = x + ADJ5_HS_AT;
	h[0] = a->hs_colorize ? 1.0f : 0.0f;
	for (int i = 0; i < 6; i++) {
		h[1 + i * 3] = a->hs_range[i].hue;
		h[2 + i * 3] = a->hs_range[i].saturation;
		h[3 + i * 3] = a->hs_range[i].lightness;
	}
	float *k = x + ADJ5_SEL_AT;
	memcpy(k, a->sel, sizeof a->sel);
	k[36] = a->sel_relative ? 1.0f : 0.0f;
	float *g = x + ADJ5_GRAD_AT;
	memcpy(g, a->grad_stop, sizeof a->grad_stop);
	g[6] = a->grad_reverse ? 1.0f : 0.0f;
	g[7] = a->grad_dither ? 1.0f : 0.0f;
}

static void adjust_from_extra5(Adjust *a, const float *x) {
	for (int i = 0; i < 4; i++) {
		const float *o = x + i * ADJ5_PER_CURVE;
		a->curve[i].n = iclamp((int)o[0], 0, ADJ_CURVE_MAX);
		for (int k = 0; k < ADJ_CURVE_MAX; k++) {
			a->curve[i].p[k].input = o[1 + k * 2];
			a->curve[i].p[k].output = o[2 + k * 2];
		}
	}
	const float *f = x + ADJ5_FILTER_AT;
	memcpy(a->filter_color, f, 3 * sizeof(float));
	a->filter_density = f[3];
	a->filter_preserve = f[4] != 0.0f;
	const float *m = x + ADJ5_MIXER_AT;
	memcpy(a->mixer, m, sizeof a->mixer);
	a->mixer_mono = m[12] != 0.0f;
	const float *t = x + ADJ5_TINT_AT;
	memcpy(a->bw_tint, t, 3 * sizeof(float));
	a->bw_tint_on = t[3] != 0.0f;
	const float *h = x + ADJ5_HS_AT;
	a->hs_colorize = h[0] != 0.0f;
	for (int i = 0; i < 6; i++) {
		a->hs_range[i].hue = h[1 + i * 3];
		a->hs_range[i].saturation = h[2 + i * 3];
		a->hs_range[i].lightness = h[3 + i * 3];
	}
	const float *k = x + ADJ5_SEL_AT;
	memcpy(a->sel, k, sizeof a->sel);
	a->sel_relative = k[36] != 0.0f;
	const float *g = x + ADJ5_GRAD_AT;
	memcpy(a->grad_stop, g, sizeof a->grad_stop);
	a->grad_reverse = g[6] != 0.0f;
	a->grad_dither = g[7] != 0.0f;
}

static bool wr_adjust_extra5(FILE *f, const Adjust *a) {
	float x[ADJ_EXTRA5];
	adjust_extra5(a, x);
	return wr(f, x, sizeof x);
}

static bool rd_adjust(FILE *f, Adjust *a, int ver) {
	int32_t kind;
	float v[5 + 4 * 5];
	if (!rd(f, &kind, 4) || !rd(f, v, sizeof v)) return false;
	*a = adjust_default(kind > ADJ_NONE && kind < ADJ_KIND_COUNT ? (AdjustKind)kind : ADJ_NONE);
	a->brightness = v[0]; a->contrast = v[1]; a->hue = v[2]; a->saturation = v[3]; a->lightness = v[4];
	for (int i = 0; i < 4; i++) {
		const float *o = v + 5 + i * 5;
		a->levels[i].in_black = o[0]; a->levels[i].in_white = o[1]; a->levels[i].gamma = o[2];
		a->levels[i].out_black = o[3]; a->levels[i].out_white = o[4];
	}
	if (ver >= 4) {
		float x[ADJ_EXTRA];
		if (!rd(f, x, sizeof x)) return false;
		adjust_from_extra(a, x);
	}
	if (ver >= 5) {
		float x[ADJ_EXTRA5];
		if (!rd(f, x, sizeof x)) return false;
		adjust_from_extra5(a, x);
	}
	return true;
}

#define FX_CONTOUR_WORDS (1 + FX_MAX_POINTS * 2)
#define FX_GRAD_WORDS (5 + FX_MAX_STOPS * 6 + 2)
#define FX_EFF_WORDS (13 + 22 + FX_CONTOUR_WORDS * 2 + FX_GRAD_WORDS + 10)

static void pack_f(uint32_t *dst, float v) { memcpy(dst, &v, 4); }
static float unpack_f(const uint32_t *src) { float v; memcpy(&v, src, 4); return v; }

static void pack_contour(uint32_t *w, const FxContour *c) {
	w[0] = (uint32_t)iclamp(c->n, 0, FX_MAX_POINTS);
	for (int i = 0; i < FX_MAX_POINTS; i++) {
		pack_f(w + 1 + i, c->in[i]);
		pack_f(w + 1 + FX_MAX_POINTS + i, c->out[i]);
	}
}

static void unpack_contour(const uint32_t *w, FxContour *c) {
	c->n = iclamp((int32_t)w[0], 0, FX_MAX_POINTS);
	for (int i = 0; i < FX_MAX_POINTS; i++) {
		c->in[i] = unpack_f(w + 1 + i);
		c->out[i] = unpack_f(w + 1 + FX_MAX_POINTS + i);
	}
}

static void pack_fx_effect(const FxEffect *e, uint32_t *w) {
	memset(w, 0, FX_EFF_WORDS * 4);
	int p = 0;
	int iv[13] = {
		(int)e->kind, e->enabled ? 1 : 0, e->blend, e->from_center ? 1 : 0, e->stroke_pos,
		e->invert ? 1 : 0, e->precise ? 1 : 0, e->has_grad ? 1 : 0, e->bevel_style, e->tech,
		e->bevel_up ? 1 : 0, e->hi_blend, e->sh_blend
	};
	for (int i = 0; i < 13; i++) w[p++] = (uint32_t)(int32_t)iv[i];
	float fv[22] = {
		e->opacity, e->rgb[0], e->rgb[1], e->rgb[2],
		e->angle, e->distance, e->spread, e->size, e->range, e->noise, e->jitter,
		e->depth, e->soften, e->altitude,
		e->hi_rgb[0], e->hi_rgb[1], e->hi_rgb[2], e->sh_rgb[0], e->sh_rgb[1], e->sh_rgb[2],
		e->hi_opacity, e->sh_opacity
	};
	for (int i = 0; i < 22; i++) pack_f(w + p++, fv[i]);
	pack_contour(w + p, &e->contour); p += FX_CONTOUR_WORDS;
	pack_contour(w + p, &e->gloss); p += FX_CONTOUR_WORDS;
	w[p++] = (uint32_t)iclamp(e->grad.nc, 0, FX_MAX_STOPS);
	w[p++] = (uint32_t)iclamp(e->grad.na, 0, FX_MAX_STOPS);
	w[p++] = (uint32_t)(int32_t)e->grad.style;
	w[p++] = (uint32_t)(e->grad.reverse ? 1 : 0);
	w[p++] = (uint32_t)(e->grad.align ? 1 : 0);
	for (int i = 0; i < FX_MAX_STOPS; i++) {
		pack_f(w + p++, e->grad.cat[i]);
		for (int c = 0; c < 3; c++) pack_f(w + p++, e->grad.crgb[i][c]);
		pack_f(w + p++, e->grad.aat[i]);
		pack_f(w + p++, e->grad.aalpha[i]);
	}
	pack_f(w + p++, e->grad.angle);
	pack_f(w + p++, e->grad.scale);
	w[p++] = e->use_global_light ? 1u : 0u;
	w[p++] = (uint32_t)(int32_t)e->fill_type;
	w[p++] = (uint32_t)(int32_t)e->pat_kind;
	pack_f(w + p++, e->pat_scale);
	pack_f(w + p++, e->pat_angle);
	w[p++] = e->bevel_tex ? 1u : 0u;
	w[p++] = (uint32_t)(int32_t)e->tex_pat;
	pack_f(w + p++, e->tex_scale);
	pack_f(w + p++, e->tex_depth);
	w[p++] = e->tex_invert ? 1u : 0u;
}

static void unpack_fx_effect(const uint32_t *w, FxEffect *e) {
	memset(e, 0, sizeof *e);
	int p = 0;
	int32_t k = (int32_t)w[p++];
	e->kind = (k >= 0 && k < FX_KIND_COUNT) ? (FxKind)k : FX_DROP_SHADOW;
	e->enabled = w[p++] != 0; e->blend = (int32_t)w[p++];
	e->from_center = w[p++] != 0; e->stroke_pos = (int32_t)w[p++];
	e->invert = w[p++] != 0; e->precise = w[p++] != 0; e->has_grad = w[p++] != 0;
	e->bevel_style = (int32_t)w[p++]; e->tech = (int32_t)w[p++];
	e->bevel_up = w[p++] != 0; e->hi_blend = (int32_t)w[p++]; e->sh_blend = (int32_t)w[p++];
	e->opacity = unpack_f(w + p++);
	for (int c = 0; c < 3; c++) e->rgb[c] = unpack_f(w + p++);
	e->angle = unpack_f(w + p++); e->distance = unpack_f(w + p++); e->spread = unpack_f(w + p++);
	e->size = unpack_f(w + p++); e->range = unpack_f(w + p++); e->noise = unpack_f(w + p++); e->jitter = unpack_f(w + p++);
	e->depth = unpack_f(w + p++); e->soften = unpack_f(w + p++); e->altitude = unpack_f(w + p++);
	for (int c = 0; c < 3; c++) e->hi_rgb[c] = unpack_f(w + p++);
	for (int c = 0; c < 3; c++) e->sh_rgb[c] = unpack_f(w + p++);
	e->hi_opacity = unpack_f(w + p++); e->sh_opacity = unpack_f(w + p++);
	unpack_contour(w + p, &e->contour); p += FX_CONTOUR_WORDS;
	unpack_contour(w + p, &e->gloss); p += FX_CONTOUR_WORDS;
	e->grad.nc = iclamp((int32_t)w[p++], 0, FX_MAX_STOPS);
	e->grad.na = iclamp((int32_t)w[p++], 0, FX_MAX_STOPS);
	e->grad.style = (int32_t)w[p++];
	e->grad.reverse = w[p++] != 0;
	e->grad.align = w[p++] != 0;
	for (int i = 0; i < FX_MAX_STOPS; i++) {
		e->grad.cat[i] = unpack_f(w + p++);
		for (int c = 0; c < 3; c++) e->grad.crgb[i][c] = unpack_f(w + p++);
		e->grad.aat[i] = unpack_f(w + p++);
		e->grad.aalpha[i] = unpack_f(w + p++);
	}
	e->grad.angle = unpack_f(w + p++);
	e->grad.scale = unpack_f(w + p++);
	e->use_global_light = w[p++] != 0;
	e->fill_type = (int32_t)w[p++];
	e->pat_kind = (int32_t)w[p++];
	e->pat_scale = unpack_f(w + p++); if (!(e->pat_scale > 0.0f)) e->pat_scale = 1.0f;
	e->pat_angle = unpack_f(w + p++);
	e->bevel_tex = w[p++] != 0;
	e->tex_pat = (int32_t)w[p++];
	e->tex_scale = unpack_f(w + p++); if (!(e->tex_scale > 0.0f)) e->tex_scale = 1.0f;
	e->tex_depth = unpack_f(w + p++); if (!(e->tex_depth > 0.0f)) e->tex_depth = 1.0f;
	e->tex_invert = w[p++] != 0;
}

static bool wr_fx(FILE *f, const Layer *l) {
	const Fx *fx = l->fx;
	uint8_t hdr[4] = { fx && fx->on ? 1 : 0, l->fx_expanded ? 1 : 0, 0, 0 };
	int32_t n = fx ? fx->n : 0;
	if (!wr(f, hdr, 4) || !wr(f, &n, 4)) return false;
	for (int i = 0; i < n; i++) {
		uint32_t w[FX_EFF_WORDS], rec_len = (uint32_t)sizeof w;
		pack_fx_effect(&fx->e[i], w);
		if (!wr(f, &rec_len, 4) || !wr(f, w, rec_len)) return false;
	}
	return true;
}

static bool rd_fx(FILE *f, Layer *l) {
	uint8_t hdr[4];
	int32_t n = 0;
	if (!rd(f, hdr, 4) || !rd(f, &n, 4) || n < 0 || n > FX_MAX_EFFECTS) return false;
	Fx *fx = layer_fx_mut(l);
	fx->on = hdr[0] != 0;
	l->fx_expanded = hdr[1] != 0;
	fx->n = n;
	for (int i = 0; i < n; i++) {
		uint32_t rec_len = 0, w[FX_EFF_WORDS] = { 0 };
		if (!rd(f, &rec_len, 4)) return false;
		size_t take = rec_len < sizeof w ? rec_len : sizeof w;
		if (take && !rd(f, w, take)) return false;
		if (rec_len > sizeof w && fseek(f, (long)(rec_len - sizeof w), SEEK_CUR) != 0) return false;
		unpack_fx_effect(w, &fx->e[i]);
	}
	return true;
}

static bool wr_path_data(FILE *f, const PathData *pd) {
	int32_t nsub = pd ? iclamp(pd->nsub, 0, PATH_MAX_SUBPATHS) : 0;
	if (!pd) return wr(f, &nsub, 4);
	bool ok = wr(f, &nsub, 4) && wr(f, pd->name, sizeof pd->name);
	for (int s = 0; ok && s < nsub; s++) {
		int32_t n = iclamp(pd->subs[s].n, 0, PATH_MAX_ANCHORS);
		uint8_t cl = pd->subs[s].closed ? 1 : 0;
		ok = wr(f, &n, 4) && wr(f, &cl, 1);
		if (ok && n > 0) ok = wr(f, pd->subs[s].pts, (size_t)n * sizeof(PathAnchor));
	}
	return ok;
}

static bool rd_path_data(FILE *f, PathData **out) {
	int32_t nsub = 0;
	if (!rd(f, &nsub, 4) || nsub < 0 || nsub > PATH_MAX_SUBPATHS) return false;
	if (nsub == 0) { *out = NULL; return true; }
	PathData *pd = xcalloc(1, sizeof *pd);
	pd->refs = 1;
	pd->nsub = nsub;
	bool ok = rd(f, pd->name, sizeof pd->name);
	pd->name[sizeof pd->name - 1] = 0;
	for (int s = 0; ok && s < nsub; s++) {
		int32_t n = 0;
		uint8_t cl = 0;
		ok = rd(f, &n, 4) && rd(f, &cl, 1) && n >= 0 && n <= PATH_MAX_ANCHORS;
		pd->subs[s].n = n;
		pd->subs[s].closed = cl != 0;
		if (ok && n > 0) ok = rd(f, pd->subs[s].pts, (size_t)n * sizeof(PathAnchor));
	}
	if (!ok) { xfree(pd); *out = NULL; } else { *out = pd; }
	return ok;
}

static bool wr_v11_layer(FILE *f, const Layer *l, TileCodec *codec) {
	uint8_t kinds = (l->smart ? 1 : 0) | (l->text ? 2 : 0) | (l->shape ? 4 : 0);
	bool ok = wr(f, &kinds, 1);
	if (ok && l->smart) {
		const SmartData *sm = l->smart;
		int32_t sc = sm->source.count, mc = sm->has_filter_mask ? sm->filter_mask.count : 0;
		int32_t dims[4] = { sm->src_w, sm->src_h, sm->n_filters, (int32_t)sm->raw_len };
		uint8_t sfl[4] = { sm->filters_enabled ? 1 : 0, sm->filters_expanded ? 1 : 0, sm->has_filter_mask ? 1 : 0, sm->filter_mask_enabled ? 1 : 0 };
		ok = wr(f, dims, sizeof dims) && wr(f, sfl, 4) && wr(f, sm->quad, sizeof sm->quad) &&
			wr(f, sm->ext, sizeof sm->ext) && wr(f, &sc, 4) && pcc_write_tiles(f, &sm->source, codec) &&
			wr(f, &mc, 4);
		if (ok && sm->has_filter_mask) ok = pcc_write_tiles(f, &sm->filter_mask, codec);
		for (int k = 0; ok && k < sm->n_filters && k < SMART_MAX_FILTERS; k++)
			ok = wr(f, &sm->filters[k], sizeof(SmartFilterEntry));
		if (ok && sm->raw_len > 0 && sm->raw) ok = wr(f, sm->raw, sm->raw_len);
	}
	if (ok && l->text) {
		const TextData *td = l->text;
		ok = wr(f, td, sizeof *td);
	}
	if (ok && l->shape) {
		const ShapeData *sh = l->shape;
		ok = wr(f, sh, sizeof *sh) && wr_path_data(f, sh->custom_path);
	}
	return ok;
}

static bool rd_v11_layer(FILE *f, Document *d, Layer *l, TileCodec *codec, TileInterner *in) {
	uint8_t kinds = 0;
	if (!rd(f, &kinds, 1)) return false;
	bool ok = true;
	if (kinds & 1) {
		int32_t dims[4], sc = 0, mc = 0;
		uint8_t sfl[4];
		SmartData *sm = xcalloc(1, sizeof *sm);
		sm->refs = 1;
		ok = rd(f, dims, sizeof dims) && rd(f, sfl, 4) && rd(f, sm->quad, sizeof sm->quad) &&
			rd(f, sm->ext, sizeof sm->ext) && rd(f, &sc, 4);
		sm->src_w = dims[0]; sm->src_h = dims[1];
		sm->n_filters = iclamp(dims[2], 0, SMART_MAX_FILTERS);
		sm->raw_len = dims[3] > 0 ? (size_t)dims[3] : 0;
		sm->filters_enabled = sfl[0] != 0; sm->filters_expanded = sfl[1] != 0;
		sm->has_filter_mask = sfl[2] != 0; sm->filter_mask_enabled = sfl[3] != 0;
		surface_init(&sm->source, doc_layer_format(d), NULL);
		if (ok) ok = pcc_read_tiles(f, &sm->source, sc, codec, in) && rd(f, &mc, 4);
		if (sm->has_filter_mask) {
			surface_init(&sm->filter_mask, pf_make(MODE_GRAYSCALE, SAMPLE_U8, false), NULL);
			if (ok) ok = pcc_read_tiles(f, &sm->filter_mask, mc, codec, in);
		}
		for (int k = 0; ok && k < sm->n_filters; k++)
			ok = rd(f, &sm->filters[k], sizeof(SmartFilterEntry));
		if (ok && sm->raw_len > 0) {
			sm->raw = xmalloc(sm->raw_len);
			ok = rd(f, sm->raw, sm->raw_len);
		}
		l->smart = sm;
	}
	if (ok && (kinds & 2)) {
		TextData *td = xcalloc(1, sizeof *td);
		ok = rd(f, td, sizeof *td);
		td->refs = 1;
		l->text = td;
	}
	if (ok && (kinds & 4)) {
		ShapeData *sh = xcalloc(1, sizeof *sh);
		ok = rd(f, sh, sizeof *sh);
		sh->refs = 1;
		sh->custom_path = NULL;
		if (ok) ok = rd_path_data(f, &sh->custom_path);
		l->shape = sh;
	}
	return ok;
}

static bool save_native(const Document *d, const wchar_t *path) {
	SpillStats ss;
	spill_stats(&ss);
	if (ss.failed) return false; /* a tile could not be read back from the scratch disk: never save zeros */
	FILE *f = _wfopen(path, L"wb");
	if (!f) return false;
	TileCodec codec = { 0 };
	bool ok = wr(f, PCC_MAGIC, 8);
	int32_t hdr[6] = { d->w, d->h, (int32_t)d->mode, (int32_t)d->depth, d->nlayers, d->active };
	ok = ok && wr(f, hdr, sizeof hdr) && wr(f, &d->dpi, sizeof d->dpi);
	for (int i = 0; ok && i < d->nlayers; i++) {
		const Layer *l = &d->layers[i];
		bool has_fx = l->fx && (l->fx->on || l->fx->n > 0);
		uint8_t flags[8] = { (uint8_t)((l->visible ? 1 : 0) | (has_fx ? 2 : 0)), l->locks.transparent, l->locks.pixels, l->locks.position, l->locks.all, l->clipped, l->is_background, (uint8_t)l->kind };
		int32_t blend = (int32_t)l->blend;
		int32_t count = l->pixels.count;
		ok = ok && wr(f, l->name, sizeof l->name) && wr(f, flags, 8) && wr(f, &blend, 4) && wr(f, &l->opacity, 4) && wr(f, &l->fill_opacity, 4) && wr(f, &count, 4) && wr_adjust(f, &l->adjust) && wr_adjust_extra(f, &l->adjust) && wr_adjust_extra5(f, &l->adjust);
		ok = ok && pcc_write_tiles(f, &l->pixels, &codec);
		/* the layer mask, after the pixels so a 02 file keeps its layout */
		uint8_t mask_flags[2] = { l->has_mask, l->mask_enabled };
		int32_t mcount = l->has_mask ? l->mask.count : 0;
		ok = ok && wr(f, mask_flags, 2) && wr(f, &mcount, 4);
		if (l->has_mask) ok = ok && pcc_write_tiles(f, &l->mask, &codec);
		if (has_fx) ok = ok && wr_fx(f, l);
		int32_t pidx = (int32_t)doc_find_layer_by_id(d, l->parent_id);
		uint8_t adv[6] = {
			l->expanded ? 1 : 0, (uint8_t)iclamp(l->knockout, 0, 2),
			l->blend_interior ? 1 : 0, l->blend_clipped ? 1 : 0,
			l->trans_shapes ? 1 : 0, l->mask_hides_fx ? 1 : 0
		};
		ok = ok && wr(f, &pidx, 4) && wr(f, adv, 6) && wr(f, l->blend_if, sizeof l->blend_if);
		uint32_t lut_i[3] = { (uint32_t)l->adjust.lut_preset, l->adjust.lut_tetrahedral ? 1u : 0u, l->adjust.lut_dither ? 1u : 0u };
		ok = ok && wr(f, lut_i, sizeof lut_i) && wr(f, &l->adjust.lut_strength, 4) && wr(f, l->adjust.lut_path, sizeof l->adjust.lut_path);
		uint32_t fhdr[3] = { (uint32_t)l->fill_kind, (uint32_t)l->fill_pat_kind, (uint32_t)l->fill_grad.nc };
		ok = ok && wr(f, fhdr, sizeof fhdr) && wr(f, l->fill_rgb, sizeof l->fill_rgb) &&
			wr(f, &l->fill_pat_scale, 4) && wr(f, &l->fill_pat_angle, 4) &&
			wr(f, l->fill_pat_fg, sizeof l->fill_pat_fg) && wr(f, l->fill_pat_bg, sizeof l->fill_pat_bg) &&
			wr(f, &l->fill_grad, sizeof l->fill_grad) && wr_v11_layer(f, l, &codec);
	}
	int32_t nch = d->nchannels;
	ok = ok && wr(f, &nch, 4);
	for (int i = 0; ok && i < nch; i++) {
		const AlphaChannel *ch = &d->channels[i];
		uint8_t vis = ch->visible ? 1 : 0;
		int32_t ccount = ch->data.count;
		ok = ok && wr(f, ch->name, sizeof ch->name) && wr(f, &vis, 1) && wr(f, ch->color, sizeof ch->color) && wr(f, &ccount, 4);
		ok = ok && pcc_write_tiles(f, &ch->data, &codec);
	}
	float gll[2] = { d->global_light_angle, d->global_light_altitude };
	int32_t np[2] = { d->npaths, d->active_path };
	ok = ok && wr(f, gll, sizeof gll) && wr(f, np, sizeof np);
	for (int i = 0; ok && i < d->npaths && i < DOC_MAX_PATHS; i++)
		ok = wr_path_data(f, d->paths[i]);
	codec_free(&codec);
	if (fclose(f) != 0) ok = false;
	return ok;
}

static bool open_native_layer(FILE *f, Document *d, int ver, TileCodec *codec, TileInterner *in, int32_t *out_pidx) {
	Layer l;
	layer_init(&l, d, "");
	uint8_t flags[8];
	int32_t blend, count;
	bool ok = rd(f, l.name, sizeof l.name) && rd(f, flags, 8) && rd(f, &blend, 4) && rd(f, &l.opacity, 4) && rd(f, &l.fill_opacity, 4) && rd(f, &count, 4);
	l.name[sizeof l.name - 1] = 0;
	if (ok && ver >= 2) ok = rd_adjust(f, &l.adjust, ver);
	l.visible = ver >= 7 ? (flags[0] & 1) != 0 : flags[0] != 0;
	l.locks.transparent = flags[1]; l.locks.pixels = flags[2]; l.locks.position = flags[3];
	l.locks.all = flags[4]; l.clipped = flags[5]; l.is_background = flags[6]; l.kind = (LayerKind)flags[7];
	l.blend = (blend >= 0 && blend < BLEND_COUNT) ? (BlendMode)blend : BLEND_NORMAL;
	size_t tb = surface_tile_bytes(&l.pixels);
	if (ok && ver >= 6) ok = pcc_read_tiles(f, &l.pixels, count, codec, in);
	for (int t = 0; ok && ver < 6 && t < count; t++) {
		int32_t xy[2];
		ok = rd(f, xy, 8);
		if (ok) {
			Tile *tt = surface_tile_mut(&l.pixels, xy[0], xy[1]);
			ok = rd(f, tile_pin_mut(tt), tb);
			tile_unpin_mut(tt);
		}
	}
	if (ok && ver >= 3) {
		uint8_t mask_flags[2];
		int32_t mcount = 0;
		ok = rd(f, mask_flags, 2) && rd(f, &mcount, 4) && mcount >= 0;
		l.has_mask = ok && mask_flags[0] != 0;
		l.mask_enabled = ok && mask_flags[1] != 0;
		size_t mb = surface_tile_bytes(&l.mask);
		if (ok && ver >= 6) ok = pcc_read_tiles(f, &l.mask, mcount, codec, in);
		for (int t = 0; ok && ver < 6 && t < mcount; t++) {
			int32_t xy[2];
			ok = rd(f, xy, 8);
			if (ok) {
				Tile *tt = surface_tile_mut(&l.mask, xy[0], xy[1]);
				ok = rd(f, tile_pin_mut(tt), mb);
				tile_unpin_mut(tt);
			}
		}
	}
	if (ver < 6) {
		surface_share_uniform(&l.pixels, in);
		surface_share_uniform(&l.mask, in);
	}
	if (ok && ver >= 7 && (flags[0] & 2)) {
		ok = rd_fx(f, &l);
		if (ok) layer_rebuild_fx(d, &l);
	}
	if (ok && ver >= 9 && out_pidx) {
		uint8_t adv[6];
		ok = rd(f, out_pidx, 4) && rd(f, adv, 6) && rd(f, l.blend_if, sizeof l.blend_if);
		if (ok) {
			l.expanded = adv[0] != 0; l.knockout = iclamp(adv[1], 0, 2);
			l.blend_interior = adv[2] != 0; l.blend_clipped = adv[3] != 0;
			l.trans_shapes = adv[4] != 0; l.mask_hides_fx = adv[5] != 0;
		}
	}
	if (ok && ver >= 10) {
		uint32_t lut_i[3], fhdr[3];
		ok = rd(f, lut_i, sizeof lut_i) && rd(f, &l.adjust.lut_strength, 4) && rd(f, l.adjust.lut_path, sizeof l.adjust.lut_path);
		if (ok) {
			l.adjust.lut_preset = (int)lut_i[0];
			l.adjust.lut_tetrahedral = lut_i[1] != 0;
			l.adjust.lut_dither = lut_i[2] != 0;
			l.adjust.lut_path[sizeof l.adjust.lut_path - 1] = 0;
			adj_lut_prepare(&l.adjust);
		}
		ok = ok && rd(f, fhdr, sizeof fhdr) && rd(f, l.fill_rgb, sizeof l.fill_rgb) &&
			rd(f, &l.fill_pat_scale, 4) && rd(f, &l.fill_pat_angle, 4) &&
			rd(f, l.fill_pat_fg, sizeof l.fill_pat_fg) && rd(f, l.fill_pat_bg, sizeof l.fill_pat_bg) &&
			rd(f, &l.fill_grad, sizeof l.fill_grad);
		if (ok) {
			l.fill_kind = (fhdr[0] <= FILL_PATTERN) ? (FillKind)fhdr[0] : FILL_SOLID;
			l.fill_pat_kind = (int)fhdr[1];
		}
	}
	if (ok && ver >= 11) ok = rd_v11_layer(f, d, &l, codec, in);
	doc_insert_layer(d, d->nlayers, &l);
	return ok;
}

static Document *open_native(const wchar_t *path, char *err, size_t errcap) {
	FILE *f = _wfopen(path, L"rb");
	if (!f) { snprintf(err, errcap, "Could not open the file."); return NULL; }
	char magic[8];
	int32_t hdr[6];
	float dpi;
	bool known = rd(f, magic, 8) != 0;
	int ver = (known && memcmp(magic, "PCCDOC", 6) == 0 && magic[6] >= '0' && magic[6] <= '9' && magic[7] >= '0' && magic[7] <= '9')
		? (magic[6] - '0') * 10 + (magic[7] - '0') : 0;
	bool okver = known && ver >= 1 && ver <= 11;
	if (!okver || !rd(f, hdr, sizeof hdr) || !rd(f, &dpi, 4) ||
		hdr[0] <= 0 || hdr[1] <= 0 || hdr[0] > 300000 || hdr[1] > 300000 || hdr[4] < 0 || hdr[4] > 100000) {
		fclose(f);
		snprintf(err, errcap, "Not a cphoto document.");
		return NULL;
	}
	char name[260];
	base_name(path, name, sizeof name);
	Document *d = doc_new(hdr[0], hdr[1], (ColorMode)hdr[2], (SampleType)hdr[3], NULL, name);
	doc_remove_layer(d, 0);
	d->dpi = dpi;
	bool ok = true;
	TileCodec codec = { 0 };
	TileInterner in = { 0 };
	int32_t *pidx = (ver >= 9 && hdr[4] > 0) ? xmalloc(sizeof(int32_t) * (size_t)hdr[4]) : NULL;
	for (int i = 0; ok && i < hdr[4]; i++)
		ok = open_native_layer(f, d, ver, &codec, &in, pidx ? &pidx[i] : NULL);
	if (ok && ver >= 9 && pidx) {
		for (int i = 0; i < d->nlayers; i++)
			if (pidx[i] >= 0 && pidx[i] < d->nlayers) d->layers[i].parent_id = d->layers[pidx[i]].id;
	}
	xfree(pidx);
	if (ok && ver >= 8) {
		int32_t nch = 0;
		if (rd(f, &nch, 4) && nch >= 0 && nch <= MAX_ALPHA_CHANNELS) {
			for (int i = 0; ok && i < nch; i++) {
				AlphaChannel ch = { 0 };
				uint8_t vis = 0;
				int32_t ccount = 0;
				ok = rd(f, ch.name, sizeof ch.name) && rd(f, &vis, 1) && rd(f, ch.color, sizeof ch.color) && rd(f, &ccount, 4) && ccount >= 0;
				ch.name[sizeof ch.name - 1] = 0;
				ch.visible = vis != 0;
				surface_init(&ch.data, pf_make(MODE_GRAYSCALE, SAMPLE_U8, false), NULL);
				if (ok) ok = pcc_read_tiles(f, &ch.data, ccount, &codec, &in);
				if (ok && d->nchannels < MAX_ALPHA_CHANNELS) d->channels[d->nchannels++] = ch;
				else surface_free(&ch.data);
			}
		} else {
			ok = false;
		}
	}
	if (ok && ver >= 9) {
		float gll[2];
		ok = rd(f, gll, sizeof gll);
		if (ok) { d->global_light_angle = gll[0]; d->global_light_altitude = gll[1]; }
	}
	if (ok && ver >= 11) {
		int32_t np[2] = { 0, -1 };
		ok = rd(f, np, sizeof np) && np[0] >= 0 && np[0] <= DOC_MAX_PATHS;
		d->npaths = ok ? np[0] : 0;
		d->active_path = ok ? np[1] : -1;
		for (int i = 0; ok && i < d->npaths; i++) ok = rd_path_data(f, &d->paths[i]);
	}
	codec_free(&codec);
	interner_free(&in);
	fclose(f);
	if (!ok || d->nlayers == 0) {
		doc_free(d);
		snprintf(err, errcap, "The document is damaged or truncated.");
		return NULL;
	}
	d->active = iclamp(hdr[5], 0, d->nlayers - 1);
	wcsncpy(d->path, path, 519);
	return d;
}

/* ---- flat images ---- */

static Document *open_flat(const wchar_t *path, char *err, size_t errcap) {
	int w = 0, h = 0;
	uint8_t *rgba = NULL;
	if (!plat_image_decode(path, &w, &h, &rgba)) {
		snprintf(err, errcap, "Could not read the image (unsupported format or damaged file).");
		return NULL;
	}
	char name[260];
	base_name(path, name, sizeof name);
	Document *d = doc_new(w, h, MODE_RGB, SAMPLE_U8, NULL, name);
	Layer *l = &d->layers[0];
	snprintf(l->name, sizeof l->name, "Background");
	bool opaque = true;
	/* write straight into the U8 RGBA tiles */
	for (int ty = 0; ty < (h + TILE_SIZE - 1) / TILE_SIZE; ty++) {
		for (int tx = 0; tx < (w + TILE_SIZE - 1) / TILE_SIZE; tx++) {
			Tile *tt = surface_tile_mut(&l->pixels, tx, ty);
			uint8_t *t = tile_pin_mut(tt);
			Rect r = rect_isect(tile_rect(tx, ty), rect_make(0, 0, w, h));
			for (int y = r.y0; y < r.y1; y++) {
				const uint8_t *s = rgba + ((size_t)y * w + r.x0) * 4;
				uint8_t *o = t + ((size_t)(y & 255) * TILE_SIZE + (r.x0 & 255)) * 4;
				memcpy(o, s, (size_t)rect_w(r) * 4);
				for (int x = r.x0; x < r.x1; x++, s += 4) if (s[3] != 255) opaque = false;
			}
			tile_unpin_mut(tt);
		}
	}
	xfree(rgba);
	TileInterner in = { 0 }; /* a flat image's solid areas cost one tile each value */
	surface_share_uniform(&l->pixels, &in);
	interner_free(&in);
	if (opaque) {
		l->is_background = true;
		l->locks.position = true;
		l->locks.transparent = true;
	} else {
		snprintf(l->name, sizeof l->name, "Layer 0");
	}
	wcsncpy(d->path, path, 519);
	return d;
}

/* What the last import could not draw, for the status bar: a PSB can leave whole features out
 * (effects, adjustment layers, groups), and the engine already counts them. */
static char g_import[200];

const char *io_last_import_notes(void) { return g_import; }

static void import_notes(const PsdReport *rep) {
	size_t at = 0;
	g_import[0] = 0;
	struct { int n; const char *what; } T[] = {
		{ rep->fx_skipped, "effect(s) not drawn" },
		{ rep->unsupported_adjust, "adjustment layer(s) not computed" },
		{ rep->approx_groups, "group(s) approximated" },
	};
	for (size_t i = 0; i < sizeof T / sizeof *T; i++) {
		if (T[i].n <= 0) continue;
		at = strlen(g_import);
		if (at) snprintf(g_import + at, sizeof g_import - at, ", ");
		at = strlen(g_import);
		snprintf(g_import + at, sizeof g_import - at, "%d %s", T[i].n, T[i].what);
	}
}

Document *io_open(const wchar_t *path, char *err, size_t errcap) {
	PC_ZONE_BEGIN("io.open", CAT_IO);
	Document *d;
	g_import[0] = 0;
	if (psd_is_path(path)) {
		PsdFile *p = psd_open(path, err, errcap);
		char name[260];
		PsdReport rep;
		memset(&rep, 0, sizeof rep);
		base_name(path, name, sizeof name);
		d = p ? psd_to_document(p, name, &rep, err, errcap) : NULL;
		if (d) import_notes(&rep);
		psd_close(p);
	} else {
		d = io_is_native(path) ? open_native(path, err, errcap) : open_flat(path, err, errcap);
	}
	PC_ZONE_END();
	return d;
}

typedef struct { const Document *d; uint8_t *rgba; } FlatJob;

static void flat_band(void *ctx, int i) {
	FlatJob *j = ctx;
	int w = j->d->w;
	Rect b = rect_make(0, i * TILE_SIZE, w, imin((i + 1) * TILE_SIZE, j->d->h));
	size_t n = (size_t)rect_w(b) * rect_h(b);
	float *buf = compose_scratch(n * 4);
	compose_region(j->d, b, buf);
	uint8_t *o = j->rgba + (size_t)b.y0 * w * 4;
	for (size_t k = 0; k < n * 4; k++) o[k] = (uint8_t)(fclamp(buf[k], 0, 1) * 255 + 0.5f);
}

bool io_save(const Document *d, const wchar_t *path, int jpeg_quality, char *err, size_t errcap) {
	PC_ZONE_BEGIN("io.save", CAT_IO);
	bool ok;
	if (io_is_native(path)) {
		ok = save_native(d, path);
		if (!ok) snprintf(err, errcap, "Could not write the document.");
	} else if (psd_is_path(path) && cphoto_env_on("CPHOTO_PSD_SAVE")) {
		ok = psd_save(d, path, _wcsicmp(ext_of(path), L"psb") == 0, err, errcap);
	} else {
		const wchar_t *ext = ext_of(path);
		bool jpg = _wcsicmp(ext, L"jpg") == 0 || _wcsicmp(ext, L"jpeg") == 0;
		uint8_t *rgba = xmalloc((size_t)d->w * d->h * 4);
		FlatJob job = { d, rgba };
		par_for((d->h + TILE_SIZE - 1) / TILE_SIZE, flat_band, &job);
		if (jpg) { /* JPEG has no alpha: flatten over white, as Photoshop's export does */
			for (size_t k = 0; k < (size_t)d->w * d->h; k++) {
				uint8_t *p = rgba + k * 4;
				int a = p[3];
				for (int c = 0; c < 3; c++) p[c] = (uint8_t)((p[c] * a + 255 * (255 - a) + 127) / 255);
				p[3] = 255;
			}
		}
		ok = plat_image_encode(path, d->w, d->h, rgba, jpg, jpeg_quality);
		xfree(rgba);
		if (!ok) snprintf(err, errcap, "Could not write the image.");
	}
	PC_ZONE_END();
	return ok;
}
