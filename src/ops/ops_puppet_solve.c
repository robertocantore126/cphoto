/* PhotoCraft ARAP Puppet Warp solver: CSR, Jacobi-PCG, Banded Cholesky (photo_util.rs), and
 * PuppetSolver (puppet.rs:750-1082). */
#define PC_MEM_TAG MEM_SCRATCH
#include "ops_puppet_int.h"
#include "trace/trace.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static double dist2(const double a[2], const double b[2]) {
	double dx = a[0] - b[0], dy = a[1] - b[1];
	return dx * dx + dy * dy;
}

/* ---------------- CSR + Jacobi-PCG (photo_util.rs:66-152) ---------------- */

typedef struct { int r, c; double v; } Triplet;

static int cmp_triplet(const void *pa, const void *pb) {
	const Triplet *a = pa, *b = pb;
	if (a->r != b->r) return a->r < b->r ? -1 : 1;
	return a->c < b->c ? -1 : (a->c > b->c ? 1 : 0);
}

static PuppetCsr csr_from_triplets(int n, Triplet *t, int nt) {
	PuppetCsr m = { 0 };
	m.n = n;
	m.rows = xcalloc((size_t)(n + 1), sizeof(int));
	m.diag = xmalloc((size_t)imax(n, 1) * sizeof(double));
	for (int i = 0; i < n; i++) m.diag[i] = 1.0;
	if (nt <= 0 || n <= 0) return m;
	qsort(t, (size_t)nt, sizeof(Triplet), cmp_triplet);
	m.cols = xmalloc((size_t)nt * sizeof(int));
	m.vals = xmalloc((size_t)nt * sizeof(double));
	int nnz = 0, lr = -1, lc = -1;
	for (int k = 0; k < nt; k++) {
		if (t[k].r == lr && t[k].c == lc) {
			m.vals[nnz - 1] += t[k].v;
			continue;
		}
		lr = t[k].r; lc = t[k].c;
		m.cols[nnz] = lc;
		m.vals[nnz] = t[k].v;
		nnz++;
		m.rows[lr + 1] = nnz;
	}
	m.nnz = nnz;
	for (int i = 0; i < n; i++)
		if (m.rows[i + 1] < m.rows[i]) m.rows[i + 1] = m.rows[i];
	for (int i = 0; i < n; i++) {
		for (int k = m.rows[i]; k < m.rows[i + 1]; k++) {
			if (m.cols[k] == i && m.vals[k] > 0.0) m.diag[i] = m.vals[k];
		}
	}
	return m;
}

static void csr_free(PuppetCsr *m) {
	xfree(m->rows); xfree(m->cols); xfree(m->vals); xfree(m->diag);
	memset(m, 0, sizeof *m);
}

static void csr_mul(const PuppetCsr *m, const double *x, double *out) {
	for (int i = 0; i < m->n; i++) {
		double s = 0.0;
		for (int k = m->rows[i]; k < m->rows[i + 1]; k++) s += m->vals[k] * x[m->cols[k]];
		out[i] = s;
	}
}

static void csr_solve_cg(const PuppetCsr *m, const double *b, double *x) {
	int n = m->n;
	if (n <= 0) return;
	double *r = xmalloc((size_t)n * sizeof(double));
	double *z = xmalloc((size_t)n * sizeof(double));
	double *p = xmalloc((size_t)n * sizeof(double));
	double *ap = xmalloc((size_t)n * sizeof(double));
	csr_mul(m, x, r);
	double bn2 = 0.0, rz = 0.0;
	for (int i = 0; i < n; i++) {
		r[i] = b[i] - r[i];
		bn2 += b[i] * b[i];
		z[i] = r[i] / m->diag[i];
		p[i] = z[i];
		rz += r[i] * z[i];
	}
	double stop = 1e-12 * fmax(sqrt(bn2), 1e-30);
	int max_it = iclamp(4 * n, 50, 2000);
	for (int it = 0; it < max_it; it++) {
		double r2 = 0.0;
		for (int i = 0; i < n; i++) r2 += r[i] * r[i];
		if (sqrt(r2) <= stop) break;
		csr_mul(m, p, ap);
		double pap = 0.0;
		for (int i = 0; i < n; i++) pap += p[i] * ap[i];
		if (fabs(pap) < 1e-300) break;
		double alpha = rz / pap;
		double rz2 = 0.0;
		for (int i = 0; i < n; i++) {
			x[i] += alpha * p[i];
			r[i] -= alpha * ap[i];
			z[i] = r[i] / m->diag[i];
			rz2 += r[i] * z[i];
		}
		double beta = rz2 / rz;
		rz = rz2;
		for (int i = 0; i < n; i++) p[i] = z[i] + beta * p[i];
	}
	xfree(r); xfree(z); xfree(p); xfree(ap);
}

/* ---------------- Banded Cholesky (photo_util.rs:157-227) ---------------- */

static PuppetBandChol *band_chol_new(const PuppetCsr *a) {
	int n = a->n;
	if (n <= 0) return NULL;
	int p = 0;
	for (int i = 0; i < n; i++) {
		for (int k = a->rows[i]; k < a->rows[i + 1]; k++) {
			int d = abs(i - a->cols[k]);
			if (d > p) p = d;
		}
	}
	if ((uint64_t)n * (uint64_t)(p + 1) > 40000000ULL) return NULL;
	size_t w = (size_t)(p + 1);
	double *l = xcalloc((size_t)n * w, sizeof(double));
	for (int i = 0; i < n; i++) {
		for (int k = a->rows[i]; k < a->rows[i + 1]; k++) {
			int j = a->cols[k];
			if (j <= i) l[(size_t)i * w + (size_t)(j + p - i)] = a->vals[k];
		}
	}
	for (int i = 0; i < n; i++) {
		int lo = i > p ? i - p : 0;
		for (int j = lo; j <= i; j++) {
			int jlo = j > p ? j - p : 0;
			if (jlo < lo) jlo = lo;
			double s = l[(size_t)i * w + (size_t)(j + p - i)];
			for (int k = jlo; k < j; k++)
				s -= l[(size_t)i * w + (size_t)(k + p - i)] * l[(size_t)j * w + (size_t)(k + p - j)];
			if (i == j) {
				if (!(s > 0.0) || !isfinite(s)) { xfree(l); return NULL; }
				l[(size_t)i * w + (size_t)p] = sqrt(s);
			} else {
				l[(size_t)i * w + (size_t)(j + p - i)] = s / l[(size_t)j * w + (size_t)p];
			}
		}
	}
	PuppetBandChol *bc = xmalloc(sizeof *bc);
	bc->n = n; bc->p = p; bc->l = l;
	return bc;
}

static void band_chol_solve(const PuppetBandChol *bc, const double *b, double *x) {
	int n = bc->n, p = bc->p;
	size_t w = (size_t)(p + 1);
	double *y = xmalloc((size_t)n * sizeof(double));
	memcpy(y, b, (size_t)n * sizeof(double));
	for (int i = 0; i < n; i++) {
		double s = y[i];
		int lo = i > p ? i - p : 0;
		for (int k = lo; k < i; k++) s -= bc->l[(size_t)i * w + (size_t)(k + p - i)] * y[k];
		y[i] = s / bc->l[(size_t)i * w + (size_t)p];
	}
	for (int i = n - 1; i >= 0; i--) {
		double s = y[i];
		int hi = imin(i + p + 1, n);
		for (int k = i + 1; k < hi; k++) s -= bc->l[(size_t)k * w + (size_t)(i + p - k)] * x[k];
		x[i] = s / bc->l[(size_t)i * w + (size_t)p];
	}
	xfree(y);
}

/* ---------------- PuppetSolver (puppet.rs:770-1082) ---------------- */

static double cot_angle(const double a[2], const double b[2], const double c[2]) {
	double ux = b[0] - a[0], uy = b[1] - a[1], vx = c[0] - a[0], vy = c[1] - a[1];
	double cross = fabs(ux * vy - uy * vx);
	return cross < 1e-12 ? 0.0 : (ux * vx + uy * vy) / cross;
}

static PuppetBound locate_pin(const PuppetMesh *m, const double p[2]) {
	for (int t = 0; t < m->ntris; t++) {
		const int *ti = m->tris[t];
		const double *a = m->verts[ti[0]], *b = m->verts[ti[1]], *c = m->verts[ti[2]];
		double det = (b[0] - a[0]) * (c[1] - a[1]) - (c[0] - a[0]) * (b[1] - a[1]);
		if (fabs(det) < 1e-12) continue;
		double l1 = ((p[0] - a[0]) * (c[1] - a[1]) - (c[0] - a[0]) * (p[1] - a[1])) / det;
		double l2 = ((b[0] - a[0]) * (p[1] - a[1]) - (p[0] - a[0]) * (b[1] - a[1])) / det;
		double l0 = 1.0 - l1 - l2;
		if (l0 >= -1e-9 && l1 >= -1e-9 && l2 >= -1e-9)
			return (PuppetBound){ { ti[0], ti[1], ti[2] }, { l0, l1, l2 } };
	}
	int best = 0;
	double best_d = 1e300;
	for (int i = 0; i < m->nverts; i++) {
		double d = dist2(m->verts[i], p);
		if (d < best_d) { best_d = d; best = i; }
	}
	return (PuppetBound){ { best, best, best }, { 1.0, 0.0, 0.0 } };
}

static int uf_find(int *p, int i) {
	while (p[i] != i) { p[i] = p[p[i]]; i = p[i]; }
	return i;
}

PuppetSolver *puppet_solver_new(PuppetMesh mesh, const double (*pin_src)[2], const bool *fixed_rot, int npins) {
	PC_ZONE_BEGIN("puppet.solver_new", CAT_CPU);
	PuppetSolver *s = xcalloc(1, sizeof *s);
	s->mesh = mesh;
	int nv = mesh.nverts, nt = mesh.ntris;
	if (nt > 0) {
		s->w = xmalloc((size_t)nt * sizeof *s->w);
		for (int t = 0; t < nt; t++) {
			const double *a = mesh.verts[mesh.tris[t][0]];
			const double *b = mesh.verts[mesh.tris[t][1]];
			const double *c = mesh.verts[mesh.tris[t][2]];
			s->w[t][0] = 0.5 * cot_angle(a, b, c);
			s->w[t][1] = 0.5 * cot_angle(b, c, a);
			s->w[t][2] = 0.5 * cot_angle(c, a, b);
		}
	}
	if (nv > 0 && npins > 0) {
		s->nbound = npins;
		s->bound = xmalloc((size_t)npins * sizeof(PuppetBound));
		for (int i = 0; i < npins; i++) s->bound[i] = locate_pin(&mesh, pin_src[i]);
	}
	int *parent = xmalloc((size_t)imax(nv, 1) * sizeof(int));
	bool *pinned_root = xcalloc((size_t)imax(nv, 1), sizeof(bool));
	s->anchored = xcalloc((size_t)imax(nv, 1), sizeof(bool));
	for (int i = 0; i < nv; i++) parent[i] = i;
	for (int t = 0; t < nt; t++) {
		for (int k = 1; k < 3; k++) {
			int a = uf_find(parent, mesh.tris[t][0]), b = uf_find(parent, mesh.tris[t][k]);
			if (a != b) parent[a] = b;
		}
	}
	for (int i = 0; i < s->nbound; i++)
		for (int k = 0; k < 3; k++) pinned_root[uf_find(parent, s->bound[i].verts[k])] = true;
	for (int v = 0; v < nv; v++) s->anchored[v] = !pinned_root[uf_find(parent, v)];
	xfree(parent); xfree(pinned_root);

	if (s->nbound > 0) {
		s->pin_tris = xcalloc((size_t)s->nbound, sizeof(int *));
		s->pin_ntris = xcalloc((size_t)s->nbound, sizeof(int));
		for (int k = 0; k < s->nbound; k++) {
			if (!fixed_rot || !fixed_rot[k]) continue;
			int v = s->bound[k].verts[0];
			double bd = dist2(mesh.verts[v], pin_src[k]);
			for (int j = 1; j < 3; j++) {
				double d = dist2(mesh.verts[s->bound[k].verts[j]], pin_src[k]);
				if (d < bd) { bd = d; v = s->bound[k].verts[j]; }
			}
			int cnt = 0;
			for (int t = 0; t < nt; t++)
				if (mesh.tris[t][0] == v || mesh.tris[t][1] == v || mesh.tris[t][2] == v) cnt++;
			if (cnt > 0) {
				s->pin_tris[k] = xmalloc((size_t)cnt * sizeof(int));
				int idx = 0;
				for (int t = 0; t < nt; t++)
					if (mesh.tris[t][0] == v || mesh.tris[t][1] == v || mesh.tris[t][2] == v) s->pin_tris[k][idx++] = t;
				s->pin_ntris[k] = cnt;
			}
		}
	}
	size_t tcap = (size_t)nt * 12 + (size_t)s->nbound * 9 + (size_t)nv + 16;
	Triplet *trip = xmalloc(tcap * sizeof(Triplet));
	int ntrip = 0;
	double diag_sum = 0.0;
	for (int t = 0; t < nt; t++) {
		for (int k = 0; k < 3; k++) {
			int i = mesh.tris[t][(k + 1) % 3], j = mesh.tris[t][(k + 2) % 3];
			double wk = s->w[t][k];
			trip[ntrip++] = (Triplet){ i, i, wk };
			trip[ntrip++] = (Triplet){ j, j, wk };
			trip[ntrip++] = (Triplet){ i, j, -wk };
			trip[ntrip++] = (Triplet){ j, i, -wk };
			diag_sum += 2.0 * wk;
		}
	}
	s->pin_weight = 1e4 * fmax(diag_sum / (double)imax(nv, 1), 1.0);
	for (int b = 0; b < s->nbound; b++) {
		for (int a = 0; a < 3; a++)
			for (int c = 0; c < 3; c++)
				trip[ntrip++] = (Triplet){ s->bound[b].verts[a], s->bound[b].verts[c],
					s->pin_weight * s->bound[b].bary[a] * s->bound[b].bary[c] };
	}
	for (int v = 0; v < nv; v++)
		if (s->anchored[v]) trip[ntrip++] = (Triplet){ v, v, s->pin_weight };
	s->matrix = csr_from_triplets(nv, trip, ntrip);
	xfree(trip);
	s->chol = band_chol_new(&s->matrix);
	PC_ZONE_END();
	return s;
}

void puppet_solver_free(PuppetSolver *s) {
	if (!s) return;
	puppet_mesh_free(&s->mesh);
	xfree(s->w);
	xfree(s->bound);
	if (s->pin_tris) {
		for (int i = 0; i < s->nbound; i++) xfree(s->pin_tris[i]);
		xfree(s->pin_tris);
	}
	xfree(s->pin_ntris);
	xfree(s->anchored);
	csr_free(&s->matrix);
	if (s->chol) { xfree(s->chol->l); xfree(s->chol); }
	xfree(s);
}

static void solver_local(const PuppetSolver *s, const double (*v)[2], PuppetMode mode,
	const bool *has_rot, const double *rot_deg, int npins, double (*rots)[4]) {
	const double (*x)[2] = s->mesh.verts;
	int nt = s->mesh.ntris;
	for (int t = 0; t < nt; t++) {
		double S[4] = { 0, 0, 0, 0 }, norm = 0.0;
		for (int k = 0; k < 3; k++) {
			int i = s->mesh.tris[t][(k + 1) % 3], j = s->mesh.tris[t][(k + 2) % 3];
			double dx = v[i][0] - v[j][0], dy = v[i][1] - v[j][1];
			double ex = x[i][0] - x[j][0], ey = x[i][1] - x[j][1];
			double wk = s->w[t][k];
			S[0] += wk * dx * ex; S[1] += wk * dx * ey;
			S[2] += wk * dy * ex; S[3] += wk * dy * ey;
			norm += wk * (ex * ex + ey * ey);
		}
		double c = S[0] + S[3], sn = S[2] - S[1];
		double th = atan2(sn, c);
		double sc = 1.0;
		if (mode == PUPPET_NORMAL) sc = sqrt(hypot(c, sn) / fmax(norm, 1e-12));
		else if (mode == PUPPET_DISTORT) sc = hypot(c, sn) / fmax(norm, 1e-12);
		if (!isfinite(sc) || sc <= 0.0) sc = 1.0;
		double sth = sin(th), cth = cos(th);
		rots[t][0] = sc * cth; rots[t][1] = -sc * sth;
		rots[t][2] = sc * sth; rots[t][3] = sc * cth;
	}
	int nb = imin(s->nbound, npins);
	for (int k = 0; k < nb; k++) {
		if (has_rot && has_rot[k] && s->pin_ntris[k] > 0) {
			double rad = rot_deg[k] * (M_PI / 180.0);
			double sn = sin(rad), cs = cos(rad);
			for (int j = 0; j < s->pin_ntris[k]; j++) {
				int ti = s->pin_tris[k][j];
				rots[ti][0] = cs; rots[ti][1] = -sn; rots[ti][2] = sn; rots[ti][3] = cs;
			}
		}
	}
}

static void solver_global(const PuppetSolver *s, const double (*rots)[4], const double (*pin_dst)[2],
	int npins, double (*v)[2]) {
	int nv = s->mesh.nverts, nt = s->mesh.ntris;
	const double (*x)[2] = s->mesh.verts;
	double *bx = xcalloc((size_t)nv, sizeof(double));
	double *by = xcalloc((size_t)nv, sizeof(double));
	for (int t = 0; t < nt; t++) {
		const double *r = rots[t];
		for (int k = 0; k < 3; k++) {
			int i = s->mesh.tris[t][(k + 1) % 3], j = s->mesh.tris[t][(k + 2) % 3];
			double ex = x[i][0] - x[j][0], ey = x[i][1] - x[j][1];
			double rex = r[0] * ex + r[1] * ey, rey = r[2] * ex + r[3] * ey;
			double wk = s->w[t][k];
			bx[i] += wk * rex; by[i] += wk * rey;
			bx[j] -= wk * rex; by[j] -= wk * rey;
		}
	}
	int nb = imin(s->nbound, npins);
	for (int b = 0; b < nb; b++) {
		for (int k = 0; k < 3; k++) {
			bx[s->bound[b].verts[k]] += s->pin_weight * s->bound[b].bary[k] * pin_dst[b][0];
			by[s->bound[b].verts[k]] += s->pin_weight * s->bound[b].bary[k] * pin_dst[b][1];
		}
	}
	for (int i = 0; i < nv; i++) {
		if (s->anchored[i]) {
			bx[i] += s->pin_weight * x[i][0];
			by[i] += s->pin_weight * x[i][1];
		}
	}
	double *sx = xmalloc((size_t)nv * sizeof(double));
	double *sy = xmalloc((size_t)nv * sizeof(double));
	for (int i = 0; i < nv; i++) { sx[i] = v[i][0]; sy[i] = v[i][1]; }
	if (s->chol) {
		band_chol_solve(s->chol, bx, sx);
		band_chol_solve(s->chol, by, sy);
	} else {
		csr_solve_cg(&s->matrix, bx, sx);
		csr_solve_cg(&s->matrix, by, sy);
	}
	for (int i = 0; i < nv; i++) { v[i][0] = sx[i]; v[i][1] = sy[i]; }
	xfree(bx); xfree(by); xfree(sx); xfree(sy);
}

static double solver_energy_with(const PuppetSolver *s, const double (*v)[2], const double (*rots)[4],
	const double (*pin_dst)[2], int npins) {
	const double (*x)[2] = s->mesh.verts;
	double e = 0.0;
	for (int t = 0; t < s->mesh.ntris; t++) {
		const double *r = rots[t];
		for (int k = 0; k < 3; k++) {
			int i = s->mesh.tris[t][(k + 1) % 3], j = s->mesh.tris[t][(k + 2) % 3];
			double dx = v[i][0] - v[j][0], dy = v[i][1] - v[j][1];
			double ex = x[i][0] - x[j][0], ey = x[i][1] - x[j][1];
			double rex = r[0] * ex + r[1] * ey, rey = r[2] * ex + r[3] * ey;
			double ox = dx - rex, oy = dy - rey;
			e += s->w[t][k] * (ox * ox + oy * oy);
		}
	}
	int nb = imin(s->nbound, npins);
	for (int b = 0; b < nb; b++) {
		double p[2] = { 0.0, 0.0 };
		for (int k = 0; k < 3; k++) {
			p[0] += s->bound[b].bary[k] * v[s->bound[b].verts[k]][0];
			p[1] += s->bound[b].bary[k] * v[s->bound[b].verts[k]][1];
		}
		e += s->pin_weight * dist2(p, pin_dst[b]);
	}
	return e;
}

double puppet_solver_energy(const PuppetSolver *s, const double (*v)[2], const double (*pin_dst)[2],
	const bool *has_rot, const double *rot_deg, int npins) {
	if (!s || s->mesh.ntris <= 0) return 0.0;
	double (*rots)[4] = xmalloc((size_t)s->mesh.ntris * sizeof *rots);
	solver_local(s, v, PUPPET_RIGID, has_rot, rot_deg, npins, rots);
	double e = solver_energy_with(s, v, rots, pin_dst, npins);
	xfree(rots);
	return e;
}

void puppet_solver_solve(const PuppetSolver *s, const double (*pin_dst)[2],
	const bool *has_rot, const double *rot_deg, int npins,
	PuppetMode mode, int iterations, const double (*init)[2],
	double (*out_v)[2], double *out_energies) {
	if (!s || s->mesh.nverts <= 0) return;
	PC_ZONE_BEGIN("puppet.arap_solve", CAT_CPU);
	int nv = s->mesh.nverts, nt = s->mesh.ntris;
	if (init) memcpy(out_v, init, (size_t)nv * sizeof *out_v);
	else memcpy(out_v, s->mesh.verts, (size_t)nv * sizeof *out_v);
	double (*rots)[4] = nt > 0 ? xmalloc((size_t)nt * sizeof *rots) : NULL;
	if (!init && nt > 0) {
		int nb = imin(s->nbound, npins), nrot = 0;
		double (*rpos)[2] = nb > 0 ? xmalloc((size_t)nb * sizeof *rpos) : NULL;
		double *rang = nb > 0 ? xmalloc((size_t)nb * sizeof(double)) : NULL;
		for (int b = 0; b < nb; b++) {
			if (!has_rot || !has_rot[b]) continue;
			rpos[nrot][0] = rpos[nrot][1] = 0.0;
			for (int k = 0; k < 3; k++) {
				rpos[nrot][0] += s->bound[b].bary[k] * s->mesh.verts[s->bound[b].verts[k]][0];
				rpos[nrot][1] += s->bound[b].bary[k] * s->mesh.verts[s->bound[b].verts[k]][1];
			}
			rang[nrot++] = rot_deg[b] * (M_PI / 180.0);
		}
		for (int t = 0; t < nt; t++) {
			if (nrot == 0) {
				rots[t][0] = 1.0; rots[t][1] = 0.0; rots[t][2] = 0.0; rots[t][3] = 1.0;
			} else {
				double c[2] = { 0, 0 };
				for (int k = 0; k < 3; k++) {
					c[0] += s->mesh.verts[s->mesh.tris[t][k]][0] / 3.0;
					c[1] += s->mesh.verts[s->mesh.tris[t][k]][1] / 3.0;
				}
				double sw = 0.0, sa = 0.0;
				for (int j = 0; j < nrot; j++) {
					double w = 1.0 / (dist2(rpos[j], c) + 1.0);
					sw += w; sa += w * rang[j];
				}
				double a = sa / sw, sn = sin(a), cs = cos(a);
				rots[t][0] = cs; rots[t][1] = -sn; rots[t][2] = sn; rots[t][3] = cs;
			}
		}
		xfree(rpos); xfree(rang);
		solver_global(s, rots, pin_dst, npins, out_v);
	}
	double (*rigid)[4] = (out_energies && nt > 0) ? xmalloc((size_t)nt * sizeof *rigid) : NULL;
	for (int it = 0; it < iterations; it++) {
		if (nt > 0) solver_local(s, out_v, mode, has_rot, rot_deg, npins, rots);
		solver_global(s, rots, pin_dst, npins, out_v);
		if (out_energies && nt > 0) {
			solver_local(s, out_v, PUPPET_RIGID, has_rot, rot_deg, npins, rigid);
			out_energies[it] = solver_energy_with(s, out_v, rigid, pin_dst, npins);
		}
	}
	xfree(rigid);
	xfree(rots);
	PC_ZONE_END();
}

typedef struct { int idx, depth; } DepthPair;
static int cmp_depth_pair(const void *pa, const void *pb) {
	const DepthPair *a = pa, *b = pb;
	if (a->depth != b->depth) return a->depth < b->depth ? -1 : 1;
	return a->idx < b->idx ? -1 : (a->idx > b->idx ? 1 : 0);
}

void puppet_solver_draw_order(const PuppetSolver *s, const int *depths, const double (*pin_src)[2],
	int npins, int *out_order) {
	if (!s || !out_order || s->mesh.ntris <= 0) return;
	int nt = s->mesh.ntris;
	bool any = false;
	for (int i = 0; i < npins; i++) if (depths && depths[i] != 0) { any = true; break; }
	if (!any || npins <= 0) {
		for (int t = 0; t < nt; t++) out_order[t] = t;
		return;
	}
	DepthPair *dp = xmalloc((size_t)nt * sizeof(DepthPair));
	for (int t = 0; t < nt; t++) {
		double c[2] = { 0, 0 };
		for (int k = 0; k < 3; k++) {
			c[0] += s->mesh.verts[s->mesh.tris[t][k]][0] / 3.0;
			c[1] += s->mesh.verts[s->mesh.tris[t][k]][1] / 3.0;
		}
		int best = 0;
		double bd = dist2(pin_src[0], c);
		for (int k = 1; k < npins; k++) {
			double d = dist2(pin_src[k], c);
			if (d < bd) { bd = d; best = k; }
		}
		dp[t] = (DepthPair){ t, depths[best] };
	}
	qsort(dp, (size_t)nt, sizeof(DepthPair), cmp_depth_pair);
	for (int t = 0; t < nt; t++) out_order[t] = dp[t].idx;
	xfree(dp);
}
