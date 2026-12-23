#define PC_MEM_TAG MEM_IO
#include "io.h"
#include "io_tiles.h"
#include "io_text.h"
#include "psd.h"
#include "psd_fx.h"
#include "compose.h"
#include "plat.h"
#include "trace/trace.h"
#include <stdio.h>
#include <errno.h>
#include <wchar.h>

void io_init(void) { plat_image_init(); doc_set_lazy_batch_fn(pcc_load_layers_batch); }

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
#define PCC_MAGIC "PCCDOC25" /* 25: v24 + fill content homography and Pattern Link With Layer; 24: per-filter Smart Filter region/mask; 23: Gradient Map multi-stop; 22: color tag and Photo Look */
#define PCC_MAGIC_V16 "PCCDOC16"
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
	pcc_check_floats(v, sizeof v / sizeof *v);
	*a = adjust_default(kind > ADJ_NONE && kind < ADJ_KIND_COUNT ? (AdjustKind)kind : ADJ_NONE);
	a->brightness = v[0]; a->contrast = v[1]; a->hue = v[2]; a->saturation = v[3]; a->lightness = v[4];
	for (int i = 0; i < 4; i++) {
		const float *o = v + 5 + i * 5;
		a->levels[i].in_black = o[0]; a->levels[i].in_white = o[1]; a->levels[i].gamma = o[2];
		a->levels[i].out_black = o[3]; a->levels[i].out_white = o[4];
	}
	if (ver >= 4) {
		float x[ADJ_EXTRA];
		if (!rd(f, x, sizeof x)) return false; pcc_check_floats(x, ADJ_EXTRA);
		adjust_from_extra(a, x);
	}
	if (ver >= 5) {
		float x[ADJ_EXTRA5];
		if (!rd(f, x, sizeof x)) return false; pcc_check_floats(x, ADJ_EXTRA5);
		adjust_from_extra5(a, x);
	}
	return true;
}

static bool wr_v11_layer(FILE *f, const Layer *l, TileCodec *codec) {
	uint8_t kinds = (l->smart ? 1 : 0) | (l->text ? 2 : 0) | (l->shape ? 4 : 0);
	bool ok = wr(f, &kinds, 1);
	if (ok && l->smart) {
		const SmartData *sm = l->smart;
		if (sm->raw_len > (size_t)SMART_RAW_MAX) return false;
		int32_t sc = sm->source.count, mc = sm->has_filter_mask ? sm->filter_mask.count : 0;
		int32_t dims[4] = { sm->src_w, sm->src_h, sm->n_filters, (int32_t)sm->raw_len };
		uint8_t sfl[4] = { sm->filters_enabled ? 1 : 0, sm->filters_expanded ? 1 : 0, sm->has_filter_mask ? 1 : 0, sm->filter_mask_enabled ? 1 : 0 };
		ok = wr(f, dims, sizeof dims) && wr(f, sfl, 4) && wr(f, sm->quad, sizeof sm->quad) &&
			wr(f, sm->ext, sizeof sm->ext) && wr(f, &sc, 4) && pcc_write_tiles(f, &sm->source, codec) &&
			wr(f, &mc, 4);
		if (ok && sm->has_filter_mask) {
			uint8_t fmdef = sm->filter_mask.defbytes[0];
			ok = wr(f, &fmdef, 1) && pcc_write_tiles(f, &sm->filter_mask, codec);
		}
		for (int k = 0; ok && k < sm->n_filters && k < SMART_MAX_FILTERS; k++)
			ok = pcc_wr_smart_filter_base(f, &sm->filters[k]);
		if (ok && sm->raw_len > 0 && sm->raw) ok = wr(f, sm->raw, sm->raw_len);
		int32_t stack = sm->stack_mode;
		if (ok) ok = wr(f, &stack, 4) && wr(f, sm->link, sizeof sm->link) && pcc_wr_smart_filters_v24(f, sm, codec); /* 20, 24 */
	}
	if (ok && l->text) ok = pcc_wr_text(f, l->text);
	if (ok && l->shape) {
		const ShapeData *sh = l->shape;
		/* Zero-padded copy with custom_path cleared so heap pointers/padding never leak to disk. */
		ShapeData sh_clean;
		memset(&sh_clean, 0, sizeof sh_clean);
		sh_clean.kind = sh->kind;
		sh_clean.x = sh->x; sh_clean.y = sh->y; sh_clean.w = sh->w; sh_clean.h = sh->h;
		sh_clean.sides = sh->sides; sh_clean.corner_r = sh->corner_r; sh_clean.inner_ratio = sh->inner_ratio;
		sh_clean.fill_kind = sh->fill_kind; memcpy(sh_clean.fill_rgb, sh->fill_rgb, sizeof sh_clean.fill_rgb);
		sh_clean.fill_grad = sh->fill_grad;
		sh_clean.stroke_kind = sh->stroke_kind; memcpy(sh_clean.stroke_rgb, sh->stroke_rgb, sizeof sh_clean.stroke_rgb);
		sh_clean.stroke_width = sh->stroke_width; sh_clean.stroke_align = sh->stroke_align;
		sh_clean.line_x0 = sh->line_x0; sh_clean.line_y0 = sh->line_y0; sh_clean.line_x1 = sh->line_x1; sh_clean.line_y1 = sh->line_y1;
		ok = wr(f, &sh_clean, PCC_SHAPE_BYTES) && pcc_wr_path(f, sh->custom_path);
	}
	return ok;
}

static bool rd_v11_layer(FILE *f, Document *d, Layer *l, TileReadBatch *batch, TileInterner *in, int ver, int64_t fsz, char *err, size_t errcap) {
	uint8_t kinds = 0;
	if (!rd(f, &kinds, 1)) return false;
	bool ok = true;
	if (kinds & 1) {
		int32_t dims[4] = { 0 }, sc = 0, mc = 0;
		uint8_t sfl[4] = { 0 };
		SmartData *sm = xcalloc(1, sizeof *sm);
		sm->refs = 1;
		ok = rd(f, dims, sizeof dims) && rd(f, sfl, 4) && rd(f, sm->quad, sizeof sm->quad) &&
			rd(f, sm->ext, sizeof sm->ext) && rd(f, &sc, 4);
		if (!ok) { xfree(sm); return false; }
		sm->src_w = dims[0]; sm->src_h = dims[1];
		sm->n_filters = iclamp(dims[2], 0, SMART_MAX_FILTERS);
		if (ok && (dims[3] < 0 || (int64_t)dims[3] > SMART_RAW_MAX)) {
			if (err && errcap) snprintf(err, errcap, dims[3] < 0 ? "Invalid Smart Object contents length." : "Smart Object contents exceed the 1 GB limit.");
			ok = false;
		}
		sm->ext[sizeof sm->ext - 1] = 0;
		sm->filters_enabled = sfl[0] != 0; sm->filters_expanded = sfl[1] != 0;
		sm->has_filter_mask = sfl[2] != 0; sm->filter_mask_enabled = sfl[3] != 0;
		surface_init(&sm->source, doc_layer_format(d), NULL);
		if (ok) ok = pcc_batch_read_tiles(f, &sm->source, sc, batch, in) && rd(f, &mc, 4);
		if (ok && sm->has_filter_mask) {
			uint8_t fmdef = 255;
			if (ver >= 19) ok = rd(f, &fmdef, 1);
			float fv = fmdef / 255.0f;
			surface_init(&sm->filter_mask, pf_make(MODE_GRAYSCALE, SAMPLE_U8, false), &fv);
			if (ok) ok = pcc_batch_read_tiles(f, &sm->filter_mask, mc, batch, in);
		}
		sm->filters_clipped = sm->filters_enabled && sm->n_filters > 0;
		for (int k = 0; ok && k < sm->n_filters; k++)
			ok = pcc_rd_smart_filter_base(f, &sm->filters[k]);
		if (ok) ok = pcc_rd_smart_raw(f, sm, dims[3], fsz, err, errcap);
		if (ok && ver >= 21) { /* Stack Mode and Place Linked */
			int32_t stack = 0;
			ok = rd(f, &stack, 4) && rd(f, sm->link, sizeof sm->link);
			if (ok) { sm->stack_mode = iclamp(stack, 0, 11); sm->link[259] = 0; }
		}
		if (ok && ver >= 24) ok = pcc_rd_smart_filters_v24(f, sm, batch, in);
		l->smart = sm;
	}
	if (ok && (kinds & 2)) {
		TextData *td = xcalloc(1, sizeof *td);
		ok = pcc_rd_text(f, ver, td);
		td->refs = 1;
		l->text = td;
	}
	if (ok && (kinds & 4)) {
		ShapeData *sh = xcalloc(1, sizeof *sh);
		ok = pcc_rd_shape(f, ver, sh);
		sh->refs = 1;
		sh->custom_path = NULL;
		if (ok) ok = pcc_rd_path(f, &sh->custom_path, ver);
		l->shape = sh;
	}
	return ok;
}

static bool save_native(const Document *d, const wchar_t *path, char *err, size_t errcap) {
	if (!pcc_check_smart_raw_save(d, err, errcap)) return false;
	SpillStats ss; spill_stats(&ss);
	if (ss.failed) { if (err && errcap) snprintf(err, errcap, "Could not save: scratch disk failed; cannot save safely."); return false; }
	wchar_t tmp[600];
	if (!plat_atomic_temp_path(path, tmp, 600)) return false;
	errno = 0;
	FILE *f = _wfopen(tmp, L"wb");
	if (!f) { pcc_set_io_error(err, errcap, errno, "Could not write the document."); return false; }
	char *iobuf = xmalloc(4u << 20);
	setvbuf(f, iobuf, _IOFBF, 4u << 20);
	bool v17 = true;
	TileCodec codec = { 0 };
	bool ok = wr(f, v17 ? PCC_MAGIC : PCC_MAGIC_V16, 8);
	int32_t hdr[6] = { d->w, d->h, (int32_t)d->mode, (int32_t)d->depth, d->nlayers, d->active };
	ok = ok && wr(f, hdr, sizeof hdr) && wr(f, &d->dpi, sizeof d->dpi);
	if (ok && v17) ok = pcc_write_doc_preview(f, d);
	/* 12: the patterns, before the layers, whose effects are rebuilt as they load */
	int32_t npat = d->npatterns;
	ok = ok && wr(f, &npat, 4);
	for (int i = 0; ok && i < npat; i++) {
		const DocPattern *p = d->patterns[i];
		int32_t wh[2] = { p->w, p->h };
		ok = wr(f, p->id, sizeof p->id) && wr(f, p->name, sizeof p->name) && wr(f, wh, sizeof wh) &&
			wr(f, p->rgba, (size_t)p->w * p->h * 4);
	}
	for (int i = 0; ok && i < d->nlayers; i++) {
		const Layer *l = d->layers[i];
		bool has_fx = l->fx && (l->fx->on || l->fx->n > 0);
		uint8_t flags[8] = { (uint8_t)((l->visible ? 1 : 0) | (has_fx ? 2 : 0)), l->locks.transparent, l->locks.pixels, l->locks.position, l->locks.all, l->clipped, l->is_background, (uint8_t)l->kind };
		int32_t blend = (int32_t)l->blend, count = l->pixels.count;
		ok = ok && wr(f, l->name, sizeof l->name) && wr(f, flags, 8) && wr(f, &blend, 4) && wr(f, &l->opacity, 4) && wr(f, &l->fill_opacity, 4) && wr(f, &count, 4) && wr_adjust(f, &l->adjust) && wr_adjust_extra(f, &l->adjust) && wr_adjust_extra5(f, &l->adjust);
		ok = ok && pcc_write_tiles(f, &l->pixels, &codec);
		/* the layer mask, after the pixels so a 02 file keeps its layout */
		uint8_t mask_flags[2] = { l->has_mask, l->mask_enabled };
		int32_t mcount = l->has_mask ? l->mask.count : 0;
		uint8_t mask_def = l->mask.defbytes[0]; /* where the mask has no tile: 255 shows, 0 hides */
		ok = ok && wr(f, mask_flags, 2) && wr(f, &mcount, 4) && wr(f, &mask_def, 1);
		if (l->has_mask) ok = ok && pcc_write_tiles(f, &l->mask, &codec);
		if (has_fx) ok = ok && pcc_wr_fx(f, l);
		int32_t pidx = (int32_t)doc_find_layer_by_id(d, l->parent_id);
		uint8_t adv[6] = { l->expanded ? 1 : 0, (uint8_t)iclamp(l->knockout, 0, 2), l->blend_interior ? 1 : 0, l->blend_clipped ? 1 : 0, l->trans_shapes ? 1 : 0, l->mask_hides_fx ? 1 : 0 };
		ok = ok && wr(f, &pidx, 4) && wr(f, adv, 6) && wr(f, l->blend_if, sizeof l->blend_if);
		uint32_t lut_i[3] = { (uint32_t)l->adjust.lut_preset, l->adjust.lut_tetrahedral ? 1u : 0u, l->adjust.lut_dither ? 1u : 0u };
		ok = ok && wr(f, lut_i, sizeof lut_i) && wr(f, &l->adjust.lut_strength, 4) && wr(f, l->adjust.lut_path, sizeof l->adjust.lut_path);
		uint32_t fhdr[3] = { (uint32_t)l->fill_kind, (uint32_t)l->fill_pat_kind, (uint32_t)l->fill_grad.nc };
		ok = ok && wr(f, fhdr, sizeof fhdr) && wr(f, l->fill_rgb, sizeof l->fill_rgb) && wr(f, &l->fill_pat_scale, 4) && wr(f, &l->fill_pat_angle, 4) && wr(f, l->fill_pat_fg, sizeof l->fill_pat_fg) && wr(f, l->fill_pat_bg, sizeof l->fill_pat_bg) &&
			wr(f, &l->fill_grad, sizeof l->fill_grad) && wr(f, &(uint8_t){ l->fill_pat_link ? 1 : 0 }, 1) && wr(f, l->fill_inv, sizeof l->fill_inv) &&
			wr_v11_layer(f, l, &codec);
		if (ok && v17) ok = pcc_write_preview(f, &l->pixels, &codec);
		if (ok) ok = wr(f, &l->color_tag, 1) && (l->adjust.kind != ADJ_PHOTO_LOOK || pcc_wr_look(f, &l->adjust)) &&
			(l->adjust.kind != ADJ_GRADIENT_MAP || pcc_wr_gradient_map(f, &l->adjust));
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
		ok = pcc_wr_path(f, d->paths[i]);
	codec_free(&codec);
	SpillStats sp_after; spill_stats(&sp_after);
	if (!ok || sp_after.failed > 0) {
		int e = errno;
		if (sp_after.failed > 0 && err && errcap) snprintf(err, errcap, "Could not save: scratch disk failed; cannot save safely.");
		else pcc_set_io_error(err, errcap, e, "Could not write the document.");
		plat_atomic_abort_file(f, tmp); xfree(iobuf); return false;
	}
	errno = 0;
	bool committed = plat_atomic_commit_file(f, tmp, path);
	if (!committed) pcc_set_io_error(err, errcap, errno, "Could not write the document.");
	xfree(iobuf);
	return committed;
}

static bool open_native_layer(FILE *f, Document *d, int ver, TileReadBatch *batch, TileInterner *in, int32_t *out_pidx, const wchar_t *path, PccLazyFile **lazy_file, int64_t fsz, char *err, size_t errcap) {
	Layer l;
	layer_init(&l, d, "");
	uint8_t flags[8] = { 0 };
	int32_t blend = 0, count = 0;
	bool ok = rd(f, l.name, sizeof l.name) && rd(f, flags, 8) && rd(f, &blend, 4) && rd(f, &l.opacity, 4) && rd(f, &l.fill_opacity, 4) && rd(f, &count, 4);
	if (!ok) { layer_free(&l); return false; }
	l.name[sizeof l.name - 1] = 0;
	if (ok && ver >= 2) ok = rd_adjust(f, &l.adjust, ver);
	l.visible = ver >= 7 ? (flags[0] & 1) != 0 : flags[0] != 0;
	l.locks.transparent = flags[1]; l.locks.pixels = flags[2]; l.locks.position = flags[3];
	l.locks.all = flags[4]; l.clipped = flags[5]; l.is_background = flags[6]; l.kind = (LayerKind)flags[7];
	l.blend = (blend >= 0 && blend < BLEND_COUNT) ? (BlendMode)blend : BLEND_NORMAL;
	int lidx = doc_insert_layer(d, d->nlayers, &l);
	Layer *dl = (Layer *)d->layers[lidx];
	size_t tb = surface_tile_bytes(&dl->pixels); bool lazy = CPHOTO_SW(CPHOTO_LAZY_PCC) && ver >= 6 && dl->kind == LAYER_RASTER && !(flags[0] & 2) && (!dl->visible || dl->opacity <= 0.0f);
	PccLazyTile *px_recs = NULL, *mask_recs = NULL; int npx = 0, nmask = 0;
	if (ok && ver >= 6) {
		if (lazy) ok = pcc_skip_tiles(f, &dl->pixels, count, &px_recs, &npx);
		else ok = pcc_batch_read_tiles(f, &dl->pixels, count, batch, in);
	}
	for (int t = 0; ok && ver < 6 && t < count; t++) {
		int32_t xy[2];
		ok = rd(f, xy, 8);
		if (ok) {
			Tile *tt = surface_tile_mut(&dl->pixels, xy[0], xy[1]);
			ok = rd(f, tile_pin_mut(tt), tb);
			tile_unpin_mut(tt);
		}
	}
	if (ok && ver >= 3) {
		uint8_t mask_flags[2] = { 0 };
		int32_t mcount = 0;
		ok = rd(f, mask_flags, 2) && rd(f, &mcount, 4) && mcount >= 0;
		dl->has_mask = ok && mask_flags[0] != 0;
		dl->mask_enabled = ok && mask_flags[1] != 0;
		uint8_t mask_def = 255;
		if (ok && ver >= 16) ok = rd(f, &mask_def, 1);
		if (ok && mask_def != 255) {
			float def[1] = { mask_def / 255.0f };
			surface_free(&dl->mask);
			surface_init(&dl->mask, pf_make(MODE_GRAYSCALE, SAMPLE_U8, false), def);
		}
		size_t mb = surface_tile_bytes(&dl->mask);
		if (ok && ver >= 6) {
			if (d->depth != SAMPLE_U8) ok = pcc_read_mask_any_depth(f, &dl->mask, mcount);
			else if (lazy) ok = pcc_skip_tiles(f, &dl->mask, mcount, &mask_recs, &nmask);
			else ok = pcc_batch_read_tiles(f, &dl->mask, mcount, batch, in);
		}
		for (int t = 0; ok && ver < 6 && t < mcount; t++) {
			int32_t xy[2];
			ok = rd(f, xy, 8);
			if (ok) {
				Tile *tt = surface_tile_mut(&dl->mask, xy[0], xy[1]);
				ok = rd(f, tile_pin_mut(tt), mb);
				tile_unpin_mut(tt);
			}
		}
	}
	if (ok && lazy) { pcc_lazy_attach(dl, path, lazy_file, px_recs, npx, mask_recs, nmask); px_recs = mask_recs = NULL; }
	if (!ok) { xfree(px_recs); xfree(mask_recs); }
	if (ok && ver < 6) { surface_share_uniform(&dl->pixels, in); surface_share_uniform(&dl->mask, in); }
	if (ok && ver >= 7 && (flags[0] & 2)) ok = pcc_rd_fx(f, dl, ver);
	if (ok && ver >= 9 && out_pidx) {
		uint8_t adv[6];
		ok = rd(f, out_pidx, 4) && rd(f, adv, 6) && rd(f, dl->blend_if, sizeof dl->blend_if);
		if (ok) {
			dl->expanded = adv[0] != 0; dl->knockout = iclamp(adv[1], 0, 2);
			dl->blend_interior = adv[2] != 0; dl->blend_clipped = adv[3] != 0;
			dl->trans_shapes = adv[4] != 0; dl->mask_hides_fx = adv[5] != 0;
		}
	}
	if (ok && ver >= 10) {
		uint32_t lut_i[3], fhdr[3];
		ok = rd(f, lut_i, sizeof lut_i) && rd(f, &dl->adjust.lut_strength, 4) && rd(f, dl->adjust.lut_path, sizeof dl->adjust.lut_path);
		if (ok) {
			dl->adjust.lut_preset = (int)lut_i[0];
			dl->adjust.lut_tetrahedral = lut_i[1] != 0;
			dl->adjust.lut_dither = lut_i[2] != 0;
			dl->adjust.lut_path[sizeof dl->adjust.lut_path - 1] = 0;
			adj_lut_prepare(&dl->adjust);
		}
		ok = ok && rd(f, fhdr, sizeof fhdr) && rd(f, dl->fill_rgb, sizeof dl->fill_rgb) &&
			rd(f, &dl->fill_pat_scale, 4) && rd(f, &dl->fill_pat_angle, 4) &&
			rd(f, dl->fill_pat_fg, sizeof dl->fill_pat_fg) && rd(f, dl->fill_pat_bg, sizeof dl->fill_pat_bg) &&
			pcc_rd_grad(f, ver, &dl->fill_grad);
		if (ok && ver >= 25) { uint8_t pat_link = 1; ok = rd(f, &pat_link, 1) && rd(f, dl->fill_inv, sizeof dl->fill_inv); if (ok) dl->fill_pat_link = pat_link != 0; }
		if (ok) { dl->fill_kind = (fhdr[0] <= FILL_PATTERN) ? (FillKind)fhdr[0] : FILL_SOLID; dl->fill_pat_kind = (int)fhdr[1]; }
	}
	if (ok && ver >= 11) ok = rd_v11_layer(f, d, dl, batch, in, ver, fsz, err, errcap);
	if (ok && ver >= 17) ok = pcc_batch_read_preview(f, &dl->pixels, batch, in);
	if (ok && ver >= 22) {
		ok = rd(f, &dl->color_tag, 1) && (dl->adjust.kind != ADJ_PHOTO_LOOK || pcc_rd_look(f, &dl->adjust));
		if (ok && dl->color_tag >= LCOLOR_COUNT) dl->color_tag = LCOLOR_NONE;
	}
	if (ok && ver >= 23 && dl->adjust.kind == ADJ_GRADIENT_MAP) ok = pcc_rd_gradient_map(f, &dl->adjust);
	return ok;
}

/* What the last file opened without, for the status bar: features of a PSB that are not drawn, damaged tiles. */
static char g_import[200];

static Document *open_native_try(const wchar_t *path, int ver_override, int *out_ver, char *err, size_t errcap) {
	if (err && errcap) err[0] = 0;
	FILE *f = _wfopen(path, L"rb");
	if (!f) { snprintf(err, errcap, "Could not open the file."); return NULL; }
	_fseeki64(f, 0, SEEK_END);
	int64_t fsz = _ftelli64(f);
	_fseeki64(f, 0, SEEK_SET);
	char *iobuf = xmalloc(4u << 20);
	setvbuf(f, iobuf, _IOFBF, 4u << 20);
	char magic[8]; int32_t hdr[6]; float dpi; pcc_damaged_tiles(NULL);
	bool known = rd(f, magic, 8) != 0;
	int ver = (known && memcmp(magic, "PCCDOC", 6) == 0 && magic[6] >= '0' && magic[6] <= '9' && magic[7] >= '0' && magic[7] <= '9')
		? (magic[6] - '0') * 10 + (magic[7] - '0') : 0;
	if (out_ver) *out_ver = ver;
	bool okver = known && ver >= 1 && ver <= 25;
	if (ver_override > 0) ver = ver_override;
	if (!okver || !rd(f, hdr, sizeof hdr) || !rd(f, &dpi, 4) ||
		hdr[0] <= 0 || hdr[1] <= 0 || hdr[0] > 300000 || hdr[1] > 300000 || hdr[4] < 0 || hdr[4] > 100000 ||
		hdr[2] < MODE_RGB || hdr[2] > MODE_LAB || hdr[3] < SAMPLE_U8 || hdr[3] > SAMPLE_F32) {
		fclose(f);
		xfree(iobuf);
		snprintf(err, errcap, "Not a cphoto document.");
		return NULL;
	}
	char name[260];
	base_name(path, name, sizeof name);
	Document *d = doc_new(hdr[0], hdr[1], (ColorMode)hdr[2], (SampleType)hdr[3], NULL, name);
	doc_remove_layer(d, 0);
	d->dpi = dpi;
	bool ok = true;
	if (ok && ver >= 19) ok = pcc_read_doc_preview(f, d);
	if (ok && ver >= 12) {
		int32_t npat = 0;
		ok = rd(f, &npat, 4) && npat >= 0 && npat <= 256;
		for (int i = 0; ok && i < npat; i++) {
			char id[FX_PAT_ID], pname[64];
			int32_t wh[2];
			ok = rd(f, id, sizeof id) && rd(f, pname, sizeof pname) && rd(f, wh, sizeof wh) &&
				wh[0] > 0 && wh[1] > 0 && wh[0] <= 30000 && wh[1] <= 30000 && (int64_t)wh[0] * wh[1] * 4 <= fsz - _ftelli64(f);
			if (!ok) break;
			id[sizeof id - 1] = pname[sizeof pname - 1] = 0;
			uint8_t *rgba = xmalloc((size_t)wh[0] * wh[1] * 4);
			ok = rd(f, rgba, (size_t)wh[0] * wh[1] * 4);
			if (ok) doc_pattern_add(d, id, pname, wh[0], wh[1], rgba);
			else xfree(rgba);
		}
	}
	TileReadBatch batch;
	pcc_batch_init(&batch);
	TileInterner in = { 0 };
	int32_t *pidx = (ver >= 9 && hdr[4] > 0) ? xmalloc(sizeof(int32_t) * (size_t)hdr[4]) : NULL;
	PccLazyFile *lazy_file = NULL;
	for (int i = 0; ok && i < hdr[4]; i++) {
		io_progress(0.85f * ((float)i / (float)imax(1, hdr[4])), "Reading layers");
		ok = open_native_layer(f, d, ver, &batch, &in, pidx ? &pidx[i] : NULL, path, &lazy_file, fsz, err, errcap);
	}
	pcc_lazy_file_release(lazy_file);
	if (ok && ver >= 9 && pidx) { pcc_check_parents(d, pidx);
		for (int i = 0; i < d->nlayers; i++)
			if (pidx[i] >= 0 && pidx[i] < d->nlayers) doc_set_parent(d, i, d->layers[pidx[i]]->id);
	}
	xfree(pidx);
	if (ok && ver >= 8) {
		int32_t nch = 0;
		if (rd(f, &nch, 4) && nch >= 0 && nch <= MAX_ALPHA_CHANNELS) {
			for (int i = 0; ok && i < nch; i++) {
				if (d->nchannels >= MAX_ALPHA_CHANNELS) { ok = false; break; }
				AlphaChannel *ch = &d->channels[d->nchannels++];
				memset(ch, 0, sizeof *ch);
				uint8_t vis = 0;
				int32_t ccount = 0;
				ok = rd(f, ch->name, sizeof ch->name) && rd(f, &vis, 1) && rd(f, ch->color, sizeof ch->color) && rd(f, &ccount, 4) && ccount >= 0;
				ch->name[sizeof ch->name - 1] = 0;
				ch->visible = vis != 0;
				surface_init(&ch->data, pf_make(MODE_GRAYSCALE, SAMPLE_U8, false), NULL);
				if (ok) ok = pcc_batch_read_tiles(f, &ch->data, ccount, &batch, &in);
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
		for (int i = 0; ok && i < d->npaths; i++) ok = pcc_rd_path(f, &d->paths[i], ver);
	}
	if (ok) ok = pcc_batch_flush(&batch);
	pcc_batch_free(&batch);
	interner_free(&in);
	fclose(f);
	xfree(iobuf);
	wcsncpy(d->path, path, 519);
	if (ok) { pcc_check_document(d, g_import, sizeof g_import); doc_rebuild_all_fx_par(d); }
	if (!ok || d->nlayers == 0) {
		doc_free(d);
		if (err && errcap && !err[0]) snprintf(err, errcap, "The document is damaged or truncated.");
		return NULL;
	}
	d->active = iclamp(hdr[5], 0, d->nlayers - 1);
	return d;
}

static Document *open_native(const wchar_t *path, char *err, size_t errcap) {
	int ver = 0;
	Document *d = open_native_try(path, 0, &ver, err, errcap);
	/* 95efc24 briefly wrote v21 Smart/Path fields under the PCCDOC20 header; retry as v21 if v20 fails. */
	if (!d && ver == 20) d = open_native_try(path, 21, NULL, err, errcap);
	return d;
}

/* ---- flat images ---- */

static Document *open_flat(const wchar_t *path, char *err, size_t errcap) {
	int w = 0, h = 0;
	uint8_t *rgba = NULL, *icc = NULL;
	size_t icc_len = 0;
	if (!plat_image_decode_icc(path, &w, &h, &rgba, &icc, &icc_len)) {
		snprintf(err, errcap, "Could not read the image (unsupported format or damaged file).");
		return NULL;
	}
	char name[260];
	base_name(path, name, sizeof name);
	Document *d = doc_new(w, h, MODE_RGB, SAMPLE_U8, NULL, name);
	if (icc && icc_len > 0) {
		char pname[64] = "";
		plat_icc_profile_name(icc, icc_len, pname, sizeof pname);
		doc_set_icc(d, icc, icc_len, pname);
		xfree(icc);
	}
	Layer *l = doc_layer_mut(d, 0);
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

const char *io_last_import_notes(void) { return g_import; }

static IoProgressFn g_progress;
static void *g_progress_ctx;
void io_set_progress(IoProgressFn fn, void *ctx) { g_progress = fn; g_progress_ctx = ctx; }
bool io_has_progress(void) { return g_progress != NULL; }
void io_progress(float frac, const char *what) { if (g_progress) g_progress(g_progress_ctx, frac, what); }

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
	io_progress(0.0f, "Opening");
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
	io_progress(1.0f, NULL); /* done: the bar goes */
	PC_ZONE_END();
	return d;
}

/* ---- flat images ---- */

typedef struct {
	const Document *d;
	Rect band;
	int y0, bh;
	bool jpg;
	uint8_t *band_rgba;
} ExportBandJob;

static void export_tile_worker(void *vctx, int tx) {
	const ExportBandJob *j = (const ExportBandJob *)vctx;
	const Document *d = j->d;
	Rect tr = rect_isect(tile_rect(tx, tile_of(j->y0)), j->band);
	if (rect_is_empty(tr)) return;
	int tw = rect_w(tr), th = rect_h(tr);
	size_t n = (size_t)tw * (size_t)th;
	float *buf = compose_scratch(n * 4);
	adj_look_set_exact(true);
	compose_region(d, tr, buf);
	adj_look_set_exact(false);
	for (int y = 0; y < th; y++) {
		const float *s = buf + (size_t)y * (size_t)tw * 4;
		uint8_t *o = j->band_rgba + ((size_t)(tr.y0 - j->y0 + y) * (size_t)d->w + (size_t)tr.x0) * 4;
		if (j->jpg) {
			for (int x = 0; x < tw; x++, s += 4, o += 4) {
				int r = (int)(fclamp(s[0], 0, 1) * 255 + 0.5f);
				int g = (int)(fclamp(s[1], 0, 1) * 255 + 0.5f);
				int b = (int)(fclamp(s[2], 0, 1) * 255 + 0.5f);
				int a = (int)(fclamp(s[3], 0, 1) * 255 + 0.5f);
				o[0] = (uint8_t)((r * a + 255 * (255 - a) + 127) / 255);
				o[1] = (uint8_t)((g * a + 255 * (255 - a) + 127) / 255);
				o[2] = (uint8_t)((b * a + 255 * (255 - a) + 127) / 255);
				o[3] = 255;
			}
		} else {
			for (int x = 0; x < tw * 4; x++)
				o[x] = (uint8_t)(fclamp(s[x], 0, 1) * 255 + 0.5f);
		}
	}
}

bool io_save(const Document *d, const wchar_t *path, int jpeg_quality, char *err, size_t errcap) {
	PC_ZONE_BEGIN("io.save", CAT_IO);
	bool ok;
	if (err && errcap) err[0] = 0;
	if (io_is_native(path)) {
		ok = pcc_prepare_save_layers(d, err, errcap) && save_native(d, path, err, errcap);
		if (!ok && err && errcap && !err[0]) snprintf(err, errcap, "Could not write the document.");
	} else if (psd_is_path(path) && CPHOTO_SW(CPHOTO_PSD_SAVE)) {
		ok = psd_save(d, path, _wcsicmp(ext_of(path), L"psb") == 0, err, errcap);
	} else {
		SpillStats ss;
		spill_stats(&ss);
		if (ss.failed) {
			snprintf(err, errcap, "Scratch disk failed; cannot export the image safely.");
			PC_ZONE_END();
			return false;
		}
		if (d->w <= 0 || d->h <= 0 || (size_t)d->w > SIZE_MAX / 4 / (size_t)d->h) {
			snprintf(err, errcap, "Image is too large to export.");
			PC_ZONE_END();
			return false;
		}
		const wchar_t *ext = ext_of(path);
		bool jpg = _wcsicmp(ext, L"jpg") == 0 || _wcsicmp(ext, L"jpeg") == 0;
		PlatImgEncoder *enc = plat_image_encode_begin(path, d->w, d->h, jpg, jpeg_quality);
		if (!enc) {
			snprintf(err, errcap, "Could not write the image.");
			PC_ZONE_END();
			return false;
		}
		int max_bh = imin(TILE_SIZE, d->h);
		uint8_t *band_rgba = xmalloc((size_t)d->w * (size_t)max_bh * 4);
		int ntx = tile_of(d->w - 1) + 1;
		ok = true;
		for (int y0 = 0; ok && y0 < d->h; y0 += TILE_SIZE) {
			int bh = imin(TILE_SIZE, d->h - y0);
			Rect b = rect_make(0, y0, d->w, y0 + bh);
			ExportBandJob job = { d, b, y0, bh, jpg, band_rgba };
			par_for(ntx, export_tile_worker, &job);
			ok = plat_image_encode_band(enc, bh, band_rgba);
		}
		xfree(band_rgba);
		ok = plat_image_encode_end(enc, ok);
		if (!ok) snprintf(err, errcap, "Could not write the image.");
	}
	PC_ZONE_END();
	return ok;
}
