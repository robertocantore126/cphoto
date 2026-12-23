/* What a .pcc said, put right before anything draws it. The tiles of a file have checksums, its numbers do not: one that
 * is no number, or far outside what the program itself writes, would read outside a table, ask for all memory or keep the
 * program busy for good. Values cphoto wrote pass unchanged. */
#define PC_MEM_TAG MEM_DOC
#include "io_tiles.h"
#include "plat.h"
#include <float.h>
#include <math.h>
#include <stdio.h>

enum { FAR_PX = 4 << 20 }; /* no document or shape reaches so far */

static float num(float v, float lo, float hi, float other) { return !isfinite(v) ? other : v < lo ? lo : v > hi ? hi : v; }
static double wide(double v, double most, double other) { return !isfinite(v) ? other : v < -most ? -most : v > most ? most : v; }
static void colours(float *v, int n) { for (int i = 0; i < n; i++) v[i] = num(v[i], -65536.0f, 65536.0f, 0.0f); }
static void parts(float *v, int n) { for (int i = 0; i < n; i++) v[i] = num(v[i], 0.0f, 1.0f, 0.0f); }
static int blend(int b) { return b >= 0 && b < BLEND_COUNT ? b : BLEND_NORMAL; }

void pcc_check_floats(float *v, size_t n) { for (size_t i = 0; i < n; i++) v[i] = num(v[i], -1e9f, 1e9f, 0.0f); }

static void gradient(FxGradient *g) {
	g->nc = iclamp(g->nc, 0, FX_MAX_STOPS); g->na = iclamp(g->na, 0, FX_MAX_STOPS);
	parts(g->cat, FX_MAX_STOPS); parts(g->aat, FX_MAX_STOPS); parts(g->aalpha, FX_MAX_STOPS);
	parts(g->cmid, FX_MAX_STOPS); parts(g->amid, FX_MAX_STOPS);
	colours(&g->crgb[0][0], FX_MAX_STOPS * 3);
	g->smoothness = num(g->smoothness, 0, 1, 0);
	g->angle = num(g->angle, -36000, 36000, 0);
	g->scale = num(g->scale, 0, 1000, 1);
	float *v[4] = { &g->x0, &g->y0, &g->x1, &g->y1 };
	for (int i = 0; i < 4; i++) *v[i] = num(*v[i], -FAR_PX, FAR_PX, 0);
}

static void contour(FxContour *c) {
	c->n = iclamp(c->n, 0, FX_MAX_POINTS);
	parts(c->in, FX_MAX_POINTS); parts(c->out, FX_MAX_POINTS);
}

static void effect(FxEffect *e) {
	e->blend = blend(e->blend); e->hi_blend = blend(e->hi_blend); e->sh_blend = blend(e->sh_blend);
	float *part[] = { &e->opacity, &e->spread, &e->range, &e->noise, &e->jitter, &e->hi_opacity, &e->sh_opacity };
	for (size_t i = 0; i < sizeof part / sizeof *part; i++) *part[i] = num(*part[i], 0, 1, 0);
	colours(e->rgb, 3); colours(e->hi_rgb, 3); colours(e->sh_rgb, 3);
	e->angle = num(e->angle, -36000, 36000, 0); e->altitude = num(e->altitude, -36000, 36000, 30); e->pat_angle = num(e->pat_angle, -36000, 36000, 0);
	e->distance = num(e->distance, -30000, 30000, 0);
	e->size = num(e->size, 0, 5000, 0); e->soften = num(e->soften, 0, 5000, 0);
	e->depth = num(e->depth, -100, 100, 1); e->tex_depth = num(e->tex_depth, -100, 100, 1);
	e->pat_scale = num(e->pat_scale, 0.01f, 100, 1); e->tex_scale = num(e->tex_scale, 0.01f, 100, 1);
	for (int i = 0; i < 2; i++) { e->pat_phase[i] = num(e->pat_phase[i], -FAR_PX, FAR_PX, 0); e->tex_phase[i] = num(e->tex_phase[i], -FAR_PX, FAR_PX, 0); }
	contour(&e->contour); contour(&e->gloss);
	gradient(&e->grad);
}

static void text(TextData *t) {
	t->font_size = num(t->font_size, 0.01f, 30000, 48); t->tracking = num(t->tracking, -10000, 10000, 0); t->leading = num(t->leading, 0, 1000, 1.2f);
	colours(t->color, 4);
	t->x = wide(t->x, FAR_PX, 0); t->y = wide(t->y, FAR_PX, 0);
	t->wrap_width = num(t->wrap_width, 0, FAR_PX, 0);
	for (int i = 0; i < 4; i++) t->mat[i] = wide(t->mat[i], 10000, i == 0 || i == 3);
	for (int i = 0; t->has_persp && i < 9; i++) if (!isfinite(t->persp[i])) t->has_persp = false;
	t->warp_bend = num(t->warp_bend, -100, 100, 0); t->warp_h = num(t->warp_h, -100, 100, 0); t->warp_v = num(t->warp_v, -100, 100, 0);
	for (int i = 0; i < t->nruns; i++) {
		TextRun *r = &t->runs[i];
		r->font_size = num(r->font_size, 0.01f, 30000, 48); r->tracking = num(r->tracking, -10000, 10000, 0);
		colours(r->color, 4);
		if (r->end < r->start) r->end = r->start;
	}
	for (int i = 0; i < t->nparas; i++) {
		TextPara *p = &t->paras[i];
		p->space_before = num(p->space_before, -30000, 30000, 0); p->space_after = num(p->space_after, -30000, 30000, 0); p->leading = num(p->leading, 0, 1000, 1.2f);
		if (p->end < p->start) p->end = p->start;
	}
}

static void path(PathData *p) {
	for (int s = 0; p && s < p->nsub; s++)
		for (int i = 0; i < p->subs[s].n; i++) {
			PathAnchor *a = &p->subs[s].pts[i];
			float *v[6] = { &a->ax, &a->ay, &a->ix, &a->iy, &a->ox, &a->oy };
			for (int k = 0; k < 6; k++) *v[k] = num(*v[k], -FAR_PX, FAR_PX, 0);
		}
}

static void shape(ShapeData *s) {
	if ((int)s->kind < SHAPE_RECT || (int)s->kind > SHAPE_WAVE) s->kind = s->custom_path ? SHAPE_CUSTOM : SHAPE_RECT;
	float *at[] = { &s->x, &s->y, &s->w, &s->h, &s->line_x0, &s->line_y0, &s->line_x1, &s->line_y1 };
	for (size_t i = 0; i < sizeof at / sizeof *at; i++) *at[i] = num(*at[i], -FAR_PX, FAR_PX, 0);
	s->sides = iclamp(s->sides, 0, 1000);
	s->corner_r = num(s->corner_r, 0, FAR_PX, 0); s->inner_ratio = num(s->inner_ratio, 0, 1, 0.5f); s->stroke_width = num(s->stroke_width, 0, 30000, 0);
	colours(s->fill_rgb, 4); colours(s->stroke_rgb, 4);
	gradient(&s->fill_grad);
	path(s->custom_path);
	gradient(&s->stroke_grad);
	s->rot = num(s->rot, -7, 7, 0);
	for (int i = 0; i < s->nmore; i++) shape(s->more[i]);
}

static void smart(SmartData *s) {
	for (int i = 0; i < 4; i++) for (int k = 0; k < 2; k++) s->quad[i][k] = wide(s->quad[i][k], FAR_PX, 0);
	s->src_w = iclamp(s->src_w, 0, 300000); s->src_h = iclamp(s->src_h, 0, 300000);
	for (int i = 0; i < s->n_filters; i++) { s->filters[i].opacity = num(s->filters[i].opacity, 0, 1, 1); s->filters[i].blend = (BlendMode)blend((int)s->filters[i].blend); }
}

/* parent: for each layer the index of its group, or none, as the file has it. Only groups hold layers, and none holds itself. */
void pcc_check_parents(const Document *d, int32_t *parent) {
	for (int i = 0; i < d->nlayers; i++) {
		int k = parent[i], hops = 0;
		if (k < 0 || k >= d->nlayers || d->layers[k]->kind != LAYER_GROUP) { parent[i] = -1; continue; }
		while (k >= 0 && k < d->nlayers && k != i && hops++ < d->nlayers) k = parent[k];
		if (k == i || hops >= d->nlayers) parent[i] = -1;
	}
}

/* After a file was read, before its effects are built: nobody else holds the document yet. notes: what is missing from it. */
void pcc_check_document(Document *d, char *notes, size_t cap) {
	d->dpi = num(d->dpi, 1, 100000, 72);
	d->global_light_angle = num(d->global_light_angle, -36000, 36000, 120); d->global_light_altitude = num(d->global_light_altitude, -36000, 36000, 30);
	if (d->active_path < -1 || d->active_path >= d->npaths) d->active_path = -1;
	for (int i = 0; i < d->npaths; i++) path(d->paths[i]);
	for (int i = 0; i < d->nchannels; i++) colours(d->channels[i].color, (int)(sizeof d->channels[i].color / sizeof d->channels[i].color[0]));
	const Surface *hurt = NULL;
	int nhurt = pcc_damaged_tiles(&hurt);
	const char *where = NULL;
	for (int i = 0; i < d->nlayers; i++) {
		Layer *l = (Layer *)d->layers[i];
		if (hurt == &l->pixels || hurt == &l->mask) where = l->name;
		if (nhurt && l->pixels.pyr) { surface_pyr_release(l->pixels.pyr); l->pixels.pyr = NULL; } /* it may be the damaged one */
		if ((int)l->kind < LAYER_RASTER || (int)l->kind > LAYER_SMART || (l->kind == LAYER_TEXT && !l->text) || (l->kind == LAYER_SHAPE && !l->shape) || (l->kind == LAYER_SMART && !l->smart)) l->kind = LAYER_RASTER;
		l->opacity = num(l->opacity, 0, 1, 1); l->fill_opacity = num(l->fill_opacity, 0, 1, 1);
		pcc_check_floats((float *)l->fill_inv, sizeof l->fill_inv / sizeof(float));
		colours(l->fill_rgb, (int)(sizeof l->fill_rgb / sizeof(float))); colours(l->fill_pat_fg, (int)(sizeof l->fill_pat_fg / sizeof(float))); colours(l->fill_pat_bg, (int)(sizeof l->fill_pat_bg / sizeof(float)));
		l->fill_pat_scale = num(l->fill_pat_scale, 0, 1000, 1); l->fill_pat_angle = num(l->fill_pat_angle, -36000, 36000, 0);
		gradient(&l->fill_grad);
		if (l->fx) { Fx *fx = layer_fx_mut(l); for (int k = 0; k < fx->n; k++) effect(&fx->e[k]); if (!isfinite(fx->ref[0]) || !isfinite(fx->ref[1])) fx->has_ref = false; }
		if (l->text) text(l->text);
		if (l->shape) shape(l->shape);
		if (l->smart) smart(l->smart);
	}
	if (!nhurt) return;
	snprintf(notes, cap, "%d damaged piece%s of the picture left out%s%s%s. Save asks for a new name, so the damaged file stays as it is", nhurt, nhurt == 1 ? "" : "s",
		where ? ", in layer \"" : "", where ? where : "", where ? "\"" : "");
	d->path[0] = 0;
}
