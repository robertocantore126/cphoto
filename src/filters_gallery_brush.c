/* Filter Gallery: Brush Strokes (8 filters) and Distort (3 filters). */
#define PC_MEM_TAG MEM_SCRATCH
#include "filters_gallery_int.h"

static void fx_accented_edges(const GalleryEffect *e, FgWin *win) {
	size_t w = (size_t)win->w, h = (size_t)win->h, npix = w * h;
	float *l = fg_win_lum_alloc(win);
	fg_blur1(l, w, h, 0.4f + fg_effect_get(e, "smoothness") * 0.3f);
	float *edge = fg_grad_mag(l, w, h);
	xfree(l);
	fg_blur1(edge, w, h, fg_effect_get(e, "edgeWidth") * 0.5f);
	float eb = fg_effect_get(e, "edgeBrightness") / 50.0f;
	for (size_t i = 0; i < npix; i++) {
		float k = fg_clamp01(edge[i] * 6.0f);
		float *p = win->c + i * 3u;
		if (eb >= 0.5f) {
			float f = k * (eb - 0.5f) * 2.0f;
			for (int c = 0; c < 3; c++) p[c] += (1.0f - p[c]) * f;
		} else {
			float f = 1.0f - k * (0.5f - eb) * 2.0f;
			for (int c = 0; c < 3; c++) p[c] *= f;
		}
	}
	xfree(edge);
}

static void fx_angled_strokes(const GalleryEffect *e, FgWin *win) {
	float len = fmaxf(fg_effect_get(e, "strokeLength"), 3.0f);
	float bal = fg_effect_get(e, "directionBalance") / 100.0f;
	size_t w = (size_t)win->w, h = (size_t)win->h, npix = w * h;
	FgWin src = *win;
	src.c = fg_win_clone_c(win);
	fg_blur3(src.c, w, h, 0.8f);
	float *l = fg_win_lum_alloc(&src);
	for (size_t i = 0; i < npix; i++) {
		int x = win->x0 + (int)(i % w), y = win->y0 + (int)(i / w);
		float k = fg_smoothstep(1.0f - bal - 0.05f, 1.0f - bal + 0.05f, l[i]);
		float down[3], up[3], t;
		fg_paint_stroke(&src, x, y, 1, 1, len, 2.0f, 83u, down, &t);
		fg_paint_stroke(&src, x, y, 1, -1, len, 2.0f, 84u, up, &t);
		float n = (fg_strokes(x, y, 1, 1, len * 0.5f, 0.7f, 85u) - 0.5f) * (1.0f - k) +
		          (fg_strokes(x, y, 1, -1, len * 0.5f, 0.7f, 86u) - 0.5f) * k;
		float *p = win->c + i * 3u;
		fg_mix3(down, up, k, p);
		p[0] += n * 0.1f; p[1] += n * 0.1f; p[2] += n * 0.1f;
	}
	xfree(l); xfree(src.c);
	fg_unsharp(win, 1.0f, 0.2f + fg_effect_get(e, "sharpness") / 10.0f * 2.3f);
}

static void fx_crosshatch(const GalleryEffect *e, FgWin *win) {
	size_t w = (size_t)win->w, h = (size_t)win->h, npix = w * h;
	size_t r = (size_t)(fg_effect_get(e, "strokeLength") / 3.0f);
	float st = fg_effect_get(e, "strength");
	for (size_t i = 0; i < npix; i++) {
		int x = win->x0 + (int)(i % w), y = win->y0 + (int)(i / w);
		float n = (fg_hash01(x, y, 0, 81u) - 0.5f) * 0.12f * st;
		win->c[i * 3u + 0] += n; win->c[i * 3u + 1] += n; win->c[i * 3u + 2] += n;
	}
	float *a = fg_win_clone_c(win);
	fg_line_blur(a, 3, w, h, 1, 1, r);
	fg_line_blur(win->c, 3, w, h, 1, -1, r);
	for (size_t i = 0; i < npix * 3u; i++) win->c[i] = 0.5f * (a[i] + win->c[i]);
	xfree(a);
	fg_unsharp(win, 1.0f, fg_effect_get(e, "sharpness") / 20.0f * 3.0f);
}

static void fx_dark_and_ink(const GalleryEffect *e, FgWin *win) {
	size_t w = (size_t)win->w, h = (size_t)win->h, npix = w * h;
	float *l = fg_win_lum_alloc(win);
	if (e->filter == FG_DARK_STROKES) {
		float bal = fg_effect_get(e, "balance") / 10.0f;
		float bi = fg_effect_get(e, "blackIntensity") / 10.0f;
		float wi = fg_effect_get(e, "whiteIntensity") / 10.0f;
		float *a = fg_win_clone_c(win);
		fg_line_blur(a, 3, w, h, 1, 1, 3);
		fg_line_blur(win->c, 3, w, h, 1, -1, 8);
		float t = 0.25f + bal * 0.5f;
		for (size_t i = 0; i < npix; i++) {
			float d[3], li[3];
			for (int c = 0; c < 3; c++) {
				d[c] = a[i * 3u + c] * (1.0f - bi * 0.85f);
				li[c] = win->c[i * 3u + c] + (1.0f - win->c[i * 3u + c]) * wi * 0.5f;
			}
			fg_mix3(d, li, fg_smoothstep(t - 0.1f, t + 0.1f, l[i]), win->c + i * 3u);
		}
		xfree(a);
	} else {
		float di = fg_effect_get(e, "darkIntensity") / 50.0f;
		float li = fg_effect_get(e, "lightIntensity") / 50.0f;
		float *edge = fg_grad_mag(l, w, h);
		fg_line_blur(win->c, 3, w, h, 1, 1, (size_t)(fg_effect_get(e, "strokeLength") * 0.5f));
		for (size_t i = 0; i < npix; i++) {
			float ink = fg_clamp01(edge[i] * 5.0f) * di * 1.5f;
			float lt = fg_smoothstep(0.5f, 1.0f, l[i]) * li;
			float dk = fg_smoothstep(0.5f, 0.0f, l[i]) * di * 0.8f;
			float mul = (1.0f - dk) * (1.0f - fg_clamp01(ink));
			float *p = win->c + i * 3u;
			for (int c = 0; c < 3; c++) p[c] = (p[c] + (1.0f - p[c]) * lt) * mul;
		}
		xfree(edge);
	}
	xfree(l);
}

static void fx_spatter_sprayed_sumi(const GalleryEffect *e, FgWin *win) {
	size_t w = (size_t)win->w, h = (size_t)win->h, npix = w * h;
	if (e->filter == FG_SPATTER || e->filter == FG_SPRAYED_STROKES) {
		FgWin src = *win;
		src.c = fg_win_clone_c(win);
		float rad = fg_effect_get(e, "sprayRadius");
		if (e->filter == FG_SPATTER) {
			float feat = 1.0f + fg_effect_get(e, "smoothness") * 0.35f;
			float reach = fminf(rad * 1.2f / feat, rad);
			for (size_t i = 0; i < npix; i++) {
				int x = win->x0 + (int)(i % w), y = win->y0 + (int)(i / w);
				float fx = (float)x / feat, fy = (float)y / feat;
				float dx = (fg_fbm(fx, fy, 91u) - 0.5f) * 3.0f * reach;
				float dy = (fg_fbm(fx, fy, 92u) - 0.5f) * 3.0f * reach;
				fg_win_sample(&src, (float)x + 0.5f + dx, (float)y + 0.5f + dy, win->c + i * 3u);
			}
		} else {
			for (size_t i = 0; i < npix; i++) {
				int x = win->x0 + (int)(i % w), y = win->y0 + (int)(i / w);
				float fx = (float)x / 1.2f, fy = (float)y / 1.2f;
				float dx = (fg_vnoise(fx, fy, 91u) - 0.5f) * 2.0f * rad;
				float dy = (fg_vnoise(fx, fy, 92u) - 0.5f) * 2.0f * rad;
				fg_win_sample(&src, (float)x + 0.5f + dx, (float)y + 0.5f + dy, win->c + i * 3u);
			}
			int dx, dy;
			fg_direction(fg_effect_choice(e, "strokeDirection"), &dx, &dy);
			fg_line_blur(win->c, 3, w, h, dx, dy, (size_t)(fg_effect_get(e, "strokeLength") * 0.5f));
		}
		xfree(src.c);
	} else {
		float sw = fg_effect_get(e, "strokeWidth");
		float pr = fg_effect_get(e, "strokePressure") / 15.0f;
		float con = fg_effect_get(e, "contrast") / 40.0f;
		fg_blur3(win->c, w, h, sw * 0.2f);
		fg_line_blur(win->c, 3, w, h, 1, 1, (size_t)(sw * 0.5f));
		for (size_t i = 0; i < npix; i++) {
			float *p = win->c + i * 3u;
			float l = fg_lum(p);
			float ink = powf(fg_smoothstep(0.65f, 0.15f, l), 1.0f - pr * 0.5f);
			float mul = 1.0f - ink * 0.9f * (0.5f + con);
			for (int c = 0; c < 3; c++) p[c] = fg_clamp01((p[c] - 0.5f) * (1.0f + con) + 0.5f) * mul;
		}
	}
}

static void fx_distort_filter(const GalleryEffect *e, FgWin *win) {
	size_t w = (size_t)win->w, h = (size_t)win->h, npix = w * h;
	if (e->filter == FG_DIFFUSE_GLOW) {
		float gr = fg_effect_get(e, "graininess") / 10.0f;
		float ga = fg_effect_get(e, "glowAmount") / 20.0f;
		float thr = 0.2f + (fg_effect_get(e, "clearAmount") / 20.0f) * 0.7f;
		for (size_t i = 0; i < npix; i++) {
			int x = win->x0 + (int)(i % w), y = win->y0 + (int)(i / w);
			float *p = win->c + i * 3u;
			float m = fg_smoothstep(thr - 0.3f, thr + 0.1f, fg_lum(p)) * ga * 1.4f;
			if (fg_hash01(x, y, 0, 101u) < gr * 0.3f * (m + 0.15f)) m += 0.5f;
			fg_mix3(p, e->background, fg_clamp01(m), p);
		}
	} else if (e->filter == FG_GLASS) {
		float dist = fg_effect_get(e, "distortion");
		float step = 0.5f + fg_effect_get(e, "smoothness") * 0.5f;
		const char *kind = fg_effect_choice(e, "texture");
		float s = fg_clamp(fg_effect_get(e, "scaling") / 100.0f, 0.5f, 2.0f);
		float sign = fg_effect_flag(e, "invert") ? -1.0f : 1.0f;
		float mx = dist * 2.0f;
		FgWin src = *win;
		src.c = fg_win_clone_c(win);
		for (size_t i = 0; i < npix; i++) {
			float fx = (float)(win->x0 + (int)(i % w)), fy = (float)(win->y0 + (int)(i / w));
			float gx = fg_texture_val(kind, fx + step, fy, s) - fg_texture_val(kind, fx - step, fy, s);
			float gy = fg_texture_val(kind, fx, fy + step, s) - fg_texture_val(kind, fx, fy - step, s);
			float dx = fg_clamp(gx * sign * dist * 3.0f, -mx, mx);
			float dy = fg_clamp(gy * sign * dist * 3.0f, -mx, mx);
			fg_win_sample(&src, fx + 0.5f + dx, fy + 0.5f + dy, win->c + i * 3u);
		}
		xfree(src.c);
	} else {
		float s = 2.0f + fg_effect_get(e, "rippleSize") * 1.2f;
		float mag = fg_effect_get(e, "rippleMagnitude") * 0.9f;
		FgWin src = *win;
		src.c = fg_win_clone_c(win);
		for (size_t i = 0; i < npix; i++) {
			int x = win->x0 + (int)(i % w), y = win->y0 + (int)(i / w);
			float fx = (float)x / s, fy = (float)y / s;
			float dx = (fg_vnoise(fx, fy, 111u) - 0.5f) * 2.0f * mag;
			float dy = (fg_vnoise(fx, fy, 112u) - 0.5f) * 2.0f * mag;
			fg_win_sample(&src, (float)x + 0.5f + dx, (float)y + 0.5f + dy, win->c + i * 3u);
		}
		xfree(src.c);
	}
}

bool fg_apply_brush(const GalleryEffect *e, FgWin *win) {
	switch (e->filter) {
	case FG_ACCENTED_EDGES: fx_accented_edges(e, win); return true;
	case FG_ANGLED_STROKES: fx_angled_strokes(e, win); return true;
	case FG_CROSSHATCH: fx_crosshatch(e, win); return true;
	case FG_DARK_STROKES:
	case FG_INK_OUTLINES: fx_dark_and_ink(e, win); return true;
	case FG_SPATTER:
	case FG_SPRAYED_STROKES:
	case FG_SUMI_E: fx_spatter_sprayed_sumi(e, win); return true;
	case FG_DIFFUSE_GLOW:
	case FG_GLASS:
	case FG_OCEAN_RIPPLE: fx_distort_filter(e, win); return true;
	default: return false;
	}
}
