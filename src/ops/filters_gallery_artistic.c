/* Filter Gallery: Artistic category (15 filters). */
#define PC_MEM_TAG MEM_SCRATCH
#include "filters_gallery_int.h"

static void normalize3(float v[3]) {
	float l = fmaxf(sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]), 1e-9f);
	v[0] /= l; v[1] /= l; v[2] /= l;
}

static void fx_colored_pencil(const GalleryEffect *e, FgWin *win) {
	float pw = fg_effect_get(e, "pencilWidth");
	float pressure = fg_effect_get(e, "strokePressure") / 15.0f;
	float pb = 0.7f + 0.3f * fg_effect_get(e, "paperBrightness") / 50.0f;
	float paper[3] = { e->background[0] * pb, e->background[1] * pb, e->background[2] * pb };
	size_t w = (size_t)win->w, h = (size_t)win->h;
	float *l = fg_win_lum_alloc(win), *edge = fg_grad_mag(l, w, h);
	float slen = 5.0f + pw * 3.0f, swid = 0.5f + pw * 0.45f;
	for (size_t i = 0; i < w * h; i++) {
		int x = win->x0 + (int)(i % w), y = win->y0 + (int)(i / w);
		float d = 1.0f - l[i];
		float h1 = fg_strokes(x, y, 1, 1, slen, swid, 11u);
		float h2 = fg_strokes(x, y, 1, -1, slen, swid, 12u);
		float hatch = fmaxf(h1, h2 * fg_smoothstep(0.3f, 0.8f, d));
		float cov = fg_clamp01(d * (0.55f + pressure) + edge[i] * 3.0f - (1.0f - hatch) * 0.8f + 0.25f);
		float *p = win->c + i * 3u;
		float dark[3] = { p[0] * 0.88f, p[1] * 0.88f, p[2] * 0.88f };
		fg_mix3(paper, dark, cov, p);
	}
	xfree(edge); xfree(l);
}

static void fx_dry_brush_or_fresco(const GalleryEffect *e, FgWin *win, bool fresco) {
	fg_kuwahara(win, 1u + (size_t)fg_effect_get(e, "brushSize"));
	fg_unsharp(win, 1.0f, fresco ? 0.9f : 0.5f);
	float levels = 3.0f + fg_effect_get(e, "brushDetail");
	float amp = 0.02f + (fg_effect_get(e, "texture") - 1.0f) * 0.05f;
	size_t w = (size_t)win->w, h = (size_t)win->h;
	float *edge = NULL;
	if (fresco) {
		float *l = fg_win_lum_alloc(win);
		edge = fg_grad_mag(l, w, h);
		xfree(l);
	}
	for (size_t i = 0; i < w * h; i++) {
		int x = win->x0 + (int)(i % w), y = win->y0 + (int)(i / w);
		float n = (fg_hash01(x, y, 0, 21u) - 0.5f) * amp;
		float *p = win->c + i * 3u;
		float ef = fresco ? 1.0f - fg_clamp01(edge[i] * 2.5f) * 0.6f : 1.0f;
		for (int c = 0; c < 3; c++) {
			float v = fg_posterize(p[c], levels) * 0.6f + p[c] * 0.4f + n;
			p[c] = fresco ? powf(fg_clamp01((v - 0.5f) * 1.3f + 0.45f), 1.15f) * ef : v;
		}
	}
	xfree(edge);
}

static void fx_film_grain(const GalleryEffect *e, FgWin *win) {
	float grain = fg_effect_get(e, "grain") / 20.0f;
	float area = fg_effect_get(e, "highlightArea"), inten = fg_effect_get(e, "intensity");
	size_t w = (size_t)win->w, h = (size_t)win->h;
	for (size_t i = 0; i < w * h; i++) {
		int x = win->x0 + (int)(i % w), y = win->y0 + (int)(i / w);
		float *p = win->c + i * 3u;
		float l = fg_lum(p);
		float n = (fg_hash01(x, y, 0, 31u) - 0.5f) * grain * 0.5f * (0.3f + 2.8f * l * (1.0f - l));
		p[0] += n; p[1] += n; p[2] += n;
		fg_highlights(p, l, area, inten);
	}
}

static void fx_neon_glow(const GalleryEffect *e, FgWin *win) {
	float size = fg_effect_get(e, "glowSize");
	float br = fg_effect_get(e, "glowBrightness") / 50.0f;
	size_t w = (size_t)win->w, h = (size_t)win->h, npix = w * h;
	float *l = fg_win_lum_alloc(win), *m = xmalloc(npix * sizeof(float));
	for (size_t i = 0; i < npix; i++) m[i] = size >= 0.0f ? l[i] : 1.0f - l[i];
	fg_blur1(m, w, h, fabsf(size) * 0.6f + 0.5f);
	for (size_t i = 0; i < npix; i++) {
		float base[3];
		fg_mix3(e->foreground, e->background, l[i], base);
		float k = fg_clamp01(m[i] * 1.2f) * br * 2.0f;
		float *p = win->c + i * 3u;
		for (int c = 0; c < 3; c++)
			p[c] = 1.0f - (1.0f - base[c]) * (1.0f - fg_clamp01(e->color[c] * k));
	}
	xfree(m); xfree(l);
}

static void fx_paint_daubs(const GalleryEffect *e, FgWin *win) {
	const char *ty = fg_effect_choice(e, "brushType");
	bool wide = !strcmp(ty, "wideSharp") || !strcmp(ty, "wideBlurry");
	float r = fg_effect_get(e, "brushSize") * 0.5f * (wide ? 1.5f : 1.0f);
	fg_kuwahara(win, (size_t)fmaxf(r, 1.0f));
	float sharp = fg_effect_get(e, "sharpness") / 40.0f;
	size_t w = (size_t)win->w, h = (size_t)win->h;
	if (!strcmp(ty, "wideBlurry")) fg_blur3(win->c, w, h, 1.5f);
	else if (!strcmp(ty, "wideSharp")) fg_unsharp(win, 1.5f, sharp * 4.0f);
	else fg_unsharp(win, 1.2f, sharp * 2.5f);
	bool lr = !strcmp(ty, "lightRough"), dr = !strcmp(ty, "darkRough"), sp = !strcmp(ty, "sparkle");
	if (lr || dr || sp) {
		float *edges = NULL;
		if (sp) { float *l = fg_win_lum_alloc(win); edges = fg_grad_mag(l, w, h); xfree(l); }
		for (size_t i = 0; i < w * h; i++) {
			int x = win->x0 + (int)(i % w), y = win->y0 + (int)(i / w);
			float n = fg_fbm((float)x * 0.5f, (float)y * 0.5f, 41u) - 0.5f;
			float *p = win->c + i * 3u;
			if (lr) { float d = fmaxf(n, 0.0f) * 0.35f; p[0] += d; p[1] += d; p[2] += d; }
			else if (dr) { float f = 1.0f - fmaxf(n, 0.0f) * 0.7f; p[0] *= f; p[1] *= f; p[2] *= f; }
			else {
				float d = fg_clamp01(edges[i] * 4.0f) * fg_smoothstep(0.75f, 0.95f, fg_hash01(x, y, 0, 42u)) * 0.8f;
				p[0] += d; p[1] += d; p[2] += d;
			}
		}
		xfree(edges);
	}
}

static void fx_palette_knife(const GalleryEffect *e, FgWin *win) {
	fg_kuwahara(win, (size_t)fmaxf(fg_effect_get(e, "strokeSize") / 3.0f, 1.0f));
	float levels = 2.0f + fg_effect_get(e, "strokeDetail") * 3.0f;
	size_t n = (size_t)win->w * (size_t)win->h * 3u;
	for (size_t i = 0; i < n; i++)
		win->c[i] = fg_posterize(win->c[i], levels) * 0.5f + win->c[i] * 0.5f;
	fg_blur3(win->c, (size_t)win->w, (size_t)win->h, fg_effect_get(e, "softness") * 0.5f);
}

static void fx_plastic_wrap(const GalleryEffect *e, FgWin *win) {
	float hs = fg_effect_get(e, "highlightStrength") / 20.0f;
	float sig = 0.5f + fg_effect_get(e, "smoothness") * 0.5f + (15.0f - fg_effect_get(e, "detail")) * 0.2f;
	size_t w = (size_t)win->w, h = (size_t)win->h, npix = w * h;
	float *l = fg_win_lum_alloc(win);
	fg_blur1(l, w, h, sig);
	float *gx = xmalloc(npix * sizeof(float)), *gy = xmalloc(npix * sizeof(float));
	fg_sobel(l, w, h, gx, gy);
	float lv[3] = {-0.45f, -0.65f, 1.0f}; normalize3(lv);
	float hv[3] = {lv[0], lv[1], lv[2] + 1.0f}; normalize3(hv);
	for (size_t i = 0; i < npix; i++) {
		float n[3] = {-14.0f * gx[i], -14.0f * gy[i], 1.0f}; normalize3(n);
		float ndh = fmaxf(n[0] * hv[0] + n[1] * hv[1] + n[2] * hv[2], 0.0f);
		float tilt = 1.0f - n[2];
		float spec = powf(ndh, 30.0f) * fg_smoothstep(0.01f, 0.12f, tilt) + fg_smoothstep(0.25f, 0.6f, tilt) * 0.25f;
		float add = spec * hs * 1.3f;
		float *p = win->c + i * 3u;
		for (int c = 0; c < 3; c++) p[c] = p[c] * 0.88f + add;
	}
	xfree(gy); xfree(gx); xfree(l);
}

static void fx_poster_edges(const GalleryEffect *e, FgWin *win) {
	size_t w = (size_t)win->w, h = (size_t)win->h, npix = w * h;
	float *l = fg_win_lum_alloc(win);
	fg_blur1(l, w, h, 0.6f + fg_effect_get(e, "edgeThickness") * 0.6f);
	float *edge = fg_grad_mag(l, w, h);
	float inten = fg_effect_get(e, "edgeIntensity") / 10.0f;
	float levels = fg_effect_get(e, "posterization") + 2.0f;
	for (size_t i = 0; i < npix; i++) {
		float ink = fg_smoothstep(0.015f, 0.06f, edge[i] * (1.0f + inten * 3.0f)) * (0.55f + inten * 0.45f);
		float *p = win->c + i * 3u;
		for (int c = 0; c < 3; c++) p[c] = fg_posterize(p[c], levels) * (1.0f - ink);
	}
	xfree(edge); xfree(l);
}

static float pastels_weight(const float *p, void *ctx) {
	(void)ctx;
	return 0.15f + 0.85f * (1.0f - fg_clamp01(fg_lum(p)));
}

static void fx_rough_pastels(const GalleryEffect *e, FgWin *win) {
	float len = fg_effect_get(e, "strokeLength");
	float det = (fg_effect_get(e, "strokeDetail") - 1.0f) / 19.0f;
	size_t w = (size_t)win->w, h = (size_t)win->h;
	if (len >= 1.0f) {
		FgWin src = *win;
		src.c = fg_win_clone_c(win);
		fg_blur3(src.c, w, h, 0.6f + (1.0f - det) * 1.2f);
		for (size_t i = 0; i < w * h; i++) {
			int x = win->x0 + (int)(i % w), y = win->y0 + (int)(i / w);
			float cp[3], t = 0.0f;
			fg_paint_stroke(&src, x, y, 1, -1, 2.0f + len, 1.5f, 51u, cp, &t);
			float n = (fg_strokes(x, y, 1, -1, 2.0f + len * 0.5f, 0.8f, 52u) - 0.5f) * 0.12f +
			          (0.5f - fabsf(t - 0.5f)) * 0.06f;
			float *p = win->c + i * 3u;
			fg_mix3(cp, p, det * 0.6f, p);
			p[0] += n; p[1] += n; p[2] += n;
		}
		xfree(src.c);
	}
	fg_texturize_wt(win, fg_effect_choice(e, "texture"), fg_effect_get(e, "scaling"),
	                fg_effect_get(e, "relief"), fg_effect_choice(e, "light"),
	                fg_effect_flag(e, "invert"), pastels_weight, NULL);
}

static void fx_smudge_sponge_under_water(const GalleryEffect *e, FgWin *win) {
	size_t w = (size_t)win->w, h = (size_t)win->h, npix = w * h;
	if (e->filter == FG_SMUDGE_STICK) {
		fg_line_blur(win->c, 3, w, h, 1, 1, (size_t)(fg_effect_get(e, "strokeLength") * 1.5f));
		float area = fg_effect_get(e, "highlightArea"), inten = fg_effect_get(e, "intensity");
		for (size_t i = 0; i < npix; i++) {
			float *p = win->c + i * 3u, l = fg_lum(p), k = 0.7f + 0.3f * l;
			p[0] *= k; p[1] *= k; p[2] *= k;
			fg_highlights(p, l, area, inten);
		}
	} else if (e->filter == FG_SPONGE) {
		fg_kuwahara(win, 1u + (size_t)fg_effect_get(e, "brushSize"));
		float def = fg_effect_get(e, "definition") / 25.0f, sc = 1.5f + fg_effect_get(e, "smoothness") * 0.5f;
		for (size_t i = 0; i < npix; i++) {
			int x = win->x0 + (int)(i % w), y = win->y0 + (int)(i / w);
			float hole = fg_smoothstep(0.58f, 0.75f, fg_fbm((float)x / sc, (float)y / sc, 61u));
			float mul = 1.0f - hole * def * 0.4f;
			float *p = win->c + i * 3u;
			for (int c = 0; c < 3; c++) p[c] = fg_clamp01((p[c] - 0.5f) * (1.0f + def * 0.6f) + 0.5f) * mul;
		}
	} else if (e->filter == FG_UNDERPAINTING) {
		float *orig = fg_win_clone_c(win);
		fg_blur3(win->c, w, h, 0.5f + fg_effect_get(e, "brushSize") * 0.4f);
		for (size_t i = 0; i < npix; i++) {
			float mixed[3];
			fg_mix3(orig + i * 3u, win->c + i * 3u, 0.8f, mixed);
			fg_saturate(mixed, 1.15f, win->c + i * 3u);
		}
		xfree(orig);
		float cov = fg_effect_get(e, "textureCoverage") / 40.0f;
		fg_texturize(win, fg_effect_choice(e, "texture"), fg_effect_get(e, "scaling"),
		             fg_effect_get(e, "relief") * (0.5f + cov * 1.5f),
		             fg_effect_choice(e, "light"), fg_effect_flag(e, "invert"));
	} else {
		fg_kuwahara(win, 1u + (size_t)((15.0f - fg_effect_get(e, "brushDetail")) / 2.5f));
		float sh = fg_effect_get(e, "shadowIntensity") / 10.0f;
		float *l = fg_win_lum_alloc(win), *edge = fg_grad_mag(l, w, h);
		xfree(l);
		float amp = (fg_effect_get(e, "texture") - 1.0f) * 0.04f;
		for (size_t i = 0; i < npix; i++) {
			int x = win->x0 + (int)(i % w), y = win->y0 + (int)(i / w);
			float n = (fg_fbm((float)x / 3.0f, (float)y / 3.0f, 71u) - 0.5f) * amp;
			float k = 1.0f - fg_clamp01(edge[i] * (3.0f + sh * 8.0f)) * 0.6f;
			float sat[3];
			fg_saturate(win->c + i * 3u, 1.2f, sat);
			for (int c = 0; c < 3; c++)
				win->c[i * 3u + c] = powf(fg_clamp01(sat[c] * k + n), 1.1f + sh * 0.6f);
		}
		xfree(edge);
	}
}

bool fg_apply_artistic(const GalleryEffect *e, FgWin *win) {
	switch (e->filter) {
	case FG_COLORED_PENCIL: fx_colored_pencil(e, win); return true;
	case FG_CUTOUT: return fg_apply_cutout(e, win);
	case FG_DRY_BRUSH: fx_dry_brush_or_fresco(e, win, false); return true;
	case FG_FILM_GRAIN: fx_film_grain(e, win); return true;
	case FG_FRESCO: fx_dry_brush_or_fresco(e, win, true); return true;
	case FG_NEON_GLOW: fx_neon_glow(e, win); return true;
	case FG_PAINT_DAUBS: fx_paint_daubs(e, win); return true;
	case FG_PALETTE_KNIFE: fx_palette_knife(e, win); return true;
	case FG_PLASTIC_WRAP: fx_plastic_wrap(e, win); return true;
	case FG_POSTER_EDGES: fx_poster_edges(e, win); return true;
	case FG_ROUGH_PASTELS: fx_rough_pastels(e, win); return true;
	case FG_SMUDGE_STICK:
	case FG_SPONGE:
	case FG_UNDERPAINTING:
	case FG_WATERCOLOR: fx_smudge_sponge_under_water(e, win); return true;
	default: return false;
	}
}
