/* Adjustment layer records into cphoto's Adjust (port of PhotoCraft crates/io/src/adjust_map.rs
 * for an RGB document). A record cphoto cannot reproduce exactly is refused with the reason, so
 * the layer is reported, never shown wrong without a word. */
#define PC_MEM_TAG MEM_IO
#include "psd.h"
#include <stdio.h>

static bool has(const uint8_t *d, uint32_t n, uint32_t at, uint32_t k) { (void)d; return at <= n && k <= n - at; }
static uint16_t be16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
static int16_t bei16(const uint8_t *p) { return (int16_t)be16(p); }
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static float bef32(const uint8_t *p) { uint32_t v = be32(p); float f; memcpy(&f, &v, 4); return f; }

static bool key(const PsdLayer *pl, const char *k) { return memcmp(pl->adj, k, 4) == 0; }

static void levels_rec(const uint8_t *r, LevelsChannel *c) {
	c->in_black = be16(r) / 255.0f;
	c->in_white = be16(r + 2) / 255.0f;
	c->out_black = be16(r + 4) / 255.0f;
	c->out_white = be16(r + 6) / 255.0f;
	c->gamma = be16(r + 8) / 100.0f;
}

/* curv: map flag, version (1 or 4), a channel bitmap, then per set bit a point count and
 * (output, input) pairs in 0..255. Bit 0 is the composite, 1..3 red, green, blue. */
static bool curves(const uint8_t *d, uint32_t n, Adjust *a, const char **why) {
	if (!has(d, n, 0, 7)) return false;
	if (d[0]) { *why = "pencil-drawn curves"; return false; }
	uint16_t ver = be16(d + 1);
	if (ver != 1 && ver != 4) return false;
	uint32_t bits = be32(d + 3), at = 7;
	*a = adjust_default(ADJ_CURVES);
	for (int bit = 0; bit < 32; bit++) {
		if (!(bits & (1u << bit))) continue;
		if (!has(d, n, at, 2)) return false;
		int np = be16(d + at);
		at += 2;
		if (!has(d, n, at, (uint32_t)np * 4)) return false;
		if (bit < 4) {
			if (np > ADJ_CURVE_MAX) { *why = "a curve with more than 16 points"; return false; }
			CurveChannel *c = &a->curve[bit];
			c->n = np;
			for (int k = 0; k < np; k++) {
				c->p[k].output = be16(d + at + k * 4) / 255.0f;
				c->p[k].input = be16(d + at + k * 4 + 2) / 255.0f;
			}
		} else {
			*why = "curves on channels past blue";
			return false;
		}
		at += (uint32_t)np * 4;
	}
	return true;
}

/* hue2: version, colorize, pad, the colorize hue/saturation/lightness, the master ones, then six
 * ranges of four bounds and hue, saturation, lightness. The ranges keep cphoto's default extent. */
static bool hue_sat(const uint8_t *d, uint32_t n, Adjust *a) {
	if (!has(d, n, 0, 16)) return false;
	*a = adjust_default(ADJ_HUE_SATURATION);
	a->hs_colorize = d[2] != 0;
	int base = a->hs_colorize ? 4 : 10;
	float hue = bei16(d + base);
	if (a->hs_colorize) hue = fmodf(fmodf(hue, 360.0f) + 360.0f, 360.0f); /* stored signed (200 as -160) */
	a->hue = hue;
	a->saturation = bei16(d + base + 2);
	a->lightness = bei16(d + base + 4);
	for (int i = 0; i < 6 && has(d, n, 16 + i * 14, 14); i++) {
		const uint8_t *r = d + 16 + i * 14;
		a->hs_range[i].hue = bei16(r + 8);
		a->hs_range[i].saturation = bei16(r + 10);
		a->hs_range[i].lightness = bei16(r + 12);
	}
	return true;
}

static bool color_balance(const uint8_t *d, uint32_t n, Adjust *a) {
	if (!has(d, n, 0, 19)) return false;
	*a = adjust_default(ADJ_COLOR_BALANCE);
	for (int t = 0; t < 3; t++)
		for (int i = 0; i < 3; i++) a->balance[t][i] = fclamp(bei16(d + (t * 3 + i) * 2), -100, 100);
	a->balance_preserve = d[18] != 0;
	return true;
}

static bool selective(const uint8_t *d, uint32_t n, Adjust *a) {
	if (!has(d, n, 0, 84) || be16(d) != 1) return false;
	*a = adjust_default(ADJ_SELECTIVE_COLOR);
	a->sel_relative = be16(d + 2) == 0;
	for (int r = 0; r < 9; r++)
		for (int k = 0; k < 4; k++) a->sel[r][k] = bei16(d + 4 + (r + 1) * 8 + k * 2);
	return true;
}

static bool mixer(const uint8_t *d, uint32_t n, Adjust *a) {
	if (!has(d, n, 0, 14) || be16(d) != 1) return false;
	*a = adjust_default(ADJ_CHANNEL_MIXER);
	a->mixer_mono = be16(d + 2) != 0;
	for (int r = 0; r < 3; r++) {
		if (!has(d, n, 4 + r * 10, 10)) { if (a->mixer_mono && r > 0) break; return false; }
		const uint8_t *q = d + 4 + r * 10;
		int src[4] = { 0, 1, 2, 4 }; /* red, green, blue, constant (the fourth is CMYK's) */
		for (int k = 0; k < 4; k++) a->mixer[r][k] = fclamp(bei16(q + src[k] * 2), -200, 200) / 100.0f;
	}
	return true;
}

/* grdm: cphoto's Gradient Map has two stops, interpolated linearly in sRGB. That is Photoshop's
 * own result only for two RGB stops at the ends, plain midpoints, Classic and Smoothness 0. */
static bool color_struct(uint16_t space, const uint8_t *c, float rgb[3]);

static bool gradient_map_ex(const uint8_t *d, uint32_t n, Adjust *a, const char **why) {
	if (!has(d, n, 0, 8)) return false;
	uint16_t ver = be16(d);
	uint32_t at = ver == 1 ? 4 : ver == 3 ? 8 : 0;
	if (!at) return false;
	int method = GRAD_M_CLASSIC;
	if (ver == 3) {
		if (!memcmp(d + 4, "Perc", 4)) method = GRAD_M_PERCEPTUAL;
		else if (!memcmp(d + 4, "Lnr ", 4)) method = GRAD_M_LINEAR;
		else if (!memcmp(d + 4, "Smoo", 4)) method = GRAD_M_SMOOTH;
		else if (memcmp(d + 4, "Gcls", 4) && memcmp(d + 4, "Clsc", 4) &&
				memcmp(d + 4, "    ", 4) && memcmp(d + 4, "\0\0\0\0", 4)) {
			*why = "a gradient map with an unknown interpolation method";
			return false;
		}
	}
	if (!has(d, n, at, 4)) return false;
	uint32_t name_chars = be32(d + at);
	at += 4;
	if (name_chars > (n - at) / 2u) return false;
	at += name_chars * 2u;
	if (!has(d, n, at, 2)) return false;
	int ns = be16(d + at);
	at += 2;
	if (ns < 1 || ns > ADJ_GRAD_MAX_STOPS || !has(d, n, at, (uint32_t)ns * 20)) {
		*why = ns > ADJ_GRAD_MAX_STOPS ? "a gradient map with more than 16 stops" : "a truncated gradient map";
		return false;
	}
	*a = adjust_default(ADJ_GRADIENT_MAP);
	a->grad_method = method;
	for (int s = 0; s < ns; s++) {
		const uint8_t *q = d + at + (uint32_t)s * 20;
		a->grad_pos[s] = fclamp(be32(q) / 4096.0f, 0.0f, 1.0f);
		a->grad_mid[s] = fclamp(be32(q + 4) / 100.0f, 0.05f, 0.95f);
		if (!color_struct(be16(q + 8), q + 10, a->grad_stops[s])) {
			*why = "a gradient map stop in an unsupported colour space";
			return false;
		}
	}
	a->grad_n = ns;
	if (ns == 1) {
		memcpy(a->grad_stops[1], a->grad_stops[0], 12);
		a->grad_pos[1] = 1.0f; a->grad_mid[1] = 0.5f;
		a->grad_n = 2;
	}
	at += (uint32_t)ns * 20;
	if (has(d, n, at, 2)) {
		uint16_t nts = be16(d + at);
		at += 2 + (uint32_t)nts * 10u + 2;
		if (has(d, n, at, 2)) a->grad_smooth = fclamp(be16(d + at) / 4096.0f, 0.0f, 1.0f);
	}
	a->grad_reverse = d[2] != 0;
	a->grad_dither = d[3] != 0;
	adj_grad_bake(a);
	return true;
}

static bool gradient_map(const uint8_t *d, uint32_t n, Adjust *a, const char **why) {
	return gradient_map_ex(d, n, a, why);
	if (!has(d, n, 0, 8)) return false;
	uint16_t ver = be16(d);
	uint32_t at = ver == 1 ? 4 : ver == 3 ? 8 : 0;
	if (!at) return false;
	if (ver == 3 && (!memcmp(d + 4, "Perc", 4) || !memcmp(d + 4, "Lnr ", 4) || !memcmp(d + 4, "Smoo", 4))) { *why = "a gradient map that is not Classic"; return false; }
	if (!has(d, n, at, 4)) return false;
	uint32_t name_chars = be32(d + at);
	at += 4;
	if (name_chars > (n - at) / 2u) return false;
	at += name_chars * 2u;
	if (!has(d, n, at, 2)) return false;
	int ns = be16(d + at);
	at += 2;
	if (ns != 2 || !has(d, n, at, 40)) { *why = "a gradient map with more than two stops"; return false; }
	*a = adjust_default(ADJ_GRADIENT_MAP);
	for (int s = 0; s < 2; s++) {
		const uint8_t *q = d + at + s * 20;
		uint32_t loc = be32(q), mid = be32(q + 4);
		if (loc != (s ? 4096u : 0u) || mid != 50 || be16(q + 8) != 0) { *why = "a gradient map with moved, uneven or non-RGB stops"; return false; }
		for (int c = 0; c < 3; c++) a->grad_stop[s][c] = be16(q + 10 + c * 2) / 65535.0f;
	}
	at += 40;
	if (!has(d, n, at, 2)) return false;
	at += 2 + be16(d + at) * 10u + 2; /* transparency stops, expansion count */
	if (!has(d, n, at, 2)) return false;
	if (be16(d + at) != 0) { *why = "a gradient map with Smoothness above 0"; return false; }
	a->grad_reverse = d[2] != 0;
	a->grad_dither = d[3] != 0;
	return true;
}

static bool vibrance(const uint8_t *d, uint32_t n, Adjust *a) {
	PsdBytes desc;
	if (!psd_versioned(d, n, &desc)) return false;
	*a = adjust_default(ADJ_VIBRANCE);
	double v = 0, s = 0; /* Photoshop omits a key whose value is 0 */
	psd_desc_number(desc, "vibrance", &v);
	psd_desc_number(desc, "Strt", &s);
	a->vibrance = fclamp((float)v, -100, 100);
	a->vibrance_saturation = fclamp((float)s, -100, 100);
	return true;
}

static bool black_white(const uint8_t *d, uint32_t n, Adjust *a) {
	static const char *K[6] = { "Rd  ", "Yllw", "Grn ", "Cyn ", "Bl  ", "Mgnt" };
	PsdBytes desc;
	if (!psd_versioned(d, n, &desc)) return false;
	*a = adjust_default(ADJ_BLACK_WHITE);
	for (int i = 0; i < 6; i++) {
		double v;
		if (psd_desc_number(desc, K[i], &v)) a->bw[i] = fclamp((float)v, -200, 300);
	}
	bool tint = false;
	psd_desc_bool(desc, "useTint", &tint);
	a->bw_tint_on = tint;
	PsdBytes col;
	double r, g, b;
	if (tint && psd_desc_object(desc, "tintColor", &col) && psd_desc_number(col, "Rd  ", &r) && psd_desc_number(col, "Grn ", &g) && psd_desc_number(col, "Bl  ", &b)) {
		a->bw_tint[0] = fclamp((float)(r / 255.0), 0, 1);
		a->bw_tint[1] = fclamp((float)(g / 255.0), 0, 1);
		a->bw_tint[2] = fclamp((float)(b / 255.0), 0, 1);
	}
	return true;
}

/* brit with its CgEd descriptor (Photoshop's modern Brightness/Contrast). The legacy formula and
 * the Light adjustment Photoshop 2026 also stores under brit are not cphoto's. */
static bool brightness(const PsdLayer *pl, Adjust *a, const char **why) {
	PsdBytes desc;
	if (!pl->cged_len || !psd_versioned(pl->cged, pl->cged_len, &desc)) { *why = "legacy Brightness/Contrast"; return false; }
	bool legacy = false;
	psd_desc_bool(desc, "useLegacy", &legacy);
	if (legacy) { *why = "legacy Brightness/Contrast"; return false; }
	double b = 0, c = 0;
	if (!psd_desc_number(desc, "Brgh", &b) || !psd_desc_number(desc, "Cntr", &c)) { *why = "a Light adjustment"; return false; }
	*a = adjust_default(ADJ_BRIGHTNESS_CONTRAST);
	a->brightness = (float)b;
	a->contrast = (float)c;
	return true;
}

static float srgb_encode(float v) {
	v = fclamp(v, 0, 1);
	return v <= 0.0031308f ? 12.92f * v : 1.055f * powf(v, 1.0f / 2.4f) - 0.055f;
}

/* XYZ (D50) to sRGB through the Bradford-adapted matrix (photocraft-color XYZ_D50_TO_SRGB). */
static void xyz_d50_to_srgb(float x, float y, float z, float rgb[3]) {
	float lin[3] = {
		3.133856f * x - 1.616867f * y - 0.490615f * z,
		-0.978768f * x + 1.916142f * y + 0.033454f * z,
		0.071945f * x - 0.228991f * y + 1.405243f * z,
	};
	for (int c = 0; c < 3; c++) rgb[c] = srgb_encode(lin[c]);
}

static float lab_finv(float t) { float t3 = t * t * t; return t3 > 0.008856f ? t3 : (116.0f * t - 16.0f) / 903.3f; }

static void hsb_to_rgb(float h, float s, float v, float rgb[3]) {
	float hh = isfinite(h) ? fmodf(h, 360.0f) : 0.0f;
	if (hh < 0.0f) hh += 360.0f;
	hh /= 60.0f;
	s = fclamp(s, 0.0f, 1.0f); v = fclamp(v, 0.0f, 1.0f);
	int sec = (int)floorf(hh);
	float f = hh - (float)sec;
	float p = v * (1.0f - s), q = v * (1.0f - s * f), t = v * (1.0f - s * (1.0f - f));
	switch (sec) {
	case 0: rgb[0] = v; rgb[1] = t; rgb[2] = p; break;
	case 1: rgb[0] = q; rgb[1] = v; rgb[2] = p; break;
	case 2: rgb[0] = p; rgb[1] = v; rgb[2] = t; break;
	case 3: rgb[0] = p; rgb[1] = q; rgb[2] = v; break;
	case 4: rgb[0] = t; rgb[1] = p; rgb[2] = v; break;
	default: rgb[0] = v; rgb[1] = p; rgb[2] = q; break;
	}
}

/* A Photoshop colour structure (space + four u16): RGB, HSB, Lab and Grayscale, as
 * decode_known_color reads them. CMYK needs a document profile cphoto does not have. */
static bool color_struct(uint16_t space, const uint8_t *c, float rgb[3]) {
	if (space == 0) { for (int i = 0; i < 3; i++) rgb[i] = be16(c + i * 2) / 65535.0f; return true; }
	if (space == 1) {
		hsb_to_rgb(be16(c) / 65535.0f * 360.0f, be16(c + 2) / 65535.0f, be16(c + 4) / 65535.0f, rgb);
		return true;
	}
	if (space == 8) { float v = 1.0f - imin(be16(c), 10000) / 10000.0f; rgb[0] = rgb[1] = rgb[2] = v; return true; }
	if (space == 7) {
		float L = imin(be16(c), 10000) / 100.0f, A = bei16(c + 2) / 100.0f, B = bei16(c + 4) / 100.0f;
		float fy = (L + 16.0f) / 116.0f, fx = fy + A / 500.0f, fz = fy - B / 200.0f;
		float y = L > 8.0f ? fy * fy * fy : L / 903.3f;
		xyz_d50_to_srgb(0.9642f * lab_finv(fx), y, 0.8249f * lab_finv(fz), rgb);
		return true;
	}
	return false;
}

/* phfl: version 2 holds a colour structure, version 3 XYZ relative to the D50 white with
 * 1.0 = 32768 (PhotoCraft's reading, which decodes every Photoshop preset exactly); then the
 * density in percent and Preserve Luminosity. */
static bool photo_filter(const uint8_t *d, uint32_t n, Adjust *a, const char **why) {
	if (!has(d, n, 0, 2)) return false;
	uint16_t ver = be16(d);
	float rgb[3];
	uint32_t at;
	if (ver == 2) {
		if (!has(d, n, 0, 17)) return false;
		if (!color_struct(be16(d + 2), d + 4, rgb)) { *why = "a Photo Filter colour in CMYK"; return false; }
		at = 12;
	} else if (ver == 3) {
		if (!has(d, n, 0, 19)) return false;
		float rel[3];
		for (int c = 0; c < 3; c++) rel[c] = be32(d + 2 + c * 4) / 32768.0f;
		if (rel[0] > 2 || rel[1] > 2 || rel[2] > 2) return false;
		xyz_d50_to_srgb(rel[0] * 0.9642f, rel[1], rel[2] * 0.8249f, rgb);
		at = 14;
	} else {
		return false;
	}
	*a = adjust_default(ADJ_PHOTO_FILTER);
	memcpy(a->filter_color, rgb, sizeof rgb);
	a->filter_density = fclamp(be32(d + at) / 100.0f, 0, 1);
	a->filter_preserve = d[at + 4] != 0;
	return true;
}

bool psd_map_adjust(const PsdLayer *pl, Adjust *a, char *why, size_t cap) {
	const uint8_t *d = pl->adj_data;
	uint32_t n = pl->adj_len;
	const char *reason = NULL;
	bool ok = false;
	if (pl->adj_truncated) reason = "a record too large to keep";
	else if (key(pl, "nvrt")) { *a = adjust_default(ADJ_INVERT); ok = true; }
	else if (key(pl, "thrs") && n >= 2) { *a = adjust_default(ADJ_THRESHOLD); a->threshold = iclamp(be16(d), 1, 255) / 255.0f; ok = true; }
	else if (key(pl, "post") && n >= 2) { *a = adjust_default(ADJ_POSTERIZE); a->posterize = (float)iclamp(be16(d), 2, 255); ok = true; }
	else if (key(pl, "levl") && n >= 42) {
		*a = adjust_default(ADJ_LEVELS);
		for (int i = 0; i < 4; i++) levels_rec(d + 2 + i * 10, &a->levels[i]);
		ok = true;
	}
	else if (key(pl, "expA") && n >= 14) {
		*a = adjust_default(ADJ_EXPOSURE);
		a->exposure = bef32(d + 2); a->exposure_offset = bef32(d + 6); a->exposure_gamma = bef32(d + 10);
		ok = true;
	}
	else if (key(pl, "curv")) ok = curves(d, n, a, &reason);
	else if (key(pl, "hue2")) ok = hue_sat(d, n, a);
	else if (key(pl, "blnc")) ok = color_balance(d, n, a);
	else if (key(pl, "selc")) ok = selective(d, n, a);
	else if (key(pl, "mixr")) ok = mixer(d, n, a);
	else if (key(pl, "grdm")) ok = gradient_map(d, n, a, &reason);
	else if (key(pl, "vibA")) ok = vibrance(d, n, a);
	else if (key(pl, "blwh")) ok = black_white(d, n, a);
	else if (key(pl, "brit")) ok = brightness(pl, a, &reason);
	else if (key(pl, "phfl")) ok = photo_filter(d, n, a, &reason);
	else reason = "an adjustment cphoto does not have";
	if (!ok) snprintf(why, cap, "%.4s: %s", pl->adj, reason ? reason : "an unreadable record");
	return ok;
}
