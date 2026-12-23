/* Patch-based hole completion: port of PhotoCraft crates/algo/src/inpaint.rs and inpaint/*
 * (common, sources, solver, synthesis's onion peel). Wexler, Shechtman, Irani, "Space-Time
 * Completion of Video" (TPAMI 2007), with the nearest-neighbour field of Barnes et al.,
 * "PatchMatch" (SIGGRAPH 2009), coarse to fine; the coarsest level starts by peeling the hole
 * from its edge inwards. Colour adaptation is the patch transform of Darabi et al., "Image
 * Melding" (SIGGRAPH 2012). Interleaved w*h*ch floats, deterministic for a seed. */
#ifndef CPHOTO_INPAINT_H
#define CPHOTO_INPAINT_H
#include "base.h"

/* What a pixel is to the completion (PhotoCraft's Px). */
enum { IPX_VOID, IPX_KNOWN, IPX_SOURCE, IPX_HOLE };

/* gain * source + bias per channel, the gain within [gain_lo, gain_hi], the bias within +-bias */
typedef struct { float gain_lo, gain_hi, bias; } InpaintAdapt;

typedef struct {
	int patch_radius, em_iters, min_em_iters, pm_iters, refine_extent;
	InpaintAdapt adapt;
	uint64_t seed;
} InpaintParams;

void inpaint_params_default(InpaintParams *p);
/* Content-Aware Fill's colour adaptation levels: 0 none, 1 default, 2 high, 3 very high. */
InpaintAdapt inpaint_color_level(int level);

/* Fills the IPX_HOLE pixels of img in place. False (img untouched) when no fully known patch
 * may be copied from: the caller falls back to a membrane. */
bool inpaint_complete(int w, int h, int ch, float *img, const uint8_t *px, const InpaintParams *p);

/* Photoshop's sampling window for a hole bounding box (content_aware.rs sampling_window). */
Rect inpaint_sampling_window(Rect hole, Rect canvas);

/* remove.rs close_loops: mask plus every cell it encloses (4-connected to no border cell). */
void inpaint_close_loops(int w, int h, uint8_t *mask);

/* ---- internal, shared by inpaint*.c ---- */
typedef struct { int x0, y0, x1, y1; } IBox;
static inline int ibox_w(IBox b) { return b.x1 > b.x0 ? b.x1 - b.x0 : 0; }
static inline int ibox_h(IBox b) { return b.y1 > b.y0 ? b.y1 - b.y0 : 0; }
static inline size_t ibox_area(IBox b) { return (size_t)ibox_w(b) * ibox_h(b); }

typedef struct { uint64_t s; } IRng;
static inline IRng irng_new(uint64_t seed) { IRng r = { seed ^ 0x9E3779B97F4A7C15ull }; return r; }
static inline uint64_t irng_next(IRng *r) {
	r->s += 0x9E3779B97F4A7C15ull;
	uint64_t z = r->s;
	z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
	z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
	return z ^ (z >> 31);
}
static inline int irng_range(IRng *r, int lo, int hi) {
	if (hi <= lo) return lo;
	return lo + (int)(irng_next(r) % (uint64_t)(hi - lo + 1));
}

#define IPATCH_NONE INT32_MIN

typedef struct {
	int w, h, ch, r;
	float *img;
	const uint8_t *px;
	uint8_t *valid;      /* w*h: valid source centres */
	IBox hb, tb;         /* hole bounds; targets' bounds (hole grown by r) */
	uint8_t *targets;    /* per tb cell: the patch overlaps the hole */
	uint8_t *full;       /* per tb cell: the whole patch is inside the grid and not void */
	InpaintAdapt adapt;
	bool adapted;
} ISolver;

void isolver_prepare(ISolver *s);
float isolver_dist(const ISolver *s, int tx, int ty, int k, int sx, int sy, float cutoff);
void isolver_costs(const ISolver *s, const int *nnf, float *cost);
void isolver_patchmatch(const ISolver *s, int *nnf, float *cost, int pass, uint64_t seed, int radius);
void isolver_vote(ISolver *s, const int *nnf, const float *cost);
static inline bool isolver_valid(const ISolver *s, int x, int y) {
	return x >= 0 && y >= 0 && x < s->w && y < s->h && s->valid[(size_t)y * s->w + x];
}

/* inpaint_level.c */
uint8_t *inpaint_valid_sources(int w, int h, int r, const uint8_t *px, int *count);
uint8_t *inpaint_targets(int w, int r, const uint8_t *px, IBox hb, IBox tb);
bool inpaint_hole_bounds(int w, int h, const uint8_t *px, IBox *out);
int inpaint_hole_thickness(int w, IBox hb, const uint8_t *px);
void inpaint_downsample(int w, int h, int ch, const float *img, const uint8_t *px, float **oimg, uint8_t **opx);
void inpaint_onion_peel(int w, int h, int ch, int r, float *img, const uint8_t *px, IBox hb, const int *src, int nsrc);
void inpaint_membrane_init(int w, int h, int ch, int r, float *img, const uint8_t *px, bool thin);
#endif
