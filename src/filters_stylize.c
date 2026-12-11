/* Stylize › Diffuse, Extrude, Tiles, Trace Contour: port of PhotoCraft crates/algo/src/stylize2.rs
 * (diffuse, extrude_direct, tiles, trace_contour). The bounds are the whole buffer; reads past an
 * edge clamp to it (Image::get). Straight RGBA float; rows run through par_for. */
#define PC_MEM_TAG MEM_SCRATCH
#include "filters.h"
#include "filters_port.h"
#include <math.h>
#include <string.h>

static const float *px_at(const float *in, int w, int h, int x, int y) {
	x = fp_clampi(x, 0, w - 1);
	y = fp_clampi(y, 0, h - 1);
	return in + ((size_t)y * w + x) * 4;
}

static float luma(const float *p) { return 0.299f * p[0] + 0.587f * p[1] + 0.114f * p[2]; }

/* ---- Diffuse ---- */

typedef struct { const float *in; float *out; int w, h, mode; uint32_t seed; } DiffuseJob;

static void diffuse_row(void *ctx, int y) {
	static const int RING[8][2] = { { 1, 0 }, { 1, 1 }, { 0, 1 }, { -1, 1 }, { -1, 0 }, { -1, -1 }, { 0, -1 }, { 1, -1 } };
	DiffuseJob *j = ctx;
	for (int x = 0; x < j->w; x++) {
		const float *me = j->in + ((size_t)y * j->w + x) * 4;
		float *o = j->out + ((size_t)y * j->w + x) * 4;
		memcpy(o, me, 4 * sizeof(float));
		if (j->mode == DIFFUSE_ANISOTROPIC) {
			float lm = luma(me), best = 3.4e38f;
			int bx = 0, by = 0, start = (int)(fp_hash01(x, y, 3, j->seed) * 8.0f);
			for (int k = 0; k < 8; k++) {   /* random start so ties do not bias one direction */
				const int *d = RING[(start + k) % 8];
				float dd = fabsf(luma(px_at(j->in, j->w, j->h, x + d[0], y + d[1])) - lm);
				if (dd < best) { best = dd; bx = d[0]; by = d[1]; }
			}
			const float *nb = px_at(j->in, j->w, j->h, x + bx, y + by);
			for (int c = 0; c < 4; c++) o[c] = 0.5f * (me[c] + nb[c]); /* half-way: softens, not shuffles */
			continue;
		}
		int dx = (int)(fp_hash01(x, y, 1, j->seed) * 3.0f) - 1, dy = (int)(fp_hash01(x, y, 2, j->seed) * 3.0f) - 1;
		const float *nb = px_at(j->in, j->w, j->h, x + dx, y + dy);
		if (nb[3] <= 0.0f && me[3] > 0.0f && j->mode != DIFFUSE_NORMAL) continue;
		bool take = j->mode == DIFFUSE_DARKEN ? luma(nb) < luma(me) : j->mode == DIFFUSE_LIGHTEN ? luma(nb) > luma(me) : true;
		if (take) memcpy(o, nb, 4 * sizeof(float));
	}
}

void filter_diffuse_rgba(const float *in, float *out, int w, int h, int mode) {
	if (w <= 0 || h <= 0) return;
	DiffuseJob j = { in, out, w, h, mode, 0 };
	par_for(h, diffuse_row, &j);
}

/* ---- Extrude ---- */

typedef struct {
	const float *in;
	float *out;
	int w, h, cs, kind;
	float depth, reach, bcx, bcy, half_diag;
	bool level_based, solid_front, mask_incomplete;
	uint32_t seed;
} ExtrudeJob;

typedef struct { int gx, gy; float col[4], h; } CellInfo;
typedef struct { CellInfo e[64]; int n; } CellCache;

static bool incomplete(const ExtrudeJob *j, int gx, int gy) {
	return gx * j->cs < 0 || gy * j->cs < 0 || (gx + 1) * j->cs > j->w || (gy + 1) * j->cs > j->h;
}

/* A cell's average colour (sparse samples, premultiplied) and its height. */
static CellInfo cell_info(const ExtrudeJob *j, int gx, int gy) {
	CellInfo ci = { gx, gy, { 0, 0, 0, 0 }, 0.0f };
	int x0 = fp_clampi(gx * j->cs, 0, j->w), x1 = fp_clampi((gx + 1) * j->cs, 0, j->w);
	int y0 = fp_clampi(gy * j->cs, 0, j->h), y1 = fp_clampi((gy + 1) * j->cs, 0, j->h);
	int step = j->cs / 8 > 1 ? j->cs / 8 : 1;
	float cnt = 0.0f;
	for (int yy = y0; yy < y1; yy += step)
		for (int xx = x0; xx < x1; xx += step) {
			const float *s = j->in + ((size_t)yy * j->w + xx) * 4;
			for (int c = 0; c < 3; c++) ci.col[c] += s[c] * s[3];
			ci.col[3] += s[3];
			cnt += 1.0f;
		}
	if (cnt > 0.0f) for (int c = 0; c < 4; c++) ci.col[c] /= cnt;
	for (int c = 0; c < 3; c++) ci.col[c] = ci.col[3] > 1e-7f ? ci.col[c] / ci.col[3] : 0.0f;
	ci.h = j->level_based ? fp_clampf(luma(ci.col), 0.0f, 1.0f) : fp_hash01(gx, gy, 21, j->seed);
	return ci;
}

static CellInfo info(const ExtrudeJob *j, CellCache *cc, int gx, int gy) {
	for (int i = 0; i < cc->n; i++) if (cc->e[i].gx == gx && cc->e[i].gy == gy) return cc->e[i];
	CellInfo v = cell_info(j, gx, gy);
	if (cc->n >= 64) { memmove(cc->e, cc->e + 1, sizeof(CellInfo) * 63); cc->n = 63; }
	cc->e[cc->n++] = v;
	return v;
}

static void shade(float *px, const float *col, float k) {
	for (int c = 0; c < 3; c++) px[c] = fp_clampf(col[c] * k, 0.0f, 1.0f);
	px[3] = col[3];
}

/* |p - (m + o t)| <= half for t in [lo, hi] of [0, 1] */
static bool interval(float p, float m, float o, float half, float *lo, float *hi) {
	if (fabsf(o) < 1e-6f) { *lo = 0.0f; *hi = 1.0f; return fabsf(p - m) <= half; }
	float a = (p - m - half) / o, b = (p - m + half) / o;
	*lo = fmaxf(fminf(a, b), 0.0f); *hi = fminf(fmaxf(a, b), 1.0f);
	return *lo <= *hi;
}

static void pyramid_px(const ExtrudeJob *j, CellCache *cc, float *px, int gx, int gy, float fx, float fy) {
	if (j->mask_incomplete && incomplete(j, gx, gy)) return;
	CellInfo ci = info(j, cc, gx, gy);
	float s = (float)j->cs / 2.0f;
	float u = fx - ((float)(gx * j->cs) + s), v = fy - ((float)(gy * j->cs) + s);
	float hgt = ci.h * fp_clampf(j->depth, 1.0f, 255.0f) / 255.0f * (float)j->cs;
	float nx = 0.0f, ny = 0.0f;
	if (fabsf(u) >= fabsf(v)) nx = (u > 0.0f ? 1.0f : u < 0.0f ? -1.0f : 0.0f) * hgt;
	else ny = (v > 0.0f ? 1.0f : v < 0.0f ? -1.0f : 0.0f) * hgt;
	float norm = sqrtf(nx * nx + ny * ny + s * s);
	float lambert = fmaxf(0.0f, (nx * -0.5f + ny * -0.5f + s * 0.70710678f) / norm);
	shade(px, ci.col, 0.35f + 0.9f * lambert);
}

static void block_px(const ExtrudeJob *j, CellCache *cc, float *px, int gx, int gy, float fx, float fy) {
	int k = (int)ceilf(j->reach / (float)j->cs) + 1;
	float half = (float)j->cs / 2.0f, best_h = -1.0f;
	int bcx = 0, bcy = 0, face = 0;
	for (int dy = -k; dy <= k; dy++)
		for (int dx = -k; dx <= k; dx++) {
			int cx = gx + dx, cy = gy + dy;
			if ((cx + 1) * j->cs <= 0 || (cy + 1) * j->cs <= 0 || cx * j->cs >= j->w || cy * j->cs >= j->h) continue;
			if (j->mask_incomplete && incomplete(j, cx, cy)) continue;
			float hh = info(j, cc, cx, cy).h;
			if (best_h >= hh) continue;
			float mx = (float)(cx * j->cs) + half, my = (float)(cy * j->cs) + half;
			float off = j->reach * hh / j->half_diag, ox = (mx - j->bcx) * off, oy = (my - j->bcy) * off;
			float ix0, ix1, iy0, iy1;
			if (!interval(fx, mx, ox, half, &ix0, &ix1) || !interval(fy, my, oy, half, &iy0, &iy1)) continue;
			if (fmaxf(ix0, iy0) > fminf(ix1, iy1)) continue;
			int f = fminf(ix1, iy1) >= 1.0f ? 0 : ix1 < iy1 ? (ox > 0.0f ? 1 : 2) : (oy > 0.0f ? 3 : 4);
			best_h = hh; bcx = cx; bcy = cy; face = f;
		}
	if (best_h < 0.0f) return;
	CellInfo ci = info(j, cc, bcx, bcy);
	if (face == 0 && !j->solid_front) {   /* the image texture, shifted with the face */
		float mx = (float)(bcx * j->cs) + half, my = (float)(bcy * j->cs) + half, off = j->reach * best_h / j->half_diag;
		int sx = (int)floorf(fx - (mx - j->bcx) * off), sy = (int)floorf(fy - (my - j->bcy) * off);
		sx = fp_clampi(sx, bcx * j->cs, (bcx + 1) * j->cs - 1);
		sy = fp_clampi(sy, bcy * j->cs, (bcy + 1) * j->cs - 1);
		memcpy(px, px_at(j->in, j->w, j->h, sx, sy), 4 * sizeof(float));
		return;
	}
	static const float SIDE[5] = { 1.0f, 0.85f, 0.55f, 0.95f, 0.45f }; /* light from the top-left */
	shade(px, ci.col, SIDE[face]);
}

static void extrude_row(void *ctx, int y) {
	ExtrudeJob *j = ctx;
	CellCache cc;
	cc.n = 0;
	for (int x = 0; x < j->w; x++) {
		float *px = j->out + ((size_t)y * j->w + x) * 4;
		memcpy(px, j->in + ((size_t)y * j->w + x) * 4, 4 * sizeof(float));
		float fx = (float)x + 0.5f, fy = (float)y + 0.5f;
		int gx = x / j->cs, gy = y / j->cs;
		if (j->kind == EXTRUDE_PYRAMIDS) pyramid_px(j, &cc, px, gx, gy, fx, fy);
		else block_px(j, &cc, px, gx, gy, fx, fy);
	}
}

void filter_extrude_rgba(const float *in, float *out, int w, int h, int kind, float size, float depth,
	bool level_based, bool solid_front, bool mask_incomplete) {
	if (w <= 0 || h <= 0) return;
	ExtrudeJob j;
	memset(&j, 0, sizeof j);
	j.in = in; j.out = out; j.w = w; j.h = h; j.kind = kind;
	j.cs = (int)lroundf(fp_clampf(size, 2.0f, 255.0f));
	j.depth = depth;
	j.reach = fp_clampf(depth, 0.0f, 255.0f) * 0.25f;   /* extrude_reach */
	j.bcx = (float)w / 2.0f; j.bcy = (float)h / 2.0f;
	j.half_diag = fmaxf(hypotf((float)w, (float)h) / 2.0f, 1.0f);
	j.level_based = level_based; j.solid_front = solid_front; j.mask_incomplete = mask_incomplete;
	par_for(h, extrude_row, &j);
}

/* ---- Tiles ---- */

typedef struct { const float *in; float *out; int w, h, fill; float ts, m; float fg[4], bg[4]; uint32_t seed; } TilesJob;

static void tiles_row(void *ctx, int y) {
	TilesJob *j = ctx;
	for (int x = 0; x < j->w; x++) {
		float *px = j->out + ((size_t)y * j->w + x) * 4;
		memcpy(px, j->in + ((size_t)y * j->w + x) * 4, 4 * sizeof(float));
		float fx = (float)x + 0.5f, fy = (float)y + 0.5f;
		int gx = (int)floorf(fx / j->ts), gy = (int)floorf(fy / j->ts);
		bool hit = false;
		int hy = 0, hx = 0;
		float hox = 0.0f, hoy = 0.0f;
		for (int dy = -1; dy <= 1; dy++)   /* the topmost tile (drawn last, row-major) covering it */
			for (int dx = -1; dx <= 1; dx++) {
				int cx = gx + dx, cy = gy + dy;
				if (cx < 0 || cy < 0 || (float)cx * j->ts >= (float)j->w || (float)cy * j->ts >= (float)j->h) continue;
				float ox = (fp_hash01(cx, cy, 31, j->seed) * 2.0f - 1.0f) * j->m;
				float oy = (fp_hash01(cx, cy, 32, j->seed) * 2.0f - 1.0f) * j->m;
				float u = fx - ox - (float)cx * j->ts, v = fy - oy - (float)cy * j->ts;
				if (u < 0.0f || v < 0.0f || u >= j->ts || v >= j->ts) continue;
				if (!hit || cy > hy || (cy == hy && cx > hx)) { hit = true; hy = cy; hx = cx; hox = ox; hoy = oy; }
			}
		if (hit) {
			int sx = (int)floorf(fx - hox), sy = (int)floorf(fy - hoy);
			memcpy(px, px_at(j->in, j->w, j->h, sx, sy), 4 * sizeof(float));
		} else if (j->fill == TILES_FILL_BACKGROUND) memcpy(px, j->bg, sizeof j->bg);
		else if (j->fill == TILES_FILL_FOREGROUND) memcpy(px, j->fg, sizeof j->fg);
		else if (j->fill == TILES_FILL_INVERSE) for (int c = 0; c < 3; c++) px[c] = 1.0f - px[c];
	}
}

void filter_tiles_rgba(const float *in, float *out, int w, int h, int count, float max_offset_pct, int fill,
	const float fg[4], const float bg[4]) {
	if (w <= 0 || h <= 0) return;
	TilesJob j;
	memset(&j, 0, sizeof j);
	j.in = in; j.out = out; j.w = w; j.h = h; j.fill = fill;
	j.ts = fmaxf((float)(w < h ? w : h) / (float)fp_clampi(count, 1, 99), 1.0f);
	j.m = fp_clampf(max_offset_pct, 0.0f, 99.0f) / 100.0f * j.ts;
	memcpy(j.fg, fg, sizeof j.fg); memcpy(j.bg, bg, sizeof j.bg);
	par_for(h, tiles_row, &j);
}

/* ---- Trace Contour ---- */

typedef struct { const float *in; float *out; int w, h; float t; bool upper; } TraceJob;

static void trace_row(void *ctx, int y) {
	static const int N4[4][2] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 } };
	TraceJob *j = ctx;
	for (int x = 0; x < j->w; x++) {
		float *px = j->out + ((size_t)y * j->w + x) * 4;
		const float *me = j->in + ((size_t)y * j->w + x) * 4;
		px[3] = me[3];
		for (int c = 0; c < 3; c++) {
			bool on = me[c] > j->t, line = false;
			if (on == j->upper)
				for (int k = 0; k < 4 && !line; k++) line = (px_at(j->in, j->w, j->h, x + N4[k][0], y + N4[k][1])[c] > j->t) != on;
			px[c] = line ? 0.0f : 1.0f;
		}
	}
}

void filter_trace_contour_rgba(const float *in, float *out, int w, int h, int level, bool upper) {
	if (w <= 0 || h <= 0) return;
	TraceJob j = { in, out, w, h, fp_clampf((float)level, 0.0f, 255.0f) / 255.0f, upper };
	par_for(h, trace_row, &j);
}
