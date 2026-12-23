/* Tile-parallel premultiplied Keys-bicubic triangle rasterizer & linked-mask renderer
 * (ported from PhotoCraft algo/src/warp.rs warp_triangles & puppet.rs render_mask). */
#define PC_MEM_TAG MEM_SCRATCH
#include "ops_puppet_int.h"
#include "job.h"
#include "trace/trace.h"
#include <math.h>
#include <string.h>

#define RAST_TILE 64
#define MAX_DST_TILES (1ULL << 20)
#define SAME_LAYER 1e-3

static float keys_w(float x) {
	x = fabsf(x);
	if (x < 1.0f) return (1.5f * x - 2.5f) * x * x + 1.0f;
	if (x < 2.0f) return ((-0.5f * x + 2.5f) * x - 4.0f) * x + 2.0f;
	return 0.0f;
}

static void read_premul(const float *buf, int w, int h, int x, int y, float out[4]) {
	if (x < 0 || y < 0 || x >= w || y >= h) { out[0] = out[1] = out[2] = out[3] = 0.0f; return; }
	const float *p = buf + ((size_t)y * w + x) * 4;
	float a = fclamp(p[3], 0.0f, 1.0f);
	out[0] = p[0] * a; out[1] = p[1] * a; out[2] = p[2] * a; out[3] = a;
}

static void sample_premul_win(const float *win, int w, int h, double fx, double fy, InterpMode interp, float out[4]) {
	double cx = fx - 0.5, cy = fy - 0.5;
	if (interp == INTERP_NEAREST) {
		read_premul(win, w, h, (int)floor(fx), (int)floor(fy), out);
		return;
	}
	int x0 = (int)floor(cx), y0 = (int)floor(cy);
	float tx = (float)(cx - x0), ty = (float)(cy - y0);
	if (interp == INTERP_BILINEAR) {
		float p00[4], p10[4], p01[4], p11[4];
		read_premul(win, w, h, x0, y0, p00);
		read_premul(win, w, h, x0 + 1, y0, p10);
		read_premul(win, w, h, x0, y0 + 1, p01);
		read_premul(win, w, h, x0 + 1, y0 + 1, p11);
		float w00 = (1.0f - tx) * (1.0f - ty), w10 = tx * (1.0f - ty);
		float w01 = (1.0f - tx) * ty, w11 = tx * ty;
		for (int c = 0; c < 4; c++)
			out[c] = p00[c] * w00 + p10[c] * w10 + p01[c] * w01 + p11[c] * w11;
		return;
	}
	/* Keys bicubic (a = -0.5) */
	float wx[4] = { keys_w(tx + 1.0f), keys_w(tx), keys_w(1.0f - tx), keys_w(2.0f - tx) };
	float wy[4] = { keys_w(ty + 1.0f), keys_w(ty), keys_w(1.0f - ty), keys_w(2.0f - ty) };
	out[0] = out[1] = out[2] = out[3] = 0.0f;
	for (int j = 0; j < 4; j++) {
		float row[4] = { 0, 0, 0, 0 };
		for (int i = 0; i < 4; i++) {
			float p[4];
			read_premul(win, w, h, x0 - 1 + i, y0 - 1 + j, p);
			for (int c = 0; c < 4; c++) row[c] += p[c] * wx[i];
		}
		for (int c = 0; c < 4; c++) out[c] += row[c] * wy[j];
	}
	out[3] = fclamp(out[3], 0.0f, 1.0f);
	for (int c = 0; c < 3; c++) out[c] = fclamp(out[c], 0.0f, out[3]);
}

static void unpremul_px(const float pm[4], float out[4]) {
	float a = fclamp(pm[3], 0.0f, 1.0f);
	if (a <= 1e-6f) { out[0] = out[1] = out[2] = out[3] = 0.0f; return; }
	float inv = 1.0f / a;
	out[0] = fclamp(pm[0] * inv, 0.0f, 1.0f);
	out[1] = fclamp(pm[1] * inv, 0.0f, 1.0f);
	out[2] = fclamp(pm[2] * inv, 0.0f, 1.0f);
	out[3] = a;
}

typedef struct {
	const Surface *src;
	Rect src_rect, dst_rect;
	int tx0, ty0, tcols, trows;
	const int *bin_off, *bin_tri;
	const double (*dst_v)[2];
	const double (*src_v)[2];
	const int (*tris)[3];
	const int *order;
	InterpMode interp;
	float **tile_px;
	Rect *tile_rect;
} TileRastJob;

static void rast_tile_worker(void *ctx, int ti) {
	const TileRastJob *j = ctx;
	int b0 = j->bin_off[ti], b1 = j->bin_off[ti + 1];
	if (b0 >= b1) return;
	Rect tr = j->tile_rect[ti];
	int w = rect_w(tr), h = rect_h(tr);
	if (w <= 0 || h <= 0) return;

	/* Compute source footprint of triangles in this tile */
	double sx0 = 1e300, sy0 = 1e300, sx1 = -1e300, sy1 = -1e300;
	for (int b = b0; b < b1; b++) {
		int tri_idx = j->order ? j->order[j->bin_tri[b]] : j->bin_tri[b];
		const int *t = j->tris[tri_idx];
		for (int k = 0; k < 3; k++) {
			double ux = j->src_v[t[k]][0], uy = j->src_v[t[k]][1];
			if (ux < sx0) sx0 = ux; if (uy < sy0) sy0 = uy;
			if (ux > sx1) sx1 = ux; if (uy > sy1) sy1 = uy;
		}
	}
	Rect foot = rect_isect(rect_make((int)floor(sx0) - 3, (int)floor(sy0) - 3,
		(int)ceil(sx1) + 3, (int)ceil(sy1) + 3), j->src_rect);
	if (rect_is_empty(foot)) return;
	int fw = rect_w(foot), fh = rect_h(foot);
	float *win = xmalloc((size_t)fw * fh * 4 * sizeof(float));
	surface_read_rgba_region(j->src, foot, win);

	size_t np = (size_t)w * h;
	float *acc = xcalloc(np * 4, sizeof(float));
	double (*last_q)[2] = xmalloc(np * sizeof *last_q);
	uint8_t *has_q = xcalloc(np, 1);

	for (int b = b0; b < b1; b++) {
		int tri_idx = j->order ? j->order[j->bin_tri[b]] : j->bin_tri[b];
		const int *t = j->tris[tri_idx];
		const double *p0 = j->dst_v[t[0]], *p1 = j->dst_v[t[1]], *p2 = j->dst_v[t[2]];
		const double *s0 = j->src_v[t[0]], *s1 = j->src_v[t[1]], *s2 = j->src_v[t[2]];
		double det = (p1[0] - p0[0]) * (p2[1] - p0[1]) - (p2[0] - p0[0]) * (p1[1] - p0[1]);
		if (fabs(det) < 1e-12) continue;
		int bx0 = imax(tr.x0, (int)floor(fmin(p0[0], fmin(p1[0], p2[0])) - 0.5));
		int by0 = imax(tr.y0, (int)floor(fmin(p0[1], fmin(p1[1], p2[1])) - 0.5));
		int bx1 = imin(tr.x1, (int)ceil(fmax(p0[0], fmax(p1[0], p2[0])) + 0.5));
		int by1 = imin(tr.y1, (int)ceil(fmax(p0[1], fmax(p1[1], p2[1])) + 0.5));
		for (int y = by0; y < by1; y++) {
			double py = (double)y + 0.5;
			for (int x = bx0; x < bx1; x++) {
				double px = (double)x + 0.5;
				double l1 = ((px - p0[0]) * (p2[1] - p0[1]) - (p2[0] - p0[0]) * (py - p0[1])) / det;
				double l2 = ((p1[0] - p0[0]) * (py - p0[1]) - (px - p0[0]) * (p1[1] - p0[1])) / det;
				double l0 = 1.0 - l1 - l2;
				if (l0 < -1e-9 || l1 < -1e-9 || l2 < -1e-9) continue;
				double qx = l0 * s0[0] + l1 * s1[0] + l2 * s2[0];
				double qy = l0 * s0[1] + l1 * s1[1] + l2 * s2[1];
				float pm[4];
				sample_premul_win(win, fw, fh, qx - foot.x0, qy - foot.y0, j->interp, pm);
				size_t o = (size_t)(y - tr.y0) * w + (size_t)(x - tr.x0);
				if (has_q[o] && hypot(last_q[o][0] - qx, last_q[o][1] - qy) > SAME_LAYER) {
					float inv_a = 1.0f - pm[3];
					for (int c = 0; c < 4; c++) acc[o * 4 + c] = pm[c] + acc[o * 4 + c] * inv_a;
				} else {
					memcpy(acc + o * 4, pm, 4 * sizeof(float));
				}
				last_q[o][0] = qx; last_q[o][1] = qy; has_q[o] = 1;
			}
		}
	}
	bool any = false;
	for (size_t i = 0; i < np; i++) {
		if (!has_q[i]) continue;
		unpremul_px(acc + i * 4, acc + i * 4);
		if (acc[i * 4 + 3] > 0.0f) any = true;
	}
	xfree(win); xfree(last_q); xfree(has_q);
	if (any) j->tile_px[ti] = acc;
	else xfree(acc);
}

void puppet_warp_triangles_rgba(const Surface *src, Rect src_rect,
	const double (*dst_v)[2], const double (*src_v)[2], int nverts,
	const int (*tris)[3], const int *order, int ntris, InterpMode interp, Surface *out) {
	if (!src || !out || rect_is_empty(src_rect) || ntris <= 0 || nverts <= 0) return;
	PC_ZONE_BEGIN("puppet.warp_triangles", CAT_CPU);
	double x0 = 1e300, y0 = 1e300, x1 = -1e300, y1 = -1e300;
	for (int t = 0; t < ntris; t++) {
		int ti = order ? order[t] : t;
		for (int k = 0; k < 3; k++) {
			int vi = tris[ti][k];
			if (vi < 0 || vi >= nverts) { PC_ZONE_END(); return; }
			double vx = dst_v[vi][0], vy = dst_v[vi][1];
			if (!isfinite(vx) || !isfinite(vy)) { PC_ZONE_END(); return; }
			if (vx < x0) x0 = vx; if (vy < y0) y0 = vy;
			if (vx > x1) x1 = vx; if (vy > y1) y1 = vy;
		}
	}
	double lim = (double)(1 << 20);
	Rect dst = rect_make((int)floor(fmax(x0, -lim)) - 1, (int)floor(fmax(y0, -lim)) - 1,
		(int)ceil(fmin(x1, lim)) + 1, (int)ceil(fmin(y1, lim)) + 1);
	uint64_t tc_x = ((uint64_t)imax(rect_w(dst), 0) + RAST_TILE - 1) / RAST_TILE + 1;
	uint64_t tc_y = ((uint64_t)imax(rect_h(dst), 0) + RAST_TILE - 1) / RAST_TILE + 1;
	if (tc_x * tc_y > MAX_DST_TILES) { PC_ZONE_END(); return; }

	int tx0 = (int)floor((double)dst.x0 / RAST_TILE) * RAST_TILE;
	int ty0 = (int)floor((double)dst.y0 / RAST_TILE) * RAST_TILE;
	int tcols = (dst.x1 - 1 - tx0) / RAST_TILE + 1;
	int trows = (dst.y1 - 1 - ty0) / RAST_TILE + 1;
	int ntiles = tcols * trows;
	int *cnt = xcalloc((size_t)ntiles, sizeof(int));
	for (int t = 0; t < ntris; t++) {
		int ti = order ? order[t] : t;
		const double *p0 = dst_v[tris[ti][0]], *p1 = dst_v[tris[ti][1]], *p2 = dst_v[tris[ti][2]];
		double det = (p1[0] - p0[0]) * (p2[1] - p0[1]) - (p2[0] - p0[0]) * (p1[1] - p0[1]);
		if (fabs(det) < 1e-12) continue;
		int bx0 = imax(dst.x0, (int)floor(fmin(p0[0], fmin(p1[0], p2[0]))));
		int by0 = imax(dst.y0, (int)floor(fmin(p0[1], fmin(p1[1], p2[1]))));
		int bx1 = imin(dst.x1 - 1, (int)ceil(fmax(p0[0], fmax(p1[0], p2[0]))));
		int by1 = imin(dst.y1 - 1, (int)ceil(fmax(p0[1], fmax(p1[1], p2[1]))));
		int c0 = iclamp((bx0 - tx0) / RAST_TILE, 0, tcols - 1), c1 = iclamp((bx1 - tx0) / RAST_TILE, 0, tcols - 1);
		int r0 = iclamp((by0 - ty0) / RAST_TILE, 0, trows - 1), r1 = iclamp((by1 - ty0) / RAST_TILE, 0, trows - 1);
		for (int ry = r0; ry <= r1; ry++)
			for (int cx = c0; cx <= c1; cx++) cnt[ry * tcols + cx]++;
	}
	int *off = xmalloc((size_t)(ntiles + 1) * sizeof(int));
	off[0] = 0;
	for (int i = 0; i < ntiles; i++) off[i + 1] = off[i] + cnt[i];
	int *bin = xmalloc((size_t)imax(off[ntiles], 1) * sizeof(int));
	memset(cnt, 0, (size_t)ntiles * sizeof(int));
	for (int t = 0; t < ntris; t++) {
		int ti = order ? order[t] : t;
		const double *p0 = dst_v[tris[ti][0]], *p1 = dst_v[tris[ti][1]], *p2 = dst_v[tris[ti][2]];
		double det = (p1[0] - p0[0]) * (p2[1] - p0[1]) - (p2[0] - p0[0]) * (p1[1] - p0[1]);
		if (fabs(det) < 1e-12) continue;
		int bx0 = imax(dst.x0, (int)floor(fmin(p0[0], fmin(p1[0], p2[0]))));
		int by0 = imax(dst.y0, (int)floor(fmin(p0[1], fmin(p1[1], p2[1]))));
		int bx1 = imin(dst.x1 - 1, (int)ceil(fmax(p0[0], fmax(p1[0], p2[0]))));
		int by1 = imin(dst.y1 - 1, (int)ceil(fmax(p0[1], fmax(p1[1], p2[1]))));
		int c0 = iclamp((bx0 - tx0) / RAST_TILE, 0, tcols - 1), c1 = iclamp((bx1 - tx0) / RAST_TILE, 0, tcols - 1);
		int r0 = iclamp((by0 - ty0) / RAST_TILE, 0, trows - 1), r1 = iclamp((by1 - ty0) / RAST_TILE, 0, trows - 1);
		for (int ry = r0; ry <= r1; ry++)
			for (int cx = c0; cx <= c1; cx++) bin[off[ry * tcols + cx] + cnt[ry * tcols + cx]++] = t;
	}
	xfree(cnt);
	Rect *trects = xmalloc((size_t)ntiles * sizeof(Rect));
	for (int ry = 0; ry < trows; ry++)
		for (int cx = 0; cx < tcols; cx++)
			trects[ry * tcols + cx] = rect_isect(rect_make(tx0 + cx * RAST_TILE, ty0 + ry * RAST_TILE,
				tx0 + (cx + 1) * RAST_TILE, ty0 + (ry + 1) * RAST_TILE), dst);
	float **tpx = xcalloc((size_t)ntiles, sizeof(float *));
	TileRastJob job = { src, src_rect, dst, tx0, ty0, tcols, trows, off, bin, dst_v, src_v, tris, order, interp, tpx, trects };
	par_for(ntiles, rast_tile_worker, &job);
	for (int i = 0; i < ntiles; i++) {
		if (!tpx[i]) continue;
		surface_write_rgba_region(out, trects[i], tpx[i]);
		xfree(tpx[i]);
	}
	xfree(off); xfree(bin); xfree(trects); xfree(tpx);
	PC_ZONE_END();
}

void puppet_warp_triangles_buf(const float *src, int sw, int sh, double sx0, double sy0,
	float *dst, int dw, int dh, double dx0, double dy0, double scale,
	const double (*dst_v)[2], const double (*src_v)[2], int nverts,
	const int (*tris)[3], const int *order, int ntris) {
	if (!src || !dst || sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return;
	size_t np = (size_t)dw * dh;
	memset(dst, 0, np * 4 * sizeof(float));
	if (ntris <= 0 || nverts <= 0) return;
	double (*last_q)[2] = xmalloc(np * sizeof *last_q);
	uint8_t *has_q = xcalloc(np, 1);
	double inv_sc = 1.0 / fmax(scale, 1e-6);
	for (int t = 0; t < ntris; t++) {
		int ti = order ? order[t] : t;
		const int *tri = tris[ti];
		double p0[2] = { (dst_v[tri[0]][0] - dx0) * inv_sc, (dst_v[tri[0]][1] - dy0) * inv_sc };
		double p1[2] = { (dst_v[tri[1]][0] - dx0) * inv_sc, (dst_v[tri[1]][1] - dy0) * inv_sc };
		double p2[2] = { (dst_v[tri[2]][0] - dx0) * inv_sc, (dst_v[tri[2]][1] - dy0) * inv_sc };
		const double *s0 = src_v[tri[0]], *s1 = src_v[tri[1]], *s2 = src_v[tri[2]];
		double det = (p1[0] - p0[0]) * (p2[1] - p0[1]) - (p2[0] - p0[0]) * (p1[1] - p0[1]);
		if (fabs(det) < 1e-12) continue;
		int bx0 = imax(0, (int)floor(fmin(p0[0], fmin(p1[0], p2[0])) - 0.5));
		int by0 = imax(0, (int)floor(fmin(p0[1], fmin(p1[1], p2[1])) - 0.5));
		int bx1 = imin(dw, (int)ceil(fmax(p0[0], fmax(p1[0], p2[0])) + 0.5));
		int by1 = imin(dh, (int)ceil(fmax(p0[1], fmax(p1[1], p2[1])) + 0.5));
		for (int y = by0; y < by1; y++) {
			double py = (double)y + 0.5;
			for (int x = bx0; x < bx1; x++) {
				double px = (double)x + 0.5;
				double l1 = ((px - p0[0]) * (p2[1] - p0[1]) - (p2[0] - p0[0]) * (py - p0[1])) / det;
				double l2 = ((p1[0] - p0[0]) * (py - p0[1]) - (px - p0[0]) * (p1[1] - p0[1])) / det;
				double l0 = 1.0 - l1 - l2;
				if (l0 < -1e-9 || l1 < -1e-9 || l2 < -1e-9) continue;
				double qx = l0 * s0[0] + l1 * s1[0] + l2 * s2[0];
				double qy = l0 * s0[1] + l1 * s1[1] + l2 * s2[1];
				float pm[4];
				sample_premul_win(src, sw, sh, (qx - sx0) * inv_sc, (qy - sy0) * inv_sc, INTERP_BILINEAR, pm);
				size_t o = (size_t)y * dw + x;
				if (has_q[o] && hypot(last_q[o][0] - qx, last_q[o][1] - qy) > SAME_LAYER) {
					float inv_a = 1.0f - pm[3];
					for (int c = 0; c < 4; c++) dst[o * 4 + c] = pm[c] + dst[o * 4 + c] * inv_a;
				} else {
					memcpy(dst + o * 4, pm, 4 * sizeof(float));
				}
				last_q[o][0] = qx; last_q[o][1] = qy; has_q[o] = 1;
			}
		}
	}
	for (size_t i = 0; i < np; i++) if (has_q[i]) unpremul_px(dst + i * 4, dst + i * 4);
	xfree(last_q); xfree(has_q);
}

bool puppet_render_mask_surface(const Surface *mask, const PuppetMesh *mesh,
	const double (*deformed)[2], const int *order, InterpMode interp, Surface *out) {
	if (!mask || !mesh || !deformed || !out) return false;
	surface_clone(out, mask);
	if (mesh->ntris <= 0 || mesh->nverts <= 0) return true;
	double x0 = 1e300, y0 = 1e300, x1 = -1e300, y1 = -1e300;
	for (int i = 0; i < mesh->nverts; i++) {
		if (!isfinite(mesh->verts[i][0]) || !isfinite(mesh->verts[i][1])) return true;
		if (mesh->verts[i][0] < x0) x0 = mesh->verts[i][0];
		if (mesh->verts[i][1] < y0) y0 = mesh->verts[i][1];
		if (mesh->verts[i][0] > x1) x1 = mesh->verts[i][0];
		if (mesh->verts[i][1] > y1) y1 = mesh->verts[i][1];
	}
	double lim = (double)(1 << 20);
	Rect src_r = rect_make((int)floor(fmax(x0, -lim)) - 1, (int)floor(fmax(y0, -lim)) - 1,
		(int)ceil(fmin(x1, lim)) + 1, (int)ceil(fmin(y1, lim)) + 1);
	if (rect_is_empty(src_r)) return true;
	float def_v = mask->def[0];
	int sw = rect_w(src_r), sh = rect_h(src_r);
	float *mvals = xmalloc((size_t)sw * sh * sizeof(float));
	surface_read_mask_region(mask, src_r, mvals);
	float *rgba = xmalloc((size_t)sw * sh * 4 * sizeof(float));
	for (size_t i = 0; i < (size_t)sw * sh; i++) {
		rgba[i * 4 + 0] = mvals[i]; rgba[i * 4 + 1] = mvals[i];
		rgba[i * 4 + 2] = mvals[i]; rgba[i * 4 + 3] = 1.0f;
	}
	xfree(mvals);
	PixelFormat f32 = { MODE_RGB, SAMPLE_F32, true };
	Surface tmp; surface_init(&tmp, f32, NULL);
	surface_write_rgba_region(&tmp, src_r, rgba);
	xfree(rgba);
	/* Lift undeformed region back to mask default */
	Surface lifted; surface_init(&lifted, f32, NULL);
	puppet_warp_triangles_rgba(&tmp, src_r, mesh->verts, mesh->verts, mesh->nverts,
		mesh->tris, order, mesh->ntris, INTERP_NEAREST, &lifted);
	Rect lb = surface_content_bounds(&lifted);
	if (!rect_is_empty(lb)) {
		size_t n = (size_t)rect_w(lb) * rect_h(lb);
		float *lp = xmalloc(n * 4 * sizeof(float));
		float *up = xmalloc(n * sizeof(float));
		surface_read_rgba_region(&lifted, lb, lp);
		surface_read_mask_region(out, lb, up);
		for (size_t i = 0; i < n; i++) up[i] = def_v * lp[i * 4 + 3] + up[i] * (1.0f - lp[i * 4 + 3]);
		surface_write_mask_region(out, lb, up);
		xfree(lp); xfree(up);
	}
	surface_free(&lifted);
	/* Lay deformed mask over what remains */
	Surface warped; surface_init(&warped, f32, NULL);
	puppet_warp_triangles_rgba(&tmp, src_r, deformed, mesh->verts, mesh->nverts,
		mesh->tris, order, mesh->ntris, interp, &warped);
	Rect wb = surface_content_bounds(&warped);
	if (!rect_is_empty(wb)) {
		size_t n = (size_t)rect_w(wb) * rect_h(wb);
		float *wp = xmalloc(n * 4 * sizeof(float));
		float *up = xmalloc(n * sizeof(float));
		surface_read_rgba_region(&warped, wb, wp);
		surface_read_mask_region(out, wb, up);
		for (size_t i = 0; i < n; i++) up[i] = wp[i * 4 + 0] * wp[i * 4 + 3] + up[i] * (1.0f - wp[i * 4 + 3]);
		surface_write_mask_region(out, wb, up);
		xfree(wp); xfree(up);
	}
	surface_free(&warped);
	surface_free(&tmp);
	return true;
}
