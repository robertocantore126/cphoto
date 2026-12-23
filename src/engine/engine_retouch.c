/* Retouch tools engine dispatch (TO5 Clone/Heal + TO6 Dodge/Burn/Sponge/Blur/Sharpen/Smudge). */
#define PC_MEM_TAG MEM_STROKE
#include "inpaint.h"
#include "engine_media.h"
#include "compose.h"
#include "color.h"
#include "trace/trace.h"
#include <math.h>
#include <float.h>
#include <string.h>

#define ORIGIN_CELL 64

typedef struct {
	int cx, cy;
	float *rgba; /* 64*64*4, NaN r = untouched */
} OrigCell;

typedef struct {
	Tool tool;
	BrushSettings b;
	Surface pre, work;
	const Surface *sel;
	bool mask_mode, lock_alpha;
	bool sample_all;
	int sample_mode; /* 0 current, 1 below, 2 all */
	int spot_type;
	double clone_dx, clone_dy;
	Rect bounds, clip;
	int ctw, cth;
	float **cov;     /* COV_TILE^2 coverage tiles for Clone/Heal/Dodge/Burn */
	double last_x, last_y, carry;
	float last_p;
	bool has_last;
	double smooth_x, smooth_y;
	float smooth_p;
	bool has_smooth;
	int ndabs;
	/* Smudge state */
	int sm_rad, sm_side;
	float *sm_carry;
	OrigCell *cells;
	int ncells, capcells;
} RetouchCtx;

bool engine_is_retouch_tool(Tool t) {
	switch (t) {
	case TOOL_SPOT_HEALING: case TOOL_REMOVE: case TOOL_HEALING: case TOOL_CLONE_STAMP:
	case TOOL_BLUR: case TOOL_SHARPEN: case TOOL_SMUDGE:
	case TOOL_DODGE: case TOOL_BURN: case TOOL_SPONGE: case TOOL_MEDIA:
		return true;
	default:
		return false;
	}
}

static float *rt_cov_tile(RetouchCtx *c, int tx, int ty, bool create) {
	if (tx < 0 || ty < 0 || tx >= c->ctw || ty >= c->cth) return NULL;
	int i = ty * c->ctw + tx;
	if (!c->cov[i] && create) c->cov[i] = xcalloc(COV_TILE * COV_TILE, sizeof(float));
	return c->cov[i];
}

static float rt_cov_get(const RetouchCtx *c, int x, int y) {
	int lx = x - c->clip.x0, ly = y - c->clip.y0;
	if (lx < 0 || ly < 0) return 0.0f;
	int tx = lx / COV_TILE, ty = ly / COV_TILE;
	if (tx >= c->ctw || ty >= c->cth) return 0.0f;
	float *t = c->cov[ty * c->ctw + tx];
	return t ? t[(ly % COV_TILE) * COV_TILE + (lx % COV_TILE)] : 0.0f;
}

static void rt_cov_add(RetouchCtx *c, int x, int y, float val, float ceil_) {
	int lx = x - c->clip.x0, ly = y - c->clip.y0;
	int tx = lx / COV_TILE, ty = ly / COV_TILE;
	float *t = rt_cov_tile(c, tx, ty, true);
	if (!t) return;
	int i = (ly % COV_TILE) * COV_TILE + (lx % COV_TILE);
	float prev = t[i];
	if (prev < ceil_) t[i] = fmin2(ceil_, prev + val * (ceil_ - prev));
}

static void sample_doc_region(const Document *d, const Layer *active, int mode, Rect r, float *out) {
	if (mode == 0 || !d) {
		surface_read_rgba_region(&active->pixels, r, out);
		return;
	}
	if (mode == 2) {
		compose_region(d, r, out);
		return;
	}
	/* mode == 1: Current & Below — temporarily hide non-ancestor layers above active */
	const Layer **tl = xmalloc((size_t)d->nlayers * sizeof(const Layer *));
	Layer *copies = xmalloc((size_t)d->nlayers * sizeof(Layer));
	int ncopies = 0;
	for (int i = 0; i < d->nlayers; i++) {
		if (i > d->active && d->layers[i]->visible && !doc_is_descendant(d, d->active, d->layers[i]->id)) {
			copies[ncopies] = *d->layers[i];
			copies[ncopies].visible = false;
			tl[i] = &copies[ncopies++];
		} else {
			tl[i] = d->layers[i];
		}
	}
	Document tmp = *d;
	tmp.layers = tl; tmp.llist = NULL;
	compose_region(&tmp, r, out);
	xfree(copies);
	xfree(tl);
}

static float *orig_cell_get(RetouchCtx *c, int cx, int cy) {
	for (int i = 0; i < c->ncells; i++)
		if (c->cells[i].cx == cx && c->cells[i].cy == cy) return c->cells[i].rgba;
	if (c->ncells == c->capcells) {
		c->capcells = c->capcells ? c->capcells * 2 : 16;
		c->cells = xrealloc(c->cells, (size_t)c->capcells * sizeof(OrigCell));
	}
	float *buf = xmalloc((size_t)ORIGIN_CELL * ORIGIN_CELL * 4 * sizeof(float));
	for (int i = 0; i < ORIGIN_CELL * ORIGIN_CELL * 4; i += 4) buf[i] = NAN;
	c->cells[c->ncells++] = (OrigCell){ cx, cy, buf };
	return buf;
}

static inline float per_dab_strength(float e, float spacing) {
	return 1.0f - powf(1.0f - fclamp(e, 0.0f, 1.0f), fclamp(spacing, 0.01f, 1.0f));
}

static void apply_clone_or_tone_region(Session *s, RetouchCtx *c, Rect r, Surface *target) {
	int rw = rect_w(r), rh = rect_h(r);
	if (rw <= 0 || rh <= 0) return;
	size_t n = (size_t)rw * rh;
	float *dst = xmalloc(n * 4 * sizeof(float));
	float *src = xmalloc(n * 4 * sizeof(float));
	float *sel = c->sel ? xmalloc(n * sizeof(float)) : NULL;
	surface_read_rgba_region(&c->pre, r, dst);
	if (sel) surface_read_mask_region(c->sel, r, sel);
	if (c->tool == TOOL_CLONE_STAMP || c->tool == TOOL_HEALING) {
		int ox = (int)llround(c->clone_dx), oy = (int)llround(c->clone_dy);
		Rect sr = rect_make(r.x0 + ox, r.y0 + oy, r.x1 + ox, r.y1 + oy);
		sample_doc_region(s->doc, doc_active(s->doc), c->sample_mode, sr, src);
	}
	float op = fclamp(c->b.opacity, 0.0f, 1.0f);
	bool burn = (c->tool == TOOL_BURN);
	for (int y = 0; y < rh; y++) {
		for (int x = 0; x < rw; x++) {
			size_t i = (size_t)y * rw + x;
			float cv = rt_cov_get(c, r.x0 + x, r.y0 + y);
			if (sel) cv *= sel[i];
			if (cv <= 0.0f) continue;
			float *px = dst + i * 4;
			if (c->tool == TOOL_DODGE || c->tool == TOOL_BURN) {
				float toned[3];
				retouch_dodge_burn(px, s->dodge_exposure, (ToneRange)s->dodge_range, burn, s->dodge_protect, toned);
				float k = cv * op;
				for (int ch = 0; ch < 3; ch++) px[ch] += (toned[ch] - px[ch]) * k;
			} else {
				float a = cv * op;
				if (c->lock_alpha) composite_atop(c->b.mode, px, src + i * 4, a, px);
				else composite(c->b.mode, px, src + i * 4, a, px);
			}
		}
	}
	surface_write_rgba_region(target, r, dst);
	xfree(dst); xfree(src); xfree(sel);
}

static void apply_dab_sponge(Session *s, RetouchCtx *c, Rect r, float x0, float y0, float diam, float cos_a, float sin_a, bool ellip) {
	int rw = rect_w(r), rh = rect_h(r);
	float *buf = xmalloc((size_t)rw * rh * 4 * sizeof(float));
	surface_read_rgba_region(&c->work, r, buf);
	float flow = fclamp(c->b.flow, 0.0f, 1.0f), sp = fclamp(c->b.spacing, 0.01f, 1.0f);
	for (int y = r.y0; y < r.y1; y++) {
		for (int x = r.x0; x < r.x1; x++) {
			float cov = paint_dab_coverage((float)x + 0.5f - x0, (float)y + 0.5f - y0, diam, c->b.hardness, c->b.roundness, cos_a, sin_a, ellip);
			float k = per_dab_strength(cov * flow * 0.5f, sp);
			if (k <= 0.0f) continue;
			float *px = buf + ((size_t)(y - r.y0) * rw + (x - r.x0)) * 4;
			float out[3];
			retouch_sponge(px, k, s->sponge_saturate, s->sponge_vibrance, out);
			px[0] = out[0]; px[1] = out[1]; px[2] = out[2];
		}
	}
	surface_write_rgba_region(&c->work, r, buf);
	xfree(buf);
}

static void apply_dab_focus(Session *s, RetouchCtx *c, Rect r, float x0, float y0, float diam, float cos_a, float sin_a, bool ellip) {
	float sigma = fclamp(c->b.size * 0.03f, 1.0f, 4.0f);
	int halo = (int)ceilf(sigma * 3.0f) + 2;
	Rect wr = rect_isect(rect_make(r.x0 - halo, r.y0 - halo, r.x1 + halo, r.y1 + halo), c->clip);
	int ww = rect_w(wr), wh = rect_h(wr), rw = rect_w(r), rh = rect_h(r);
	if (ww <= 0 || wh <= 0 || rw <= 0 || rh <= 0) return;
	float *in = xmalloc((size_t)ww * wh * 4 * sizeof(float));
	float *out = xmalloc((size_t)rw * rh * 4 * sizeof(float));
	surface_read_rgba_region(&c->work, wr, in);
	if (c->tool == TOOL_SHARPEN)
		retouch_local_sharpen(in, ww, wh, r.x0 - wr.x0, r.y0 - wr.y0, r.x1 - wr.x0, r.y1 - wr.y0, 1.0f, s->focus_protect, out);
	else
		retouch_local_blur(in, ww, wh, r.x0 - wr.x0, r.y0 - wr.y0, r.x1 - wr.x0, r.y1 - wr.y0, sigma, out);
	float str = s->focus_strength, sp = fclamp(c->b.spacing, 0.01f, 1.0f);
	for (int y = r.y0; y < r.y1; y++) {
		for (int x = r.x0; x < r.x1; x++) {
			float cov = paint_dab_coverage((float)x + 0.5f - x0, (float)y + 0.5f - y0, diam, c->b.hardness, c->b.roundness, cos_a, sin_a, ellip);
			float k = per_dab_strength(cov * str, sp);
			if (k <= 0.0f) continue;
			float *wp = in + ((size_t)(y - wr.y0) * ww + (x - wr.x0)) * 4;
			const float *op = out + ((size_t)(y - r.y0) * rw + (x - r.x0)) * 4;
			for (int ch = 0; ch < 4; ch++) wp[ch] += (op[ch] - wp[ch]) * k;
		}
	}
	surface_write_rgba_region(&c->work, wr, in);
	xfree(in); xfree(out);
}

static void init_smudge_carry(Session *s, RetouchCtx *c, int cx, int cy) {
	int rad = c->sm_rad, side = c->sm_side;
	c->sm_carry = xcalloc((size_t)side * side * 4, sizeof(float));
	if (s->smudge_finger) {
		float fa = 1.0f;
		for (int i = 0; i < side * side; i++) {
			c->sm_carry[i * 4 + 0] = s->fg[0] * fa;
			c->sm_carry[i * 4 + 1] = s->fg[1] * fa;
			c->sm_carry[i * 4 + 2] = s->fg[2] * fa;
			c->sm_carry[i * 4 + 3] = fa;
		}
		return;
	}
	Rect sr = rect_make(cx - rad, cy - rad, cx + rad + 1, cy + rad + 1);
	Rect cr = rect_isect(sr, c->clip);
	if (rect_is_empty(cr)) return;
	float *tmp = xmalloc((size_t)rect_w(cr) * rect_h(cr) * 4 * sizeof(float));
	surface_read_rgba_region(&c->work, cr, tmp);
	for (int qy = 0; qy < side; qy++) {
		int y = iclamp(cy + qy - rad, cr.y0, cr.y1 - 1);
		for (int qx = 0; qx < side; qx++) {
			int x = iclamp(cx + qx - rad, cr.x0, cr.x1 - 1);
			const float *sp = tmp + ((size_t)(y - cr.y0) * rect_w(cr) + (x - cr.x0)) * 4;
			float *dp = c->sm_carry + ((size_t)qy * side + qx) * 4;
			dp[0] = sp[0] * sp[3]; dp[1] = sp[1] * sp[3]; dp[2] = sp[2] * sp[3]; dp[3] = sp[3];
		}
	}
	xfree(tmp);
}

static void apply_dab_smudge(Session *s, RetouchCtx *c, Rect r, float x0, float y0, float diam, float cos_a, float sin_a, bool ellip) {
	int cx = (int)floorf(x0), cy = (int)floorf(y0), rad = c->sm_rad, side = c->sm_side;
	if (!c->sm_carry) init_smudge_carry(s, c, cx, cy);
	Rect br = rect_isect(rect_union(r, rect_make(cx - rad, cy - rad, cx + rad + 1, cy + rad + 1)), c->clip);
	int bw = rect_w(br), bh = rect_h(br);
	if (bw <= 0 || bh <= 0) return;
	float *buf = xmalloc((size_t)bw * bh * 4 * sizeof(float));
	surface_read_rgba_region(&c->work, br, buf);
	float str = fclamp(s->smudge_strength, 0.0f, 1.0f);
	BlendMode mode = s->smudge_mode;
	for (int y = r.y0; y < r.y1; y++) {
		for (int x = r.x0; x < r.x1; x++) {
			int qx = x - cx + rad, qy = y - cy + rad;
			if (qx < 0 || qy < 0 || qx >= side || qy >= side) continue;
			float cov = paint_dab_coverage((float)x + 0.5f - x0, (float)y + 0.5f - y0, diam, c->b.hardness, c->b.roundness, cos_a, sin_a, ellip);
			float k = cov * str;
			if (k <= 0.0f) continue;
			const float *cv = c->sm_carry + ((size_t)qy * side + qx) * 4;
			float car[4] = { cv[3] > 1e-6f ? cv[0] / cv[3] : cv[0], cv[3] > 1e-6f ? cv[1] / cv[3] : cv[1],
				cv[3] > 1e-6f ? cv[2] / cv[3] : cv[2], cv[3] };
			float *px = buf + ((size_t)(y - br.y0) * bw + (x - br.x0)) * 4;
			if (mode == BLEND_NORMAL) {
				paint_mix_premul(px, car, k);
			} else {
				int gx = x >= 0 ? x / ORIGIN_CELL : (x - ORIGIN_CELL + 1) / ORIGIN_CELL;
				int gy = y >= 0 ? y / ORIGIN_CELL : (y - ORIGIN_CELL + 1) / ORIGIN_CELL;
				float *cell = orig_cell_get(c, gx, gy);
				int lx = ((x % ORIGIN_CELL) + ORIGIN_CELL) % ORIGIN_CELL;
				int ly = ((y % ORIGIN_CELL) + ORIGIN_CELL) % ORIGIN_CELL;
				float *first = cell + ((size_t)ly * ORIGIN_CELL + lx) * 4;
				if (isnan(first[0])) memcpy(first, px, 4 * sizeof(float));
				float sm[4]; memcpy(sm, px, sizeof sm);
				paint_mix_premul(sm, car, str);
				float bo[4]; composite(mode, first, sm, first[3], bo);
				for (int ch = 0; ch < 3; ch++) sm[ch] += (bo[ch] - sm[ch]) * first[3];
				paint_mix_premul(px, sm, cov);
			}
		}
	}
	for (int qy = 0; qy < side; qy++) {
		int y = cy + qy - rad;
		if (y < br.y0 || y >= br.y1) continue;
		for (int qx = 0; qx < side; qx++) {
			int x = cx + qx - rad;
			if (x < br.x0 || x >= br.x1) continue;
			const float *px = buf + ((size_t)(y - br.y0) * bw + (x - br.x0)) * 4;
			float *cv = c->sm_carry + ((size_t)qy * side + qx) * 4;
			float pa = px[3];
			cv[0] = cv[0] * str + (px[0] * pa) * (1.0f - str);
			cv[1] = cv[1] * str + (px[1] * pa) * (1.0f - str);
			cv[2] = cv[2] * str + (px[2] * pa) * (1.0f - str);
			cv[3] = cv[3] * str + pa * (1.0f - str);
		}
	}
	surface_write_rgba_region(&c->work, br, buf);
	xfree(buf);
}

static void sync_work_to_target(RetouchCtx *c, Rect r, Surface *target) {
	int rw = rect_w(r), rh = rect_h(r);
	size_t n = (size_t)rw * rh;
	float *pre = xmalloc(n * 4 * sizeof(float));
	float *wrk = xmalloc(n * 4 * sizeof(float));
	float *sel = c->sel ? xmalloc(n * sizeof(float)) : NULL;
	surface_read_rgba_region(&c->pre, r, pre);
	surface_read_rgba_region(&c->work, r, wrk);
	if (sel) surface_read_mask_region(c->sel, r, sel);
	float op = fclamp(c->b.opacity, 0.0f, 1.0f);
	for (size_t i = 0; i < n; i++) {
		float k = op * (sel ? sel[i] : 1.0f);
		if (c->lock_alpha) {
			float a = pre[i * 4 + 3];
			for (int ch = 0; ch < 3; ch++) wrk[i * 4 + ch] = pre[i * 4 + ch] + (wrk[i * 4 + ch] - pre[i * 4 + ch]) * k;
			wrk[i * 4 + 3] = a;
		} else {
			paint_mix_premul(pre + i * 4, wrk + i * 4, k);
			memcpy(wrk + i * 4, pre + i * 4, 4 * sizeof(float));
		}
	}
	surface_write_rgba_region(target, r, wrk);
	xfree(pre); xfree(wrk); xfree(sel);
}

static Rect place_retouch_dab(Session *s, RetouchCtx *c, double x, double y, float pr, Surface *target) {
	float diam = fmax2(0.5f, c->b.size * (c->b.pressure_size ? fclamp(pr, 0.0f, 1.0f) : 1.0f));
	float flow = fclamp(c->b.flow, 0.0f, 1.0f);
	float ceil_ = c->b.pressure_opacity ? fclamp(pr, 0.0f, 1.0f) : 1.0f;
	float rnd = c->b.roundness > 0.0f ? fclamp(c->b.roundness, 0.01f, 1.0f) : 1.0f;
	bool ellip = rnd < 0.999f || fabsf(c->b.angle) > 0.01f;
	float rad = -c->b.angle * 0.0174532925f;
	float ca = cosf(rad), sa = sinf(rad);
	float reach = paint_dab_reach(diam, c->b.hardness);
	Rect r = rect_isect(rect_make((int)floor(x - reach), (int)floor(y - reach), (int)ceil(x + reach) + 1, (int)ceil(y + reach) + 1), c->clip);
	if (rect_is_empty(r)) return r;
	c->ndabs++;
	if (c->cov) {
		for (int py = r.y0; py < r.y1; py++)
			for (int px = r.x0; px < r.x1; px++) {
				float cv = paint_dab_coverage((float)px + 0.5f - (float)x, (float)py + 0.5f - (float)y, diam, c->b.hardness, rnd, ca, sa, ellip);
				if (cv > 0.0f) rt_cov_add(c, px, py, cv * flow, ceil_);
			}
		if (c->tool == TOOL_SPOT_HEALING || c->tool == TOOL_REMOVE) {
			/* spot heal previews darkened overlay softly while dragging, solves on up */
			int rw = rect_w(r), rh = rect_h(r);
			float *buf = xmalloc((size_t)rw * rh * 4 * sizeof(float));
			surface_read_rgba_region(&c->pre, r, buf);
			for (int py = r.y0; py < r.y1; py++)
				for (int px = r.x0; px < r.x1; px++) {
					float cv = rt_cov_get(c, px, py);
					if (cv <= 0.0f) continue;
					float *dp = buf + ((size_t)(py - r.y0) * rw + (px - r.x0)) * 4;
					for (int ch = 0; ch < 3; ch++) dp[ch] *= (1.0f - cv * 0.35f);
				}
			surface_write_rgba_region(target, r, buf);
			xfree(buf);
		} else {
			apply_clone_or_tone_region(s, c, r, target);
		}
	} else {
		if (c->tool == TOOL_SPONGE) apply_dab_sponge(s, c, r, (float)x, (float)y, diam, ca, sa, ellip);
		else if (c->tool == TOOL_BLUR || c->tool == TOOL_SHARPEN) apply_dab_focus(s, c, r, (float)x, (float)y, diam, ca, sa, ellip);
		else if (c->tool == TOOL_SMUDGE) apply_dab_smudge(s, c, r, (float)x, (float)y, diam, ca, sa, ellip);
		sync_work_to_target(c, r, target);
	}
	return r;
}

static void add_point(Session *s, RetouchCtx *c, double x, double y, float pr, Surface *target) {
	Rect dmg = { 0, 0, 0, 0 };
	if (!c->has_last) {
		dmg = place_retouch_dab(s, c, x, y, pr, target);
		c->last_x = x; c->last_y = y; c->last_p = pr; c->has_last = true;
		c->carry = fmax(c->b.size * fmax2(c->b.spacing, 0.01f), 0.5);
	} else {
		double dx = x - c->last_x, dy = y - c->last_y, len = hypot(dx, dy);
		if (len <= 0.0) return;
		double pos = c->carry;
		int guard = 0;
		while (pos <= len && guard++ < 50000) {
			double t = pos / len;
			float p = c->last_p + (float)t * (pr - c->last_p);
			dmg = rect_union(dmg, place_retouch_dab(s, c, c->last_x + dx * t, c->last_y + dy * t, p, target));
			pos += fmax(c->b.size * (c->b.pressure_size ? fclamp(p, 0.0f, 1.0f) : 1.0f) * fmax2(c->b.spacing, 0.01f), 0.5);
		}
		c->carry = pos - len;
		c->last_x = x; c->last_y = y; c->last_p = pr;
	}
	if (!rect_is_empty(dmg)) {
		c->bounds = rect_union(c->bounds, dmg);
		session_invalidate(s, dmg);
	}
}

/* Content-Aware spot healing and the Remove tool: the hole is completed patch by patch
 * (inpaint.c, PhotoCraft inpaint.rs) from the pixels around it, a membrane where nothing can be
 * copied. PhotoCraft's Remove uses its non-local variant (nonlocal.rs: texture features, best
 * patch per pixel, gradient-domain seams), which is not ported: Remove shares this completion. */
static void complete_hole(int w, int h, const float *dst, const uint8_t *mask, float *healed) {
	size_t n = (size_t)w * h;
	uint8_t *px = xmalloc(n);
	for (size_t i = 0; i < n; i++) px[i] = mask[i] ? IPX_HOLE : IPX_SOURCE;
	memcpy(healed, dst, n * 4 * sizeof(float));
	InpaintParams p;
	inpaint_params_default(&p);
	if (!inpaint_complete(w, h, 4, healed, px, &p)) poisson_membrane_fill(w, h, 4, dst, mask, healed);
	xfree(px);
}

static void finish_healing(Session *s, RetouchCtx *c, Surface *target) {
	if (rect_is_empty(c->bounds)) return;
	/* the completion copies from around the hole: Remove reads a wider margin (remove.rs tiles
	 * keep six times the hole's thickness, 48 px at least) */
	int pad = c->tool == TOOL_REMOVE ? imax(48, (int)(c->b.size * 3.0f))
		: c->tool == TOOL_SPOT_HEALING ? imax(16, (int)(c->b.size * 1.25f)) : 2;
	Rect g = rect_isect(rect_make(c->bounds.x0 - pad, c->bounds.y0 - pad, c->bounds.x1 + pad, c->bounds.y1 + pad), c->clip);
	int w = rect_w(g), h = rect_h(g);
	if (w <= 0 || h <= 0) return;
	size_t n = (size_t)w * h;
	float *dst = xmalloc(n * 4 * sizeof(float));
	float *src = xmalloc(n * 4 * sizeof(float));
	float *healed = xmalloc(n * 4 * sizeof(float));
	float *out = xmalloc(n * 4 * sizeof(float));
	uint8_t *mask = xcalloc(n, 1);
	Layer *active = doc_active_mut(s->doc);
	int mode = (c->tool == TOOL_SPOT_HEALING || c->tool == TOOL_REMOVE) ? (c->sample_all ? 2 : 0) : c->sample_mode;
	if (mode == 0) surface_read_rgba_region(&c->pre, g, dst);
	else sample_doc_region(s->doc, active, mode, g, dst);
	for (int y = g.y0; y < g.y1; y++)
		for (int x = g.x0; x < g.x1; x++)
			if (rt_cov_get(c, x, y) > 0.0f) mask[(size_t)(y - g.y0) * w + (x - g.x0)] = 1;
	if (c->tool == TOOL_REMOVE) inpaint_close_loops(w, h, mask);   /* a stroke around an object removes it */
	bool completed = c->tool == TOOL_REMOVE || (c->tool == TOOL_SPOT_HEALING && c->spot_type == 0);
	if (c->tool == TOOL_HEALING) {
		int ox = (int)llround(c->clone_dx), oy = (int)llround(c->clone_dy);
		Rect sr = rect_make(g.x0 + ox, g.y0 + oy, g.x1 + ox, g.y1 + oy);
		if (c->sample_mode == 0) surface_read_rgba_region(&c->pre, sr, src);
		else sample_doc_region(s->doc, active, c->sample_mode, sr, src);
	} else if (completed) {
		complete_hole(w, h, dst, mask, healed);
	} else {
		/* Spot Healing: membrane fill in expanded mask + texture copy for Proximity Match */
		poisson_membrane_fill(w, h, 4, dst, mask, src);
		if (c->spot_type == 2) {
			/* Proximity Match: pick best ring block */
			int bx = w / 2, by = h / 2;
			double best_d = DBL_MAX; int bdx = 0, bdy = 0;
			int max_shift = imin(32, imax(8, (int)(c->b.size * 0.8f)));
			for (int sy = -max_shift; sy <= max_shift; sy += 4)
				for (int sx = -max_shift; sx <= max_shift; sx += 4) {
					if (sx == 0 && sy == 0) continue;
					double err = 0.0; int cnt = 0;
					for (int y = 2; y < h - 2; y += 3)
						for (int x = 2; x < w - 2; x += 3) {
							int i = y * w + x;
							if (mask[i]) continue;
							int nx = iclamp(x + sx, 0, w - 1), ny = iclamp(y + sy, 0, h - 1);
							if (mask[ny * w + nx]) continue;
							for (int k = 0; k < 3; k++) { float d = dst[i * 4 + k] - dst[(ny * w + nx) * 4 + k]; err += d * d; }
							cnt++;
						}
					if (cnt > 4 && err / cnt < best_d) { best_d = err / cnt; bdx = sx; bdy = sy; }
				}
			if (best_d < DBL_MAX)
				for (size_t i = 0; i < n; i++) if (mask[i]) {
					int x = iclamp((int)(i % w) + bdx, 0, w - 1), y = iclamp((int)(i / w) + bdy, 0, h - 1);
					if (!mask[y * w + x]) memcpy(src + i * 4, dst + (size_t)(y * w + x) * 4, 4 * sizeof(float));
				}
			(void)bx; (void)by;
		}
	}
	if (!completed) poisson_seamless_clone(w, h, 4, src, dst, mask, healed);
	surface_read_rgba_region(&c->pre, g, out);
	float *sel = c->sel ? xmalloc(n * sizeof(float)) : NULL;
	if (sel) surface_read_mask_region(c->sel, g, sel);
	float op = fclamp(c->b.opacity, 0.0f, 1.0f);
	for (int y = g.y0; y < g.y1; y++)
		for (int x = g.x0; x < g.x1; x++) {
			size_t i = (size_t)(y - g.y0) * w + (x - g.x0);
			float cov = rt_cov_get(c, x, y);
			if (cov <= 0.0f && c->tool == TOOL_REMOVE && mask[i]) cov = 1.0f;   /* enclosed by the stroke */
			float cv = cov * op * (sel ? sel[i] : 1.0f);
			if (cv <= 0.0f) continue;
			for (int k = 0; k < 4; k++) healed[i * 4 + k] = fclamp(healed[i * 4 + k], 0.0f, 1.0f);
			if (c->lock_alpha) composite_atop(c->b.mode, out + i * 4, healed + i * 4, cv, out + i * 4);
			else composite(c->b.mode, out + i * 4, healed + i * 4, cv, out + i * 4);
		}
	surface_write_rgba_region(target, g, out);
	session_invalidate(s, g);
	xfree(dst); xfree(src); xfree(healed); xfree(out); xfree(mask); xfree(sel);
}

static void ctx_free(Session *s, RetouchCtx *c) {
	if (!c) return;
	if (c->cov) {
		for (int i = 0; i < c->ctw * c->cth; i++) xfree(c->cov[i]);
		xfree(c->cov);
	}
	for (int i = 0; i < c->ncells; i++) xfree(c->cells[i].rgba);
	xfree(c->cells);
	xfree(c->sm_carry);
	surface_free(&c->pre);
	surface_free(&c->work);
	xfree(c);
	s->retouch_ctx = NULL;
}

bool engine_retouch_down(Session *s, double x, double y, float pressure, int mods) {
	if (!s || !s->doc || !engine_is_retouch_tool(s->tool)) return false;
	if (s->tool == TOOL_MEDIA) return engine_media_down(s, x, y, pressure, mods);
	bool is_to5 = (s->tool == TOOL_SPOT_HEALING || s->tool == TOOL_REMOVE || s->tool == TOOL_HEALING || s->tool == TOOL_CLONE_STAMP);
	(void)is_to5;
	if ((s->tool == TOOL_CLONE_STAMP || s->tool == TOOL_HEALING) && (mods & KMOD_ALT)) {
		s->has_clone_src = true;
		s->clone_src_x = x; s->clone_src_y = y;
		s->clone_has_anchor = false;
		session_status(s, "Clone source set", NULL);
		return true;
	}
	if ((s->tool == TOOL_CLONE_STAMP || s->tool == TOOL_HEALING) && !s->has_clone_src) {
		if (s->sv.message) s->sv.message(s->sv.app, "cphoto",
			"Alt-click to define a clone source point before painting.");
		return true;
	}
	/* only the Clone Stamp adds pixels of its own; the others change what the layer holds */
	bool adds = s->tool == TOOL_CLONE_STAMP;
	if (!(adds ? session_can_edit_pixels(s, tool_name(s->tool)) : session_can_edit_existing_pixels(s, tool_name(s->tool)))) return true;
	Document *d = s->doc;
	Layer *l = doc_active_mut(d);
	engine_bake_offset(d, l); /* the brush is in document coordinates */
	bool mask = session_paints_mask(s, l);
	Surface *target = mask ? &l->mask : &l->pixels;
	RetouchCtx *c = xcalloc(1, sizeof *c);
	c->tool = s->tool;
	c->b = s->retouch_brush;
	if (s->tool != TOOL_CLONE_STAMP && s->tool != TOOL_HEALING && s->tool != TOOL_SPOT_HEALING && s->tool != TOOL_REMOVE)
		c->b.mode = BLEND_NORMAL;
	surface_clone(&c->pre, target);
	c->clip = doc_bounds(d);
	c->sel = d->has_selection ? &d->selection : NULL;
	c->mask_mode = mask;
	c->lock_alpha = !mask && doc_layer_alpha_locked(d, d->active);
	c->sample_all = s->retouch_sample_all && !mask;
	c->sample_mode = mask ? 0 : s->clone_sample_mode;
	c->spot_type = s->spot_type;
	if (s->tool == TOOL_CLONE_STAMP || s->tool == TOOL_HEALING) {
		if (!s->clone_aligned || !s->clone_has_anchor) {
			c->clone_dx = s->clone_src_x - x;
			c->clone_dy = s->clone_src_y - y;
			s->clone_anchor_x = x; s->clone_anchor_y = y;
			s->clone_has_anchor = true;
		} else {
			c->clone_dx = s->clone_src_x - s->clone_anchor_x;
			c->clone_dy = s->clone_src_y - s->clone_anchor_y;
		}
	}
	if (is_to5 || s->tool == TOOL_DODGE || s->tool == TOOL_BURN) {
		c->ctw = (rect_w(c->clip) + COV_TILE - 1) / COV_TILE;
		c->cth = (rect_h(c->clip) + COV_TILE - 1) / COV_TILE;
		c->cov = xcalloc((size_t)c->ctw * c->cth, sizeof(float *));
	} else {
		surface_clone(&c->work, target);
		if (s->tool == TOOL_SMUDGE) {
			c->sm_rad = (int)ceilf(c->b.size * 0.5f) + 2;
			c->sm_side = 2 * c->sm_rad + 1;
		}
	}
	s->retouch_ctx = c;
	s->dragging = true;
	s->drag_tool = s->tool;
	add_point(s, c, x, y, pressure, target);
	return true;
}

void engine_retouch_move(Session *s, double x, double y, float pressure, int mods) {
	(void)mods;
	if (s && s->media_stroke) { engine_media_move(s, x, y, pressure); return; }
	RetouchCtx *c = s ? s->retouch_ctx : NULL;
	if (!c || !s->doc) return;
	Layer *l = doc_active_mut(s->doc);
	Surface *target = c->mask_mode ? &l->mask : &l->pixels;
	add_point(s, c, x, y, pressure, target);
}

void engine_retouch_up(Session *s, double x, double y, int mods) {
	(void)x; (void)y; (void)mods;
	if (s && s->media_stroke) { engine_media_up(s); return; }
	RetouchCtx *c = s ? s->retouch_ctx : NULL;
	if (!c || !s->doc) return;
	Layer *l = doc_active_mut(s->doc);
	Surface *target = c->mask_mode ? &l->mask : &l->pixels;
	if (c->tool == TOOL_HEALING || c->tool == TOOL_SPOT_HEALING || c->tool == TOOL_REMOVE) finish_healing(s, c, target);
	if (c->ndabs > 0) {
		session_record_fade(s, l, &c->pre, c->mask_mode);
		session_refresh_layer_fx(s, l);
		history_push(s, tool_name(c->tool));
	}
	ctx_free(s, c);
}

void engine_retouch_cancel(Session *s) {
	if (s && s->media_stroke) { engine_media_cancel(s); return; }
	RetouchCtx *c = s ? s->retouch_ctx : NULL;
	if (!c || !s->doc) return;
	Layer *l = doc_active_mut(s->doc);
	Surface *target = c->mask_mode ? &l->mask : &l->pixels;
	session_invalidate(s, c->bounds);
	surface_assign(target, &c->pre);
	ctx_free(s, c);
}
