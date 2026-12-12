/* PhotoCraft ARAP Puppet Warp API (puppet.rs:1084-1185) + 4x4 Bezier Mesh Warp. */
#define PC_MEM_TAG MEM_SCRATCH
#include "ops_puppet_int.h"
#include "job.h"
#include "trace/trace.h"
#include <math.h>
#include <string.h>

#define PW_GRID 28

PuppetMesh op_puppet_build_mesh(const Surface *src, Rect bounds, PuppetDensity density, double expansion) {
	return puppet_build_mesh(src, bounds, density, expansion);
}

void op_puppet_mesh_free(PuppetMesh *m) {
	puppet_mesh_free(m);
}

static PuppetMesh mesh_clone(const PuppetMesh *m) {
	PuppetMesh c = { 0 };
	c.nverts = m->nverts; c.ntris = m->ntris; c.spacing = m->spacing;
	if (m->nverts > 0) {
		c.verts = xmalloc((size_t)m->nverts * sizeof *c.verts);
		memcpy(c.verts, m->verts, (size_t)m->nverts * sizeof *c.verts);
	}
	if (m->ntris > 0) {
		c.tris = xmalloc((size_t)m->ntris * sizeof *c.tris);
		memcpy(c.tris, m->tris, (size_t)m->ntris * sizeof *c.tris);
	}
	return c;
}

bool op_puppet_deform(const Surface *src, Rect bounds, const PuppetWarpParams *p, int iterations,
	PuppetMesh *out_mesh, double (**out_v)[2], int **out_order, double *out_energies) {
	if (!src || !p || !out_mesh || !out_v || !out_order) return false;
	PuppetMesh mesh = puppet_build_mesh(src, bounds, p->density, p->expansion);
	int np = p->npins > 0 && p->pins ? p->npins : 0;
	double (*psrc)[2] = np > 0 ? xmalloc((size_t)np * sizeof *psrc) : NULL;
	double (*pdst)[2] = np > 0 ? xmalloc((size_t)np * sizeof *pdst) : NULL;
	bool *frot = np > 0 ? xmalloc((size_t)np * sizeof(bool)) : NULL;
	double *rdeg = np > 0 ? xmalloc((size_t)np * sizeof(double)) : NULL;
	int *depths = np > 0 ? xmalloc((size_t)np * sizeof(int)) : NULL;
	for (int i = 0; i < np; i++) {
		psrc[i][0] = p->pins[i].src_x; psrc[i][1] = p->pins[i].src_y;
		pdst[i][0] = p->pins[i].dst_x; pdst[i][1] = p->pins[i].dst_y;
		frot[i] = p->pins[i].has_rotate;
		rdeg[i] = p->pins[i].rotate_deg;
		depths[i] = p->pins[i].depth;
	}
	PuppetSolver *solver = puppet_solver_new(mesh, psrc, frot, np);
	double (*v)[2] = solver->mesh.nverts > 0 ? xmalloc((size_t)solver->mesh.nverts * sizeof *v) : NULL;
	int *order = solver->mesh.ntris > 0 ? xmalloc((size_t)solver->mesh.ntris * sizeof(int)) : NULL;
	puppet_solver_solve(solver, pdst, frot, rdeg, np, p->mode, iterations, NULL, v, out_energies);
	puppet_solver_draw_order(solver, depths, psrc, np, order);
	*out_mesh = mesh_clone(&solver->mesh);
	*out_v = v;
	*out_order = order;
	puppet_solver_free(solver);
	xfree(psrc); xfree(pdst); xfree(frot); xfree(rdeg); xfree(depths);
	return true;
}

bool op_puppet_warp_with_mesh(const Surface *src, Rect bounds, const PuppetMesh *mesh,
	const double (*deformed)[2], InterpMode interp, Surface *out_px) {
	if (!src || !mesh || !deformed || !out_px || mesh->ntris <= 0 || mesh->nverts <= 0) return false;
	for (int t = 0; t < mesh->ntris; t++)
		for (int k = 0; k < 3; k++)
			if (mesh->tris[t][k] < 0 || mesh->tris[t][k] >= mesh->nverts) return false;
	double x0 = 1e300, y0 = 1e300, x1 = -1e300, y1 = -1e300;
	for (int i = 0; i < mesh->nverts; i++) {
		if (!isfinite(mesh->verts[i][0]) || !isfinite(mesh->verts[i][1]) ||
			!isfinite(deformed[i][0]) || !isfinite(deformed[i][1])) return false;
		if (deformed[i][0] < x0) x0 = deformed[i][0];
		if (deformed[i][1] < y0) y0 = deformed[i][1];
		if (deformed[i][0] > x1) x1 = deformed[i][0];
		if (deformed[i][1] > y1) y1 = deformed[i][1];
	}
	double area = (x1 - x0 + 1.0) * (y1 - y0 + 1.0);
	if (!isfinite(area) || area > PUPPET_MAX_WARP_PIXELS) return false;
	double covered = 0.0;
	for (int t = 0; t < mesh->ntris; t++) {
		double ax = deformed[mesh->tris[t][0]][0], bx = deformed[mesh->tris[t][1]][0], cx = deformed[mesh->tris[t][2]][0];
		double ay = deformed[mesh->tris[t][0]][1], by = deformed[mesh->tris[t][1]][1], cy = deformed[mesh->tris[t][2]][1];
		double sw = fmax(ax, fmax(bx, cx)) - fmin(ax, fmin(bx, cx)) + 1.0;
		double sh = fmax(ay, fmax(by, cy)) - fmin(ay, fmin(by, cy)) + 1.0;
		covered += sw * sh;
	}
	if (covered > PUPPET_MAX_MESH_COVERAGE * area) return false;
	surface_init(out_px, src->fmt, NULL);
	puppet_warp_triangles_rgba(src, bounds, deformed, mesh->verts, mesh->nverts,
		mesh->tris, NULL, mesh->ntris, interp, out_px);
	return true;
}

bool op_puppet_warp_surface(const Surface *src, Rect bounds, const PuppetWarpParams *p, InterpMode interp,
	const Surface *mask, Surface *out_px, Surface *out_mask) {
	if (!src || !p || !out_px) return false;
	PuppetMesh mesh = { 0 };
	double (*v)[2] = NULL;
	int *order = NULL;
	if (!op_puppet_deform(src, bounds, p, PUPPET_ITERATIONS, &mesh, &v, &order, NULL)) return false;
	if (mesh.ntris <= 0) {
		/* #951: empty mesh warps nothing instead of dropping pixels */
		surface_clone(out_px, src);
		if (mask && out_mask) surface_clone(out_mask, mask);
		puppet_mesh_free(&mesh); xfree(v); xfree(order);
		return true;
	}
	double x0 = 1e300, y0 = 1e300, x1 = -1e300, y1 = -1e300;
	for (int i = 0; i < mesh.nverts; i++) {
		if (!isfinite(v[i][0]) || !isfinite(v[i][1])) {
			puppet_mesh_free(&mesh); xfree(v); xfree(order); return false;
		}
		if (v[i][0] < x0) x0 = v[i][0]; if (v[i][1] < y0) y0 = v[i][1];
		if (v[i][0] > x1) x1 = v[i][0]; if (v[i][1] > y1) y1 = v[i][1];
	}
	double area = (x1 - x0 + 1.0) * (y1 - y0 + 1.0);
	if (!isfinite(area) || area > PUPPET_MAX_WARP_PIXELS) {
		puppet_mesh_free(&mesh); xfree(v); xfree(order);
		return false;
	}
	surface_init(out_px, src->fmt, NULL);
	puppet_warp_triangles_rgba(src, bounds, v, mesh.verts, mesh.nverts, mesh.tris, order, mesh.ntris, interp, out_px);
	if (mask && out_mask)
		puppet_render_mask_surface(mask, &mesh, v, order, interp, out_mask);
	puppet_mesh_free(&mesh); xfree(v); xfree(order);
	return true;
}

Rect op_puppet_warp_layer(Document *d, Layer *l, const PuppetWarpParams *p, InterpMode interp) {
	if (!d || !l || !p || l->kind != LAYER_RASTER || !doc_ptr_can(d, l, LOCK_ACT_PAINT))
		return rect_make(0, 0, 0, 0);
	Rect src_b = surface_content_bounds(&l->pixels);
	if (rect_is_empty(src_b)) return rect_make(0, 0, 0, 0);
	/* Translate pins into layer-pixel space if layer has an active offset */
	PuppetPin *lp = p->npins > 0 ? xmalloc((size_t)p->npins * sizeof(PuppetPin)) : NULL;
	for (int i = 0; i < p->npins; i++) {
		lp[i] = p->pins[i];
		lp[i].src_x -= l->ox; lp[i].src_y -= l->oy;
		lp[i].dst_x -= l->ox; lp[i].dst_y -= l->oy;
	}
	PuppetWarpParams wp = *p;
	wp.pins = lp;
	Surface out_px = { 0 }, out_mask = { 0 };
	bool ok = op_puppet_warp_surface(&l->pixels, src_b, &wp, interp,
		l->has_mask ? &l->mask : NULL, &out_px, l->has_mask ? &out_mask : NULL);
	xfree(lp);
	if (!ok) return rect_make(0, 0, 0, 0);
	Rect dst_b = surface_content_bounds(&out_px);
	surface_free(&l->pixels);
	l->pixels = out_px;
	if (l->has_mask) { surface_free(&l->mask); l->mask = out_mask; }
	Rect dirty = rect_union(rect_make(src_b.x0 + l->ox, src_b.y0 + l->oy, src_b.x1 + l->ox, src_b.y1 + l->oy),
		rect_make(dst_b.x0 + l->ox, dst_b.y0 + l->oy, dst_b.x1 + l->ox, dst_b.y1 + l->oy));
	return rect_isect(dirty, doc_bounds(d));
}

/* ---------------- Interactive PuppetSession ---------------- */

struct PuppetSession {
	PuppetMesh base_mesh;
	PuppetSolver *solver;
	double (*pin_src)[2];
	bool *pin_frot;
	int npins;
	double (*deformed)[2];
	int *order;
	bool has_deformed;
};

PuppetSession *op_puppet_session_new(const Surface *src, Rect bounds, PuppetDensity density, double expansion) {
	if (!src || rect_is_empty(bounds)) return NULL;
	PuppetSession *ps = xcalloc(1, sizeof *ps);
	ps->base_mesh = puppet_build_mesh(src, bounds, density, expansion);
	if (ps->base_mesh.nverts > 0) {
		ps->deformed = xmalloc((size_t)ps->base_mesh.nverts * sizeof *ps->deformed);
		memcpy(ps->deformed, ps->base_mesh.verts, (size_t)ps->base_mesh.nverts * sizeof *ps->deformed);
	}
	if (ps->base_mesh.ntris > 0) {
		ps->order = xmalloc((size_t)ps->base_mesh.ntris * sizeof(int));
		for (int i = 0; i < ps->base_mesh.ntris; i++) ps->order[i] = i;
	}
	return ps;
}

void op_puppet_session_free(PuppetSession *ps) {
	if (!ps) return;
	puppet_mesh_free(&ps->base_mesh);
	puppet_solver_free(ps->solver);
	xfree(ps->pin_src); xfree(ps->pin_frot);
	xfree(ps->deformed); xfree(ps->order);
	xfree(ps);
}

const PuppetMesh *op_puppet_session_mesh(const PuppetSession *ps) { return ps ? &ps->base_mesh : NULL; }
const double (*op_puppet_session_deformed(const PuppetSession *ps))[2] { return ps ? ps->deformed : NULL; }
const int *op_puppet_session_order(const PuppetSession *ps) { return ps ? ps->order : NULL; }

bool op_puppet_session_solve(PuppetSession *ps, const PuppetPin *pins, int npins, PuppetMode mode, int iterations) {
	if (!ps || ps->base_mesh.nverts <= 0) return false;
	if (npins <= 0 || !pins) {
		memcpy(ps->deformed, ps->base_mesh.verts, (size_t)ps->base_mesh.nverts * sizeof *ps->deformed);
		for (int i = 0; i < ps->base_mesh.ntris; i++) ps->order[i] = i;
		ps->has_deformed = false;
		return true;
	}
	bool need_rebuild = (!ps->solver || ps->npins != npins);
	for (int i = 0; !need_rebuild && i < npins; i++) {
		if (fabs(ps->pin_src[i][0] - pins[i].src_x) > 1e-6 ||
			fabs(ps->pin_src[i][1] - pins[i].src_y) > 1e-6 ||
			ps->pin_frot[i] != pins[i].has_rotate) need_rebuild = true;
	}
	if (need_rebuild) {
		puppet_solver_free(ps->solver);
		xfree(ps->pin_src); xfree(ps->pin_frot);
		ps->pin_src = xmalloc((size_t)npins * sizeof *ps->pin_src);
		ps->pin_frot = xmalloc((size_t)npins * sizeof(bool));
		ps->npins = npins;
		for (int i = 0; i < npins; i++) {
			ps->pin_src[i][0] = pins[i].src_x; ps->pin_src[i][1] = pins[i].src_y;
			ps->pin_frot[i] = pins[i].has_rotate;
		}
		ps->solver = puppet_solver_new(mesh_clone(&ps->base_mesh), ps->pin_src, ps->pin_frot, npins);
		ps->has_deformed = false;
	}
	double (*pdst)[2] = xmalloc((size_t)npins * sizeof *pdst);
	double *rdeg = xmalloc((size_t)npins * sizeof(double));
	int *depths = xmalloc((size_t)npins * sizeof(int));
	for (int i = 0; i < npins; i++) {
		pdst[i][0] = pins[i].dst_x; pdst[i][1] = pins[i].dst_y;
		rdeg[i] = pins[i].rotate_deg;
		depths[i] = pins[i].depth;
	}
	puppet_solver_solve(ps->solver, pdst, ps->pin_frot, rdeg, npins, mode, iterations,
		ps->has_deformed ? ps->deformed : NULL, ps->deformed, NULL);
	puppet_solver_draw_order(ps->solver, depths, ps->pin_src, npins, ps->order);
	ps->has_deformed = true;
	xfree(pdst); xfree(rdeg); xfree(depths);
	return true;
}

void op_puppet_session_preview(const PuppetSession *ps, const float *src, int sw, int sh, double sx0, double sy0,
	float *dst, int dw, int dh, double dx0, double dy0, double scale) {
	if (!ps || ps->base_mesh.ntris <= 0 || !ps->deformed) return;
	puppet_warp_triangles_buf(src, sw, sh, sx0, sy0, dst, dw, dh, dx0, dy0, scale,
		ps->deformed, ps->base_mesh.verts, ps->base_mesh.nverts,
		ps->base_mesh.tris, ps->order, ps->base_mesh.ntris);
}

/* ---------------- 4x4 Bezier Mesh Warp ---------------- */

static void sample_bilinear_f32(const float *src, int w, int h, float fx, float fy, float out[4]) {
	if (fx < -0.5f || fy < -0.5f || fx > (float)w - 0.5f || fy > (float)h - 0.5f) {
		out[0] = out[1] = out[2] = out[3] = 0.0f;
		return;
	}
	int x0 = (int)floorf(fx), y0 = (int)floorf(fy);
	float tx = fx - (float)x0, ty = fy - (float)y0;
	int ix0 = iclamp(x0, 0, w - 1), ix1 = iclamp(x0 + 1, 0, w - 1);
	int iy0 = iclamp(y0, 0, h - 1), iy1 = iclamp(y0 + 1, 0, h - 1);
	const float *p00 = src + ((size_t)iy0 * w + ix0) * 4, *p10 = src + ((size_t)iy0 * w + ix1) * 4;
	const float *p01 = src + ((size_t)iy1 * w + ix0) * 4, *p11 = src + ((size_t)iy1 * w + ix1) * 4;
	float w00 = (1.0f - tx) * (1.0f - ty), w10 = tx * (1.0f - ty), w01 = (1.0f - tx) * ty, w11 = tx * ty;
	for (int c = 0; c < 4; c++) out[c] = p00[c] * w00 + p10[c] * w10 + p01[c] * w01 + p11[c] * w11;
}

typedef struct {
	const float *src; int sw, sh; float sx0, sy0;
	float *dst; int dw, dh; float dx0, dy0, scale;
	const float *gx, *gy; int gw, gh;
} GridWarpJob;

static void grid_warp_row(void *ctx, int y) {
	const GridWarpJob *j = ctx;
	float fv = j->dh > 1 ? (float)y / (float)(j->dh - 1) * (float)(j->gh - 1) : 0.0f;
	int gy0 = iclamp((int)fv, 0, j->gh - 2); float tv = fv - (float)gy0;
	for (int x = 0; x < j->dw; x++) {
		float fu = j->dw > 1 ? (float)x / (float)(j->dw - 1) * (float)(j->gw - 1) : 0.0f;
		int gx0 = iclamp((int)fu, 0, j->gw - 2); float tu = fu - (float)gx0;
		int i00 = gy0 * j->gw + gx0, i10 = i00 + 1, i01 = i00 + j->gw, i11 = i01 + 1;
		float w00 = (1.0f - tu) * (1.0f - tv), w10 = tu * (1.0f - tv), w01 = (1.0f - tu) * tv, w11 = tu * tv;
		float wx = j->gx[i00] * w00 + j->gx[i10] * w10 + j->gx[i01] * w01 + j->gx[i11] * w11;
		float wy = j->gy[i00] * w00 + j->gy[i10] * w10 + j->gy[i01] * w01 + j->gy[i11] * w11;
		sample_bilinear_f32(j->src, j->sw, j->sh, (wx - j->sx0) / j->scale - 0.5f, (wy - j->sy0) / j->scale - 0.5f,
			j->dst + ((size_t)y * j->dw + x) * 4);
	}
}

static void bern3(float t, float b[4], float db[4]) {
	float it = 1.0f - t;
	b[0] = it * it * it; b[1] = 3.0f * t * it * it; b[2] = 3.0f * t * t * it; b[3] = t * t * t;
	if (db) {
		db[0] = -3.0f * it * it; db[1] = 3.0f * it * it - 6.0f * t * it;
		db[2] = 6.0f * t * it - 3.0f * t * t; db[3] = 3.0f * t * t;
	}
}

void op_mesh_warp_eval(const float cp[16][2], float u, float v, float *ox, float *oy) {
	float bu[4], bv[4], x = 0.0f, y = 0.0f;
	bern3(u, bu, NULL); bern3(v, bv, NULL);
	for (int j = 0; j < 4; j++)
		for (int i = 0; i < 4; i++) { float wt = bu[i] * bv[j]; x += cp[j * 4 + i][0] * wt; y += cp[j * 4 + i][1] * wt; }
	*ox = x; *oy = y;
}

void op_mesh_warp_preset_grid(WarpKind kind, float bend, float h_dist, float v_dist, Rect box, float cp[16][2]) {
	float w = (float)imax(rect_w(box), 1), h = (float)imax(rect_h(box), 1);
	for (int j = 0; j < 4; j++) {
		float v = (float)j / 3.0f;
		for (int i = 0; i < 4; i++) {
			float u = (float)i / 3.0f, ou = u * 2.0f - 1.0f, ov = v * 2.0f - 1.0f;
			if (kind != WARP_NONE) ops_warp_eval_preset(kind, bend, h_dist, v_dist, ou, ov, &ou, &ov);
			cp[j * 4 + i][0] = box.x0 + (ou * 0.5f + 0.5f) * w;
			cp[j * 4 + i][1] = box.y0 + (ov * 0.5f + 0.5f) * h;
		}
	}
}

static bool mesh_invert(const float cp[16][2], float tx, float ty, float *ou, float *ov) {
	float best_u = 0.5f, best_v = 0.5f, best_d = 1e30f;
	for (int j = 0; j <= 8; j++) {
		float v = (float)j / 8.0f;
		for (int i = 0; i <= 8; i++) {
			float u = (float)i / 8.0f, px, py;
			op_mesh_warp_eval(cp, u, v, &px, &py);
			float d = (px - tx) * (px - tx) + (py - ty) * (py - ty);
			if (d < best_d) { best_d = d; best_u = u; best_v = v; }
		}
	}
	float u = best_u, v = best_v;
	for (int it = 0; it < 10; it++) {
		float bu[4], bv[4], dbu[4], dbv[4], px = 0, py = 0, xu = 0, yu = 0, xv = 0, yv = 0;
		bern3(u, bu, dbu); bern3(v, bv, dbv);
		for (int j = 0; j < 4; j++)
			for (int i = 0; i < 4; i++) {
				float cx = cp[j * 4 + i][0], cy = cp[j * 4 + i][1];
				px += cx * bu[i] * bv[j]; py += cy * bu[i] * bv[j];
				xu += cx * dbu[i] * bv[j]; yu += cy * dbu[i] * bv[j];
				xv += cx * bu[i] * dbv[j]; yv += cy * bu[i] * dbv[j];
			}
		float ex = px - tx, ey = py - ty, det = xu * yv - xv * yu;
		if (ex * ex + ey * ey < 1e-4f || fabsf(det) < 1e-7f) break;
		u = fclamp(u - (ex * yv - ey * xv) / det, -0.25f, 1.25f);
		v = fclamp(v - (xu * ey - yu * ex) / det, -0.25f, 1.25f);
	}
	*ou = u; *ov = v;
	return u >= -0.005f && u <= 1.005f && v >= -0.005f && v <= 1.005f;
}

void op_mesh_warp_buf(const float *src, int sw, int sh, float sx0, float sy0,
	float *dst, int dw, int dh, float dx0, float dy0, float scale, const float cp[16][2]) {
	if (!src || !dst || sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0 || !cp) return;
	PC_ZONE_BEGIN("op.mesh_warp", CAT_CPU);
	int gw = PW_GRID, gh = PW_GRID;
	float gx[PW_GRID * PW_GRID], gy[PW_GRID * PW_GRID], box_w = (float)sw * scale, box_h = (float)sh * scale;
	for (int j = 0; j < gh; j++) {
		float wy = dy0 + ((float)j / (float)(gh - 1)) * (float)(dh - 1) * scale + 0.5f * scale;
		for (int i = 0; i < gw; i++) {
			float wx = dx0 + ((float)i / (float)(gw - 1)) * (float)(dw - 1) * scale + 0.5f * scale, u, v;
			mesh_invert(cp, wx, wy, &u, &v);
			gx[j * gw + i] = sx0 + u * box_w; gy[j * gw + i] = sy0 + v * box_h;
		}
	}
	GridWarpJob job = { src, sw, sh, sx0, sy0, dst, dw, dh, dx0, dy0, scale, gx, gy, gw, gh };
	par_for(dh, grid_warp_row, &job);
	PC_ZONE_END();
}

Rect op_mesh_warp_layer(Document *d, Layer *l, const float cp[16][2]) {
	if (!d || !l || !cp || l->kind != LAYER_RASTER || !doc_ptr_can(d, l, LOCK_ACT_PAINT))
		return rect_make(0, 0, 0, 0);
	Rect src_r = surface_content_bounds(&l->pixels);
	if (rect_is_empty(src_r)) src_r = doc_bounds(d);
	else src_r = rect_isect(rect_make(src_r.x0 + l->ox, src_r.y0 + l->oy, src_r.x1 + l->ox, src_r.y1 + l->oy), doc_bounds(d));
	if (rect_is_empty(src_r)) return rect_make(0, 0, 0, 0);
	float minx = cp[0][0], maxx = cp[0][0], miny = cp[0][1], maxy = cp[0][1];
	for (int k = 1; k < 16; k++) {
		minx = fminf(minx, cp[k][0]); maxx = fmaxf(maxx, cp[k][0]);
		miny = fminf(miny, cp[k][1]); maxy = fmaxf(maxy, cp[k][1]);
	}
	Rect dst_r = rect_isect(rect_make((int)floorf(minx) - 2, (int)floorf(miny) - 2,
		(int)ceilf(maxx) + 2, (int)ceilf(maxy) + 2), doc_bounds(d));
	if (rect_is_empty(dst_r)) return rect_make(0, 0, 0, 0);
	int sw = rect_w(src_r), sh = rect_h(src_r), dw = rect_w(dst_r), dh = rect_h(dst_r);
	float *sbuf = xmalloc((size_t)sw * sh * 4 * sizeof(float));
	float *dbuf = xmalloc((size_t)dw * dh * 4 * sizeof(float));
	surface_read_rgba_region(&l->pixels, rect_make(src_r.x0 - l->ox, src_r.y0 - l->oy, src_r.x1 - l->ox, src_r.y1 - l->oy), sbuf);
	op_mesh_warp_buf(sbuf, sw, sh, (float)src_r.x0, (float)src_r.y0, dbuf, dw, dh, (float)dst_r.x0, (float)dst_r.y0, 1.0f, cp);
	Rect dirty = rect_union(src_r, dst_r);
	surface_clear(&l->pixels);
	surface_write_rgba_region(&l->pixels, rect_make(dst_r.x0 - l->ox, dst_r.y0 - l->oy, dst_r.x1 - l->ox, dst_r.y1 - l->oy), dbuf);
	xfree(sbuf); xfree(dbuf);
	return dirty;
}
