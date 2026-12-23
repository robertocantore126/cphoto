/* Stepped reads and writes of a surface: previews, and the canvas when zoomed out. */
#define PC_MEM_TAG MEM_TILE
#include "raster.h"
#include <string.h>

static bool is_rgba8(PixelFormat f) { return f.mode == MODE_RGB && f.sample == SAMPLE_U8 && f.alpha; }
_Static_assert(MINI_STEP * MINI == TILE_SIZE && MINI_STEP == 4, "read_step shifts by 2");

static int ceil_div(int a, int b) { return a >= 0 ? (a + b - 1) / b : -((-a) / b); }

/* The sample indices i in [0, n) whose coordinate org + i*step falls in [t0, t1). */
static void step_span(int org, int step, int n, int t0, int t1, int *a, int *b) {
	*a = imax(0, ceil_div(t0 - org, step));
	*b = imin(n, ceil_div(t1 - org, step));
}

/* chans 4: straight RGBA as surface_read_rgba_region; chans 1: the first channel. */
static void read_step(const Surface *s, int x0, int y0, int w, int h, int step, float *out, int chans) {
	int n = pf_channels(s->fmt);
	float defv[4];
	if (chans == 4) pf_to_rgba(s->fmt, s->def, defv);
	else defv[0] = s->def[0];
	int xl = x0 + (w - 1) * step, yl = y0 + (h - 1) * step;
	for (int ty = tile_of(y0); ty <= tile_of(yl); ty++) {
		int j0, j1;
		step_span(y0, step, h, ty * TILE_SIZE, (ty + 1) * TILE_SIZE, &j0, &j1);
		if (j0 >= j1) continue;
		for (int tx = tile_of(x0); tx <= tile_of(xl); tx++) {
			int i0, i1;
			step_span(x0, step, w, tx * TILE_SIZE, (tx + 1) * TILE_SIZE, &i0, &i1);
			if (i0 >= i1) continue;
			Tile *tile = surface_tile_get(s, tx, ty);
			/* the small copy has these very pixels; between them, it is near enough when the tile's bytes are not in memory */
			bool mini = tile && step % MINI_STEP == 0 && ((x0 % MINI_STEP == 0 && y0 % MINI_STEP == 0) || !tile->data);
			bool pinned = false;
			const uint8_t *t = !tile ? NULL : mini ? tile_mini(tile) : tile_peek_ro(tile, &pinned);
			int sh = mini ? 2 : 0, side = TILE_SIZE >> sh;
			for (int j = j0; j < j1; j++) {
				int y = ((y0 + j * step) & (TILE_SIZE - 1)) >> sh;
				float *o = out + ((size_t)j * w + i0) * chans;
				for (int i = i0; i < i1; i++, o += chans) {
					if (!t) { memcpy(o, defv, chans * sizeof(float)); continue; }
					int x = ((x0 + i * step) & (TILE_SIZE - 1)) >> sh;
					size_t base = ((size_t)y * side + x) * n;
					if (chans == 1) { o[0] = read_sample(t, s->fmt.sample, base); continue; }
					if (is_rgba8(s->fmt)) {
						const uint8_t *p = t + base;
						o[0] = p[0] * (1.0f / 255); o[1] = p[1] * (1.0f / 255); o[2] = p[2] * (1.0f / 255); o[3] = p[3] * (1.0f / 255);
					} else {
						float px[MAX_CHANNELS];
						for (int c = 0; c < n; c++) px[c] = read_sample(t, s->fmt.sample, base + c);
						pf_to_rgba(s->fmt, px, o);
					}
				}
			}
			if (pinned) tile_unpin(tile);
		}
	}
}

/* Four pixels as one: of the tile's own as tile_downsample_rgba8, of the small copy's as downsample_mini (compose_gpu_mip.c). */
static void mean4(const uint8_t *p, size_t row, bool small, float *o) {
	const uint8_t *q = p + row;
	uint32_t a = (uint32_t)p[3] + p[7] + q[3] + q[7];
	if (a < (small ? 1u : 2u)) { o[0] = o[1] = o[2] = o[3] = 0.0f; return; }
	float k = 1.0f / (float)a;
	for (int c = 0; c < 3; c++) {
		uint32_t v = (uint32_t)p[c] * p[3] + (uint32_t)p[c + 4] * p[7] + (uint32_t)q[c] * q[3] + (uint32_t)q[c + 4] * q[7];
		o[c] = (float)(small ? (v + a / 2) / a : (uint32_t)((float)v * k + 0.5f)) * (1.0f / 255);
	}
	o[3] = (float)((a + 2) >> 2) * (1.0f / 255);
}

/* Each pixel is the average of the square of the layer's grid it falls on (step x step, at most 8 x 8): what the graphics
 * card draws, so a layer looks the same whichever of the two draws it (compose_gpu_mip.c, fetch_shifted). */
static void read_averaged(const Surface *s, int x0, int y0, int w, int h, int step, float *out) {
	int cell = imin(step, 8), xl, yl;
	float defv[4];
	pf_to_rgba(s->fmt, s->def, defv);
	x0 += cell / 2; y0 += cell / 2;
	xl = x0 + (w - 1) * step; yl = y0 + (h - 1) * step;
	for (int ty = tile_of(y0); ty <= tile_of(yl); ty++) {
		int j0, j1;
		step_span(y0, step, h, ty * TILE_SIZE, (ty + 1) * TILE_SIZE, &j0, &j1);
		if (j0 >= j1) continue;
		for (int tx = tile_of(x0); tx <= tile_of(xl); tx++) {
			int i0, i1;
			step_span(x0, step, w, tx * TILE_SIZE, (tx + 1) * TILE_SIZE, &i0, &i1);
			if (i0 >= i1) continue;
			Tile *tile = surface_tile_get(s, tx, ty);
			bool pinned = false;
			const uint8_t *t = !tile ? NULL : cell >= MINI_STEP ? tile_mini(tile) : tile_peek_ro(tile, &pinned);
			int unit = cell >= MINI_STEP ? MINI_STEP : 1; /* of the tile's pixels, one of t */
			size_t row = (size_t)(TILE_SIZE / unit) * 4;
			for (int j = j0; j < j1; j++) {
				const uint8_t *line = t ? t + (size_t)(((y0 + j * step) & (TILE_SIZE - 1)) / cell * (cell / unit)) * row : NULL;
				float *o = out + ((size_t)j * w + i0) * 4;
				for (int i = i0; i < i1; i++, o += 4) {
					if (!t) { memcpy(o, defv, sizeof defv); continue; }
					const uint8_t *p = line + (size_t)(((x0 + i * step) & (TILE_SIZE - 1)) / cell * (cell / unit)) * 4;
					if (cell == unit) { o[0] = p[0] * (1.0f / 255); o[1] = p[1] * (1.0f / 255); o[2] = p[2] * (1.0f / 255); o[3] = p[3] * (1.0f / 255); }
					else mean4(p, row, unit == MINI_STEP, o);
				}
			}
			if (pinned) tile_unpin(tile);
		}
	}
}

void surface_read_rgba_step(const Surface *s, int x0, int y0, int w, int h, int step, float *out) {
	if (step >= 4 && surface_pyr_read_step(s, x0, y0, w, h, step, out)) return;
	if (is_rgba8(s->fmt) && step > 1 && (step & (step - 1)) == 0) { read_averaged(s, x0, y0, w, h, step, out); return; }
	read_step(s, x0, y0, w, h, step, out, 4);
}

void surface_read_mask_step(const Surface *s, int x0, int y0, int w, int h, int step, float *out) {
	read_step(s, x0, y0, w, h, step, out, 1);
}

static bool step_block_opaque(const float *in, int w, int i0, int i1, int j0, int j1) {
	for (int j = j0; j < j1; j++) {
		const float *src = in + ((size_t)j * w + i0) * 4;
		for (int i = i0; i < i1; i++, src += 4)
			if (src[3] > 0.0f) return true;
	}
	return false;
}

static void write_rgba_step_impl(Surface *s, int x0, int y0, int w, int h, int step, const float *in, bool skip_empty) {
	int n = pf_channels(s->fmt);
	int xl = x0 + (w - 1) * step, yl = y0 + (h - 1) * step;
	for (int ty = tile_of(y0); ty <= tile_of(yl); ty++) {
		int j0, j1;
		step_span(y0, step, h, ty * TILE_SIZE, (ty + 1) * TILE_SIZE, &j0, &j1);
		if (j0 >= j1) continue;
		for (int tx = tile_of(x0); tx <= tile_of(xl); tx++) {
			int i0, i1;
			step_span(x0, step, w, tx * TILE_SIZE, (tx + 1) * TILE_SIZE, &i0, &i1);
			if (i0 >= i1) continue;
			if (skip_empty && !step_block_opaque(in, w, i0, i1, j0, j1)) continue;
			Tile *tt = surface_tile_mut(s, tx, ty);
			uint8_t *t = tile_pin_mut(tt);
			for (int j = j0; j < j1; j++) {
				int y = (y0 + j * step) & (TILE_SIZE - 1);
				const float *src = in + ((size_t)j * w + i0) * 4;
				for (int i = i0; i < i1; i++, src += 4) {
					int x = (x0 + i * step) & (TILE_SIZE - 1);
					size_t base = ((size_t)y * TILE_SIZE + x) * n;
					if (is_rgba8(s->fmt)) {
						uint8_t *p = t + base;
						for (int c = 0; c < 4; c++) p[c] = (uint8_t)(fclamp(src[c], 0, 1) * 255.0f + 0.5f);
					} else {
						float px[MAX_CHANNELS];
						pf_from_rgba(s->fmt, src, px);
						for (int c = 0; c < n; c++) write_sample(t, s->fmt.sample, base + c, px[c]);
					}
				}
			}
			tile_unpin_mut(tt);
		}
	}
}

void surface_write_rgba_step(Surface *s, int x0, int y0, int w, int h, int step, const float *in) {
	write_rgba_step_impl(s, x0, y0, w, h, step, in, false);
}

void surface_write_rgba_step_sparse(Surface *s, int x0, int y0, int w, int h, int step, const float *in) {
	write_rgba_step_impl(s, x0, y0, w, h, step, in, true);
}

bool surface_step_opaque(const Surface *s, Rect r, int step) {
	if (step < MINI_STEP || !s->fmt.alpha) return surface_region_opaque(s, r);
	if (rect_is_empty(r)) return true;
	int n = pf_channels(s->fmt), a = n - 1;
	for (int ty = tile_of(r.y0); ty <= tile_of(r.y1 - 1); ty++)
		for (int tx = tile_of(r.x0); tx <= tile_of(r.x1 - 1); tx++) {
			Rect tr = tile_rect(tx, ty), q = rect_isect(tr, r);
			Tile *t = surface_tile_get(s, tx, ty);
			if (!t) { if (s->def[a] < 1.0f) return false; continue; }
			TileMeta m;
			if (tile_meta_known(s, t, &m)) { if (m.opaque) continue; if (rect_w(q) == TILE_SIZE && rect_h(q) == TILE_SIZE) return false; }
			const uint8_t *p = tile_mini(t);
			int x0 = (q.x0 - tr.x0) / MINI_STEP, x1 = (q.x1 - tr.x0 + MINI_STEP - 1) / MINI_STEP;
			for (int y = (q.y0 - tr.y0) / MINI_STEP; y < (q.y1 - tr.y0 + MINI_STEP - 1) / MINI_STEP; y++)
				for (int x = x0; x < x1; x++) if (read_sample(p, s->fmt.sample, ((size_t)y * MINI + (size_t)x) * (size_t)n + (size_t)a) < 1.0f) return false;
		}
	return true;
}

Rect surface_step_nonzero_bounds(const Surface *s, Rect r, int step) {
	if (step >= MINI_STEP && !rect_is_empty(r))
		for (int ty = tile_of(r.y0); ty <= tile_of(r.y1 - 1); ty++)
			for (int tx = tile_of(r.x0); tx <= tile_of(r.x1 - 1); tx++) {
				Tile *t = surface_tile_get(s, tx, ty);
				TileMeta m;
				if (t && !tile_meta_known(s, t, &m)) return r; /* finding out would read it all */
			}
	return surface_nonzero_bounds_in(s, r);
}
