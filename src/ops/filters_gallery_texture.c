/* Filter Gallery: Stylize (1 filter) and Texture (6 filters). */
#define PC_MEM_TAG MEM_SCRATCH
#include "filters_gallery_int.h"

static void fx_glowing_edges(const GalleryEffect *e, FgWin *win) {
	size_t w = (size_t)win->w, h = (size_t)win->h, npix = w * h;
	fg_blur3(win->c, w, h, 0.3f + fg_effect_get(e, "smoothness") * 0.25f);
	float *e3 = xmalloc(npix * 3u * sizeof(float)), *plane = xmalloc(npix * sizeof(float));
	for (int c = 0; c < 3; c++) {
		for (size_t i = 0; i < npix; i++) plane[i] = win->c[i * 3u + c];
		float *gm = fg_grad_mag(plane, w, h);
		for (size_t i = 0; i < npix; i++) e3[i * 3u + c] = gm[i];
		xfree(gm);
	}
	xfree(plane);
	fg_blur3(e3, w, h, fg_effect_get(e, "edgeWidth") * 0.4f);
	float k = 2.0f + fg_effect_get(e, "edgeBrightness") * 1.2f;
	for (size_t i = 0; i < npix * 3u; i++) win->c[i] = fg_clamp01(e3[i] * k);
	xfree(e3);
}

static float crack_fn(float x, float y, float cell, float width) {
	float d1, d2, px, py;
	fg_voronoi(x, y, cell, 201u, &d1, &d2, &px, &py);
	return 1.0f - fg_smoothstep(0.0f, width, d2 - d1);
}

static void fx_craquelure(const GalleryEffect *e, FgWin *win) {
	float sp = fg_effect_get(e, "crackSpacing");
	float dep = fg_effect_get(e, "crackDepth") / 10.0f;
	float bri = fg_effect_get(e, "crackBrightness") / 10.0f;
	float cell = sp * 1.3f + 1.0f, width = 0.8f + dep * 0.8f;
	float ltx, lty; fg_light_dir("topLeft", &ltx, &lty);
	size_t w = (size_t)win->w, h = (size_t)win->h, npix = w * h;
	for (size_t i = 0; i < npix; i++) {
		float fx = (float)(win->x0 + (int)(i % w)) + 0.5f;
		float fy = (float)(win->y0 + (int)(i / w)) + 0.5f;
		float c0 = crack_fn(fx, fy, cell, width);
		float gx = crack_fn(fx + 1.0f, fy, cell, width) - c0;
		float gy = crack_fn(fx, fy + 1.0f, cell, width) - c0;
		float f = fg_clamp(fg_shade(-gx, -gy, ltx, lty, dep * 2.0f), 0.0f, 2.0f);
		float mul = (0.55f + bri * 0.5f) * (1.0f - c0 * dep * 0.6f) * f;
		float *p = win->c + i * 3u;
		p[0] *= mul; p[1] *= mul; p[2] *= mul;
	}
}

static void fx_grain(const GalleryEffect *e, FgWin *win) {
	float it = fg_effect_get(e, "intensity") / 100.0f;
	float co = fg_effect_get(e, "contrast") / 100.0f;
	const char *ty = fg_effect_choice(e, "grainType");
	enum { G_REG, G_SOFT, G_SPRK, G_CLMP, G_CONT, G_ENLG, G_STIP, G_HORZ, G_VERT, G_SPEC } gk = G_REG;
	if (!strcmp(ty, "soft")) gk = G_SOFT;
	else if (!strcmp(ty, "sprinkles")) gk = G_SPRK;
	else if (!strcmp(ty, "clumped")) gk = G_CLMP;
	else if (!strcmp(ty, "contrasty")) gk = G_CONT;
	else if (!strcmp(ty, "enlarged")) gk = G_ENLG;
	else if (!strcmp(ty, "stippled")) gk = G_STIP;
	else if (!strcmp(ty, "horizontal")) gk = G_HORZ;
	else if (!strcmp(ty, "vertical")) gk = G_VERT;
	else if (!strcmp(ty, "speckle")) gk = G_SPEC;
	size_t w = (size_t)win->w, h = (size_t)win->h, npix = w * h;
	for (size_t i = 0; i < npix; i++) {
		int x = win->x0 + (int)(i % w), y = win->y0 + (int)(i / w);
		float *p = win->c + i * 3u, q[3] = { p[0], p[1], p[2] };
		if (gk == G_SOFT || gk == G_REG) {
			float s = gk == G_SOFT ? 0.4f : 0.8f;
			for (int c = 0; c < 3; c++) q[c] += (fg_hash01(x, y, (uint32_t)c, 211u) - 0.5f) * it * s;
		} else if (gk == G_SPRK) {
			if (fg_hash01(x, y, 3u, 211u) < it * 0.15f) memcpy(q, e->background, sizeof q);
		} else if (gk == G_CLMP) {
			float d = (fg_vnoise((float)x * 0.5f, (float)y * 0.5f, 212u) - 0.5f) * it * 1.2f;
			q[0] += d; q[1] += d; q[2] += d;
		} else if (gk == G_CONT) {
			float d = (fg_hash01(x, y, 4u, 211u) - 0.5f) * it * 0.5f;
			for (int c = 0; c < 3; c++) q[c] = (q[c] - 0.5f) * (1.0f + it * 2.0f) + 0.5f + d;
		} else if (gk == G_ENLG) {
			float fx = (float)x / 3.0f, fy = (float)y / 3.0f;
			for (int c = 0; c < 3; c++) q[c] += (fg_vnoise(fx, fy, 213u + (uint32_t)c) - 0.5f) * it;
		} else if (gk == G_STIP) {
			const float *st = fg_lum(p) > fg_hash01(x, y, 5u, 211u) ? e->background : e->foreground;
			fg_mix3(p, st, 0.3f + it * 0.7f, q);
		} else if (gk == G_HORZ || gk == G_VERT) {
			float fx = gk == G_HORZ ? (float)x / 25.0f : (float)x;
			float fy = gk == G_HORZ ? (float)y : (float)y / 25.0f;
			float d = (fg_vnoise(fx, fy, gk == G_HORZ ? 216u : 217u) - 0.5f) * it;
			q[0] += d; q[1] += d; q[2] += d;
		} else if (fg_hash01(x, y, 6u, 211u) < it * 0.1f) {
			fg_mix3(p, e->foreground, 0.85f, q);
		}
		for (int c = 0; c < 3; c++) p[c] = (q[c] - 0.5f) * (0.5f + co) + 0.5f;
	}
}

static float mosaic_edge(float x, float y, float ts) {
	float jx = x + (fg_vnoise(x / ts * 0.7f, y / ts * 0.7f, 221u) - 0.5f) * ts * 0.3f;
	float jy = y + (fg_vnoise(x / ts * 0.7f, y / ts * 0.7f, 222u) - 0.5f) * ts * 0.3f;
	float u = fg_rem_euclid_f(jx, ts), v = fg_rem_euclid_f(jy, ts);
	return fminf(fminf(u, ts - u), fminf(v, ts - v));
}

static void fx_mosaic_tiles(const GalleryEffect *e, FgWin *win) {
	float ts = fg_effect_get(e, "tileSize");
	float gw = fg_effect_get(e, "groutWidth");
	float lg = fg_effect_get(e, "lightenGrout") / 10.0f;
	size_t w = (size_t)win->w, h = (size_t)win->h, npix = w * h;
	for (size_t i = 0; i < npix; i++) {
		float fx = (float)(win->x0 + (int)(i % w)) + 0.5f;
		float fy = (float)(win->y0 + (int)(i / w)) + 0.5f;
		float de = mosaic_edge(fx, fy, ts);
		float grout = fg_smoothstep(gw * 0.5f + 0.7f, gw * 0.5f - 0.3f, de);
		float h0 = fg_smoothstep(gw * 0.5f, gw * 0.5f + 2.5f, mosaic_edge(fx - 1.0f, fy - 1.0f, ts));
		float h1 = fg_smoothstep(gw * 0.5f, gw * 0.5f + 2.5f, mosaic_edge(fx + 1.0f, fy + 1.0f, ts));
		float s = (h0 - h1) * 0.35f;
		float *p = win->c + i * 3u;
		float gval = fg_clamp01(fg_lum(p) * 0.5f + lg * 0.45f);
		float gc[3] = { gval, gval, gval };
		float shaded[3] = { p[0] * (1.0f + s), p[1] * (1.0f + s), p[2] * (1.0f + s) };
		fg_mix3(shaded, gc, grout, p);
	}
}

static float patch_hv(float x, float y, float size) {
	int bx = (int)floorf(x / size), by = (int)floorf(y / size);
	float u = fg_rem_euclid_f(x, size), v = fg_rem_euclid_f(y, size);
	float bevel = fg_smoothstep(0.0f, 1.5f, fminf(fminf(u, size - u), fminf(v, size - v)));
	return fg_hash01(bx, by, 0, 231u) * bevel;
}

static void fx_patchwork_stained(const GalleryEffect *e, FgWin *win) {
	size_t w = (size_t)win->w, h = (size_t)win->h, npix = w * h;
	if (e->filter == FG_PATCHWORK) {
		float size = 3.0f + fg_effect_get(e, "squareSize") * 1.5f;
		float rel = fg_effect_get(e, "relief") / 25.0f;
		FgWin src = *win; src.c = fg_win_clone_c(win);
		for (size_t i = 0; i < npix; i++) {
			float fx = (float)(win->x0 + (int)(i % w)) + 0.5f;
			float fy = (float)(win->y0 + (int)(i / w)) + 0.5f;
			float bx = floorf(fx / size), by = floorf(fy / size);
			float col[3];
			fg_win_at(&src, (int)((bx + 0.5f) * size), (int)((by + 0.5f) * size), col);
			float s = (patch_hv(fx - 1.0f, fy - 1.0f, size) - patch_hv(fx + 1.0f, fy + 1.0f, size)) * rel * 1.5f;
			for (int c = 0; c < 3; c++) win->c[i * 3u + c] = col[c] * (1.0f + s);
		}
		xfree(src.c);
	} else {
		float cell = fg_effect_get(e, "cellSize") * 1.6f + 1.0f;
		float bt = fg_effect_get(e, "borderThickness");
		float li = fg_effect_get(e, "lightIntensity") / 10.0f;
		float cx = (float)win->bx0 + (float)win->bw * 0.5f;
		float cy = (float)win->by0 + (float)win->bh * 0.5f;
		float half = fmaxf((float)(win->bw > win->bh ? win->bw : win->bh) * 0.5f, 1.0f);
		FgWin src = *win; src.c = fg_win_clone_c(win);
		for (size_t i = 0; i < npix; i++) {
			float fx = (float)(win->x0 + (int)(i % w)) + 0.5f;
			float fy = (float)(win->y0 + (int)(i / w)) + 0.5f;
			float d1, d2, px, py;
			fg_voronoi(fx, fy, cell, 241u, &d1, &d2, &px, &py);
			float border = fg_smoothstep(bt * 0.5f + 0.6f, bt * 0.5f - 0.4f, (d2 - d1) * 0.5f);
			float dn = fminf(sqrtf((fx - cx) * (fx - cx) + (fy - cy) * (fy - cy)) / half, 1.0f);
			float col[3];
			fg_win_at(&src, (int)px, (int)py, col);
			float mul = 1.0f + li * 0.6f * (1.0f - dn);
			for (int c = 0; c < 3; c++) col[c] *= mul;
			fg_mix3(col, e->foreground, border, win->c + i * 3u);
		}
		xfree(src.c);
	}
}

bool fg_apply_texture(const GalleryEffect *e, FgWin *win) {
	switch (e->filter) {
	case FG_GLOWING_EDGES: fx_glowing_edges(e, win); return true;
	case FG_CRAQUELURE: fx_craquelure(e, win); return true;
	case FG_GRAIN: fx_grain(e, win); return true;
	case FG_MOSAIC_TILES: fx_mosaic_tiles(e, win); return true;
	case FG_PATCHWORK:
	case FG_STAINED_GLASS: fx_patchwork_stained(e, win); return true;
	case FG_TEXTURIZER:
		fg_texturize(win, fg_effect_choice(e, "texture"), fg_effect_get(e, "scaling"),
		             fg_effect_get(e, "relief"), fg_effect_choice(e, "light"), fg_effect_flag(e, "invert"));
		return true;
	default: return false;
	}
}
