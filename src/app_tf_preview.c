/* Free Transform's live preview, as the document composes it.
 *
 * It used to draw a texture between two flattened caches (the layers under and the layers over),
 * laid with Normal: wrong wherever a layer above blends otherwise, is an adjustment, has effects
 * like Bevel & Emboss, or sits in a group (Rob's PSD, 2026-11-15). Now each transformed layer is
 * swapped, while the transform is open, for its transformed pixels, sampled only where the canvas
 * reads them (the pyramid level of the view, compose.c), and the document composes as it always
 * does over the kept backdrop of the layers under them. The layers are put back before the real
 * transform is applied (app_transform_commit) or on cancel. Effects are hidden while it is open.
 *
 * On the GPU canvas the layers keep their pixels and the resident compositor samples their textures
 * through the homography (compose_gpu_tf.c). tf_preview_to_cpu swaps the pixels in as above when
 * the canvas leaves the GPU or a tile that shows one of them has to be composed on the CPU. */
#define PC_MEM_TAG MEM_UI
#include "app.h"
#include "plat.h"
#include "trace/trace.h"
#include <string.h>

typedef struct {
	int idx;
	uint8_t *tex;          /* straight RGBA8 of the layer over src (document space), scaled to fit */
	int tw, th;
	Rect src;
	Surface base;          /* what stays where the layer was: nothing, or the unselected rest */
	Surface saved_px, saved_mask;
	bool saved_has_mask, saved_fx_on, is_group, has_rest;
	int sox, soy;
} TfpLayer;

static struct {
	bool on, gpu_mode, flat_set;
	int flat_rep;          /* T1.1: index in g.l[] of the flattened representative layer */
	TfpLayer *l;
	int n;
	Rect frame, clip;      /* clip: the view the swapped-in pixels cover */
	double rect[4], quad[4][2];
	Rect last;             /* where the preview drew last */
	bool built;
	int last_preview_level;
	float *buf;
	size_t buf_cap;
} g;

/* The layer over its document rect sr into an RGBA8 texture of at most TEX_MAX a side, one source
 * row at a time (a full-canvas layer would not fit as floats). mask: its layer mask, in alpha. */
static void build_tex(TfpLayer *t, const Surface *px, const Layer *mask, int ox, int oy, Rect sr, int tex_max) {
	int sw = imax(1, rect_w(sr)), sh = imax(1, rect_h(sr));
	double k = fmin(1.0, (double)tex_max / imax(sw, sh));
	t->tw = imax(1, (int)lround(sw * k));
	t->th = imax(1, (int)lround(sh * k));
	t->src = sr;
	t->tex = xmalloc((size_t)t->tw * t->th * 4);
	float *row = xmalloc((size_t)sw * 4 * sizeof(float));
	float *mrow = mask ? xmalloc((size_t)sw * sizeof(float)) : NULL;
	for (int y = 0; y < t->th; y++) {
		int sy = sr.y0 + iclamp((int)(((y + 0.5) / t->th) * sh), 0, sh - 1);
		surface_read_rgba_region(px, rect_make(sr.x0 - ox, sy - oy, sr.x1 - ox, sy - oy + 1), row);
		if (mrow) surface_read_mask_region(&mask->mask, rect_make(sr.x0 - ox, sy - oy, sr.x1 - ox, sy - oy + 1), mrow);
		uint8_t *o = t->tex + (size_t)y * t->tw * 4;
		for (int x = 0; x < t->tw; x++, o += 4) {
			int sx = iclamp((int)(((x + 0.5) / t->tw) * sw), 0, sw - 1);
			const float *p = row + (size_t)sx * 4;
			float al = p[3] * (mrow ? mrow[sx] : 1.0f);
			for (int c = 0; c < 3; c++) o[c] = (uint8_t)(fclamp(p[c], 0, 1) * 255.0f + 0.5f);
			o[3] = (uint8_t)(fclamp(al, 0, 1) * 255.0f + 0.5f);
		}
	}
	xfree(mrow);
	xfree(row);
}

static inline int tfp_floor_f(float x) { int i = (int)x; return i - (x < (float)i); }

/* Bilinear over premultiplied texels at texture position (fx, fy): straight RGBA in out. */
static void tex_sample(const TfpLayer *t, float fx, float fy, float out[4]) {
	int x0 = tfp_floor_f(fx), y0 = tfp_floor_f(fy);
	float ax = fx - (float)x0, ay = fy - (float)y0;
	float omx = 1.0f - ax, omy = 1.0f - ay;
	float w0 = omx * omy, w1 = ax * omy, w2 = omx * ay, w3 = ax * ay;
	if (x0 >= 0 && y0 >= 0 && x0 + 1 < t->tw && y0 + 1 < t->th) {
		const uint8_t *r0 = t->tex + ((size_t)y0 * t->tw + x0) * 4;
		const uint8_t *r1 = r0 + (size_t)t->tw * 4;
		float a0 = w0 * r0[3], a1 = w1 * r0[7], a2 = w2 * r1[3], a3 = w3 * r1[7];
		float a = a0 + a1 + a2 + a3;
		if (a <= 1e-6f) { out[0] = out[1] = out[2] = out[3] = 0.0f; return; }
		float inv = 1.0f / (a * 255.0f);
		out[0] = (r0[0] * a0 + r0[4] * a1 + r1[0] * a2 + r1[4] * a3) * inv;
		out[1] = (r0[1] * a0 + r0[5] * a1 + r1[1] * a2 + r1[5] * a3) * inv;
		out[2] = (r0[2] * a0 + r0[6] * a1 + r1[2] * a2 + r1[6] * a3) * inv;
		out[3] = a * (1.0f / 255.0f);
		return;
	}
	float ws[4] = { w0, w1, w2, w3 };
	int xs[4] = { x0, x0 + 1, x0, x0 + 1 }, ys[4] = { y0, y0, y0 + 1, y0 + 1 };
	float r = 0.0f, gr = 0.0f, b = 0.0f, a = 0.0f;
	for (int i = 0; i < 4; i++) {
		if (xs[i] < 0 || ys[i] < 0 || xs[i] >= t->tw || ys[i] >= t->th) continue;
		const uint8_t *p = t->tex + ((size_t)ys[i] * t->tw + xs[i]) * 4;
		float w = ws[i] * (float)p[3];
		r += p[0] * w; gr += p[1] * w; b += p[2] * w; a += w;
	}
	if (a <= 1e-6f) { out[0] = out[1] = out[2] = out[3] = 0.0f; return; }
	float inv = 1.0f / (a * 255.0f);
	out[0] = r * inv; out[1] = gr * inv; out[2] = b * inv;
	out[3] = a * (1.0f / 255.0f);
}

/* A texel per pixel up to these sides; more layers share the GPU atlas cleanly. */
static int tex_max_for(int n) { return n == 1 ? 2048 : n <= 4 ? 1024 : n <= 32 ? 512 : n <= 256 ? 256 : 128; }

typedef struct {
	const Document *d;
	TfpLayer *ls;
	Rect frame;
	int n, tex_max;
} BuildTexJob;

static void build_tex_worker(void *ctx, int i) {
	BuildTexJob *j = ctx;
	TfpLayer *t = &j->ls[i];
	if (t->is_group) return;
	const Layer *l = j->d->layers[t->idx];
	const Layer *mask = l->has_mask && l->mask_enabled ? l : NULL;
	Rect sr = engine_transform_bounds(j->d, l);
	if (j->n > 1 || j->d->has_selection) {
		Rect cb = surface_content_bounds(&l->pixels);
		sr = rect_make(cb.x0 + l->ox, cb.y0 + l->oy, cb.x1 + l->ox, cb.y1 + l->oy);
	}
	build_tex(t, &l->pixels, mask, l->ox, l->oy, rect_is_empty(sr) ? j->frame : sr, j->tex_max);
}

/* T1.1: Check if the transform set is safe to flatten into one texture. */
static bool tfp_can_flatten(const Document *d, const int *idx, int n, int *out_rep) {
	if (!d || !idx || n <= 1 || cphoto_env_opt_in("CPHOTO_TF_NO_FLAT_SET")) return false;
	uint8_t *in = xcalloc((size_t)d->nlayers, 1);
	int lo = d->nlayers, hi = -1;
	for (int i = 0; i < n; i++) {
		int k = idx[i];
		if (k < 0 || k >= d->nlayers) { xfree(in); return false; }
		in[k] = 1; lo = imin(lo, k); hi = imax(hi, k);
		if (d->layers[k]->knockout != 0) { xfree(in); return false; }
	}
	/* Nothing outside the set may clip into it. */
	for (int k = hi + 1; k < d->nlayers; k++) {
		if (!d->layers[k]->clipped) break;
		if (!in[k]) { xfree(in); return false; }
	}
	/* Case 1: exactly one group (topmost in idx) + its descendants, blend != Pass Through. */
	const Layer *top = d->layers[hi];
	if (top->kind == LAYER_GROUP && top->blend != BLEND_PASS_THROUGH) {
		bool ok = true;
		for (int i = 0; i < n && ok; i++)
			if (idx[i] != hi && !doc_is_descendant(d, idx[i], top->id)) ok = false;
		if (ok) {
			for (int k = 0; k < hi; k++)
				if (!in[k] && doc_is_descendant(d, k, top->id)) { ok = false; break; }
		}
		xfree(in);
		if (ok) { *out_rep = hi; return true; }
		return false;
	}
	/* Case 2: contiguous run of top-level Normal, unmasked, 100% fill non-group/adj layers. */
	/* the top layer's own entry applies its opacity to the whole texture: it must be 1; a clipped
	 * bottom layer would lose its base, which is outside the set */
	bool ok = (hi - lo + 1 == n) && d->layers[hi]->opacity >= 1.0f && !d->layers[lo]->clipped;
	for (int k = lo; k <= hi && ok; k++) {
		const Layer *l = d->layers[k];
		if (!in[k] || l->parent_id != 0 || l->kind == LAYER_GROUP || l->kind == LAYER_ADJUSTMENT) ok = false;
		if (l->blend != BLEND_NORMAL || (l->has_mask && l->mask_enabled) || l->fill_opacity < 1.0f) ok = false;
	}
	xfree(in);
	if (ok) { *out_rep = hi; return true; }
	return false;
}

typedef struct {
	const Document *sub;
	uint8_t *tex;
	Rect sr;
	int tw, th, sw, sh, ntx, tx0, ty0;
} FlatTileJob;

static void tfp_flat_tile_worker(void *ctx, int ti) {
	FlatTileJob *j = ctx;
	int tx = j->tx0 + (ti % j->ntx), ty = j->ty0 + (ti / j->ntx);
	Rect tr = rect_isect(tile_rect(tx, ty), j->sr);
	if (rect_is_empty(tr)) return;
	int rw = rect_w(tr), rh = rect_h(tr);
	float *fbuf = xmalloc((size_t)rw * rh * 4 * sizeof(float));
	compose_region(j->sub, tr, fbuf);
	int y0 = imax(0, (int)floor(((double)(tr.y0 - j->sr.y0) / j->sh) * j->th));
	int y1 = imin(j->th, (int)ceil(((double)(tr.y1 - j->sr.y0) / j->sh) * j->th));
	int x0 = imax(0, (int)floor(((double)(tr.x0 - j->sr.x0) / j->sw) * j->tw));
	int x1 = imin(j->tw, (int)ceil(((double)(tr.x1 - j->sr.x0) / j->sw) * j->tw));
	for (int y = y0; y < y1; y++) {
		int sy = j->sr.y0 + iclamp((int)(((y + 0.5) / j->th) * j->sh), 0, j->sh - 1);
		if (sy < tr.y0 || sy >= tr.y1) continue;
		uint8_t *o = j->tex + ((size_t)y * j->tw + x0) * 4u;
		for (int x = x0; x < x1; x++, o += 4) {
			int sx = j->sr.x0 + iclamp((int)(((x + 0.5) / j->tw) * j->sw), 0, j->sw - 1);
			if (sx < tr.x0 || sx >= tr.x1) continue;
			const float *p = fbuf + ((size_t)(sy - tr.y0) * rw + (sx - tr.x0)) * 4u;
			for (int c = 0; c < 4; c++) o[c] = (uint8_t)(fclamp(p[c], 0.0f, 1.0f) * 255.0f + 0.5f);
		}
	}
	xfree(fbuf);
}

static bool tfp_build_flat_tex(const Document *d, const int *idx, int n, Rect sr, TfpLayer *out) {
	sr = rect_isect(sr, doc_bounds(d));
	if (rect_is_empty(sr)) return false;
	int sw = imax(1, rect_w(sr)), sh = imax(1, rect_h(sr));
	double k = fmin(1.0, 4096.0 / imax(sw, sh));
	out->tw = imax(1, (int)lround(sw * k));
	out->th = imax(1, (int)lround(sh * k));
	out->src = sr;
	out->tex = xcalloc((size_t)out->tw * out->th, 4u);
	Document sub = *d;
	sub.layers = xmalloc((size_t)n * sizeof(const Layer *));
	sub.nlayers = 0; sub.cap = n; sub.hot = NULL; sub.hot_lock = 0; sub.kids = NULL; sub.kids_lock = 0;
	/* document order, whatever order the selection came in; a group is composed as a root at 100 %
	 * and Normal, because its preview entry applies its parent placement, opacity and blend once */
	Layer top;
	for (int k = 0; k < d->nlayers; k++) for (int i = 0; i < n; i++) if (idx[i] == k) {
		const Layer *l = d->layers[k];
		if (l->kind == LAYER_GROUP && sub.nlayers == n - 1) { /* the set's top: the group itself */
			top = *l; top.parent_id = 0; top.opacity = 1.0f; top.fill_opacity = 1.0f; top.blend = BLEND_NORMAL; l = &top;
		}
		sub.layers[sub.nlayers++] = l;
		break;
	}
	int tx0 = floor_div(sr.x0, TILE_SIZE), ty0 = floor_div(sr.y0, TILE_SIZE);
	int tx1 = floor_div(sr.x1 - 1, TILE_SIZE), ty1 = floor_div(sr.y1 - 1, TILE_SIZE);
	int ntx = tx1 - tx0 + 1, nty = ty1 - ty0 + 1;
	FlatTileJob job = { &sub, out->tex, sr, out->tw, out->th, sw, sh, ntx, tx0, ty0 };
	par_for(ntx * nty, tfp_flat_tile_worker, &job);
	doc_kids_free(&sub);
	xfree(sub.layers);
	return true;
}

/* The layers' textures in one buffer on the view's compositor. */
static bool tfp_upload_gpu(const Document *d) {
	if (g.flat_set && g.flat_rep >= 0 && g.flat_rep < g.n) {
		const TfpLayer *t = &g.l[g.flat_rep];
		size_t cnt = (size_t)t->tw * (size_t)t->th;
		if (cnt == 0 || cnt > (128u << 20)) return false;
		GpuTfLayer gl = { d->layers[t->idx]->id, 0u, t->tw, t->th, t->src, t->src };
		if (!compose_gpu_tf_begin(compose_gpu_view_cg(), &gl, 1, (const uint32_t *)t->tex, cnt)) return false;
		uint64_t *hids = xmalloc((size_t)g.n * sizeof(uint64_t));
		int nh = 0;
		for (int i = 0; i < g.n; i++)
			if (i != g.flat_rep) hids[nh++] = d->layers[g.l[i].idx]->id;
		compose_gpu_tf_set_hidden(hids, nh);
		xfree(hids);
		return true;
	}
	size_t total = 0;
	int ng = 0, gi = 0;
	for (int i = 0; i < g.n; i++) if (!g.l[i].is_group) { total += (size_t)g.l[i].tw * (size_t)g.l[i].th; ng++; }
	int max_g = cphoto_env_opt_in("CPHOTO_TF_MAX64") ? 64 : 4096;
	if (ng == 0 || ng > max_g || total > (128u << 20)) return false;
	uint32_t *atlas = xmalloc_try(total * 4u);
	if (!atlas) return false;
	GpuTfLayer *gl = xcalloc((size_t)ng, sizeof(GpuTfLayer));
	size_t off = 0;
	for (int i = 0; i < g.n; i++) {
		const TfpLayer *t = &g.l[i];
		if (t->is_group) continue;
		size_t cnt = (size_t)t->tw * (size_t)t->th;
		memcpy(atlas + off, t->tex, cnt * 4u);
		gl[gi++] = (GpuTfLayer){ d->layers[t->idx]->id, (uint32_t)off, t->tw, t->th, t->src, t->src };
		off += cnt;
	}
	bool ok = compose_gpu_tf_begin(compose_gpu_view_cg(), gl, ng, atlas, total);
	xfree(gl);
	xfree(atlas);
	return ok;
}

/* Puts the layer's preview pixels in its place: what stays there, no offset. */
static void tfp_swap_in(const Document *d, TfpLayer *t, Layer *l) {
	float zero[4] = { 0, 0, 0, 0 };
	if (!t->has_rest) surface_init(&t->base, pf_make(d->mode, d->depth, true), zero);
	surface_clone(&l->pixels, &t->base);
	l->ox = l->oy = 0;
}

static void preview_begin(App *a, const int *idx, int n, bool use_sel, Rect frame, bool want_gpu) {
	Session *s = &a->s;
	Document *d = s->doc;
	tf_preview_end(a);
	g.l = xcalloc((size_t)n, sizeof(TfpLayer));
	g.n = n;
	g.frame = frame;
	int lo = d->nlayers, hi = -1;
	Rect area = rect_make(0, 0, 0, 0);
	/* a Blend If layer uses the same entry fields, a lifted selection leaves pixels behind */
	for (int i = 0; i < n; i++) {
		const Layer *l = d->layers[idx[i]];
		if (use_sel || (l->kind != LAYER_GROUP && !layer_blend_if_is_default(l))) want_gpu = false;
	}
	bool par_tex = !use_sel && n >= 4;
	int flat_rep_doc = -1;
	g.flat_set = want_gpu && !use_sel && tfp_can_flatten(d, idx, n, &flat_rep_doc); /* the CPU preview warps each layer */
	g.flat_rep = -1;
	if (g.flat_set) par_tex = false;
	for (int i = 0; i < n; i++) {
		TfpLayer *t = &g.l[i];
		Layer *l = doc_layer_mut(d, idx[i]);
		t->idx = idx[i];
		if (g.flat_set && idx[i] == flat_rep_doc) g.flat_rep = i;
		lo = imin(lo, idx[i]);
		hi = imax(hi, idx[i]);
		if (l->kind == LAYER_GROUP) {
			t->is_group = true;
			t->saved_px = l->pixels;
			t->saved_mask = l->mask;
			t->saved_has_mask = l->has_mask;
			t->saved_fx_on = l->fx && l->fx->on;
			t->sox = l->ox; t->soy = l->oy;
			continue;
		}
		if (!par_tex && !g.flat_set) {
			const Layer *mask = l->has_mask && l->mask_enabled ? l : NULL;
			if (use_sel && l->kind == LAYER_RASTER) { /* the selected pixels move, the rest stays */
				Surface lifted, rest;
				Surface px;
				surface_clone(&px, &l->pixels);
				if (!px.fmt.alpha) { Surface c; surface_convert_format(&c, &px, pf_make(d->mode, d->depth, true)); surface_free(&px); px = c; }
				/* ox/oy are 0 outside a Move drag, and a transform never opens during one */
				engine_transform_split_selected(&px, &d->selection, &lifted, &rest);
				surface_free(&px);
				build_tex(t, &lifted, NULL, 0, 0, frame, tex_max_for(n));
				surface_free(&lifted);
				t->base = rest;
				t->has_rest = true;
			} else {
				Rect sr = engine_transform_bounds(d, l);
				if (n > 1 || d->has_selection) { /* the whole layer */
					Rect cb = surface_content_bounds(&l->pixels);
					sr = rect_make(cb.x0 + l->ox, cb.y0 + l->oy, cb.x1 + l->ox, cb.y1 + l->oy);
				}
				build_tex(t, &l->pixels, mask, l->ox, l->oy, rect_is_empty(sr) ? frame : sr, tex_max_for(n));
			}
			area = rect_union(area, t->src);
		}
		t->saved_px = l->pixels;
		t->saved_mask = l->mask;
		t->saved_has_mask = l->has_mask;
		t->sox = l->ox; t->soy = l->oy;
		t->saved_fx_on = l->fx && l->fx->on;
	}
	if (g.flat_set && g.flat_rep >= 0) {
		if (tfp_build_flat_tex(d, idx, n, frame, &g.l[g.flat_rep])) area = g.l[g.flat_rep].src;
		else { g.flat_set = false; g.flat_rep = -1; par_tex = true; }
	}
	if (par_tex) {
		BuildTexJob btj = { d, g.l, frame, n, tex_max_for(n) };
		par_for(n, build_tex_worker, &btj);
		for (int i = 0; i < n; i++) if (!g.l[i].is_group) area = rect_union(area, g.l[i].src);
	}
	for (int i = 0; i < n; i++) {
		if (g.l[i].is_group) continue;
		Layer *l = doc_layer_mut(d, g.l[i].idx);
		session_invalidate(s, rect_union(layer_tile_bounds(l), layer_fx_bounds(l)));
		l->has_mask = false;
		if (l->fx) l->fx->on = false;
	}
	g.gpu_mode = want_gpu && tfp_upload_gpu(d);
	if (g.flat_set && !g.gpu_mode) { /* the GPU refused the flattened texture: back to one texture per layer */
		for (int i = 0; i < n; i++) { xfree(g.l[i].tex); g.l[i].tex = NULL; }
		g.flat_set = false; g.flat_rep = -1;
		BuildTexJob btj = { d, g.l, frame, n, tex_max_for(n) };
		par_for(n, build_tex_worker, &btj);
		for (int i = 0; i < n; i++) if (!g.l[i].is_group) area = rect_union(area, g.l[i].src);
	}
	for (int i = 0; i < n; i++) {
		TfpLayer *t = &g.l[i];
		if (t->is_group) continue;
		if (g.gpu_mode) { xfree(t->tex); t->tex = NULL; }
		else tfp_swap_in(d, t, doc_layer_mut(d, t->idx));
	}
	if (g.flat_set && g.gpu_mode && g.flat_rep >= 0) { xfree(g.l[g.flat_rep].tex); g.l[g.flat_rep].tex = NULL; }
	g.on = true;
	g.built = false;
	g.last_preview_level = a->gpu_canvas_active ? compose_gpu_view_step(1.0 / a->zoom) : s->cache.preview_level;
	g.last = rect_isect(area, doc_bounds(d));
	session_invalidate(s, g.last);
	if (!a->gpu_canvas_active) cache_backdrop_begin_range(&s->cache, d, lo, hi);
}

bool tf_preview_begin(App *a, const int *idx, int n, bool use_sel, Rect frame) {
	preview_begin(a, idx, n, use_sel, frame, a->gpu_canvas_active);
	return true;
}

/* The canvas cannot show the GPU preview (it left the GPU, or a tile was composed on the CPU):
 * the same transform, with the pixels swapped in. Called before the canvas composes the frame. */
bool tf_preview_to_cpu(App *a) {
	if (!g.on || !g.gpu_mode) return false;
	PC_ZONE_BEGIN("tf.to_cpu", CAT_UI);
	int n = g.n;
	int *idx = xmalloc((size_t)n * sizeof(int));
	for (int i = 0; i < n; i++) idx[i] = g.l[i].idx;
	bool built = g.built;
	double rect[4], quad[4][2];
	memcpy(rect, g.rect, sizeof rect);
	memcpy(quad, g.quad, sizeof quad);
	preview_begin(a, idx, n, false, g.frame, false);
	if (built) tf_preview_update(a, rect, quad);
	xfree(idx);
	PC_ZONE_END();
	return true;
}

typedef struct {
	const TfpLayer *t;
	float *buf;
	int gx0, gy0, gw, step;
	double sw, sh, front;
	Homography inv;
	bool has_base;
} TfpWarpJob;

static void tfp_warp_row(void *ctx, int y) {
	const TfpWarpJob *j = ctx;
	const TfpLayer *t = j->t;
	double dy = j->gy0 + y * j->step + 0.5;
	float *row = j->buf + (size_t)y * j->gw * 4;
	bool affine = fabs(j->inv.m[6]) < 1e-12 && fabs(j->inv.m[7]) < 1e-12 && fabs(j->inv.m[8]) > 1e-12;
	if (affine) {
		double iw = 1.0 / j->inv.m[8];
		double sx = (double)t->tw / j->sw, sy = (double)t->th / j->sh;
		double dx0 = j->gx0 + 0.5;
		double u0 = (j->inv.m[0] * dx0 + j->inv.m[1] * dy + j->inv.m[2]) * iw;
		double v0 = (j->inv.m[3] * dx0 + j->inv.m[4] * dy + j->inv.m[5]) * iw;
		double fx = (u0 - t->src.x0) * sx - 0.5, fy = (v0 - t->src.y0) * sy - 0.5;
		double dfx = j->inv.m[0] * j->step * iw * sx, dfy = j->inv.m[3] * j->step * iw * sy;
		for (int x = 0; x < j->gw; x++, fx += dfx, fy += dfy) {
			if (fx < -1.0 || fy < -1.0 || fx > t->tw || fy > t->th) continue;
			float sp[4], *o = row + (size_t)x * 4;
			tex_sample(t, (float)fx, (float)fy, sp);
			if (sp[3] <= 0.0f) continue;
			if (j->has_base) composite(BLEND_NORMAL, o, sp, 1.0f, o);
			else { o[0] = sp[0]; o[1] = sp[1]; o[2] = sp[2]; o[3] = sp[3]; }
		}
		return;
	}
	for (int x = 0; x < j->gw; x++) {
		double dx = j->gx0 + x * j->step + 0.5;
		if (j->front * (j->inv.m[6] * dx + j->inv.m[7] * dy + j->inv.m[8]) <= 1e-9) continue;
		double u, v;
		homography_apply(&j->inv, dx, dy, &u, &v);
		double fx = (u - t->src.x0) / j->sw * t->tw - 0.5, fy = (v - t->src.y0) / j->sh * t->th - 0.5;
		if (fx < -1.0 || fy < -1.0 || fx > t->tw || fy > t->th) continue;
		float sp[4], *o = row + (size_t)x * 4;
		tex_sample(t, (float)fx, (float)fy, sp);
		if (sp[3] <= 0.0f) continue;
		if (j->has_base) composite(BLEND_NORMAL, o, sp, 1.0f, o);
		else { o[0] = sp[0]; o[1] = sp[1]; o[2] = sp[2]; o[3] = sp[3]; }
	}
}

static void tfp_update_gpu(Session *s, Rect bb, const Homography *h, const Homography *inv, double front) {
	if (g.flat_set && g.flat_rep >= 0) {
		TfpLayer *t = &g.l[g.flat_rep];
		Rect lbb = bb;
		if (!rect_is_empty(t->src)) {
			double lx0 = 1e18, ly0 = 1e18, lx1 = -1e18, ly1 = -1e18;
			double cs[4][2] = { { t->src.x0, t->src.y0 }, { t->src.x1, t->src.y0 }, { t->src.x1, t->src.y1 }, { t->src.x0, t->src.y1 } };
			for (int c_i = 0; c_i < 4; c_i++) {
				double wx, wy; homography_apply(h, cs[c_i][0], cs[c_i][1], &wx, &wy);
				lx0 = fmin(lx0, wx); ly0 = fmin(ly0, wy); lx1 = fmax(lx1, wx); ly1 = fmax(ly1, wy);
			}
			lbb = rect_isect(rect_make((int)floor(lx0) - 2, (int)floor(ly0) - 2, (int)ceil(lx1) + 2, (int)ceil(ly1) + 2), bb);
		}
		float inv_f[9];
		for (int k = 0; k < 9; k++) inv_f[k] = (float)inv->m[k];
		compose_gpu_tf_update(inv_f, (float)front, &lbb, 1);
		PC_ZONE_BEGIN_ID(zi, "tf.invalidate", CAT_UI);
		session_invalidate(s, rect_union(g.last, bb));
		PC_ZONE_END_ID(zi);
		g.last = bb;
		return;
	}
	int ng = 0;
	for (int i = 0; i < g.n; i++) if (!g.l[i].is_group) ng++;
	Rect *bbs = xmalloc((size_t)imax(1, ng) * sizeof(Rect));
	int gi = 0;
	for (int i = 0; i < g.n; i++) {
		TfpLayer *t = &g.l[i];
		const TfpLayer *src_t = t;
		if (g.flat_set) {
			if (i != g.flat_rep) continue;
			if (t->is_group) {
				int dst_i = -1;
				for (int k = g.n - 1; k >= 0; k--) if (!g.l[k].is_group) { dst_i = k; break; }
				if (dst_i < 0) continue;
				t = &g.l[dst_i];
			}
		}
		if (t->is_group || t->idx < 0 || t->idx >= s->doc->nlayers) continue; /* GPU mode freed every texture after upload */
		Rect lbb = bb;
		if (!rect_is_empty(t->src)) {
			double lx0 = 1e18, ly0 = 1e18, lx1 = -1e18, ly1 = -1e18;
			double cs[4][2] = { { t->src.x0, t->src.y0 }, { t->src.x1, t->src.y0 }, { t->src.x1, t->src.y1 }, { t->src.x0, t->src.y1 } };
			for (int c_i = 0; c_i < 4; c_i++) {
				double wx, wy; homography_apply(h, cs[c_i][0], cs[c_i][1], &wx, &wy);
				lx0 = fmin(lx0, wx); ly0 = fmin(ly0, wy); lx1 = fmax(lx1, wx); ly1 = fmax(ly1, wy);
			}
			lbb = rect_isect(rect_make((int)floor(lx0) - 2, (int)floor(ly0) - 2, (int)ceil(lx1) + 2, (int)ceil(ly1) + 2), bb);
		}
		bbs[gi++] = lbb;
	}
	float inv_f[9];
	for (int k = 0; k < 9; k++) inv_f[k] = (float)inv->m[k];
	compose_gpu_tf_update(inv_f, (float)front, bbs, gi);
	xfree(bbs);
	PC_ZONE_BEGIN_ID(zi, "tf.invalidate", CAT_UI);
	session_invalidate(s, rect_union(g.last, bb));
	PC_ZONE_END_ID(zi);
	g.last = bb;
}

/* Rebuild the preview pixels when the quad moved (or the view's level changed). */
void tf_preview_update(App *a, const double rect[4], const double quad[4][2]) {
	if (!g.on) return;
	Session *s = &a->s;
	Document *d = s->doc;
	CompCache *c = &s->cache;
	int cur_lvl = a->gpu_canvas_active ? compose_gpu_view_step(1.0 / a->zoom) : c->preview_level;
	bool relevel = (a->gpu_canvas_active || c->edit_active) && cur_lvl != g.last_preview_level;
	/* swapped-in pixels cover the view they were made for: a pan past it needs them again */
	Rect vis = rect_isect(c->view_rect, doc_bounds(d)), seen = rect_isect(vis, g.clip);
	bool moved_out = !g.gpu_mode && !rect_is_empty(g.clip) && !rect_is_empty(vis) && memcmp(&seen, &vis, sizeof vis) != 0;
	if (g.built && !relevel && !moved_out && !memcmp(g.quad, quad, sizeof g.quad)) return;
	PC_ZONE_BEGIN("tf.preview", CAT_UI);
	{ char mn[128]; session_tile_mem_note(s, mn, sizeof mn); PC_ZONE_NOTE("%d layers path=%s %s", g.n, g.flat_set ? (g.gpu_mode ? "flat_gpu" : "flat_cpu") : (g.gpu_mode ? "gpu" : "cpu"), mn); }
	if (relevel) { /* zoomed while transforming: keep the backdrop at the new level */
		if (!a->gpu_canvas_active) {
			int lo = d->nlayers, hi = -1;
			for (int i = 0; i < g.n; i++) { lo = imin(lo, g.l[i].idx); hi = imax(hi, g.l[i].idx); }
			cache_backdrop_begin_range(c, d, lo, hi);
		}
		g.last_preview_level = cur_lvl;
	}
	memcpy(g.quad, quad, sizeof g.quad);
	memcpy(g.rect, rect, sizeof g.rect);
	g.built = true;
	Homography h, inv;
	if (!homography_rect_to_quad(rect, quad, &h) || !homography_inverse(&h, &inv)) { PC_ZONE_END(); return; }
	double minx = 1e18, miny = 1e18, maxx = -1e18, maxy = -1e18;
	for (int i = 0; i < 4; i++) {
		minx = fmin(minx, quad[i][0]); maxx = fmax(maxx, quad[i][0]);
		miny = fmin(miny, quad[i][1]); maxy = fmax(maxy, quad[i][1]);
	}
	Rect bb = rect_isect(rect_make((int)floor(minx) - 1, (int)floor(miny) - 1, (int)ceil(maxx) + 1, (int)ceil(maxy) + 1), doc_bounds(d));
	g.clip = rect_make(0, 0, 0, 0);
	if (!g.gpu_mode && !rect_is_empty(c->view_rect)) { /* the shader samples any tile the view reaches */
		Rect vr = g.clip = rect_make(c->view_rect.x0 - 256, c->view_rect.y0 - 256, c->view_rect.x1 + 256, c->view_rect.y1 + 256);
		bb = rect_isect(bb, vr);
	}
	int step = a->gpu_canvas_active ? cur_lvl : ((c->edit_active && c->edit_level > 0) ? (1 << c->edit_level) : 1);
	int gx0 = ((bb.x0 + step - 1) / step) * step, gy0 = ((bb.y0 + step - 1) / step) * step;
	int gw = bb.x1 > gx0 ? (bb.x1 - 1 - gx0) / step + 1 : 0, gh = bb.y1 > gy0 ? (bb.y1 - 1 - gy0) / step + 1 : 0;
	double cx = (quad[0][0] + quad[2][0]) * 0.5, cy = (quad[0][1] + quad[2][1]) * 0.5;
	double front = (inv.m[6] * cx + inv.m[7] * cy + inv.m[8]) >= 0.0 ? 1.0 : -1.0;
	if (g.gpu_mode) {
		tfp_update_gpu(s, bb, &h, &inv, front);
		PC_ZONE_END();
		return;
	}
	size_t need = gw > 0 && gh > 0 ? (size_t)gw * gh * 4 : 0;
	if (need > g.buf_cap) {
		xfree(g.buf);
		g.buf = xmalloc(need * sizeof(float));
		g.buf_cap = need;
	}
	float *buf = need > 0 ? g.buf : NULL;
	for (int i = 0; i < g.n; i++) {
		TfpLayer *t = &g.l[i];
		const TfpLayer *src_t = t;
		if (g.flat_set) {
			if (i != g.flat_rep) continue;
			if (t->is_group) {
				int dst_i = -1;
				for (int k = g.n - 1; k >= 0; k--) if (!g.l[k].is_group) { dst_i = k; break; }
				if (dst_i < 0) continue;
				t = &g.l[dst_i];
			}
		}
		if (t->is_group || !src_t->tex) continue;
		Layer *l = doc_layer_mut(d, t->idx);
		bool has_base = t->base.count > 0 || t->base.def[pf_channels(t->base.fmt) - 1] > 0.0f;
		/* Always reset to base instead of zeroing stale tiles from prior drag positions (avoids uploading dead zero tiles to GPU). */
		PC_ZONE_BEGIN_ID(zr, "tf.layer_reset", CAT_UI);
		surface_free(&l->pixels);
		surface_clone(&l->pixels, &t->base);
		PC_ZONE_END_ID(zr);
		if (!buf) continue;
		/* Tighten destination rect to this layer's own transformed source bounds (huge win for many layers). */
		Rect lbb = bb;
		if (g.n > 1 && !has_base && !rect_is_empty(src_t->src)) {
			double lx0 = 1e18, ly0 = 1e18, lx1 = -1e18, ly1 = -1e18;
			double cs[4][2] = { { src_t->src.x0, src_t->src.y0 }, { src_t->src.x1, src_t->src.y0 }, { src_t->src.x1, src_t->src.y1 }, { src_t->src.x0, src_t->src.y1 } };
			for (int c_i = 0; c_i < 4; c_i++) {
				double wx, wy;
				homography_apply(&h, cs[c_i][0], cs[c_i][1], &wx, &wy);
				lx0 = fmin(lx0, wx); ly0 = fmin(ly0, wy); lx1 = fmax(lx1, wx); ly1 = fmax(ly1, wy);
			}
			lbb = rect_isect(rect_make((int)floor(lx0) - 2, (int)floor(ly0) - 2, (int)ceil(lx1) + 2, (int)ceil(ly1) + 2), bb);
		}
		int lgx0 = ((lbb.x0 + step - 1) / step) * step, lgy0 = ((lbb.y0 + step - 1) / step) * step;
		int lgw = lbb.x1 > lgx0 ? (lbb.x1 - 1 - lgx0) / step + 1 : 0;
		int lgh = lbb.y1 > lgy0 ? (lbb.y1 - 1 - lgy0) / step + 1 : 0;
		if (lgw <= 0 || lgh <= 0) continue;
		size_t lneed = (size_t)lgw * lgh * 4;
		if (has_base) surface_read_rgba_step(&t->base, lgx0, lgy0, lgw, lgh, step, buf);
		else memset(buf, 0, lneed * sizeof(float));
		TfpWarpJob job = { src_t, buf, lgx0, lgy0, lgw, step, fmax(rect_w(src_t->src), 1), fmax(rect_h(src_t->src), 1), front, inv, has_base };
		PC_ZONE_BEGIN_ID(zw, "tf.warp", CAT_UI);
		par_for(lgh, tfp_warp_row, &job);
		PC_ZONE_END_ID(zw);
		PC_ZONE_BEGIN_ID(zwr, "tf.write", CAT_UI);
		if (has_base) surface_write_rgba_step(&l->pixels, lgx0, lgy0, lgw, lgh, step, buf);
		else surface_write_rgba_step_sparse(&l->pixels, lgx0, lgy0, lgw, lgh, step, buf);
		PC_ZONE_END_ID(zwr);
	}
	PC_ZONE_BEGIN_ID(zi, "tf.invalidate", CAT_UI);
	session_invalidate(s, rect_union(g.last, bb));
	PC_ZONE_END_ID(zi);
	g.last = bb;
	PC_ZONE_END();
}

void tf_preview_end(App *a) {
	if (!g.on) { xfree(g.l); g.l = NULL; g.n = 0; xfree(g.buf); g.buf = NULL; g.buf_cap = 0; return; }
	Session *s = &a->s;
	Document *d = s->doc;
	Rect area = g.last;
	if (g.gpu_mode) compose_gpu_tf_end();
	for (int i = 0; i < g.n; i++) {
		TfpLayer *t = &g.l[i];
		if (!t->is_group && d && t->idx < d->nlayers) {
			Layer *l = doc_layer_mut(d, t->idx);
			if (!g.gpu_mode) {
				surface_free(&l->pixels);
				l->pixels = t->saved_px;
				l->mask = t->saved_mask;
				l->ox = t->sox; l->oy = t->soy;
			}
			l->has_mask = t->saved_has_mask;
			if (l->fx) l->fx->on = t->saved_fx_on;
			area = rect_union(area, rect_union(layer_tile_bounds(l), layer_fx_bounds(l)));
		}
		xfree(t->tex);
		if (!g.gpu_mode) surface_free(&t->base);
	}
	xfree(g.l);
	g.l = NULL;
	g.n = 0;
	g.on = false;
	g.gpu_mode = false;
	g.flat_set = false;
	g.flat_rep = -1;
	xfree(g.buf);
	g.buf = NULL;
	g.buf_cap = 0;
	if (d) {
		cache_backdrop_end(&s->cache);
		session_invalidate(s, rect_isect(area, doc_bounds(d)));
	}
}

void tf_preview_swap_saved(App *a, bool to_saved) {
	if (!g.on || !a || !a->s.doc) return;
	Document *d = a->s.doc;
	(void)to_saved;
	for (int i = 0; i < g.n; i++) {
		TfpLayer *t = &g.l[i];
		if (t->is_group || t->idx < 0 || t->idx >= d->nlayers) continue;
		Layer *l = doc_layer_mut(d, t->idx);
		if (!g.gpu_mode) {
			Surface spx = l->pixels; l->pixels = t->saved_px; t->saved_px = spx;
			Surface sm = l->mask; l->mask = t->saved_mask; t->saved_mask = sm;
			int ox = l->ox; l->ox = t->sox; t->sox = ox;
			int oy = l->oy; l->oy = t->soy; t->soy = oy;
		}
		bool hm = l->has_mask; l->has_mask = t->saved_has_mask; t->saved_has_mask = hm;
		/* the preview hides the effects: a commit must clone them as the layer had them */
		if (l->fx) { bool on = l->fx->on; l->fx->on = t->saved_fx_on; t->saved_fx_on = on; }
	}
}
