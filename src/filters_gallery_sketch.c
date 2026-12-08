/* Filter Gallery: Sketch category (14 filters). */
#define PC_MEM_TAG MEM_SCRATCH
#include "filters_gallery_int.h"

static void fx_bas_relief(const GalleryEffect *e, FgWin *win) {
	size_t w = (size_t)win->w, h = (size_t)win->h, npix = w * h;
	float *l = fg_win_lum_alloc(win), *orig = xmalloc(npix * sizeof(float));
	memcpy(orig, l, npix * sizeof(float));
	float sig = 0.3f + fg_effect_get(e, "smoothness") * 0.5f + (15.0f - fg_effect_get(e, "detail")) * 0.12f;
	fg_blur1(l, w, h, sig);
	float *gx = xmalloc(npix * sizeof(float)), *gy = xmalloc(npix * sizeof(float));
	fg_sobel(l, w, h, gx, gy);
	float ltx, lty; fg_light_dir(fg_effect_choice(e, "light"), &ltx, &lty);
	float k = 3.0f + fg_effect_get(e, "detail") * 0.4f;
	for (size_t i = 0; i < npix; i++) {
		float t = fg_clamp01(orig[i] * 0.5f + 0.25f + k * -(gx[i] * ltx + gy[i] * lty));
		fg_mix3(e->foreground, e->background, t, win->c + i * 3u);
	}
	xfree(gy); xfree(gx); xfree(orig); xfree(l);
}

static void fx_chalk_char_chrome_conte(const GalleryEffect *e, FgWin *win) {
	size_t w = (size_t)win->w, h = (size_t)win->h, npix = w * h;
	if (e->filter == FG_CHALK_CHARCOAL) {
		float ca = fg_effect_get(e, "charcoalArea") / 20.0f;
		float ch = fg_effect_get(e, "chalkArea") / 20.0f;
		float pr = fg_effect_get(e, "strokePressure") / 5.0f;
		float mid[3]; fg_mix3(e->foreground, e->background, 0.5f, mid);
		for (size_t i = 0; i < npix; i++) {
			int x = win->x0 + (int)(i % w), y = win->y0 + (int)(i / w);
			float *p = win->c + i * 3u, l = fg_lum(p);
			float cn = fg_strokes(x, y, 1, 1, 9.0f, 0.9f, 121u) - 0.5f;
			float kn = fg_strokes(x, y, 1, -1, 9.0f, 0.9f, 122u) - 0.5f;
			float cc = fg_smoothstep(0.25f, 0.6f, (1.0f - l) * (0.4f + ca * 1.2f) + cn * (0.6f + pr * 0.4f) - 0.15f);
			float kc = fg_smoothstep(0.25f, 0.6f, l * (0.4f + ch * 1.2f) + kn * (0.6f + pr * 0.4f) - 0.15f);
			float tmp[3]; fg_mix3(mid, e->foreground, cc, tmp);
			fg_mix3(tmp, e->background, kc * (1.0f - cc), p);
		}
	} else if (e->filter == FG_CHARCOAL) {
		float th = fg_effect_get(e, "charcoalThickness");
		float det = fg_effect_get(e, "detail") / 5.0f;
		float bal = fg_effect_get(e, "lightDarkBalance") / 100.0f;
		float *l = fg_win_lum_alloc(win); fg_blur1(l, w, h, 1.0f);
		float *edge = fg_grad_mag(l, w, h);
		for (size_t i = 0; i < npix; i++) {
			int x = win->x0 + (int)(i % w), y = win->y0 + (int)(i / w);
			float sn = fg_strokes(x, y, 1, 1, 8.0f + th * 3.0f, 0.6f + th * 0.5f, 131u) - 0.5f;
			float cov = fg_smoothstep(1.0f - bal - 0.2f, 1.0f - bal + 0.2f, 1.0f - l[i] + sn * 0.6f) +
			            fg_clamp01(edge[i] * det * 6.0f);
			fg_mix3(e->background, e->foreground, fg_clamp01(cov), win->c + i * 3u);
		}
		xfree(edge); xfree(l);
	} else if (e->filter == FG_CHROME) {
		float det = fg_effect_get(e, "detail") / 10.0f, sm = fg_effect_get(e, "smoothness") / 10.0f;
		float *l = fg_win_lum_alloc(win); fg_blur1(l, w, h, 1.0f + sm * 4.0f);
		float *edge = fg_grad_mag(l, w, h);
		for (size_t i = 0; i < npix; i++) {
			float v = 0.5f + 0.5f * sinf((l[i] * (2.5f + det * 3.0f) + edge[i] * 6.0f) * FG_TAU);
			float g = fg_smoothstep(0.05f, 0.95f, v);
			win->c[i * 3u + 0] = g; win->c[i * 3u + 1] = g; win->c[i * 3u + 2] = g;
		}
		xfree(edge); xfree(l);
	} else {
		float fl = fg_effect_get(e, "foregroundLevel") / 15.0f;
		float bl = fg_effect_get(e, "backgroundLevel") / 15.0f;
		float mid[3]; fg_mix3(e->foreground, e->background, 0.5f, mid);
		for (size_t i = 0; i < npix; i++) {
			int x = win->x0 + (int)(i % w), y = win->y0 + (int)(i / w);
			float *p = win->c + i * 3u, l = fg_lum(p);
			float sn = fg_strokes(x, y, 1, -1, 7.0f, 1.0f, 141u) - 0.5f;
			float cf = fg_clamp01((0.6f - l) * 2.0f * fl * 1.4f + sn * 0.5f);
			float cb = fg_clamp01((l - 0.4f) * 2.0f * bl * 1.4f - sn * 0.5f);
			float tmp[3]; fg_mix3(mid, e->foreground, cf, tmp);
			fg_mix3(tmp, e->background, cb * (1.0f - cf), p);
		}
		fg_texturize(win, fg_effect_choice(e, "texture"), fg_effect_get(e, "scaling"),
		             fg_effect_get(e, "relief"), fg_effect_choice(e, "light"), fg_effect_flag(e, "invert"));
	}
}

static void fx_graphic_pen(const GalleryEffect *e, FgWin *win) {
	size_t r = (size_t)(fg_effect_get(e, "strokeLength") * 0.5f);
	float bal = fg_effect_get(e, "lightDarkBalance") / 100.0f;
	size_t w = (size_t)win->w, h = (size_t)win->h, npix = w * h;
	float *l = fg_win_lum_alloc(win), *n = xmalloc(npix * sizeof(float));
	for (size_t i = 0; i < npix; i++) {
		int x = win->x0 + (int)(i % w), y = win->y0 + (int)(i / w);
		n[i] = fg_hash01(x, y, 0, 151u);
	}
	int dx, dy; fg_direction(fg_effect_choice(e, "strokeDirection"), &dx, &dy);
	fg_line_blur(n, 1, w, h, dx, dy, r);
	float sd = 0.2887f / sqrtf((float)(2u * r + 1u));
	for (size_t i = 0; i < npix; i++) {
		float t = l[i] + ((n[i] - 0.5f) / sd) * 0.16f;
		fg_mix3(e->background, e->foreground, fg_smoothstep(bal + 0.04f, bal - 0.04f, t), win->c + i * 3u);
	}
	xfree(n); xfree(l);
}

static void fx_halftone_pattern(const GalleryEffect *e, FgWin *win) {
	float cell = 1.5f + 2.0f * fg_clamp(fg_effect_get(e, "size"), 1.0f, 12.0f);
	float gain = 0.5f + fg_effect_get(e, "contrast") * 0.6f;
	float offsets[256]; fg_halftone_offsets(gain, offsets);
	size_t w = (size_t)win->w, h = (size_t)win->h, npix = w * h;
	float *l = fg_win_lum_alloc(win);
	fg_blur1(l, w, h, cell * 0.15f);
	float cx = (float)win->bx0 + (float)win->bw * 0.5f;
	float cy = (float)win->by0 + (float)win->bh * 0.5f;
	const char *ty = fg_effect_choice(e, "patternType");
	bool is_circle = !strcmp(ty, "circle"), is_line = !strcmp(ty, "line");
	const float *dots = fg_halftone_dot_ranks();
	for (size_t i = 0; i < npix; i++) {
		float fx = (float)(win->x0 + (int)(i % w)) + 0.5f, fy = (float)(win->y0 + (int)(i / w)) + 0.5f;
		float spot;
		if (is_circle) {
			float d = sqrtf((fx - cx) * (fx - cx) + (fy - cy) * (fy - cy));
			spot = fabsf(fg_rem_euclid_f(d / cell, 1.0f) - 0.5f) * 2.0f;
		} else if (is_line) {
			spot = fabsf(fg_rem_euclid_f(fy / cell, 1.0f) - 0.5f) * 2.0f;
		} else {
			float rx = (fx + fy) * FG_FRAC_1_SQRT2, ry = (fy - fx) * FG_FRAC_1_SQRT2;
			float u = fg_rem_euclid_f(rx / cell, 1.0f), v = fg_rem_euclid_f(ry / cell, 1.0f);
			float f = (cosf(FG_TAU * u) + cosf(FG_TAU * v)) * 0.5f;
			size_t lo = 0, hi = 128u * 128u;
			while (lo < hi) { size_t m = lo + (hi - lo) / 2u; if (dots[m] < f) lo = m + 1u; else hi = m; }
			spot = (float)lo / (float)(128u * 128u);
		}
		float tone = fg_clamp01(1.0f - l[i]) * 255.0f;
		int k = (int)floorf(tone); if (k > 254) k = 254;
		float f = tone - (float)k;
		float level = offsets[k] + (offsets[k + 1] - offsets[k]) * f;
		float ink = fg_clamp01(0.5f + (level - spot) * gain);
		fg_mix3(e->background, e->foreground, ink, win->c + i * 3u);
	}
	xfree(l);
}

static void fx_note_photo_plaster(const GalleryEffect *e, FgWin *win) {
	size_t w = (size_t)win->w, h = (size_t)win->h, npix = w * h;
	float *l = fg_win_lum_alloc(win);
	if (e->filter == FG_NOTE_PAPER) {
		float bal = fg_effect_get(e, "imageBalance") / 50.0f;
		float gr = fg_effect_get(e, "graininess") / 20.0f;
		float rel = fg_effect_get(e, "relief") / 25.0f;
		fg_blur1(l, w, h, 1.0f);
		for (size_t i = 0; i < npix; i++) l[i] = fg_smoothstep(bal - 0.05f, bal + 0.05f, l[i]);
		fg_blur1(l, w, h, 1.2f);
		float *gx = xmalloc(npix * sizeof(float)), *gy = xmalloc(npix * sizeof(float));
		fg_sobel(l, w, h, gx, gy);
		float ltx, lty; fg_light_dir("topLeft", &ltx, &lty);
		for (size_t i = 0; i < npix; i++) {
			int x = win->x0 + (int)(i % w), y = win->y0 + (int)(i / w);
			float n = (fg_hash01(x, y, 0, 161u) - 0.5f) * gr * 0.3f;
			float f = fg_clamp(fg_shade(gx[i], gy[i], ltx, lty, rel * 6.0f), 0.0f, 2.0f);
			float tmp[3]; fg_mix3(e->foreground, e->background, l[i], tmp);
			for (int c = 0; c < 3; c++) win->c[i * 3u + c] = (tmp[c] + n) * f;
		}
		xfree(gy); xfree(gx);
	} else if (e->filter == FG_PHOTOCOPY) {
		float det = fg_effect_get(e, "detail"), dk = fg_effect_get(e, "darkness") / 50.0f;
		float *b = xmalloc(npix * sizeof(float)); memcpy(b, l, npix * sizeof(float));
		fg_blur1(b, w, h, 1.0f + det * 0.5f);
		for (size_t i = 0; i < npix; i++) {
			float hp = l[i] - b[i];
			float ink = fg_smoothstep(0.0f, 0.06f, -hp * (1.0f + dk * 8.0f)) +
			            fg_smoothstep(0.35f, 0.05f, l[i]) * dk * 1.5f;
			fg_mix3(e->background, e->foreground, fg_clamp01(ink), win->c + i * 3u);
		}
		xfree(b);
	} else {
		float bal = fg_effect_get(e, "imageBalance") / 50.0f;
		fg_blur1(l, w, h, 0.5f + fg_effect_get(e, "smoothness") * 0.8f);
		for (size_t i = 0; i < npix; i++) l[i] = fg_smoothstep(bal + 0.1f, bal - 0.1f, l[i]);
		fg_blur1(l, w, h, 1.5f);
		float *gx = xmalloc(npix * sizeof(float)), *gy = xmalloc(npix * sizeof(float));
		fg_sobel(l, w, h, gx, gy);
		float ltx, lty; fg_light_dir(fg_effect_choice(e, "light"), &ltx, &lty);
		for (size_t i = 0; i < npix; i++) {
			float f = fg_clamp(fg_shade(gx[i], gy[i], ltx, lty, 6.0f), 0.0f, 2.0f);
			float tmp[3]; fg_mix3(e->background, e->foreground, l[i] * 0.6f, tmp);
			for (int c = 0; c < 3; c++) win->c[i * 3u + c] = tmp[c] * f;
		}
		xfree(gy); xfree(gx);
	}
	xfree(l);
}

static void fx_retic_stamp_torn_water(const GalleryEffect *e, FgWin *win) {
	size_t w = (size_t)win->w, h = (size_t)win->h, npix = w * h;
	if (e->filter == FG_RETICULATION) {
		float den = fg_effect_get(e, "density") / 50.0f;
		float fl = fg_effect_get(e, "foregroundLevel") / 50.0f;
		float bl = fg_effect_get(e, "backgroundLevel") / 50.0f;
		float ink_c[3], paper[3];
		fg_mix3(e->background, e->foreground, 0.3f + fl * 0.7f, ink_c);
		fg_mix3(e->background, e->foreground, bl * 0.6f, paper);
		for (size_t i = 0; i < npix; i++) {
			int x = win->x0 + (int)(i % w), y = win->y0 + (int)(i / w);
			float n = 0.5f * fg_hash01(x, y, 0, 171u) + 0.5f * fg_vnoise((float)x / 1.8f, (float)y / 1.8f, 172u);
			float t = (1.0f - fg_lum(win->c + i * 3u)) + (n - 0.5f) * (0.4f + den * 1.2f);
			fg_mix3(paper, ink_c, fg_smoothstep(0.45f, 0.55f, t), win->c + i * 3u);
		}
	} else if (e->filter == FG_STAMP) {
		float bal = fg_effect_get(e, "lightDarkBalance") / 50.0f;
		float *l = fg_win_lum_alloc(win);
		fg_blur1(l, w, h, 0.3f + fg_effect_get(e, "smoothness") * 0.3f);
		for (size_t i = 0; i < npix; i++)
			memcpy(win->c + i * 3u, l[i] < bal ? e->foreground : e->background, 3u * sizeof(float));
		xfree(l);
	} else if (e->filter == FG_TORN_EDGES) {
		float bal = fg_effect_get(e, "imageBalance") / 50.0f;
		float sm = fg_effect_get(e, "smoothness"), con = fg_effect_get(e, "contrast");
		float *l = fg_win_lum_alloc(win); fg_blur1(l, w, h, 1.0f);
		float rough = (16.0f - sm) / 15.0f * 0.35f, aa = 0.25f / con;
		for (size_t i = 0; i < npix; i++) {
			int x = win->x0 + (int)(i % w), y = win->y0 + (int)(i / w);
			float t = l[i] + (fg_fbm((float)x * 0.5f, (float)y * 0.5f, 181u) - 0.5f) * rough;
			fg_mix3(e->background, e->foreground, fg_smoothstep(bal + aa, bal - aa, t), win->c + i * 3u);
		}
		xfree(l);
	} else {
		float fl = fg_clamp(fg_effect_get(e, "fiberLength"), 3.0f, 50.0f);
		float br = fg_effect_get(e, "brightness") / 100.0f, co = fg_effect_get(e, "contrast") / 100.0f;
		size_t r = (size_t)(fl / 6.0f);
		fg_line_blur(win->c, 3, w, h, 1, 0, r);
		fg_line_blur(win->c, 3, w, h, 0, 1, r);
		for (size_t i = 0; i < npix; i++) {
			int x = win->x0 + (int)(i % w), y = win->y0 + (int)(i / w);
			float fib = fmaxf(fg_strokes(x, y, 1, 0, fl, 1.0f, 191u), fg_strokes(x, y, 0, 1, fl, 1.0f, 192u));
			float *p = win->c + i * 3u;
			for (int c = 0; c < 3; c++)
				p[c] = (p[c] * (0.85f + 0.25f * fib) - 0.5f) * (co * 1.6f + 0.2f) + 0.5f + (br - 0.5f) * 0.8f;
		}
	}
}

bool fg_apply_sketch(const GalleryEffect *e, FgWin *win) {
	switch (e->filter) {
	case FG_BAS_RELIEF: fx_bas_relief(e, win); return true;
	case FG_CHALK_CHARCOAL:
	case FG_CHARCOAL:
	case FG_CHROME:
	case FG_CONTE_CRAYON: fx_chalk_char_chrome_conte(e, win); return true;
	case FG_GRAPHIC_PEN: fx_graphic_pen(e, win); return true;
	case FG_HALFTONE_PATTERN: fx_halftone_pattern(e, win); return true;
	case FG_NOTE_PAPER:
	case FG_PHOTOCOPY:
	case FG_PLASTER: fx_note_photo_plaster(e, win); return true;
	case FG_RETICULATION:
	case FG_STAMP:
	case FG_TORN_EDGES:
	case FG_WATER_PAPER: fx_retic_stamp_torn_water(e, win); return true;
	default: return false;
	}
}
