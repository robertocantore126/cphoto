/* Adjustment layers as their PSD blocks: the inverse of psd_adjust.c, with the layouts and
 * Photoshop's defaults of photocraft-io adjust_map/encode.rs and adjust_map.rs write(). */
#define PC_MEM_TAG MEM_IO
#include "psd_save.h"
#include <math.h>
#include <string.h>

static uint16_t q255(float v) { return (uint16_t)lroundf(fclamp(v, 0, 1) * 255.0f); }
static uint16_t q65535(float v) { return (uint16_t)lroundf(fclamp(v, 0, 1) * 65535.0f); }
static void i16(PsdW *w, float v) { pw_u16(w, (uint16_t)(int16_t)fclamp(roundf(v), -32768.0f, 32767.0f)); }

static void levels_rec(PsdW *w, const LevelsChannel *c) {
	pw_u16(w, q255(c->in_black));
	pw_u16(w, q255(c->in_white));
	pw_u16(w, q255(c->out_black));
	pw_u16(w, q255(c->out_white));
	pw_u16(w, (uint16_t)fclamp(roundf(c->gamma * 100.0f), 1.0f, 999.0f));
}

static void levels(PsdW *w, const Adjust *a) {
	static const LevelsChannel ident = { 0.0f, 1.0f, 1.0f, 0.0f, 1.0f };
	pw_u16(w, 2);
	for (int i = 0; i < 4; i++) levels_rec(w, &a->levels[i]);
	for (int i = 4; i < 29; i++) levels_rec(w, &ident); /* black (CMYK only), then unused records */
}

static void curves(PsdW *w, const Adjust *a) {
	pw_u8(w, 0); /* points, not a pencil map */
	pw_u16(w, 1);
	pw_u32(w, 0xF); /* composite, red, green, blue */
	for (int c = 0; c < 4; c++) {
		const CurveChannel *ch = &a->curve[c];
		CurveChannel id;
		if (ch->n < 2) { curve_identity(&id); ch = &id; }
		pw_u16(w, (uint16_t)ch->n);
		for (int k = 0; k < ch->n; k++) {
			pw_u16(w, q255(ch->p[k].output));
			pw_u16(w, q255(ch->p[k].input));
		}
	}
}

/* hue2: the colorize triplet, then the master one (the inactive gets Photoshop's defaults), then
 * the six ranges with their default bounds (cphoto keeps the default extent). */
static void hue_sat(PsdW *w, float hue, float sat, float light, bool colorize, const HueRangePara r[6]) {
	pw_u16(w, 2);
	pw_u8(w, colorize ? 1 : 0);
	pw_u8(w, 0);
	if (colorize) {
		float h = fmodf(fmodf(hue, 360.0f) + 360.0f, 360.0f);
		i16(w, h > 180.0f ? h - 360.0f : h); i16(w, sat); i16(w, light);
		i16(w, 0); i16(w, 0); i16(w, 0);
	} else {
		i16(w, 30); i16(w, 25); i16(w, 0);
		i16(w, hue); i16(w, sat); i16(w, light);
	}
	for (int i = 0; i < 6; i++) {
		float c = 60.0f * (float)i, b[4] = { c - 45.0f, c - 15.0f, c + 15.0f, c + 45.0f };
		for (int k = 0; k < 4; k++) pw_u16(w, (uint16_t)(((int)lroundf(fmodf(fmodf(b[k], 360.0f) + 360.0f, 360.0f))) % 360));
		HueRangePara z = { 0 };
		const HueRangePara *p = r ? &r[i] : &z;
		i16(w, p->hue); i16(w, p->saturation); i16(w, p->lightness);
	}
}

static void gradient_map(PsdW *w, const Adjust *a) {
	bool multi = cphoto_env_on("CPHOTO_GRAD_STOPS") && a->grad_n >= 2;
	const char *code = NULL;
	if (multi) {
		if (a->grad_method == GRAD_M_PERCEPTUAL) code = "Perc";
		else if (a->grad_method == GRAD_M_LINEAR) code = "Lnr ";
		else if (a->grad_method == GRAD_M_SMOOTH) code = "Smoo";
	}
	size_t start = w->n;
	pw_u16(w, code ? 3 : 1);
	pw_u8(w, a->grad_reverse ? 1 : 0);
	pw_u8(w, a->grad_dither ? 1 : 0);
	if (code) pw_bytes(w, code, 4);
	static const char name[] = "Custom";
	pw_u32(w, 7);
	for (int i = 0; i < 7; i++) pw_u16(w, (uint16_t)name[i]);
	int n = multi ? imin(a->grad_n, 16) : 2;
	pw_u16(w, (uint16_t)n);
	for (int s = 0; s < n; s++) {
		float pos = multi ? a->grad_pos[s] : (float)s, mid = multi ? a->grad_mid[s] : 0.5f;
		const float *c = multi ? a->grad_stops[s] : a->grad_stop[s];
		pw_u32(w, (uint32_t)lroundf(fclamp(pos, 0, 1) * 4096.0f));
		pw_u32(w, (uint32_t)lroundf(fclamp(mid, 0.05f, 0.95f) * 100.0f));
		pw_u16(w, 0); /* RGB */
		for (int k = 0; k < 3; k++) pw_u16(w, q65535(c[k]));
		pw_u16(w, 0);
		pw_u16(w, 0);
	}
	pw_u16(w, 2); /* transparency stops: opaque at both ends */
	for (int t = 0; t < 2; t++) { pw_u32(w, t ? 4096 : 0); pw_u32(w, 50); pw_u16(w, 255); }
	pw_u16(w, 2); /* expansion count */
	pw_u16(w, (uint16_t)lroundf(fclamp(multi ? a->grad_smooth : 0.0f, 0, 1) * 4096.0f));
	pw_u16(w, 32); pw_u16(w, 0); pw_u32(w, 0); pw_u16(w, 0); pw_u16(w, 0); pw_u32(w, 2048);
	pw_u16(w, 3);
	static const uint16_t tail[8] = { 0, 0, 0, 0, 0x8000, 0x8000, 0x8000, 0x8000 };
	for (int i = 0; i < 8; i++) pw_u16(w, tail[i]);
	pw_u16(w, 0);
	while ((w->n - start) % 4) pw_u8(w, 0); /* Photoshop counts this pad in the grdm length */
}

static void rgb_obj(PsdW *w, const char *key, const float c[3]) {
	pw_obj(w, key, "RGBC");
	pw_doub(w, "Rd  ", fclamp(c[0], 0, 1) * 255.0);
	pw_doub(w, "Grn ", fclamp(c[1], 0, 1) * 255.0);
	pw_doub(w, "Bl  ", fclamp(c[2], 0, 1) * 255.0);
	pw_end(w);
}

static int32_t pct(float v, float lo, float hi) { return (int32_t)lroundf(fclamp(v, lo, hi)); }

/* Writes the layer's adjustment block(s) into x; false when Photoshop has no such layer. */
bool psd_save_adjust(PsdW *x, const Adjust *a) {
	PsdW d;
	pw_init(&d);
	const char *key = NULL;
	switch (a->kind) {
	case ADJ_INVERT: key = "nvrt"; break;
	case ADJ_THRESHOLD: key = "thrs"; pw_u16(&d, (uint16_t)imax(1, q255(a->threshold))); pw_u16(&d, 0); break;
	case ADJ_POSTERIZE: key = "post"; pw_u16(&d, (uint16_t)iclamp((int)lroundf(a->posterize), 2, 255)); pw_u16(&d, 0); break;
	case ADJ_LEVELS: key = "levl"; levels(&d, a); break;
	case ADJ_CURVES: key = "curv"; curves(&d, a); break;
	case ADJ_HUE_SATURATION: key = "hue2"; hue_sat(&d, a->hue, a->saturation, a->lightness, a->hs_colorize, a->hs_range); break;
	/* Photoshop has no Desaturate layer; Hue/Saturation at -100 is the same result */
	case ADJ_DESATURATE: key = "hue2"; hue_sat(&d, 0, -100, 0, false, NULL); break;
	case ADJ_EXPOSURE: {
		key = "expA";
		pw_u16(&d, 1);
		float v[3] = { a->exposure, a->exposure_offset, a->exposure_gamma };
		for (int i = 0; i < 3; i++) { uint32_t b; memcpy(&b, &v[i], 4); pw_u32(&d, b); }
		pw_u8(&d, 1);
		break;
	}
	case ADJ_COLOR_BALANCE:
		key = "blnc";
		for (int t = 0; t < 3; t++) for (int i = 0; i < 3; i++) i16(&d, fclamp(a->balance[t][i], -100, 100));
		pw_u8(&d, a->balance_preserve ? 1 : 0);
		pw_u8(&d, 0);
		break;
	case ADJ_SELECTIVE_COLOR:
		key = "selc";
		pw_u16(&d, 1);
		pw_u16(&d, a->sel_relative ? 0 : 1);
		for (int i = 0; i < 8; i++) pw_u8(&d, 0); /* record 0 is reserved */
		for (int r = 0; r < 9; r++) for (int k = 0; k < 4; k++) i16(&d, fclamp(a->sel[r][k], -100, 100));
		break;
	case ADJ_CHANNEL_MIXER:
		key = "mixr";
		pw_u16(&d, 1);
		pw_u16(&d, a->mixer_mono ? 1 : 0);
		for (int r = 0; r < 4; r++) { /* red, green, blue, then the gray record monochrome uses */
			const float *row = a->mixer[r < 3 ? r : 0];
			for (int k = 0; k < 3; k++) i16(&d, fclamp(row[k] * 100.0f, -200, 200));
			pw_u16(&d, 0);
			i16(&d, fclamp(row[3] * 100.0f, -200, 200));
		}
		break;
	case ADJ_GRADIENT_MAP: key = "grdm"; gradient_map(&d, a); break;
	case ADJ_PHOTO_FILTER:
		key = "phfl";
		pw_u16(&d, 2);
		pw_u16(&d, 0);
		for (int k = 0; k < 3; k++) pw_u16(&d, q65535(a->filter_color[k]));
		pw_u16(&d, 0);
		pw_u32(&d, (uint32_t)lroundf(fclamp(a->filter_density, 0, 1) * 100.0f));
		pw_u8(&d, a->filter_preserve ? 1 : 0);
		pw_u8(&d, 0); pw_u8(&d, 0); pw_u8(&d, 0); /* Photoshop opens it only padded to 4 */
		break;
	case ADJ_VIBRANCE:
		key = "vibA";
		pw_versioned(&d, "null");
		pw_long(&d, "vibrance", pct(a->vibrance, -100, 100));
		pw_long(&d, "Strt", pct(a->vibrance_saturation, -100, 100));
		pw_end(&d);
		break;
	case ADJ_BLACK_WHITE: {
		static const char *K[6] = { "Rd  ", "Yllw", "Grn ", "Cyn ", "Bl  ", "Mgnt" };
		static const float def_tint[3] = { 225.0f / 255.0f, 211.0f / 255.0f, 179.0f / 255.0f };
		key = "blwh";
		pw_versioned(&d, "null");
		for (int i = 0; i < 6; i++) pw_long(&d, K[i], pct(a->bw[i], -200, 300));
		pw_bool(&d, "useTint", a->bw_tint_on);
		rgb_obj(&d, "tintColor", a->bw_tint_on ? a->bw_tint : def_tint);
		pw_long(&d, "bwPresetKind", 1);
		pw_text(&d, "blackAndWhitePresetFileName", "");
		pw_end(&d);
		break;
	}
	case ADJ_BRIGHTNESS_CONTRAST: {
		/* the legacy brit record, then the CgEd descriptor that holds the modern settings */
		i16(&d, a->brightness); i16(&d, a->contrast); pw_u16(&d, 127); pw_u8(&d, 0);
		pw_block(x, "brit", d.b, d.n, 2);
		pw_free(&d);
		pw_init(&d);
		pw_versioned(&d, "null");
		pw_long(&d, "Vrsn", 1);
		pw_long(&d, "Brgh", (int32_t)lroundf(a->brightness));
		pw_long(&d, "Cntr", (int32_t)lroundf(a->contrast));
		pw_long(&d, "means", 127);
		pw_bool(&d, "Lab ", false);
		pw_bool(&d, "useLegacy", false);
		pw_bool(&d, "Auto", false);
		pw_end(&d);
		key = "CgEd";
		break;
	}
	default: break; /* Color Lookup, Equalize: no block this writer can make */
	}
	if (key) pw_block(x, key, d.b, d.n, 2);
	pw_free(&d);
	return key != NULL;
}
