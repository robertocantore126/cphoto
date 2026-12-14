/* Extended filters Part 1: Blur, Sharpen, Noise and High Pass (FX8, CPHOTO_FILTERS_EX).
 * Port of photocraft-algo's blur.rs, blur2.rs, sharpen.rs, noise.rs and denoise.rs. */
#define PC_MEM_TAG MEM_SCRATCH
#include "filters.h"
#include "plat.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifndef FEX_PI
#define FEX_PI 3.14159265358979323846f
#define FEX_TAU (2.0f * FEX_PI)
#endif

static float fex_clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }
static int fex_clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
static float fex_smoothstep(float e0, float e1, float x) {
	float t = fex_clampf((x - e0) / fmaxf(e1 - e0, 1e-6f), 0.0f, 1.0f);
	return t * t * (3.0f - 2.0f * t);
}
static float fex_luma(const float *p) { return 0.299f * p[0] + 0.587f * p[1] + 0.114f * p[2]; }

static float fex_hash01(int x, int y, unsigned c, unsigned seed) {
	unsigned h = (unsigned)x * 0x8da6b343u ^ (unsigned)y * 0xd8163841u ^ c * 0xcb1ab31fu ^ seed * 0x9e3779b9u;
	h ^= h >> 16; h *= 0x7feb352du; h ^= h >> 15; h *= 0x846ca68bu; h ^= h >> 16;
	return (float)(h >> 8) / (float)(1u << 24);
}

const char *filter_ex_name(FilterKind k) {
	switch (k) {
	case FILTER_GAUSSIAN_BLUR: return "Gaussian Blur";
	case FILTER_BOX_BLUR: return "Box Blur";
	case FILTER_UNSHARP_MASK: return "Unsharp Mask";
	case FILTER_ADD_NOISE: return "Add Noise";
	case FILTER_AVERAGE: return "Average";
	case FILTER_BLUR: return "Blur";
	case FILTER_BLUR_MORE: return "Blur More";
	case FILTER_MOTION_BLUR: return "Motion Blur";
	case FILTER_RADIAL_BLUR: return "Radial Blur";
	case FILTER_SURFACE_BLUR: return "Surface Blur";
	case FILTER_LENS_BLUR: return "Lens Blur";
	case FILTER_SHAPE_BLUR: return "Shape Blur";
	case FILTER_SMART_BLUR: return "Smart Blur";
	case FILTER_SHARPEN: return "Sharpen";
	case FILTER_SHARPEN_MORE: return "Sharpen More";
	case FILTER_SHARPEN_EDGES: return "Sharpen Edges";
	case FILTER_SMART_SHARPEN: return "Smart Sharpen";
	case FILTER_DESPECKLE: return "Despeckle";
	case FILTER_MEDIAN: return "Median";
	case FILTER_DUST_SCRATCHES: return "Dust & Scratches";
	case FILTER_REDUCE_NOISE: return "Reduce Noise";
	case FILTER_MOSAIC: return "Mosaic";
	case FILTER_CRYSTALLIZE: return "Crystallize";
	case FILTER_POINTILLIZE: return "Pointillize";
	case FILTER_COLOR_HALFTONE: return "Color Halftone";
	case FILTER_MEZZOTINT: return "Mezzotint";
	case FILTER_FACET: return "Facet";
	case FILTER_FRAGMENT: return "Fragment";
	case FILTER_DISPLACE: return "Displace";
	case FILTER_PINCH: return "Pinch";
	case FILTER_POLAR: return "Polar Coordinates";
	case FILTER_RIPPLE: return "Ripple";
	case FILTER_SHEAR: return "Shear";
	case FILTER_SPHERIZE: return "Spherize";
	case FILTER_TWIRL: return "Twirl";
	case FILTER_WAVE: return "Wave";
	case FILTER_ZIGZAG: return "ZigZag";
	case FILTER_CLOUDS: return "Clouds";
	case FILTER_DIFF_CLOUDS: return "Difference Clouds";
	case FILTER_FIBERS: return "Fibers";
	case FILTER_LENS_FLARE: return "Lens Flare";
	case FILTER_EMBOSS: return "Emboss";
	case FILTER_FIND_EDGES: return "Find Edges";
	case FILTER_SOLARIZE: return "Solarize";
	case FILTER_HIGH_PASS: return "High Pass";
	case FILTER_MINIMUM: return "Minimum";
	case FILTER_MAXIMUM: return "Maximum";
	case FILTER_OFFSET: return "Offset";
	case FILTER_CUSTOM: return "Custom";
	case FILTER_DEINTERLACE: return "De-Interlace";
	case FILTER_NTSC: return "NTSC Colors";
	case FILTER_GALLERY: return "Filter Gallery";
	case FILTER_VKEI: return "Visual Kei Poster";
	case FILTER_VKEI_ACID: return "Visual Kei Acid";
	case FILTER_CAMERA_RAW: return "Camera Raw Filter";
	case FILTER_LENS_CORRECTION: return "Lens Correction";
	case FILTER_WIND: return "Wind";
	case FILTER_HSB_HSL: return "HSB/HSL";
	case FILTER_OIL_PAINT: return "Oil Paint";
	case FILTER_DIFFUSE: return "Diffuse";
	case FILTER_EXTRUDE: return "Extrude";
	case FILTER_TILES: return "Tiles";
	case FILTER_TRACE_CONTOUR: return "Trace Contour";
	case FILTER_FIELD_BLUR: return "Field Blur";
	case FILTER_IRIS_BLUR: return "Iris Blur";
	case FILTER_TILT_SHIFT: return "Tilt-Shift";
	case FILTER_PATH_BLUR: return "Path Blur";
	case FILTER_SPIN_BLUR: return "Spin Blur";
	case FILTER_LIGHTING_EFFECTS: return "Lighting Effects";
	default: return filter_name(k);
	}
}

bool filter_ex_has_dialog(FilterKind k) {
	switch (k) {
	case FILTER_AVERAGE: case FILTER_BLUR: case FILTER_BLUR_MORE:
	case FILTER_SHARPEN: case FILTER_SHARPEN_MORE: case FILTER_SHARPEN_EDGES:
	case FILTER_DESPECKLE: case FILTER_FACET: case FILTER_FRAGMENT:
	case FILTER_CLOUDS: case FILTER_DIFF_CLOUDS:
	case FILTER_FIND_EDGES: case FILTER_SOLARIZE: case FILTER_NTSC:
		return false;
	default:
		return true;
	}
}

bool filter_ex_needs_full(FilterKind k) {
	switch (k) {
	case FILTER_AVERAGE: case FILTER_RADIAL_BLUR:
	case FILTER_MOSAIC: case FILTER_CRYSTALLIZE: case FILTER_POINTILLIZE: case FILTER_COLOR_HALFTONE:
	case FILTER_DISPLACE: case FILTER_PINCH: case FILTER_POLAR: case FILTER_RIPPLE:
	case FILTER_SHEAR: case FILTER_SPHERIZE: case FILTER_TWIRL: case FILTER_WAVE: case FILTER_ZIGZAG:
	case FILTER_OFFSET: case FILTER_LENS_FLARE:
	case FILTER_LENS_CORRECTION: /* distortion is radial about the layer's centre */
	case FILTER_WIND:             /* reads along the row, so a band edge would show a seam */
	case FILTER_OIL_PAINT: case FILTER_DIFFUSE: case FILTER_EXTRUDE: case FILTER_TILES:
	case FILTER_TRACE_CONTOUR: case FILTER_FIELD_BLUR: case FILTER_IRIS_BLUR: case FILTER_TILT_SHIFT:
	case FILTER_PATH_BLUR: case FILTER_SPIN_BLUR: case FILTER_LIGHTING_EFFECTS:
	case FILTER_VKEI_ACID: /* its glow, relief and smoke are sized by the picture */
		return true;
	default:
		return false;
	}
}

int filter_ex_halo(const FilterExParams *p) {
	if (!p) return 0;
	switch (p->base.kind) {
	case FILTER_GAUSSIAN_BLUR: case FILTER_BOX_BLUR: case FILTER_UNSHARP_MASK:
		return filter_halo(&p->base);
	case FILTER_BLUR: case FILTER_BLUR_MORE: case FILTER_SHARPEN:
	case FILTER_SHARPEN_MORE: case FILTER_SHARPEN_EDGES: case FILTER_FIND_EDGES:
		return 3;
	case FILTER_SMART_SHARPEN: case FILTER_HIGH_PASS:
		return (int)ceilf(fmaxf(p->base.radius, 0.1f) * 3.0f) + 1;
	case FILTER_MOTION_BLUR: return (int)ceilf(fmaxf(p->distance, 1.0f) * 0.5f) + 2;
	case FILTER_SURFACE_BLUR: case FILTER_SHAPE_BLUR: case FILTER_SMART_BLUR: case FILTER_LENS_BLUR:
	case FILTER_MEDIAN: case FILTER_DUST_SCRATCHES: case FILTER_MINIMUM: case FILTER_MAXIMUM:
		return fex_clampi((int)ceilf(p->base.radius) + 1, 1, 128);
	case FILTER_DESPECKLE: case FILTER_FACET: return 3;
	case FILTER_FRAGMENT: return 4;
	case FILTER_EMBOSS: return fex_clampi((int)ceilf(p->distance) + 1, 1, 32);
	case FILTER_REDUCE_NOISE: return 34;
	case FILTER_CUSTOM: return 2;
	case FILTER_DEINTERLACE: return 1;
	case FILTER_VKEI: return filter_vkei_halo(p);
	default: return 0;
	}
}

/* One pin / path in the middle of the layer, as Photoshop opens each Blur Gallery mode. */
/* PhotoCraft engine-core filters_ext.rs: one pin / path from the flat defaults, blur 15 */
static void blur_gallery_defaults(FilterKind k, FilterExParams *p) {
	memset(p->m45, 0, sizeof p->m45);
	memset(p->kernel, 0, sizeof p->kernel);
	p->i45[0] = 1;
	if (k == FILTER_FIELD_BLUR) { p->kernel[0] = 0.5f; p->kernel[1] = 0.5f; p->kernel[2] = 15.0f; }
	else if (k == FILTER_IRIS_BLUR) {
		const float m[8] = { 15.0f, 0.5f, 0.5f, 0.35f, 0.25f, 0.0f, 0.5f, 0.0f };
		memcpy(p->m45, m, sizeof m);
	} else if (k == FILTER_TILT_SHIFT) {
		const float m[8] = { 15.0f, 0.5f, 0.5f, 0.1f, 0.15f, 0.0f, 0.0f, 0.0f };
		memcpy(p->m45, m, sizeof m);
	} else if (k == FILTER_SPIN_BLUR) {
		const float pin[6] = { 0.5f, 0.5f, 0.3f, 0.3f, 0.0f, 15.0f };
		memcpy(p->kernel, pin, sizeof pin);
	} else {   /* Path */
		const float pts[4] = { 0.2f, 0.5f, 0.8f, 0.5f };
		memcpy(p->kernel, pts, sizeof pts);
		p->i45[0] = 2; p->m45[0] = 50.0f; p->m45[1] = 0.0f;
	}
}

void filter_ex_defaults(FilterKind k, FilterExParams *p) {
	memset(p, 0, sizeof *p);
	p->base.kind = k;
	p->base.seed = 1;
	p->base.radius = 4.0f;
	p->cx = 0.5f; p->cy = 0.5f;
	p->scale = 1.0f;
	switch (k) {
	case FILTER_UNSHARP_MASK: p->base.amount = 100.0f; p->base.radius = 1.0f; break;
	case FILTER_ADD_NOISE: p->base.amount = 12.5f; break;
	case FILTER_MOTION_BLUR: p->angle = 0.0f; p->distance = 10.0f; break;
	case FILTER_RADIAL_BLUR: p->base.amount = 10.0f; p->quality = 1; break;
	case FILTER_SURFACE_BLUR: p->base.radius = 5.0f; p->base.threshold = 15.0f; break;
	case FILTER_LENS_BLUR: p->base.radius = 15.0f; p->blades = 6; p->noise = 0.0f; p->base.threshold = 255.0f; break;
	case FILTER_SHAPE_BLUR: p->base.radius = 15.0f; break;
	case FILTER_SMART_BLUR: p->base.radius = 3.0f; p->base.threshold = 25.0f; p->quality = 1; break;
	case FILTER_SMART_SHARPEN: p->base.amount = 100.0f; p->base.radius = 2.0f; p->noise = 10.0f; break;
	case FILTER_MEDIAN: p->base.radius = 2.0f; break;
	case FILTER_DUST_SCRATCHES: p->base.radius = 2.0f; p->base.threshold = 12.0f; break;
	case FILTER_REDUCE_NOISE: p->base.amount = 6.0f; p->preserve = 25; p->color_denoise = 30.0f; p->sharpen = 20.0f; break;
	case FILTER_MOSAIC: case FILTER_CRYSTALLIZE: case FILTER_POINTILLIZE: p->cell = 10.0f; break;
	case FILTER_COLOR_HALFTONE: p->cell = 8.0f; p->angle = 45.0f; break;
	case FILTER_DISPLACE: p->dx = 10.0f; p->dy = 10.0f; break;
	case FILTER_PINCH: p->base.amount = 50.0f; break;
	case FILTER_RIPPLE: p->base.amount = 100.0f; p->quality = 1; break;
	case FILTER_SHEAR: p->shear_y[2] = 0.25f; break;
	case FILTER_SPHERIZE: p->base.amount = 50.0f; break;
	case FILTER_TWIRL: p->angle = 90.0f; break;
	case FILTER_WAVE:
		p->waves = 5; p->wl_min = 10.0f; p->wl_max = 120.0f; p->amp_min = 5.0f; p->amp_max = 35.0f; break;
	case FILTER_ZIGZAG: p->base.amount = 30.0f; p->waves = 5; break;
	case FILTER_FIBERS: p->wl_min = 16.0f; p->base.amount = 4.0f; break;
	case FILTER_LENS_FLARE: p->base.amount = 100.0f; p->cx = 0.35f; p->cy = 0.35f; break;
	case FILTER_EMBOSS: p->angle = 135.0f; p->distance = 3.0f; p->base.amount = 100.0f; break;
	case FILTER_HIGH_PASS: p->base.radius = 10.0f; break;
	case FILTER_MINIMUM: case FILTER_MAXIMUM: p->base.radius = 2.0f; break;
	case FILTER_OFFSET: p->dx = 32.0f; p->dy = 32.0f; break;
	case FILTER_DEINTERLACE: p->mode = 0; p->quality = 1; break; /* Photoshop: odd fields, by interpolation */
	case FILTER_CAMERA_RAW: /* all zero = the untouched image */
		p->dx = 0.0f; p->dy = 0.0f; p->base.amount = 0.0f; p->base.threshold = 0.0f;
		p->wl_min = 0.0f; p->wl_max = 0.0f; p->amp_min = 0.0f; p->amp_max = 0.0f;
		p->noise = 0.0f; p->sharpen = 0.0f; break;
	case FILTER_LENS_CORRECTION: p->base.amount = 0.0f; p->base.threshold = 0.0f; break;
	case FILTER_WIND: p->base.amount = 50.0f; p->mode = 0; break; /* From the Right */
	case FILTER_HSB_HSL: p->mode = 0; break;                    /* HSL */
	case FILTER_OIL_PAINT: /* stylization, cleanliness, scale, bristle, angle, shine */
		p->base.amount = 4.0f; p->base.threshold = 5.0f; p->cell = 1.0f; p->m45[1] = 5.0f; p->i45[1] = 1;
		p->angle = -60.0f; p->m45[0] = 1.0f; break; /* PhotoCraft's defaults */
	case FILTER_DIFFUSE: p->i45[0] = DIFFUSE_NORMAL; break;
	case FILTER_EXTRUDE: p->i45[0] = EXTRUDE_BLOCKS; p->cell = 30.0f; p->i45[1] = 30; p->m45[0] = 0.0f; /* random */
		p->i45[2] = 0; p->i45[3] = 0; break;
	case FILTER_TILES: p->cell = 10.0f; p->i45[0] = 10; p->i45[1] = TILES_FILL_BACKGROUND; break;
	case FILTER_TRACE_CONTOUR: p->i45[0] = 128; p->i45[1] = 0; break; /* Edge: Lower */
	case FILTER_FIELD_BLUR: case FILTER_IRIS_BLUR: case FILTER_TILT_SHIFT: case FILTER_PATH_BLUR: case FILTER_SPIN_BLUR:
		blur_gallery_defaults(k, p); break;
	case FILTER_LIGHTING_EFFECTS:
		lighting_defaults(p); break;
	case FILTER_VKEI_ACID: filter_vkei_acid_defaults(p); break;
	case FILTER_VKEI: /* Strength, Pale Skin, Reds, Contrast, Glow, Grain; mint tint */
		p->base.amount = 100.0f; p->wl_min = 100.0f; p->wl_max = 100.0f; p->amp_min = 60.0f; p->amp_max = 35.0f;
		p->base.radius = 8.0f; p->noise = 25.0f; p->mode = 0; break;
	case FILTER_CUSTOM:
		memset(p->kernel, 0, sizeof p->kernel);
		p->kernel[7] = -1.0f; p->kernel[11] = -1.0f; p->kernel[12] = 5.0f; p->kernel[13] = -1.0f; p->kernel[17] = -1.0f;
		p->scale = 1.0f;
		break;
	default: break;
	}
}

/* ---------------- Blur algorithms ---------------- */

static void blur_average(const FilterPass *f) {
	size_t n = (size_t)f->w * (size_t)f->h;
	double sr = 0, sg = 0, sb = 0, sw = 0;
	for (size_t i = 0; i < n; i++) {
		const float *p = f->in + i * 4;
		double a = p[3];
		sr += (double)p[0] * a; sg += (double)p[1] * a; sb += (double)p[2] * a; sw += a;
	}
	float mr = sw > 0.0 ? (float)(sr / sw) : 0.0f;
	float mg = sw > 0.0 ? (float)(sg / sw) : 0.0f;
	float mb = sw > 0.0 ? (float)(sb / sw) : 0.0f;
	for (size_t i = 0; i < n; i++) {
		const float *s = f->in + i * 4;
		float *d = f->out + i * 4;
		if (sw > 0.0) { d[0] = mr; d[1] = mg; d[2] = mb; d[3] = s[3]; }
		else memcpy(d, s, 4 * sizeof(float));
	}
}

static void blur_more_3x3(const FilterPass *f, int y0, int y1) {
	static const float K[9] = { 1, 2, 1, 2, 2, 2, 1, 2, 1 };
	for (int y = y0; y < y1; y++) {
		for (int x = 0; x < f->w; x++) {
			float acc[4] = { 0, 0, 0, 0 };
			for (int dy = -1; dy <= 1; dy++) {
				int yy = fex_clampi(y + dy, 0, f->h - 1);
				for (int dx = -1; dx <= 1; dx++) {
					int xx = fex_clampi(x + dx, 0, f->w - 1);
					const float *p = f->in + ((size_t)yy * (size_t)f->w + (size_t)xx) * 4;
					float w = K[(dy + 1) * 3 + (dx + 1)] / 14.0f;
					float a = p[3];
					acc[0] += p[0] * a * w; acc[1] += p[1] * a * w; acc[2] += p[2] * a * w; acc[3] += a * w;
				}
			}
			float *d = f->out + ((size_t)y * (size_t)f->w + (size_t)x) * 4;
			if (acc[3] > 1e-6f) { d[0] = acc[0] / acc[3]; d[1] = acc[1] / acc[3]; d[2] = acc[2] / acc[3]; }
			else d[0] = d[1] = d[2] = 0.0f;
			d[3] = acc[3];
		}
	}
}

static void sample_premul_clamped(const float *buf, int w, int h, float fx, float fy, float out[4]) {
	float sx = fx - 0.5f, sy = fy - 0.5f;
	int x0 = (int)floorf(sx), y0 = (int)floorf(sy);
	float tx = sx - (float)x0, ty = sy - (float)y0;
	float w00 = (1.0f - tx) * (1.0f - ty), w10 = tx * (1.0f - ty), w01 = (1.0f - tx) * ty, w11 = tx * ty;
	int xs[2] = { fex_clampi(x0, 0, w - 1), fex_clampi(x0 + 1, 0, w - 1) };
	int ys[2] = { fex_clampi(y0, 0, h - 1), fex_clampi(y0 + 1, 0, h - 1) };
	const float *p00 = buf + ((size_t)ys[0] * (size_t)w + (size_t)xs[0]) * 4;
	const float *p10 = buf + ((size_t)ys[0] * (size_t)w + (size_t)xs[1]) * 4;
	const float *p01 = buf + ((size_t)ys[1] * (size_t)w + (size_t)xs[0]) * 4;
	const float *p11 = buf + ((size_t)ys[1] * (size_t)w + (size_t)xs[1]) * 4;
	float a00 = p00[3] * w00, a10 = p10[3] * w10, a01 = p01[3] * w01, a11 = p11[3] * w11;
	out[0] = p00[0] * a00 + p10[0] * a10 + p01[0] * a01 + p11[0] * a11;
	out[1] = p00[1] * a00 + p10[1] * a10 + p01[1] * a01 + p11[1] * a11;
	out[2] = p00[2] * a00 + p10[2] * a10 + p01[2] * a01 + p11[2] * a11;
	out[3] = a00 + a10 + a01 + a11;
}

static void blur_motion(const FilterExParams *p, const FilterPass *f, int y0, int y1) {
	float dist = fex_clampf(p->distance, 0.0f, 500.0f);
	if (dist < 0.5f) { memcpy(f->out + (size_t)y0 * f->w * 4, f->in + (size_t)y0 * f->w * 4, (size_t)(y1 - y0) * f->w * 4 * sizeof(float)); return; }
	float rad = -p->angle * (FEX_PI / 180.0f);
	float cs = cosf(rad), sn = sinf(rad), half = dist * 0.5f;
	int steps = fex_clampi((int)ceilf(dist) * 2 + 1, 3, 255);
	for (int y = y0; y < y1; y++) {
		for (int x = 0; x < f->w; x++) {
			float acc[4] = { 0, 0, 0, 0 };
			for (int i = 0; i < steps; i++) {
				float t = ((float)i / (float)(steps - 1) - 0.5f) * 2.0f * half;
				float s[4];
				sample_premul_clamped(f->in, f->w, f->h, (float)x + 0.5f + cs * t, (float)y + 0.5f + sn * t, s);
				acc[0] += s[0]; acc[1] += s[1]; acc[2] += s[2]; acc[3] += s[3];
			}
			float inv = 1.0f / (float)steps;
			float *d = f->out + ((size_t)y * (size_t)f->w + (size_t)x) * 4;
			float a = acc[3] * inv;
			if (a > 1e-6f) { d[0] = (acc[0] * inv) / a; d[1] = (acc[1] * inv) / a; d[2] = (acc[2] * inv) / a; }
			else d[0] = d[1] = d[2] = 0.0f;
			d[3] = a;
		}
	}
}

static void blur_radial(const FilterExParams *p, const FilterPass *f, int bw, int bh, int bx0, int by0, int y0, int y1) {
	float amt = fex_clampf(p->base.amount, 0.0f, 100.0f);
	float cx = (float)bx0 + (float)bw * p->cx - (float)f->x0;
	float cy = (float)by0 + (float)bh * p->cy - (float)f->y0;
	int max_n = p->quality == 0 ? 16 : p->quality == 2 ? 96 : 40;
	for (int y = y0; y < y1; y++) {
		for (int x = 0; x < f->w; x++) {
			float fx = (float)x + 0.5f - cx, fy = (float)y + 0.5f - cy;
			float r = sqrtf(fx * fx + fy * fy);
			float path = p->mode == 0 ? (amt * FEX_PI / 180.0f) * r : (amt / 200.0f) * r;
			int n = fex_clampi((int)ceilf(path), 1, max_n);
			float acc[4] = { 0, 0, 0, 0 };
			for (int i = 0; i <= n; i++) {
				float u = (float)i / (float)n, sx, sy, s[4];
				if (p->mode == 0) {
					float t = (u - 0.5f) * amt * (FEX_PI / 180.0f), sn = sinf(t), cs = cosf(t);
					sx = cx + fx * cs - fy * sn; sy = cy + fx * sn + fy * cs;
				} else {
					float sc = 1.0f - u * (amt / 200.0f);
					sx = cx + fx * sc; sy = cy + fy * sc;
				}
				sample_premul_clamped(f->in, f->w, f->h, sx, sy, s);
				acc[0] += s[0]; acc[1] += s[1]; acc[2] += s[2]; acc[3] += s[3];
			}
			float inv = 1.0f / (float)(n + 1), a = acc[3] * inv;
			float *d = f->out + ((size_t)y * (size_t)f->w + (size_t)x) * 4;
			if (a > 1e-6f) { d[0] = (acc[0] * inv) / a; d[1] = (acc[1] * inv) / a; d[2] = (acc[2] * inv) / a; }
			else d[0] = d[1] = d[2] = 0.0f;
			d[3] = a;
		}
	}
}

static void blur_surface(float radius, float threshold, const FilterPass *f, int ry0, int ry1) {
	int r = fex_clampi((int)lroundf(radius), 1, 24);
	float t = (fmaxf(threshold, 1.0f) / 255.0f) * 2.5f;
	for (int y = ry0; y < ry1; y++) {
		for (int x = 0; x < f->w; x++) {
			const float *me = f->in + ((size_t)y * (size_t)f->w + (size_t)x) * 4;
			float *d = f->out + ((size_t)y * (size_t)f->w + (size_t)x) * 4;
			if (me[3] <= 0.0f) { memcpy(d, me, 4 * sizeof(float)); continue; }
			float num[3] = { 0, 0, 0 }, den[3] = { 0, 0, 0 };
			int y0 = fex_clampi(y - r, 0, f->h - 1), y1 = fex_clampi(y + r, 0, f->h - 1);
			int x0 = fex_clampi(x - r, 0, f->w - 1), x1 = fex_clampi(x + r, 0, f->w - 1);
			for (int yy = y0; yy <= y1; yy++) {
				for (int xx = x0; xx <= x1; xx++) {
					const float *p = f->in + ((size_t)yy * (size_t)f->w + (size_t)xx) * 4;
					if (p[3] <= 0.0f) continue;
					for (int c = 0; c < 3; c++) {
						float w = 1.0f - fabsf(p[c] - me[c]) / t;
						if (w > 0.0f) { num[c] += p[c] * w; den[c] += w; }
					}
				}
			}
			for (int c = 0; c < 3; c++) d[c] = den[c] > 0.0f ? num[c] / den[c] : me[c];
			d[3] = me[3];
		}
	}
}

static bool shape_hit(int shape, float u, float v) {
	float r2 = u * u + v * v, r = sqrtf(r2), th = atan2f(v, u);
	switch (shape) {
	case 1: return fabsf(u) <= 0.85f && fabsf(v) <= 0.85f; /* square */
	case 2: { /* hexagon */
		float s = cosf(FEX_PI / 6.0f) / fmaxf(cosf(fmodf(fabsf(th), FEX_PI / 3.0f) - FEX_PI / 6.0f), 1e-4f);
		return r <= s * 0.9f;
	}
	case 3: { /* star (5-point) */
		float a = fabsf(fmodf(th + FEX_PI / 2.0f + FEX_TAU, FEX_TAU / 5.0f) - FEX_PI / 5.0f);
		float s = 0.42f + 0.58f * (1.0f - a / (FEX_PI / 5.0f));
		return r <= s;
	}
	case 4: { /* heart */
		float hv = -v * 1.15f + 0.15f, hx = u * 1.15f;
		float q = hx * hx + hv * hv - 0.55f;
		return q * q * q - hx * hx * hv * hv * hv <= 0.0f;
	}
	case 5: return fabsf(u) < 0.35f || fabsf(v) < 0.35f; /* cross */
	default: return r2 <= 1.0f; /* circle / disc */
	}
}

static void blur_shape_or_lens(const FilterExParams *p, const FilterPass *f, bool lens, int y0, int y1) {
	int r = fex_clampi((int)ceilf(p->base.radius), 1, 20);
	int blades = fex_clampi(p->blades, 3, 8);
	float curv = fex_clampf(p->curvature / 100.0f, 0.0f, 1.0f);
	float rot = p->angle * (FEX_PI / 180.0f) - FEX_PI * 0.5f;
	float th_spec = p->base.threshold / 255.0f, boost = fex_clampf(p->scale / 100.0f, 0.0f, 1.0f) * 3.0f;
	int dx[1681], dy[1681];
	int nt = 0;
	for (int iy = -r; iy <= r; iy++) {
		for (int ix = -r; ix <= r; ix++) {
			float u = (float)ix / (float)r, v = (float)iy / (float)r;
			bool ok;
			if (!lens) ok = shape_hit(p->mode, u, v);
			else {
				float sec = FEX_TAU / (float)blades, rho = sqrtf(u * u + v * v);
				float a = atan2f(v, u) - rot, in_sec = fmodf(a + FEX_TAU * 4.0f, sec) - sec * 0.5f;
				float pr = cosf(sec * 0.5f) / fmaxf(cosf(in_sec), 1e-4f);
				ok = rho <= pr + (1.0f - pr) * curv;
			}
			if (ok) { dx[nt] = ix; dy[nt] = iy; nt++; }
		}
	}
	if (nt == 0) { dx[0] = 0; dy[0] = 0; nt = 1; }
	for (int y = y0; y < y1; y++) {
		for (int x = 0; x < f->w; x++) {
			float acc[4] = { 0, 0, 0, 0 };
			for (int t = 0; t < nt; t++) {
				int xx = fex_clampi(x + dx[t], 0, f->w - 1), yy = fex_clampi(y + dy[t], 0, f->h - 1);
				const float *q = f->in + ((size_t)yy * (size_t)f->w + (size_t)xx) * 4;
				float b = 1.0f;
				if (lens && boost > 0.0f) b += boost * fex_smoothstep(th_spec, th_spec + 0.04f, fex_luma(q));
				acc[0] += q[0] * q[3] * b; acc[1] += q[1] * q[3] * b; acc[2] += q[2] * q[3] * b; acc[3] += q[3];
			}
			float inv = 1.0f / (float)nt, a = acc[3] * inv;
			float *d = f->out + ((size_t)y * (size_t)f->w + (size_t)x) * 4;
			if (a > 1e-6f) { d[0] = (acc[0] * inv) / a; d[1] = (acc[1] * inv) / a; d[2] = (acc[2] * inv) / a; }
			else d[0] = d[1] = d[2] = 0.0f;
			d[3] = a;
			if (lens && p->noise > 0.0f && d[3] > 0.0f) {
				float na = (p->noise / 100.0f) * 0.25f;
				for (int c = 0; c < 3; c++) d[c] += (fex_hash01(f->x0 + x, f->y0 + y, p->base.mono ? 0u : (unsigned)c, p->base.seed) - 0.5f) * 2.0f * na;
			}
		}
	}
}

static void blur_smart(const FilterExParams *p, const FilterPass *f, int y0, int y1) {
	int r = fex_clampi((int)ceilf(p->base.radius), 1, 24);
	int stride = imax(1, r / (p->quality == 0 ? 3 : p->quality == 2 ? 9 : 6));
	float t = fmaxf(p->base.threshold, 0.1f) / 255.0f;
	for (int y = y0; y < y1; y++) {
		for (int x = 0; x < f->w; x++) {
			const float *me = f->in + ((size_t)y * (size_t)f->w + (size_t)x) * 4;
			float *d = f->out + ((size_t)y * (size_t)f->w + (size_t)x) * 4;
			if (p->mode != 0) {
				bool edge = false;
				const int ox[4] = { 1, 0, -1, 0 }, oy[4] = { 0, 1, 0, -1 };
				for (int k = 0; k < 4; k++) {
					const float *nb = f->in + ((size_t)fex_clampi(y + oy[k], 0, f->h - 1) * (size_t)f->w + (size_t)fex_clampi(x + ox[k], 0, f->w - 1)) * 4;
					for (int c = 0; c < 3; c++) if (fabsf(nb[c] - me[c]) > t) edge = true;
				}
				if (p->mode == 1) { d[0] = d[1] = d[2] = edge ? 1.0f : 0.0f; d[3] = me[3]; continue; }
				if (edge) { d[0] = d[1] = d[2] = 1.0f; d[3] = me[3]; continue; }
			}
			float acc[3] = { 0, 0, 0 }; int cnt = 0;
			for (int dy = -r; dy <= r; dy += stride) {
				int yy = y + dy;
				if (yy < 0 || yy >= f->h) continue;
				for (int dx = -r; dx <= r; dx += stride) {
					int xx = x + dx;
					if (xx < 0 || xx >= f->w || dx * dx + dy * dy > r * r + 1) continue;
					const float *q = f->in + ((size_t)yy * (size_t)f->w + (size_t)xx) * 4;
					if (fabsf(q[0] - me[0]) <= t && fabsf(q[1] - me[1]) <= t && fabsf(q[2] - me[2]) <= t) {
						acc[0] += q[0]; acc[1] += q[1]; acc[2] += q[2]; cnt++;
					}
				}
			}
			d[0] = cnt ? acc[0] / (float)cnt : me[0];
			d[1] = cnt ? acc[1] / (float)cnt : me[1];
			d[2] = cnt ? acc[2] / (float)cnt : me[2];
			d[3] = me[3];
		}
	}
}

/* ---------------- Sharpen / High Pass / Median / Reduce Noise ---------------- */

static void smart_sharpen_and_highpass(const FilterExParams *p, const FilterPass *f, bool highpass) {
	FilterParams gp = p->base;
	gp.kind = FILTER_GAUSSIAN_BLUR;
	size_t n = (size_t)f->w * (size_t)f->h;
	float *blur = xmalloc(n * 4 * sizeof(float));
	FilterPass gf = *f;
	gf.out = blur;
	filter_apply(&gp, &gf);
	float k = p->base.amount / 100.0f, nr = fex_clampf(p->noise / 100.0f, 0.0f, 1.0f);
	for (size_t i = 0; i < n; i++) {
		const float *o = f->in + i * 4, *b = blur + i * 4;
		float *d = f->out + i * 4;
		if (o[3] <= 0.0f) { memcpy(d, o, 4 * sizeof(float)); continue; }
		for (int c = 0; c < 3; c++) {
			if (highpass) d[c] = fex_clampf(0.5f + (o[c] - b[c]), 0.0f, 1.0f);
			else {
				float diff = o[c] - b[c];
				float keep = 1.0f - nr * expf(-fabsf(diff) * 40.0f);
				d[c] = o[c] + k * diff * keep;
			}
		}
		d[3] = o[3];
	}
	xfree(blur);
}

static float quickselect_median(float *a, int n) {
	int lo = 0, hi = n - 1, mid = n >> 1;
	while (lo < hi) {
		float piv = a[(lo + hi) >> 1];
		int i = lo, j = hi;
		while (i <= j) {
			while (a[i] < piv) i++;
			while (a[j] > piv) j--;
			if (i <= j) { float t = a[i]; a[i] = a[j]; a[j] = t; i++; j--; }
		}
		if (j < mid) lo = i;
		if (mid < i) hi = j;
	}
	return a[mid];
}

static void noise_median(float radius, float threshold_255, bool has_thresh, const FilterPass *f, int y0, int y1) {
	int r = fex_clampi((int)lroundf(radius), 0, 12);
	if (r <= 0) { memcpy(f->out + (size_t)y0 * f->w * 4, f->in + (size_t)y0 * f->w * 4, (size_t)(y1 - y0) * f->w * 4 * sizeof(float)); return; }
	float t = threshold_255 / 255.0f;
	float vals[4][625];
	for (int y = y0; y < y1; y++) {
		for (int x = 0; x < f->w; x++) {
			const float *me = f->in + ((size_t)y * (size_t)f->w + (size_t)x) * 4;
			float *d = f->out + ((size_t)y * (size_t)f->w + (size_t)x) * 4;
			int cnt = 0;
			for (int dy = -r; dy <= r; dy++) {
				int yy = fex_clampi(y + dy, 0, f->h - 1);
				for (int dx = -r; dx <= r; dx++) {
					if (dx * dx + dy * dy > r * r + r) continue;
					const float *p = f->in + ((size_t)yy * (size_t)f->w + (size_t)fex_clampi(x + dx, 0, f->w - 1)) * 4;
					for (int c = 0; c < 4; c++) vals[c][cnt] = p[c];
					cnt++;
				}
			}
			for (int c = 0; c < 4; c++) {
				float med = quickselect_median(vals[c], cnt);
				d[c] = (!has_thresh || fabsf(me[c] - med) > t) ? med : me[c];
			}
		}
	}
}

static void box_mean_plane(const float *src, float *tmp, float *dst, int w, int h, int r) {
	float inv = 1.0f / (float)(2 * r + 1);
	for (int y = 0; y < h; y++) {
		const float *sr = src + (size_t)y * w;
		float *tr = tmp + (size_t)y * w;
		double s = (double)sr[0] * (r + 1);
		for (int dx = 1; dx <= r; dx++) s += sr[fex_clampi(dx, 0, w - 1)];
		for (int x = 0; x < w; x++) {
			tr[x] = (float)(s * inv);
			s += sr[fex_clampi(x + r + 1, 0, w - 1)] - sr[fex_clampi(x - r, 0, w - 1)];
		}
	}
	for (int x = 0; x < w; x++) {
		double s = (double)tmp[x] * (r + 1);
		for (int dy = 1; dy <= r; dy++) s += tmp[(size_t)fex_clampi(dy, 0, h - 1) * w + x];
		for (int y = 0; y < h; y++) {
			dst[(size_t)y * w + x] = (float)(s * inv);
			s += tmp[(size_t)fex_clampi(y + r + 1, 0, h - 1) * w + x] - tmp[(size_t)fex_clampi(y - r, 0, h - 1) * w + x];
		}
	}
}

static void guided_plane(const float *g, const float *p, float *dst, int w, int h, int r, float eps, float amount) {
	size_t n = (size_t)w * (size_t)h;
	float *mg = xmalloc(n * sizeof(float)), *mp = xmalloc(n * sizeof(float));
	float *mgg = xmalloc(n * sizeof(float)), *mgp = xmalloc(n * sizeof(float));
	float *a = xmalloc(n * sizeof(float)), *b = xmalloc(n * sizeof(float)), *tmp = xmalloc(n * sizeof(float));
	for (size_t i = 0; i < n; i++) { a[i] = g[i] * g[i]; b[i] = g[i] * p[i]; }
	box_mean_plane(g, tmp, mg, w, h, r);
	box_mean_plane(p, tmp, mp, w, h, r);
	box_mean_plane(a, tmp, mgg, w, h, r);
	box_mean_plane(b, tmp, mgp, w, h, r);
	for (size_t i = 0; i < n; i++) {
		float var = fmaxf(0.0f, mgg[i] - mg[i] * mg[i]);
		float cov = mgp[i] - mg[i] * mp[i];
		a[i] = cov / (var + eps);
		b[i] = mp[i] - a[i] * mg[i];
	}
	box_mean_plane(a, tmp, mg, w, h, r);
	box_mean_plane(b, tmp, mp, w, h, r);
	for (size_t i = 0; i < n; i++) {
		float filt = mg[i] * g[i] + mp[i];
		dst[i] = p[i] + (filt - p[i]) * amount;
	}
	xfree(tmp); xfree(mg); xfree(mp); xfree(mgg); xfree(mgp); xfree(a); xfree(b);
}

static void noise_reduce(const FilterExParams *p, const FilterPass *f) {
	size_t n = (size_t)f->w * (size_t)f->h;
	float s = fex_clampf(p->base.amount / 10.0f, 0.0f, 1.0f);
	float col = fex_clampf(p->color_denoise / 100.0f, 0.0f, 1.0f);
	float pres = fex_clampf((float)p->preserve / 100.0f, 0.0f, 1.0f);
	float sh = fex_clampf(p->sharpen / 100.0f, 0.0f, 1.0f);
	float *y_in = xmalloc(n * sizeof(float)), *cb = xmalloc(n * sizeof(float)), *cr = xmalloc(n * sizeof(float));
	float *y_clean = xmalloc(n * sizeof(float)), *cb_out = xmalloc(n * sizeof(float)), *cr_out = xmalloc(n * sizeof(float));
	for (size_t i = 0; i < n; i++) {
		const float *px = f->in + i * 4;
		float l = 0.299f * px[0] + 0.587f * px[1] + 0.114f * px[2];
		y_in[i] = l;
		cb[i] = (px[2] - l) * 0.564f;
		cr[i] = (px[0] - l) * 0.713f;
	}
	int rl = 1 + (int)lroundf(s * 3.0f);
	float eps_l = (0.0005f + 0.02f * s * s) * (1.0f - 0.85f * pres);
	guided_plane(y_in, y_in, y_clean, f->w, f->h, rl, eps_l, s);
	if (col > 0.0f) {
		int rc = 2 + (int)lroundf(col * 5.0f);
		float eps_c = 0.002f + 0.04f * col;
		guided_plane(y_clean, cb, cb_out, f->w, f->h, rc, eps_c, col);
		guided_plane(y_clean, cr, cr_out, f->w, f->h, rc, eps_c, col);
	} else { memcpy(cb_out, cb, n * sizeof(float)); memcpy(cr_out, cr, n * sizeof(float)); }
	for (size_t i = 0; i < n; i++) {
		float l = y_clean[i];
		if (sh > 0.0f) l += (y_in[i] - y_clean[i]) * (sh * 0.6f);
		float r = l + cr_out[i] / 0.713f;
		float b = l + cb_out[i] / 0.564f;
		float g = (l - 0.299f * r - 0.114f * b) / 0.587f;
		float *d = f->out + i * 4;
		d[0] = fex_clampf(r, 0.0f, 1.0f); d[1] = fex_clampf(g, 0.0f, 1.0f); d[2] = fex_clampf(b, 0.0f, 1.0f); d[3] = f->in[i * 4 + 3];
	}
	xfree(y_in); xfree(cb); xfree(cr); xfree(y_clean); xfree(cb_out); xfree(cr_out);
}

typedef struct { const FilterExParams *p; const FilterPass *f; int bw, bh, bx0, by0; } ExRowJob;

static void ex_row_worker(void *ctx, int y0, int y1) {
	ExRowJob *j = ctx;
	const FilterExParams *p = j->p;
	const FilterPass *f = j->f;
	switch (p->base.kind) {
	case FILTER_BLUR_MORE: blur_more_3x3(f, y0, y1); break;
	case FILTER_MOTION_BLUR: blur_motion(p, f, y0, y1); break;
	case FILTER_RADIAL_BLUR: blur_radial(p, f, j->bw, j->bh, j->bx0, j->by0, y0, y1); break;
	case FILTER_SURFACE_BLUR: blur_surface(p->base.radius, p->base.threshold, f, y0, y1); break;
	case FILTER_LENS_BLUR: blur_shape_or_lens(p, f, true, y0, y1); break;
	case FILTER_SHAPE_BLUR: blur_shape_or_lens(p, f, false, y0, y1); break;
	case FILTER_SMART_BLUR: blur_smart(p, f, y0, y1); break;
	case FILTER_DESPECKLE: blur_surface(2.0f, 12.0f, f, y0, y1); break;
	case FILTER_MEDIAN: noise_median(p->base.radius, 0.0f, false, f, y0, y1); break;
	case FILTER_DUST_SCRATCHES: noise_median(p->base.radius, p->base.threshold, true, f, y0, y1); break;
	default: break;
	}
}

void filter_ex_apply(const FilterExParams *p, const FilterPass *f, int bw, int bh, int bx0, int by0) {
	if (!p || !f || !f->in || !f->out || f->w <= 0 || f->h <= 0) return;
	(void)0;
	FilterParams preset;
	switch (p->base.kind) {
	case FILTER_GAUSSIAN_BLUR: case FILTER_BOX_BLUR: case FILTER_UNSHARP_MASK: case FILTER_ADD_NOISE:
		filter_apply(&p->base, f); break;
	case FILTER_AVERAGE: blur_average(f); break;
	case FILTER_BLUR: preset = p->base; preset.kind = FILTER_GAUSSIAN_BLUR; preset.radius = 0.6f; filter_apply(&preset, f); break;
	case FILTER_BLUR_MORE: case FILTER_MOTION_BLUR: case FILTER_RADIAL_BLUR: case FILTER_SURFACE_BLUR:
	case FILTER_LENS_BLUR: case FILTER_SHAPE_BLUR: case FILTER_SMART_BLUR:
	case FILTER_DESPECKLE: case FILTER_MEDIAN: case FILTER_DUST_SCRATCHES: {
		if (p->base.kind == FILTER_MOTION_BLUR && p->distance >= 0.5f) {
			int steps = (int)ceilf(fminf(p->distance, 500.0f)) * 2 + 1;
			if (filter_gpu_try(GPU_FILTER_MOTION, f, 0, NULL, p->angle, p->distance, 4 * steps)) break;
		}
		if (p->base.kind == FILTER_SURFACE_BLUR) {
			int sr = (int)lroundf(p->base.radius);
			sr = sr < 1 ? 1 : sr > 24 ? 24 : sr;
			if (filter_gpu_try(GPU_FILTER_SURFACE, f, sr, NULL, p->base.threshold, 0.0f, (2 * sr + 1) * (2 * sr + 1))) break;
		}
		ExRowJob job = { p, f, bw, bh, bx0, by0 };
		filter_par_rows(f->h, ex_row_worker, &job);
		break;
	}
	case FILTER_SHARPEN: preset = p->base; preset.kind = FILTER_UNSHARP_MASK; preset.amount = 60.0f; preset.radius = 0.5f; preset.threshold = 0.0f; filter_apply(&preset, f); break;
	case FILTER_SHARPEN_MORE: preset = p->base; preset.kind = FILTER_UNSHARP_MASK; preset.amount = 150.0f; preset.radius = 0.6f; preset.threshold = 0.0f; filter_apply(&preset, f); break;
	case FILTER_SHARPEN_EDGES: preset = p->base; preset.kind = FILTER_UNSHARP_MASK; preset.amount = 100.0f; preset.radius = 0.8f; preset.threshold = 6.0f; filter_apply(&preset, f); break;
	case FILTER_SMART_SHARPEN: smart_sharpen_and_highpass(p, f, false); break;
	case FILTER_REDUCE_NOISE: noise_reduce(p, f); break;
	case FILTER_HIGH_PASS: smart_sharpen_and_highpass(p, f, true); break;
	case FILTER_VKEI: filter_vkei_apply(p, f); break;
	case FILTER_VKEI_ACID: filter_vkei_acid_apply(p, f); break;
	/* F4 photo filters: the values live in the extended parameters (see filter_ex_defaults) */
	case FILTER_CAMERA_RAW: {
		float v[10] = { p->dx, p->dy, p->base.amount, p->base.threshold, p->wl_min, p->wl_max,
			p->amp_min, p->amp_max, p->noise, p->sharpen };
		filter_camera_raw10(f->in, f->out, f->w, f->h, v);
		break;
	}
	case FILTER_LENS_CORRECTION:
		filter_lens_correction_rgba(f->in, f->out, f->w, f->h, p->base.amount, p->base.threshold); break;
	case FILTER_WIND:
		filter_stylize_wind_rgba(f->in, f->out, f->w, f->h, (int)lroundf(p->base.amount), p->mode != 0); break;
	case FILTER_HSB_HSL:
		filter_hsb_hsl_rgba(f->in, f->out, f->w, f->h, p->mode == 0); break;
	case FILTER_OIL_PAINT:
		filter_oil_paint_rgba(f->in, f->out, f->w, f->h, p->base.amount, p->base.threshold, p->cell,
			p->m45[1], p->i45[1] != 0, p->angle, p->m45[0]);
		break;
	case FILTER_DIFFUSE:
		filter_diffuse_rgba(f->in, f->out, f->w, f->h, p->i45[0]); break;
	case FILTER_EXTRUDE:
		filter_extrude_rgba(f->in, f->out, f->w, f->h, p->i45[0], (float)p->cell, (float)p->i45[1],
			p->m45[0] != 0.0f, p->i45[2] != 0, p->i45[3] != 0); break;
	case FILTER_TILES:
		filter_tiles_rgba(f->in, f->out, f->w, f->h, (int)lround(p->cell), (float)p->i45[0], p->i45[1], p->fg, p->bg); break;
	case FILTER_TRACE_CONTOUR:
		filter_trace_contour_rgba(f->in, f->out, f->w, f->h, p->i45[0], p->i45[1] != 0); break;
	case FILTER_FIELD_BLUR: case FILTER_IRIS_BLUR: case FILTER_TILT_SHIFT: case FILTER_PATH_BLUR: case FILTER_SPIN_BLUR: {
		int gk = p->base.kind == FILTER_FIELD_BLUR ? 0 : p->base.kind == FILTER_IRIS_BLUR ? 1 :
			p->base.kind == FILTER_TILT_SHIFT ? 2 : p->base.kind == FILTER_PATH_BLUR ? 3 : 4;
		filter_blur_gallery_rgba(f->in, f->out, f->w, f->h, gk, p->m45, p->i45[0], p->kernel);
		break;
	}
	case FILTER_LIGHTING_EFFECTS:
		{ LightingSpec ls; lighting_spec_from_params(p, &ls); filter_lighting_effects_rgba(f->in, f->out, f->w, f->h, &ls); }
		break;
	default: filter_distort_apply(p, f, bw, bh, bx0, by0); break;
	}
}
