/* Exact full-resolution CPU/deferred materializer for LayerRecipe chains (L2). */
#define PC_MEM_TAG MEM_SCRATCH
#include "ops_recipe.h"
#include "ops.h"
#include "filters.h"
#include "raster_defer.h"
#include "job.h"
#include "trace/trace.h"
#include <math.h>
#include <string.h>

static void apply_invert_buf(float *px, size_t np, Rect r, Rect area) {
	int w = rect_w(r);
	for (int y = r.y0; y < r.y1; y++) {
		if (y < area.y0 || y >= area.y1) continue;
		int x0 = imax(r.x0, area.x0), x1 = imin(r.x1, area.x1);
		float *row = px + ((size_t)(y - r.y0) * (size_t)w + (size_t)(x0 - r.x0)) * 4u;
		for (int x = x0; x < x1; x++, row += 4) {
			row[0] = 1.0f - row[0];
			row[1] = 1.0f - row[1];
			row[2] = 1.0f - row[2];
		}
	}
}

static void apply_fill_buf(float *px, Rect r, const RecipeNode *n) {
	Rect is = rect_isect(r, n->area);
	if (rect_is_empty(is)) return;
	int w = rect_w(r);
	for (int y = is.y0; y < is.y1; y++) {
		float *row = px + ((size_t)(y - r.y0) * (size_t)w + (size_t)(is.x0 - r.x0)) * 4u;
		for (int x = is.x0; x < is.x1; x++, row += 4) {
			if (n->preserve_alpha && row[3] <= 0.0f) continue;
			float src[4] = { n->fill_rgba[0], n->fill_rgba[1], n->fill_rgba[2], n->fill_rgba[3] };
			float out[4];
			composite(n->fill_blend, row, src, n->fill_opacity, out);
			if (n->preserve_alpha) out[3] = row[3];
			memcpy(row, out, 16);
		}
	}
}

static void apply_adjust_buf(float *px, Rect r, const RecipeNode *n) {
	Rect is = rect_isect(r, n->area);
	if (rect_is_empty(is)) return;
	int w = rect_w(r), iw = rect_w(is);
	if (is.x0 == r.x0 && is.y0 == r.y0 && is.x1 == r.x1 && is.y1 == r.y1) {
		adjust_apply(px, w * rect_h(r), &n->adj, 1.0f, NULL, 255);
		return;
	}
	for (int y = is.y0; y < is.y1; y++) {
		float *row = px + ((size_t)(y - r.y0) * (size_t)w + (size_t)(is.x0 - r.x0)) * 4u;
		adjust_apply(row, iw, &n->adj, 1.0f, NULL, 255);
	}
}

static Rect transform_needed_src(const RecipeNode *n, Rect dst_r) {
	if (rect_is_empty(dst_r)) return rect_make(0, 0, 0, 0);
	double u0 = 1e30, v0 = 1e30, u1 = -1e30, v1 = -1e30;
	double xs[2] = { (double)dst_r.x0 + 0.5, (double)dst_r.x1 - 0.5 };
	double ys[2] = { (double)dst_r.y0 + 0.5, (double)dst_r.y1 - 0.5 };
	bool any = false;
	for (int j = 0; j < 2; j++) for (int i = 0; i < 2; i++) {
		double w = n->inv[6] * xs[i] + n->inv[7] * ys[j] + n->inv[8];
		if (n->front * w <= 1e-9) return n->src_bb;
		double u = (n->inv[0] * xs[i] + n->inv[1] * ys[j] + n->inv[2]) / w;
		double v = (n->inv[3] * xs[i] + n->inv[4] * ys[j] + n->inv[5]) / w;
		if (u < u0) u0 = u; if (u > u1) u1 = u;
		if (v < v0) v0 = v; if (v > v1) v1 = v;
		any = true;
	}
	if (!any) return rect_make(0, 0, 0, 0);
	int pad = n->interp == INTERP_BICUBIC ? 4 : 2;
	Rect sr = rect_make((int)floor(u0) - pad, (int)floor(v0) - pad, (int)ceil(u1) + pad, (int)ceil(v1) + pad);
	return rect_isect(sr, n->src_bb);
}

static void warp_buf_exact(const float *src, Rect sr, const RecipeNode *n, Rect dr, float *dst) {
	int sw = rect_w(sr), sh = rect_h(sr), dw = rect_w(dr), dh = rect_h(dr);
	memset(dst, 0, (size_t)dw * (size_t)dh * 4u * sizeof(float));
	if (sw <= 0 || sh <= 0) return;
	for (int y = 0; y < dh; y++) {
		double dy = (double)(dr.y0 + y) + 0.5;
		float *out = dst + (size_t)y * (size_t)dw * 4u;
		for (int x = 0; x < dw; x++, out += 4) {
			double dx = (double)(dr.x0 + x) + 0.5;
			double hw = n->inv[6] * dx + n->inv[7] * dy + n->inv[8];
			if (n->front * hw <= 1e-9) continue;
			double u = (n->inv[0] * dx + n->inv[1] * dy + n->inv[2]) / hw;
			double v = (n->inv[3] * dx + n->inv[4] * dy + n->inv[5]) / hw;
			if (n->interp == INTERP_NEAREST) {
				int ix = (int)floor(u) - sr.x0, iy = (int)floor(v) - sr.y0;
				if (ix >= 0 && iy >= 0 && ix < sw && iy < sh)
					memcpy(out, src + ((size_t)iy * (size_t)sw + (size_t)ix) * 4u, 16);
				continue;
			}
			double fx = u - 0.5 - sr.x0, fy = v - 0.5 - sr.y0;
			int x0 = (int)floor(fx), y0 = (int)floor(fy);
			float ax = (float)(fx - x0), ay = (float)(fy - y0);
			float acc[4] = { 0, 0, 0, 0 };
			for (int j = 0; j < 2; j++) {
				int yy = y0 + j; if (yy < 0 || yy >= sh) continue;
				float wy = j == 0 ? (1.0f - ay) : ay;
				for (int i = 0; i < 2; i++) {
					int xx = x0 + i; if (xx < 0 || xx >= sw) continue;
					const float *p = src + ((size_t)yy * (size_t)sw + (size_t)xx) * 4u;
					float w = (i == 0 ? (1.0f - ax) : ax) * wy * p[3];
					acc[0] += p[0] * w; acc[1] += p[1] * w; acc[2] += p[2] * w; acc[3] += w;
				}
			}
			if (acc[3] > 1e-6f) {
				out[0] = acc[0] / acc[3]; out[1] = acc[1] / acc[3]; out[2] = acc[2] / acc[3]; out[3] = acc[3];
			}
		}
	}
}

static void eval_node_chain(const LayerRecipe *r, int upto, Rect out_r, float *out_rgba) {
	if (rect_is_empty(out_r)) return;
	if (upto < 0) {
		surface_read_rgba_region(&r->base, out_r, out_rgba);
		return;
	}
	const RecipeNode *n = &r->nodes[upto];
	if (!n->enabled) { eval_node_chain(r, upto - 1, out_r, out_rgba); return; }

	if (n->kind == RECIPE_INVERT) {
		eval_node_chain(r, upto - 1, out_r, out_rgba);
		apply_invert_buf(out_rgba, (size_t)rect_w(out_r) * (size_t)rect_h(out_r), out_r, n->area);
	} else if (n->kind == RECIPE_ADJUST) {
		eval_node_chain(r, upto - 1, out_r, out_rgba);
		apply_adjust_buf(out_rgba, out_r, n);
	} else if (n->kind == RECIPE_FILL) {
		eval_node_chain(r, upto - 1, out_r, out_rgba);
		apply_fill_buf(out_rgba, out_r, n);
	} else if (n->kind == RECIPE_GAUSSIAN_BLUR) {
		FilterExParams p;
		memset(&p, 0, sizeof p);
		p.base.kind = FILTER_GAUSSIAN_BLUR;
		p.base.radius = n->radius;
		int grow = filter_ex_halo(&p);
		Rect dom = rect_is_empty(n->dom) ? rect_union(out_r, n->area) : n->dom;
		Rect g = rect_isect(rect_make(out_r.x0 - grow, out_r.y0 - grow, out_r.x1 + grow, out_r.y1 + grow), dom);
		if (rect_is_empty(g)) { memset(out_rgba, 0, (size_t)rect_w(out_r) * (size_t)rect_h(out_r) * 16u); return; }
		size_t gn = (size_t)rect_w(g) * (size_t)rect_h(g);
		float *in = (float *)xmalloc(gn * 4u * sizeof(float));
		float *tmp = (float *)xmalloc(gn * 4u * sizeof(float));
		eval_node_chain(r, upto - 1, g, in);
		Rect cr = rect_isect(out_r, dom);
		FilterPass fp = { in, tmp, rect_w(g), rect_h(g), g.x0, g.y0, cr.x0 - g.x0, cr.y0 - g.y0, rect_w(cr), rect_h(cr) };
		filter_ex_apply(&p, &fp, rect_w(dom), rect_h(dom), dom.x0, dom.y0);
		memset(out_rgba, 0, (size_t)rect_w(out_r) * (size_t)rect_h(out_r) * 16u);
		for (int y = cr.y0; y < cr.y1; y++) {
			const float *sr = tmp + ((size_t)(y - g.y0) * (size_t)rect_w(g) + (size_t)(cr.x0 - g.x0)) * 4u;
			float *dr = out_rgba + ((size_t)(y - out_r.y0) * (size_t)rect_w(out_r) + (size_t)(cr.x0 - out_r.x0)) * 4u;
			memcpy(dr, sr, (size_t)rect_w(cr) * 16u);
		}
		xfree(tmp); xfree(in);
	} else if (n->kind == RECIPE_TRANSFORM) {
		Rect sr = transform_needed_src(n, out_r);
		if (rect_is_empty(sr)) { memset(out_rgba, 0, (size_t)rect_w(out_r) * (size_t)rect_h(out_r) * 16u); return; }
		float *in = (float *)xmalloc((size_t)rect_w(sr) * (size_t)rect_h(sr) * 4u * sizeof(float));
		eval_node_chain(r, upto - 1, sr, in);
		warp_buf_exact(in, sr, n, out_r, out_rgba);
		xfree(in);
	}
}

void ops_recipe_eval_rect(const LayerRecipe *r, Rect out_r, float *out_rgba) {
	if (!r || rect_is_empty(out_r) || !out_rgba) return;
	PC_ZONE_BEGIN("recipe.eval_rect", CAT_CPU);
	eval_node_chain(r, r->count - 1, out_r, out_rgba);
	PC_ZONE_END();
}

void ops_recipe_eval_tile_rgba8(const LayerRecipe *r, int tx, int ty, uint8_t *out_rgba8) {
	if (!r || !out_rgba8) return;
	float *buf = (float *)xmalloc((size_t)TILE_SIZE * TILE_SIZE * 4u * sizeof(float));
	ops_recipe_eval_rect(r, tile_rect(tx, ty), buf);
	raster_pack_rgba8_simd(out_rgba8, buf, TILE_SIZE * TILE_SIZE);
	xfree(buf);
}

void ops_recipe_read_rgba(const LayerRecipe *r, Rect lr, int w, int h, int shift, float *out_rgba) {
	if (!r || !out_rgba || w <= 0 || h <= 0) return;
	if (shift <= 0) { ops_recipe_eval_rect(r, lr, out_rgba); return; }
	int st = 1 << shift;
	int fw = w * st, fh = h * st;
	if ((int64_t)fw * fh <= 1024 * 1024) {
		float *tmp = (float *)xmalloc((size_t)fw * (size_t)fh * 4u * sizeof(float));
		ops_recipe_eval_rect(r, rect_make(lr.x0, lr.y0, lr.x0 + fw, lr.y0 + fh), tmp);
		for (int y = 0; y < h; y++) for (int x = 0; x < w; x++)
			memcpy(out_rgba + ((size_t)y * w + x) * 4u, tmp + ((size_t)(y * st) * fw + (x * st)) * 4u, 16u);
		xfree(tmp);
		return;
	}
	float px[4];
	for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
		int lx = lr.x0 + x * st, ly = lr.y0 + y * st;
		ops_recipe_eval_rect(r, rect_make(lx, ly, lx + 1, ly + 1), px);
		memcpy(out_rgba + ((size_t)y * w + x) * 4u, px, 16u);
	}
}

static void recipe_tile_cb(void *ctx, int tx, int ty, uint8_t *out) {
	ops_recipe_eval_tile_rgba8((const LayerRecipe *)ctx, tx, ty, out);
}

static void recipe_tile_free(void *ctx) {
	layer_recipe_release((LayerRecipe *)ctx);
}

void ops_recipe_commit_deferred(Layer *l) {
	if (!l || !l->recipe) return;
	LayerRecipe *r = l->recipe;
	Rect bb = r->bounds;
	Surface fresh;
	surface_init(&fresh, r->base.fmt, r->base.def);
	if (!rect_is_empty(bb)) {
		TileRecipe *tr = tile_recipe_new(recipe_tile_cb, recipe_tile_free, layer_recipe_retain(r), false);
		int tx0 = tile_of(bb.x0), ty0 = tile_of(bb.y0), tx1 = tile_of(bb.x1 - 1), ty1 = tile_of(bb.y1 - 1);
		for (int ty = ty0; ty <= ty1; ty++) for (int tx = tx0; tx <= tx1; tx++)
			surface_put_tile(&fresh, tx, ty, tile_new_deferred(surface_tile_bytes(&fresh), tr, tx, ty));
		tile_recipe_release(tr);
	}
	surface_free(&l->pixels);
	l->pixels = fresh;
	layer_recipe_clear(l);
}

typedef struct {
	const LayerRecipe *r;
	int tx0, ty0, tw;
	Tile **tiles;
} MatJob;

static void mat_tile_job(void *ctx, int k) {
	MatJob *j = (MatJob *)ctx;
	int tx = j->tx0 + (k % j->tw), ty = j->ty0 + (k / j->tw);
	Tile *t = tile_new((size_t)TILE_SIZE * TILE_SIZE * 4u);
	uint8_t *dst = tile_pin_mut(t);
	ops_recipe_eval_tile_rgba8(j->r, tx, ty, dst);
	tile_unpin_mut(t);
	j->tiles[k] = t;
}

void ops_recipe_materialize_layer(Layer *l) {
	if (!l || !l->recipe) return;
	PC_ZONE_BEGIN("recipe.materialize", CAT_CPU);
	LayerRecipe *r = l->recipe;
	Rect bb = r->bounds;
	Surface fresh;
	surface_init(&fresh, r->base.fmt, r->base.def);
	if (!rect_is_empty(bb)) {
		int tx0 = tile_of(bb.x0), ty0 = tile_of(bb.y0), tx1 = tile_of(bb.x1 - 1), ty1 = tile_of(bb.y1 - 1);
		int tw = tx1 - tx0 + 1, th = ty1 - ty0 + 1, nt = tw * th;
		Tile **tiles = (Tile **)xcalloc((size_t)nt, sizeof(Tile *));
		MatJob mj = { r, tx0, ty0, tw, tiles };
		par_for(nt, mat_tile_job, &mj);
		for (int k = 0; k < nt; k++)
			surface_put_tile(&fresh, tx0 + (k % tw), ty0 + (k / tw), tiles[k]);
		xfree(tiles);
		surface_prune(&fresh);
	}
	surface_free(&l->pixels);
	l->pixels = fresh;
	layer_recipe_clear(l);
	PC_ZONE_END();
}

void ops_recipe_commit_doc_deferred(Document *d) {
	if (!d) return;
	for (int i = 0; i < d->nlayers; i++)
		if (d->layers[i]->recipe) ops_recipe_commit_deferred(doc_layer_mut(d, i));
}

void ops_recipe_materialize_doc(Document *d) {
	if (!d) return;
	for (int i = 0; i < d->nlayers; i++) {
		if (d->layers[i]->recipe) ops_recipe_materialize_layer(doc_layer_mut(d, i));
	}
}

int ops_recipe_append(Layer *l, const RecipeNode *node) {
	if (!l || !node || !layer_recipe_eligible(l)) return -1;
	if (l->recipe && l->recipe->count >= RECIPE_MAX_NODES) {
		/* Auto-checkpoint long chains into deferred tiles so chain depth stays bounded. */
		ops_recipe_commit_deferred(l);
	}
	return layer_recipe_append(l, node);
}
