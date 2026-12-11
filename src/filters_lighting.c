/* Render › Lighting Effects: port of PhotoCraft crates/algo/src/render.rs `lighting` (with the
 * Light of params_ext.rs). Blinn-Phong shading of the image as a surface, bumped by a texture
 * channel, under one spot, point or infinite light. The whole buffer is the bounds; rows run
 * through par_for. */
#define PC_MEM_TAG MEM_SCRATCH
#include "filters.h"
#include "filters_port.h"
#include <math.h>
#include <string.h>

typedef struct {
	const float *in;
	float *out;
	int w, h;
	const LightingSpec *sp;
	float hscale, shininess, spec_k, metal, expo, ambient, short_side;
} LightJob;

static float nrm3(float v[3]) {
	float m = fmaxf(sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]), 1e-9f);
	v[0] /= m; v[1] /= m; v[2] /= m;
	return m;
}

static float dot3(const float a[3], const float b[3]) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

static float tex(const LightJob *j, int x, int y) {
	const float *p = j->in + ((size_t)fp_clampi(y, 0, j->h - 1) * j->w + fp_clampi(x, 0, j->w - 1)) * 4;
	float v = 0.0f;
	switch (j->sp->texture) {
	case LIGHT_TEX_RED: v = p[0]; break;
	case LIGHT_TEX_GREEN: v = p[1]; break;
	case LIGHT_TEX_BLUE: v = p[2]; break;
	case LIGHT_TEX_ALPHA: v = p[3]; break;
	case LIGHT_TEX_LUMINANCE: v = 0.299f * p[0] + 0.587f * p[1] + 0.114f * p[2]; break;
	default: break;
	}
	return j->sp->white_is_high ? v : 1.0f - v;
}

/* direction towards the light and its attenuation at (fx, fy) */
static float light_at(const LightJob *j, float fx, float fy, float ldir[3]) {
	const LightingSpec *s = j->sp;
	float lp[3] = { s->x * (float)j->w, s->y * (float)j->h, s->z * j->short_side };
	if (s->kind == LIGHT_INFINITE) {
		float a = s->angle * (float)M_PI / 180.0f, e = fp_clampf(s->elevation, 0.0f, 90.0f) * (float)M_PI / 180.0f;
		ldir[0] = cosf(a) * cosf(e); ldir[1] = -sinf(a) * cosf(e); ldir[2] = sinf(e);
		nrm3(ldir);
		return 1.0f;
	}
	ldir[0] = lp[0] - fx; ldir[1] = lp[1] - fy; ldir[2] = lp[2];
	if (s->kind == LIGHT_POINT) {
		float dist = sqrtf(ldir[0] * ldir[0] + ldir[1] * ldir[1]), reach = fmaxf(s->radius * j->short_side, 1.0f);
		nrm3(ldir);
		float t = fp_clampf(1.0f - dist / reach, 0.0f, 1.0f);
		return t * t;
	}
	nrm3(ldir);   /* spot */
	float axis[3] = { s->target_x * (float)j->w - lp[0], s->target_y * (float)j->h - lp[1], -lp[2] };
	nrm3(axis);
	float cosang = -dot3(ldir, axis), cone = fp_clampf(s->cone, 1.0f, 89.0f);
	float outer = cosf(cone * (float)M_PI / 180.0f);
	float inner = cosf(cone * fp_clampf(s->hotspot, 0.0f, 100.0f) / 100.0f * (float)M_PI / 180.0f);
	return fp_smoothstep(outer, fmaxf(inner, outer + 1e-4f), cosang);
}

static void light_row(void *ctx, int y) {
	LightJob *j = ctx;
	const LightingSpec *s = j->sp;
	for (int x = 0; x < j->w; x++) {
		const float *src = j->in + ((size_t)y * j->w + x) * 4;
		float *px = j->out + ((size_t)y * j->w + x) * 4;
		float fx = (float)x + 0.5f, fy = (float)y + 0.5f;
		float nrm[3] = { 0.0f, 0.0f, 1.0f };
		if (s->texture != LIGHT_TEX_NONE && j->hscale > 0.0f) {
			nrm[0] = -(tex(j, x + 1, y) - tex(j, x - 1, y)) * 0.5f * j->hscale;
			nrm[1] = -(tex(j, x, y + 1) - tex(j, x, y - 1)) * 0.5f * j->hscale;
			nrm3(nrm);
		}
		float lit[3] = { j->ambient, j->ambient, j->ambient }, spc[3] = { 0, 0, 0 }, ldir[3];
		float att = light_at(j, fx, fy, ldir);
		if (att > 0.0f) {
			float inten = fp_clampf(s->intensity, -100.0f, 100.0f) / 50.0f * att;
			float ndl = fmaxf(dot3(nrm, ldir), 0.0f);
			float hv[3] = { ldir[0], ldir[1], ldir[2] + 1.0f };
			nrm3(hv);
			float sv = powf(fmaxf(dot3(nrm, hv), 0.0f), j->shininess) * j->spec_k;
			for (int k = 0; k < 3; k++) {
				lit[k] += ndl * inten * s->color[k];
				/* metallic highlights take the surface colour, plastic ones the light's */
				spc[k] += sv * fmaxf(inten, 0.0f) * (s->color[k] * (1.0f - j->metal) + src[k] * j->metal);
			}
		}
		for (int k = 0; k < 3; k++) px[k] = fp_clampf((src[k] * lit[k] + spc[k]) * j->expo, 0.0f, 1.0f);
		px[3] = src[3];
	}
}

void filter_lighting_effects_rgba(const float *in, float *out, int w, int h, const LightingSpec *sp) {
	if (w <= 0 || h <= 0 || !sp) return;
	LightJob j;
	memset(&j, 0, sizeof j);
	j.in = in; j.out = out; j.w = w; j.h = h; j.sp = sp;
	j.short_side = fmaxf((float)(w < h ? w : h), 1.0f);
	j.hscale = fp_clampf(sp->height, 0.0f, 100.0f) / 100.0f * 0.06f * j.short_side;
	float g = fp_clampf(sp->gloss, -100.0f, 100.0f);
	j.shininess = powf(2.0f, 1.0f + (g + 100.0f) / 200.0f * 7.0f);
	j.spec_k = (g + 100.0f) / 200.0f * 0.7f;
	j.metal = (fp_clampf(sp->metallic, -100.0f, 100.0f) + 100.0f) / 200.0f;
	j.expo = powf(2.0f, fp_clampf(sp->exposure, -100.0f, 100.0f) / 50.0f);
	j.ambient = fp_clampf(sp->ambience, -100.0f, 100.0f) / 100.0f * 0.5f;
	par_for(h, light_row, &j);
}

/* FilterExParams layout: i45 = kind, texture, white is high; kernel = x, y, z, target x, target y,
 * angle, elevation, intensity, cone, hotspot, radius, colour r g b (not fg: the engine fills fg
 * with the foreground swatch); m45 = gloss, metallic, exposure, ambience, height. */
void lighting_spec_from_params(const FilterExParams *p, LightingSpec *s) {
	const float *k = p->kernel;
	s->kind = p->i45[0]; s->texture = p->i45[1]; s->white_is_high = p->i45[2] != 0;
	s->x = k[0]; s->y = k[1]; s->z = k[2]; s->target_x = k[3]; s->target_y = k[4];
	s->angle = k[5]; s->elevation = k[6]; s->intensity = k[7]; s->cone = k[8]; s->hotspot = k[9]; s->radius = k[10];
	s->color[0] = k[11]; s->color[1] = k[12]; s->color[2] = k[13];
	s->gloss = p->m45[0]; s->metallic = p->m45[1]; s->exposure = p->m45[2]; s->ambience = p->m45[3]; s->height = p->m45[4];
}

/* PhotoCraft's Light::default (a spot from the top-left onto the middle), ambience 8 */
void lighting_defaults(FilterExParams *p) {
	static const float K[14] = { 0.25f, 0.2f, 0.6f, 0.5f, 0.55f, 135.0f, 45.0f, 75.0f, 45.0f, 50.0f, 0.8f, 1.0f, 1.0f, 1.0f };
	memset(p->kernel, 0, sizeof p->kernel);
	memcpy(p->kernel, K, sizeof K);
	p->i45[0] = LIGHT_SPOT; p->i45[1] = LIGHT_TEX_NONE; p->i45[2] = 1;
	memset(p->m45, 0, sizeof p->m45);
	p->m45[3] = 8.0f; p->m45[4] = 50.0f;
}
