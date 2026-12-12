/* Internal L2 header for PhotoCraft Puppet Warp port (ops_puppet_*.c). */
#ifndef PC_OPS_PUPPET_INT_H
#define PC_OPS_PUPPET_INT_H

#include "ops.h"
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#define PUPPET_MAX_WARP_PIXELS ((double)(1ULL << 30))
#define PUPPET_MAX_MESH_COVERAGE 16.0
#define PUPPET_ITERATIONS 40

typedef struct {
	int n;
	int *rows;   /* n + 1 */
	int *cols;   /* nnz */
	double *vals;/* nnz */
	double *diag;/* n */
	int nnz;
} PuppetCsr;

typedef struct {
	int n;
	int p;       /* half-bandwidth */
	double *l;   /* n * (p + 1) */
} PuppetBandChol;

typedef struct {
	int verts[3];
	double bary[3];
} PuppetBound;

typedef struct {
	PuppetMesh mesh;
	double (*w)[3];       /* ntris: cotangent weights per edge opposite corner k */
	PuppetBound *bound;   /* nbound */
	int nbound;
	int **pin_tris;       /* nbound arrays of triangle indices for fixed-rotation pins */
	int *pin_ntris;       /* nbound counts */
	bool *anchored;       /* nverts: components without pins */
	PuppetCsr matrix;
	PuppetBandChol *chol; /* NULL when bandwidth > 40M entries (falls back to CG) */
	double pin_weight;
} PuppetSolver;

/* ops_puppet_mesh.c */
double puppet_orient(const double a[2], const double b[2], const double c[2]);
double puppet_in_circle(const double a[2], const double b[2], const double c[2], const double d[2]);
void puppet_mesh_free(PuppetMesh *m);
PuppetMesh puppet_build_mesh(const Surface *src, Rect bounds, PuppetDensity density, double expansion);

/* ops_puppet_solve.c */
PuppetSolver *puppet_solver_new(PuppetMesh mesh, const double (*pin_src)[2], const bool *fixed_rot, int npins);
void puppet_solver_free(PuppetSolver *s);
double puppet_solver_energy(const PuppetSolver *s, const double (*v)[2], const double (*pin_dst)[2],
	const bool *has_rot, const double *rot_deg, int npins);
void puppet_solver_solve(const PuppetSolver *s, const double (*pin_dst)[2],
	const bool *has_rot, const double *rot_deg, int npins,
	PuppetMode mode, int iterations, const double (*init)[2],
	double (*out_v)[2], double *out_energies);
void puppet_solver_draw_order(const PuppetSolver *s, const int *depths, const double (*pin_src)[2],
	int npins, int *out_order);

/* ops_puppet_rast.c */
void puppet_warp_triangles_rgba(const Surface *src, Rect src_rect,
	const double (*dst_v)[2], const double (*src_v)[2], int nverts,
	const int (*tris)[3], const int *order, int ntris, InterpMode interp, Surface *out);
void puppet_warp_triangles_buf(const float *src, int sw, int sh, double sx0, double sy0,
	float *dst, int dw, int dh, double dx0, double dy0, double scale,
	const double (*dst_v)[2], const double (*src_v)[2], int nverts,
	const int (*tris)[3], const int *order, int ntris);
bool puppet_render_mask_surface(const Surface *mask, const PuppetMesh *mesh,
	const double (*deformed)[2], const int *order, InterpMode interp, Surface *out);

#endif
