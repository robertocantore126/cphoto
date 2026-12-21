/* Paints an effect's coverage map into its plane (split from psd_fx_paint.c): a colour, a gradient
 * or a pattern through the map, tile by tile on every core. */
#define PC_MEM_TAG MEM_IO
#include "psd_fx_ctx.h"
#include "ops.h"
#include "job.h"

static void sample_pat(const PatternTile *pt, float scale, float angle_deg, int x, int y, float out[4]) {
	float sc = fmaxf(scale, 0.05f);
	float rad = -angle_deg * 3.14159265f / 180.0f, cs = cosf(rad), sn = sinf(rad);
	float fx = ((float)x * cs - (float)y * sn) / sc;
	float fy = ((float)x * sn + (float)y * cs) / sc;
	int px = ((int)floorf(fx) % pt->w + pt->w) % pt->w;
	int py = ((int)floorf(fy) % pt->h + pt->h) % pt->h;
	const uint8_t *q = pt->rgba + ((size_t)py * pt->w + px) * 4;
	out[0] = q[0] / 255.0f; out[1] = q[1] / 255.0f; out[2] = q[2] / 255.0f; out[3] = q[3] / 255.0f;
}

typedef struct {
	const Ctx *c;
	const FxMap *m;
	const float *rgb;
	const FxGradient *grad;
	const FxEffect *pat_fx;
	PatternTile pt;
	FxGradLut glut;
	const DocPattern *dp;
	FxPatPlace place;
	Rect grad_sb;
	float glow_gain, in_w, out_w;
	bool use_pat, is_glow, is_burst, solid_only;
	int tx0, ty0, tw;
	int *at; /* fill_find: -1 where the map is empty; then the tiles to paint */
	Tile **tiles;
} FillJob;

static Rect fill_rect(const FillJob *j, int i) { return rect_isect(tile_rect(j->tx0 + i % j->tw, j->ty0 + i / j->tw), j->c->r); }

static void fill_find(void *vp, int i) {
	FillJob *j = vp;
	Rect tr = fill_rect(j, i);
	j->at[i] = -1;
	for (int y = tr.y0; y < tr.y1; y++) {
		const float *row = j->m->v + (size_t)(y - j->c->r.y0) * j->m->w - j->c->r.x0;
		for (int x = tr.x0; x < tr.x1; x++) if (row[x] > 0.0f) { j->at[i] = i; return; }
	}
}

static void fill_tile(void *vp, int k) {
	const FillJob *j = vp;
	const Ctx *c = j->c;
	const FxMap *m = j->m;
	const float *rgb = j->rgb;
	const FxGradient *grad = j->grad;
	const FxEffect *pat_fx = j->pat_fx;
	Rect tr = fill_rect(j, j->at[k]);
	float rgba[4];
	uint8_t *d = tile_pin_mut(j->tiles[k]);
	for (int y = tr.y0; y < tr.y1; y++)
		for (int x = tr.x0; x < tr.x1; x++) {
			size_t at = (size_t)(y - c->r.y0) * c->w + (size_t)(x - c->r.x0);
			float a = fclamp(m->v[at], 0.0f, 1.0f);
			size_t idx = (size_t)(y & (TILE_SIZE - 1)) * TILE_SIZE + (x & (TILE_SIZE - 1));
			if (j->solid_only) {
				d[idx] = a > 0.0f ? (uint8_t)(a * 255.0f + 0.5f) : 0;
				continue;
			}
			uint8_t *o = d + idx * 4;
			if (a <= 0.0f) { o[0] = o[1] = o[2] = o[3] = 0; continue; }
			float col[3] = { rgb[0], rgb[1], rgb[2] };
			if (j->dp) {
				fx_pat_sample(j->dp, &j->place, x, y, rgba);
				col[0] = rgba[0]; col[1] = rgba[1]; col[2] = rgba[2];
				a *= rgba[3];
			} else if (j->use_pat && j->pt.rgba) {
				sample_pat(&j->pt, pat_fx->pat_scale, pat_fx->pat_angle, x, y, rgba);
				col[0] = rgba[0]; col[1] = rgba[1]; col[2] = rgba[2];
				a *= rgba[3];
			} else if (grad) {
				float t;
				if (j->is_glow) {
					t = fclamp(1.0f - a + (pat_fx->jitter > 0.0f ? (fx_hash(x, y) - 0.5f) * pat_fx->jitter : 0.0f), 0.0f, 1.0f);
					a = fmin2(a * j->glow_gain, 1.0f);
				} else if (j->is_burst) {
					bool ctr = pat_fx->stroke_pos == FX_STROKE_CENTER;
					float dv = c->stroke_d->v[at];
					t = fx_shape_burst_t(c->stroke_in ? (ctr ? j->in_w - dv : dv) : (j->out_w - dv), pat_fx->size, ctr);
					if (grad->reverse) t = 1.0f - t;
				} else {
					t = fx_gradient_t(grad, (float)x + 0.5f, (float)y + 0.5f, j->grad_sb);
				}
				op_gradient_lut_sample(&j->glut, t, rgba);
				float dn = grad->dither ? (fx_hash(x, y) - 0.5f) / 255.0f : 0.0f;
				col[0] = rgba[0] + dn; col[1] = rgba[1] + dn; col[2] = rgba[2] + dn;
				a *= rgba[3];
			}
			o[0] = (uint8_t)(fclamp(col[0], 0.0f, 1.0f) * 255.0f + 0.5f);
			o[1] = (uint8_t)(fclamp(col[1], 0.0f, 1.0f) * 255.0f + 0.5f);
			o[2] = (uint8_t)(fclamp(col[2], 0.0f, 1.0f) * 255.0f + 0.5f);
			o[3] = (uint8_t)(a * 255.0f + 0.5f);
		}
	tile_unpin_mut(j->tiles[k]);
}

void fx_fill_plane(FxPlane *p, const Ctx *c, const FxMap *m, const float rgb[3], const FxGradient *grad, const FxEffect *pat_fx) {
	FillJob j = { .c = c, .m = m, .rgb = rgb, .grad = grad, .pat_fx = pat_fx, .glow_gain = 1.0f };
	if (grad) op_gradient_lut_build(grad, &j.glut);
	bool use_pat = j.use_pat = pat_fx && (pat_fx->kind == FX_PATTERN_OVERLAY || (pat_fx->kind == FX_STROKE && pat_fx->fill_type == 2));
	/* the document's own pattern (PSD import): sampled as Photoshop places it */
	const DocPattern *dp = j.dp = use_pat && pat_fx->pat_id[0] ? doc_pattern_find(c->d, pat_fx->pat_id) : NULL;
	if (dp) j.place = fx_pat_place(c->ax, c->ay, pat_fx->pat_link, pat_fx->pat_phase, pat_fx->pat_scale, pat_fx->pat_angle);
	else if (use_pat && pat_fx->pat_id[0]) return; /* its pattern is gone: an empty plane, never a stand-in */
	if (use_pat && !dp) {
		float fg[4] = { pat_fx->rgb[0], pat_fx->rgb[1], pat_fx->rgb[2], 1.0f };
		float bg[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
		int pk = (pat_fx->pat_kind >= 0 && pat_fx->pat_kind < PAT_CUSTOM) ? pat_fx->pat_kind : 0;
		op_pattern_generate((PatternKind)pk, NULL, fg, bg, &j.pt);
	}
	j.grad_sb = c->sb;
	/* Align with Layer off: Photoshop spans the gradient over the canvas, so it slides under a
	 * moved layer instead of travelling with it */
	if (grad && pat_fx && pat_fx->kind == FX_GRADIENT_OVERLAY && !pat_fx->grad.align && c->d)
		j.grad_sb = rect_make(0, 0, c->d->w, c->d->h);
	j.is_glow = pat_fx && (pat_fx->kind == FX_OUTER_GLOW || pat_fx->kind == FX_INNER_GLOW);
	j.is_burst = grad && pat_fx && pat_fx->kind == FX_STROKE && grad->style == FX_GRAD_SHAPE_BURST && c->stroke_d && c->stroke_d->v;
	if (j.is_glow) {
		float r = isfinite(pat_fx->range) ? fclamp(pat_fx->range, 0.01f, 1.0f) : 1.0f;
		j.glow_gain = 1.0f / (r * r);
	} else if (pat_fx && pat_fx->kind == FX_STROKE) {
		stroke_widths(pat_fx, &j.in_w, &j.out_w);
		int g = imax(0, (int)ceilf(fminf(j.out_w, FX_REACH_MAX)) - 1);
		j.grad_sb = rect_make(c->sb.x0 - g, c->sb.y0 - g, c->sb.x1 + g, c->sb.y1 + g);
	}
	j.solid_only = !use_pat && !grad;
	if (j.solid_only) {
		surface_init(&p->pixels, pf_make(MODE_GRAYSCALE, SAMPLE_U8, false), NULL);
		p->is_solid = true;
		p->solid_rgb[0] = rgb[0]; p->solid_rgb[1] = rgb[1]; p->solid_rgb[2] = rgb[2];
	}
	j.tx0 = tile_of(c->r.x0); j.ty0 = tile_of(c->r.y0);
	j.tw = tile_of(c->r.x1 - 1) - j.tx0 + 1;
	int nt = j.tw * (tile_of(c->r.y1 - 1) - j.ty0 + 1), n = 0;
	j.at = xmalloc(sizeof(int) * (size_t)nt);
	par_for(nt, fill_find, &j);
	for (int i = 0; i < nt; i++) if (j.at[i] >= 0) j.at[n++] = i;
	Tile **t = xmalloc(sizeof(Tile *) * (size_t)(n ? n : 1)); /* made here: a surface grows on one thread */
	for (int i = 0; i < n; i++) t[i] = surface_tile_mut(&p->pixels, j.tx0 + j.at[i] % j.tw, j.ty0 + j.at[i] / j.tw);
	j.tiles = t;
	par_for(n, fill_tile, &j);
	xfree(t);
	xfree(j.at);
	if (j.pt.rgba) pattern_tile_free(&j.pt);
}
