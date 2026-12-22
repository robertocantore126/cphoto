/* Independent naive per-pixel reference compositor for gates (Step 0).
 * No tile index, no bitset, no CompCache, no backdrop, no flattened top, no cover-skip,
 * no layer_touches skip, no pyramid, and no SIMD blend kernels. */
#ifndef COMPOSE_REF_H
#define COMPOSE_REF_H

#include "engine.h"
#include "ops.h"
#include "ops_recipe.h"
#include <math.h>
#include <string.h>

static void ref_read_rgba(const Surface *s, Rect lr, int w, int h, int level, float *out) {
	if (level == 0) surface_read_rgba_region(s, lr, out);
	else surface_read_rgba_step(s, lr.x0, lr.y0, w, h, 1 << level, out);
}

static void ref_read_mask(const Surface *s, Rect lr, int w, int h, int level, float *out) {
	if (level == 0) surface_read_mask_region(s, lr, out);
	else surface_read_mask_step(s, lr.x0, lr.y0, w, h, 1 << level, out);
}

static void ref_blend_buf(float *out, const float *src, int w, int h, Rect r, BlendMode mode, float opacity) {
	if (mode == BLEND_PASS_THROUGH) mode = BLEND_NORMAL;
	for (int y = 0; y < h; y++) {
		for (int x = 0; x < w; x++) {
			size_t idx = ((size_t)y * w + x) * 4;
			const float *s = src + idx;
			float *o = out + idx;
			if (s[3] <= 0.0f) continue;
			if (mode == BLEND_DISSOLVE) {
				float a = s[3] * opacity;
				float keep = dither_noise(r.x0 + x, r.y0 + y) < a ? 1.0f : 0.0f;
				float s2[4] = { s[0], s[1], s[2], keep };
				composite(BLEND_NORMAL, o, s2, 1.0f, o);
			} else {
				composite(mode, o, s, opacity, o);
			}
		}
	}
}

static float ref_blend_if_ramp(float v, uint8_t b0, uint8_t b1, uint8_t w0, uint8_t w1) {
	if (v < (float)b0 || v > (float)w1) return 0.0f;
	float w = 1.0f;
	if (b1 > b0 && v < (float)b1) w *= (v - (float)b0) / (float)(b1 - b0);
	if (w1 > w0 && v > (float)w0) w *= ((float)w1 - v) / (float)(w1 - w0);
	return fclamp(w, 0.0f, 1.0f);
}

static void ref_apply_blend_if(const Layer *l, const float *dst, float *src, size_t n) {
	if (layer_blend_if_is_default(l)) return;
	for (size_t i = 0; i < n; i++) {
		float *s = src + i * 4;
		if (s[3] <= 0.0f) continue;
		const float *d = dst + i * 4;
		float w = 1.0f;
		for (int c = 0; c < 4 && w > 0.0f; c++) {
			float sv = (c == 0) ? (s[0] * 0.30f + s[1] * 0.59f + s[2] * 0.11f) * 255.0f : s[c - 1] * 255.0f;
			float dv = (c == 0) ? (d[0] * 0.30f + d[1] * 0.59f + d[2] * 0.11f) * 255.0f : d[c - 1] * 255.0f;
			const uint8_t *r = l->blend_if[c];
			if (r[0] || r[1] || r[2] < 255 || r[3] < 255) w *= ref_blend_if_ramp(sv, r[0], r[1], r[2], r[3]);
			if (r[4] || r[5] || r[6] < 255 || r[7] < 255) w *= ref_blend_if_ramp(dv, r[4], r[5], r[6], r[7]);
		}
		s[3] *= w;
	}
}

static void ref_apply_knockout(float *out, const float *kb, const float *src, size_t n, float layer_op) {
	for (size_t i = 0; i < n; i++) {
		float ka = fclamp(src[i * 4 + 3] * layer_op, 0.0f, 1.0f);
		if (ka <= 0.0f) continue;
		float *o = out + i * 4, oa = o[3], ba = kb ? kb[i * 4 + 3] : 0.0f;
		float pa0 = o[0] * oa, pa1 = o[1] * oa, pa2 = o[2] * oa;
		float pb0 = kb ? kb[i * 4] * ba : 0.0f, pb1 = kb ? kb[i * 4 + 1] * ba : 0.0f, pb2 = kb ? kb[i * 4 + 2] * ba : 0.0f;
		float na = oa * (1.0f - ka) + ba * ka;
		if (na <= 1e-6f) { o[0] = o[1] = o[2] = o[3] = 0.0f; }
		else {
			float inv = 1.0f / na;
			o[0] = (pa0 * (1.0f - ka) + pb0 * ka) * inv;
			o[1] = (pa1 * (1.0f - ka) + pb1 * ka) * inv;
			o[2] = (pa2 * (1.0f - ka) + pb2 * ka) * inv;
			o[3] = na;
		}
	}
}

static void ref_read_fx_plane(const FxPlane *p, Rect lr, int w, int h, int level, float *dst) {
	if (!p->is_solid) { ref_read_rgba(&p->pixels, lr, w, h, level, dst); return; }
	size_t n = (size_t)w * h;
	float *m = pc_alloc(n * sizeof(float), MEM_SCRATCH);
	ref_read_mask(&p->pixels, lr, w, h, level, m);
	for (size_t i = 0; i < n; i++) {
		dst[i * 4] = p->solid_rgb[0]; dst[i * 4 + 1] = p->solid_rgb[1];
		dst[i * 4 + 2] = p->solid_rgb[2]; dst[i * 4 + 3] = m[i];
	}
	pc_free(m);
}

static void ref_fx_planes(const FxPlane *planes, int nplanes, Rect lr, Rect r, int w, int h, int level,
	float layer_op, bool clipped, const float *base_alpha, bool mask_fx, const float *cov, float *out) {
	size_t n = (size_t)w * h;
	float *src = pc_alloc(n * 4 * sizeof(float), MEM_SCRATCH);
	for (int k = 0; k < nplanes; k++) {
		const FxPlane *p = &planes[k];
		float op = fclamp(p->opacity * layer_op, 0.0f, 1.0f);
		if (op <= 0.0f || p->no_pixels) continue;
		ref_read_fx_plane(p, lr, w, h, level, src);
		if (mask_fx && cov) for (size_t i = 0; i < n; i++) src[i * 4 + 3] *= cov[i];
		if (clipped) for (size_t i = 0; i < n; i++) src[i * 4 + 3] *= base_alpha[i];
		ref_blend_buf(out, src, w, h, r, p->blend, op);
	}
	pc_free(src);
}

static void ref_fill_point(const Layer *l, float px, float py, float *qx, float *qy) {
	float sx = px, sy = py;
	if (layer_fill_content_linked(l)) { sx -= (float)l->ox; sy -= (float)l->oy; }
	const float *m = l->fill_inv;
	float w = m[6] * sx + m[7] * sy + m[8];
	if (fabsf(w) < 1e-12f) w = 1e-12f;
	*qx = (m[0] * sx + m[1] * sy + m[2]) / w;
	*qy = (m[3] * sx + m[4] * sy + m[5]) / w;
}

static void ref_fill_at(const Layer *l, const Document *d, int x0, int y0, int w, int h, int step, float *src) {
	size_t n = (size_t)w * h;
	if (l->fill_kind == FILL_SOLID) {
		float c[4] = { l->fill_rgb[0], l->fill_rgb[1], l->fill_rgb[2], fclamp(l->fill_rgb[3], 0.0f, 1.0f) };
		for (size_t i = 0; i < n; i++) memcpy(src + i * 4, c, 4 * sizeof(float));
		return;
	}
	if (l->fill_kind == FILL_GRADIENT) {
		Rect b = doc_bounds(d);
		FxGradLut lut;
		op_gradient_lut_build(&l->fill_grad, &lut);
		for (int y = 0; y < h; y++)
			for (int x = 0; x < w; x++) {
				int px = x0 + x * step, py = y0 + y * step;
				float qx, qy;
				ref_fill_point(l, (float)px + 0.5f, (float)py + 0.5f, &qx, &qy);
				float t = op_gradient_t(&l->fill_grad, qx, qy, b);
				float *dst = src + ((size_t)y * w + x) * 4;
				op_gradient_lut_sample(&lut, t, dst);
				if (l->fill_grad.dither) {
					float nz = (dither_noise((int)floorf(qx), (int)floorf(qy)) - 0.5f) / 255.0f;
					for (int c = 0; c < 3; c++) dst[c] = fclamp(dst[c] + nz, 0.0f, 1.0f);
				}
			}
		return;
	}
	uint8_t pbuf[32 * 16 * 4];
	PatternTile pat = { 0, 0, pbuf };
	op_pattern_builtin_tile((PatternKind)l->fill_pat_kind, l->fill_pat_fg, l->fill_pat_bg, pbuf, &pat.w, &pat.h);
	float inv_s = 1.0f / fmax2(l->fill_pat_scale, 0.05f);
	float rad = -l->fill_pat_angle * 0.0174532925f, cs = cosf(rad), sn = sinf(rad);
	for (int y = 0; y < h; y++)
		for (int x = 0; x < w; x++) {
			float qx, qy;
			ref_fill_point(l, (float)(x0 + x * step), (float)(y0 + y * step), &qx, &qy);
			op_pattern_sample(&pat, (qx * cs - qy * sn) * inv_s, (qx * sn + qy * cs) * inv_s, src + ((size_t)y * w + x) * 4);
		}
}

static void ref_source_finish(const Layer *l, int w, int h, Rect r, float *out, float *src,
	const float *knock_shallow, const float *knock_deep, bool masked, const float *cov,
	bool clipped, float *base_alpha, bool *base_loaded, float opacity, const float *shape) {
	size_t n = (size_t)w * h;
	if (masked) for (size_t i = 0; i < n; i++) src[i * 4 + 3] *= cov[i];
	if (!l->clipped) {
		for (size_t i = 0; i < n; i++) base_alpha[i] = shape ? shape[i] * (masked ? cov[i] : 1.0f) : src[i * 4 + 3];
		*base_loaded = true;
	} else if (clipped) {
		for (size_t i = 0; i < n; i++) src[i * 4 + 3] *= base_alpha[i];
	}
	if (l->knockout != 0)
		ref_apply_knockout(out, l->knockout == 1 ? knock_shallow : knock_deep, src, n, l->opacity);
	if (opacity > 0.0f) {
		ref_apply_blend_if(l, out, src, n);
		ref_blend_buf(out, src, w, h, r, l->blend, opacity);
	}
}

static void ref_compose_until(const Document *d, uint64_t parent_id, int end_li, Rect r, int level, float *out,
	const float *knock_shallow, const float *knock_deep, float *base_alpha, int depth);

static void ref_compose_list(const Document *d, uint64_t parent_id, Rect r, int level, float *out,
	const float *knock_shallow, const float *knock_deep, float *base_alpha, int depth) {
	ref_compose_until(d, parent_id, d->nlayers, r, level, out, knock_shallow, knock_deep, base_alpha, depth);
}

/* Everything the layers of parent_id below end_li show, over the whole canvas: what a Photo Look
 * that reads around itself can ever reach. No source rects, no tiles, no reuse. */
static void ref_backdrop(const Document *d, uint64_t parent_id, int end_li, Rect all, int level, float *out) {
	size_t n = (size_t)rect_w(all) * rect_h(all);
	int gi = parent_id ? doc_find_layer_by_id(d, parent_id) : -1;
	const Layer *g = gi >= 0 ? d->layers[gi] : NULL;
	bool fx = g && g->fx && g->fx->on && g->opacity > 0.0f && g->fx_stack && (g->fx_stack->next + g->fx_stack->nover > 0);
	if (g && g->blend == BLEND_PASS_THROUGH && !fx) ref_backdrop(d, g->parent_id, gi, all, level, out);
	else memset(out, 0, n * 4 * sizeof(float));
	float *base = pc_alloc(n * sizeof(float), MEM_SCRATCH);
	ref_compose_until(d, parent_id, end_li, all, level, out, NULL, NULL, base, 0);
	pc_free(base);
}

static void ref_look(const Document *d, uint64_t parent_id, int li, Rect r, int level, float *io, float mix, const float *cover) {
	const Adjust *a = &d->layers[li]->adjust;
	int m = (1 << level) - 1;
	Rect all = rect_make(0, 0, (d->w + m) >> level, (d->h + m) >> level);
	size_t n = (size_t)rect_w(r) * rect_h(r), an = (size_t)rect_w(all) * rect_h(all);
	float *src = pc_alloc(an * 4 * sizeof(float), MEM_SCRATCH), *done = pc_alloc(n * 4 * sizeof(float), MEM_SCRATCH);
	float *work = pc_alloc((adj_look_work_floats(a, r, level, d->w, d->h) + 1) * sizeof(float), MEM_SCRATCH);
	ref_backdrop(d, parent_id, li, all, level, src);
	adj_look_grade_full(src, (int)an, a);
	memcpy(done, io, n * 4 * sizeof(float));
	adj_look_grade_full(done, (int)n, a);
	adj_look_spatial(done, r, src, all, level, d->w, d->h, a, work);
	adj_look_mix(io, done, n, a, mix, cover);
	pc_free(work); pc_free(done); pc_free(src);
}

static bool ref_next_sibling_clipped(const Document *d, const Layer *l) {
	int i = 0;
	while (i < d->nlayers && d->layers[i] != l) i++;
	for (i++; i < d->nlayers; i++)
		if (d->layers[i]->parent_id == l->parent_id) return d->layers[i]->clipped;
	return false;
}

static void ref_compose_group(const Document *d, const Layer *l, Rect r, int level, float *out,
	const float *knock_shallow, const float *knock_deep, bool masked, const float *cov,
	bool clipped, float *base_alpha, bool *base_loaded, int depth) {
	int w = rect_w(r), h = rect_h(r);
	size_t n = (size_t)w * h;
	Rect lr = rect_make((r.x0 << level) - l->ox, (r.y0 << level) - l->oy, (r.x1 << level) - l->ox, (r.y1 << level) - l->oy);
	bool has_fx = l->fx && l->fx->on && l->opacity > 0.0f && l->fx_stack && (l->fx_stack->next + l->fx_stack->nover > 0);
	bool pass = (l->blend == BLEND_PASS_THROUGH) && !has_fx;
	bool base_needed = !l->clipped && depth < 9 && ref_next_sibling_clipped(d, l);
	if (depth >= 9) return;
	float *grp = pc_alloc(n * 4 * sizeof(float), MEM_SCRATCH);
	float *cbase = pc_alloc(n * sizeof(float), MEM_SCRATCH);
	if (pass) memcpy(grp, out, n * 4 * sizeof(float));
	else memset(grp, 0, n * 4 * sizeof(float));
	ref_compose_list(d, l->id, r, level, grp, pass ? knock_shallow : out, knock_deep, cbase, depth + 1);
	if (pass) {
		float op = l->opacity * l->fill_opacity;
		for (size_t i = 0; i < n; i++) {
			float m = op * (masked ? cov[i] : 1.0f) * (clipped ? base_alpha[i] : 1.0f);
			if (m <= 0.0f) continue;
			/* premultiplied mix: a straight-colour lerp darkens the result over a transparent backdrop
			 * (inside an isolated group, or an empty canvas) */
			float *o = out + i * 4;
			const float *g = grp + i * 4;
			float oa = o[3], na = oa + (g[3] - oa) * m;
			if (na <= 0.0f) { o[0] = o[1] = o[2] = o[3] = 0.0f; continue; }
			for (int c = 0; c < 3; c++) o[c] = fclamp((o[c] * oa + (g[c] * g[3] - o[c] * oa) * m) / na, 0.0f, 1.0f);
			o[3] = na;
		}
		if (base_needed) {
			memset(grp, 0, n * 4 * sizeof(float));
			ref_compose_list(d, l->id, r, level, grp, NULL, NULL, cbase, depth + 1);
			for (size_t i = 0; i < n; i++) base_alpha[i] = grp[i * 4 + 3] * (masked ? cov[i] : 1.0f);
			*base_loaded = true;
		}
		pc_free(cbase); pc_free(grp);
		return;
	}
	if (!has_fx) {
		if (masked) for (size_t i = 0; i < n; i++) grp[i * 4 + 3] *= cov[i];
		if (!l->clipped) {
			for (size_t i = 0; i < n; i++) base_alpha[i] = grp[i * 4 + 3];
			*base_loaded = true;
		} else if (clipped) {
			for (size_t i = 0; i < n; i++) grp[i * 4 + 3] *= base_alpha[i];
		}
		if (l->knockout != 0)
			ref_apply_knockout(out, l->knockout == 1 ? knock_shallow : knock_deep, grp, n, l->opacity);
		ref_apply_blend_if(l, out, grp, n);
		ref_blend_buf(out, grp, w, h, r, l->blend, l->opacity * l->fill_opacity);
	} else {
		bool mask_fx = l->mask_hides_fx;
		if (l->fx_stack->next > 0)
			ref_fx_planes(l->fx_stack->ext, l->fx_stack->next, lr, r, w, h, level, l->opacity, clipped, base_alpha, mask_fx, masked ? cov : NULL, out);
		if (l->fx_stack->nover > 0 && !mask_fx && l->knockout == 0 &&
			(l->blend == BLEND_NORMAL || l->blend == BLEND_PASS_THROUGH)) {
			float *shape = pc_alloc(n * sizeof(float), MEM_SCRATCH);
			float *pl = pc_alloc(n * 4 * sizeof(float), MEM_SCRATCH);
			float fill = fclamp(l->fill_opacity, 0.0f, 1.0f);
			for (size_t i = 0; i < n; i++) {
				shape[i] = grp[i * 4 + 3];
				grp[i * 4 + 3] = shape[i] > 0.5f / 255.0f ? fill : 0.0f;
			}
			for (int k = 0; k < l->fx_stack->nover; k++) {
				const FxPlane *p = &l->fx_stack->over[k];
				float op = fclamp(p->opacity, 0.0f, 1.0f);
				if (p->shades_composite || op <= 0.0f) continue;
				if (p->no_pixels) {
					for (size_t i = 0; i < n; i++) {
						pl[i * 4] = p->solid_rgb[0]; pl[i * 4 + 1] = p->solid_rgb[1];
						pl[i * 4 + 2] = p->solid_rgb[2]; pl[i * 4 + 3] = shape[i] > 0.5f / 255.0f ? 1.0f : 0.0f;
					}
					ref_blend_buf(grp, pl, w, h, r, p->blend, op);
					continue;
				}
				ref_read_fx_plane(p, lr, w, h, level, pl);
				ref_blend_buf(grp, pl, w, h, r, p->blend, op);
			}
			for (size_t i = 0; i < n; i++) grp[i * 4 + 3] *= fminf(shape[i], 1.0f);
			ref_source_finish(l, w, h, r, out, grp, knock_shallow, knock_deep, masked, cov, clipped, base_alpha, base_loaded,
				l->opacity, shape);
			for (int k = 0; k < l->fx_stack->nover; k++)
				if (l->fx_stack->over[k].shades_composite)
					ref_fx_planes(&l->fx_stack->over[k], 1, lr, r, w, h, level, l->opacity, clipped, base_alpha, false, masked ? cov : NULL, out);
			pc_free(pl); pc_free(shape);
		} else {
			ref_source_finish(l, w, h, r, out, grp, knock_shallow, knock_deep, masked, cov, clipped, base_alpha, base_loaded,
				l->opacity * l->fill_opacity, NULL);
			if (l->fx_stack->nover > 0)
				ref_fx_planes(l->fx_stack->over, l->fx_stack->nover, lr, r, w, h, level, l->opacity, clipped, base_alpha, mask_fx, masked ? cov : NULL, out);
		}
	}
	pc_free(cbase); pc_free(grp);
}

static void ref_compose_raster(const Layer *l, const Document *d, Rect lr, Rect r, int level, float *out,
	const float *knock_shallow, const float *knock_deep, bool masked, const float *cov,
	bool clipped, float *base_alpha, bool *base_loaded) {
	int w = rect_w(r), h = rect_h(r);
	size_t n = (size_t)w * h;
	float *src = pc_alloc(n * 4 * sizeof(float), MEM_SCRATCH);
	bool mask_fx = l->mask_hides_fx;
	bool has_fx = l->fx && l->fx->on && l->opacity > 0.0f && l->fx_stack && (l->fx_stack->next > 0 || l->fx_stack->nover > 0);
	if (has_fx && l->fx_stack->next > 0)
		ref_fx_planes(l->fx_stack->ext, l->fx_stack->next, lr, r, w, h, level, l->opacity, clipped, base_alpha, mask_fx, masked ? cov : NULL, out);
	if (l->kind == LAYER_FILL) {
		ref_fill_at(l, d, r.x0, r.y0, w, h, 1 << level, src);
		ref_source_finish(l, w, h, r, out, src, knock_shallow, knock_deep, masked, cov, clipped, base_alpha, base_loaded,
			l->opacity * l->fill_opacity, NULL);
	} else if (has_fx && l->fx_stack->nover > 0 && !mask_fx && l->knockout == 0 &&
		(l->blend == BLEND_NORMAL || l->blend == BLEND_PASS_THROUGH)) {
		float *shape = pc_alloc(n * sizeof(float), MEM_SCRATCH);
		float *pl = pc_alloc(n * 4 * sizeof(float), MEM_SCRATCH);
		float fill = fclamp(l->fill_opacity, 0.0f, 1.0f);
		if (l->recipe) ops_recipe_read_rgba(l->recipe, lr, w, h, level, src);
		else ref_read_rgba(&l->pixels, lr, w, h, level, src);
		for (size_t i = 0; i < n; i++) {
			shape[i] = src[i * 4 + 3];
			src[i * 4 + 3] = shape[i] > 0.5f / 255.0f ? fill : 0.0f;
		}
		const FxStack *st = l->fx_stack;
		for (int k = 0; k < st->nover; k++) {
			const FxPlane *p = &st->over[k];
			float op = fclamp(p->opacity, 0.0f, 1.0f);
			if (p->shades_composite || op <= 0.0f) continue;
			if (p->no_pixels) {
				for (size_t i = 0; i < n; i++) {
					pl[i * 4] = p->solid_rgb[0]; pl[i * 4 + 1] = p->solid_rgb[1];
					pl[i * 4 + 2] = p->solid_rgb[2]; pl[i * 4 + 3] = shape[i] > 0.5f / 255.0f ? 1.0f : 0.0f;
				}
				ref_blend_buf(src, pl, w, h, r, p->blend, op);
				continue;
			}
			ref_read_fx_plane(p, lr, w, h, level, pl);
			ref_blend_buf(src, pl, w, h, r, p->blend, op);
		}
		for (size_t i = 0; i < n; i++) src[i * 4 + 3] *= fminf(shape[i], 1.0f);
		ref_source_finish(l, w, h, r, out, src, knock_shallow, knock_deep, masked, cov, clipped, base_alpha, base_loaded, l->opacity, shape);
		for (int k = 0; k < st->nover; k++)
			if (st->over[k].shades_composite)
				ref_fx_planes(&st->over[k], 1, lr, r, w, h, level, l->opacity, clipped, base_alpha, false, masked ? cov : NULL, out);
		pc_free(pl); pc_free(shape); pc_free(src);
		return;
	} else {
		if (l->recipe) ops_recipe_read_rgba(l->recipe, lr, w, h, level, src);
		else ref_read_rgba(&l->pixels, lr, w, h, level, src);
		ref_source_finish(l, w, h, r, out, src, knock_shallow, knock_deep, masked, cov, clipped, base_alpha, base_loaded,
			l->opacity * l->fill_opacity, NULL);
	}
	if (has_fx && l->fx_stack->nover > 0)
		ref_fx_planes(l->fx_stack->over, l->fx_stack->nover, lr, r, w, h, level, l->opacity, clipped, base_alpha, mask_fx, masked ? cov : NULL, out);
	pc_free(src);
}

static void ref_compose_until(const Document *d, uint64_t parent_id, int end_li, Rect r, int level, float *out,
	const float *knock_shallow, const float *knock_deep, float *base_alpha, int depth) {
	int w = rect_w(r), h = rect_h(r);
	size_t n = (size_t)w * h;
	float *cov = pc_alloc(n * sizeof(float), MEM_SCRATCH);
	bool base_visible = false, base_loaded = false;
	int quantum = d->depth == SAMPLE_U16 ? 65535 : d->depth == SAMPLE_F32 ? 0 : 255;
	for (int li = 0; li < end_li; li++) {
		const Layer *l = d->layers[li];
		if (l->parent_id != parent_id) continue;
		if (!l->clipped) { base_visible = l->visible; base_loaded = false; }
		if (!l->visible || (l->clipped && !base_visible)) continue;
		Rect lr = rect_make((r.x0 << level) - l->ox, (r.y0 << level) - l->oy, (r.x1 << level) - l->ox, (r.y1 << level) - l->oy);
		bool masked = l->has_mask && l->mask_enabled;
		if (masked) ref_read_mask(&l->mask, lr, w, h, level, cov);
		if (l->kind == LAYER_ADJUSTMENT) {
			float opacity = l->opacity * l->fill_opacity;
			bool clipped = l->clipped && base_loaded;
			const float *cover = NULL;
			if (masked || clipped) {
				for (size_t i = 0; i < n; i++)
					cov[i] = (masked ? cov[i] : 1.0f) * (clipped ? base_alpha[i] : 1.0f);
				cover = cov;
			}
			bool look = l->adjust.kind == ADJ_PHOTO_LOOK && adj_look_has_spatial(&l->adjust);
			if (l->blend == BLEND_NORMAL || l->blend == BLEND_PASS_THROUGH) {
				if (look) ref_look(d, parent_id, li, r, level, out, opacity, cover);
				else adjust_apply(out, (int)n, &l->adjust, opacity, cover, quantum);
			} else {
				float *adj = pc_alloc(n * 4 * sizeof(float), MEM_SCRATCH);
				memcpy(adj, out, n * 4 * sizeof(float));
				if (look) ref_look(d, parent_id, li, r, level, adj, 1.0f, NULL);
				else adjust_apply(adj, (int)n, &l->adjust, 1.0f, NULL, quantum);
				for (size_t i = 0; i < n; i++) {
					float a = opacity * (cover ? cover[i] : 1.0f);
					if (a > 0.0f) composite(l->blend, out + i * 4, adj + i * 4, a, out + i * 4);
				}
				pc_free(adj);
			}
			continue;
		}
		if (l->kind == LAYER_GROUP) {
			ref_compose_group(d, l, r, level, out, knock_shallow, knock_deep, masked, cov, l->clipped && base_loaded, base_alpha, &base_loaded, depth);
			continue;
		}
		if (l->kind == LAYER_FILL && false) continue;
		ref_compose_raster(l, d, lr, r, level, out, knock_shallow, knock_deep, masked, cov, l->clipped && base_loaded, base_alpha, &base_loaded);
	}
	pc_free(cov);
}

static void compose_ref_region(const Document *d, Rect r, int level, float *out) {
	int w = rect_w(r), h = rect_h(r);
	size_t n = (size_t)w * h;
	memset(out, 0, n * 4 * sizeof(float));
	float *base_alpha = pc_alloc(n * sizeof(float), MEM_SCRATCH);
	ref_compose_list(d, 0, r, level, out, NULL, NULL, base_alpha, 0);
	pc_free(base_alpha);
}

#endif
