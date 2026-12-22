/* Photo Look layers with a spatial part, in the compositor (L3). Distortion, CA, Detail and Lens
 * Blur write a pixel from others around it, so composing a tile needs the layer's backdrop over a
 * larger (or shifted) rect than the tile: it is composed here, on scratch of its own, rather than
 * clamped at the tile's edge, which showed as seams every 256 px. The same reach, read backwards,
 * says which tiles a change under such a layer touches (compose_look_spread). */
#define PC_MEM_TAG MEM_SCRATCH
#include "compose.h"
#include "compose_view_tiles.h"
#include "plat.h"
#include "trace/trace.h"
#include <math.h>
#include <string.h>

/* Set once a look that reads its surroundings has been composed: until then no kept tile depends on
 * its neighbours, and invalidation has nothing to look for. */
static volatile bool g_area_seen;

/* The backdrop of t_src.layer, already composed by look_backdrop for the range it starts there. */
typedef struct { const Layer *layer; float *px; Rect r; } LookSource;
static __declspec(thread) LookSource t_src;

void compose_side_begin(ComposeSide *s, bool exact) {
	memset(s, 0, sizeof *s);
	s->look = t_src.layer; s->look_px = t_src.px; s->look_r = t_src.r;
	t_src = (LookSource){ 0 };
	s->fx_tree = compose_fx_get_tree();
	compose_fx_set_tree(NULL);
	compose_kids_swap(&s->kids);
	s->exact = adj_look_set_exact(exact);
}
void compose_side_end(const ComposeSide *s) {
	DocKidTree k = s->kids;
	adj_look_set_exact(s->exact);
	compose_kids_swap(&k);
	pc_free(k.start); pc_free(k.list);
	compose_fx_set_tree(s->fx_tree);
	t_src = (LookSource){ s->look, s->look_px, s->look_r };
}

enum { SLOT_BACKDROP = 25, SLOT_WORK = 26 };

static size_t rect_n(Rect r) { return (size_t)rect_w(r) * (size_t)rect_h(r); }

static bool rect_holds(Rect a, Rect b) {
	return rect_is_empty(b) || (b.x0 >= a.x0 && b.y0 >= a.y0 && b.x1 <= a.x1 && b.y1 <= a.y1);
}

static bool area_look(const Layer *l) {
	return l->kind == LAYER_ADJUSTMENT && l->visible && l->opacity * l->fill_opacity > 0.0f && adj_look_needs_area(&l->adjust);
}

bool compose_look_is_spatial(const Layer *l) {
	return l->kind == LAYER_ADJUSTMENT && l->adjust.kind == ADJ_PHOTO_LOOK && adj_look_has_spatial(&l->adjust);
}

/* True when layer li is a top-level spatial Photo Look handled by plat_gpu_look_win32.c
 * (Detail: sharpen + lum/color NR + outliers, Optical Vignette, Effects: post-crop vignette + grain).
 * Distortion/CA and Lens Blur stay on the CPU path. */
bool compose_look_can_gpu_spatial(const Document *d, int li) {
	if (!d || li < 0 || li >= d->nlayers || CPHOTO_SW(CPHOTO_NO_GPU_LOOK)) return false;
	const Layer *l = d->layers[li];
	if (!l->visible || l->parent_id != 0 || l->clipped || !compose_look_is_spatial(l)) return false;
	if (l->blend != BLEND_NORMAL && l->blend != BLEND_PASS_THROUGH) return false;
	if ((l->has_mask && l->mask_enabled && (l->mask.count > 0 || l->mask.def[0] < 1.0f)) || l->knockout != 0 || !layer_blend_if_is_default(l)) return false;
	for (int k = li + 1; k < d->nlayers; k++) if (d->layers[k]->visible) return false;
	Adjust eff;
	adj_look_effective(&l->adjust, &eff);
	if (eff.look_opt_ca || eff.look_opt_lens || fabsf(eff.look_opt_dist) > 1e-3f ||
		fabsf(eff.look_ca_red) > 1e-3f || fabsf(eff.look_ca_blue) > 1e-3f) return false;
	if (eff.look_lb_enabled && eff.look_lb_amount > 1e-3f) return false;
	return true;
}

int compose_look_top_gpu_idx(const Document *d) {
	if (!d || CPHOTO_SW(CPHOTO_NO_GPU_LOOK)) return -1;
	for (int i = d->nlayers - 1; i >= 0; i--) {
		if (!d->layers[i]->visible) continue;
		return compose_look_can_gpu_spatial(d, i) ? i : -1;
	}
	return -1;
}

static void fill_gpu_look_params(const Layer *l, int doc_w, int doc_h, int step, uint32_t lut_idx, bool has_lut, GpuLookParams *o) {
	memset(o, 0, sizeof *o);
	Adjust eff;
	adj_look_effective(&l->adjust, &eff);
	int shift = 0;
	for (int s = step; s > 1; s >>= 1) shift++;
	o->tiles_x = (uint32_t)((doc_w + TILE_SIZE - 1) / TILE_SIZE);
	o->doc_w = (uint32_t)doc_w; o->doc_h = (uint32_t)doc_h; o->step = (uint32_t)imax(step, 1);
	o->lut_idx = lut_idx; o->has_lut = has_lut ? 1u : 0u;
	float sig_l = 0.04f + (1.0f - fclamp(eff.look_nr_detail * 0.01f, 0.0f, 1.0f)) * 0.22f;
	float sig_c = 0.05f / powf(fclamp(eff.look_nr_color_detail * 0.01f, 0.1f, 1.0f), 4.0f);
	o->nr_lum = fclamp(eff.look_nr_lum * 0.01f, 0.0f, 3.0f);
	float nr_col = fclamp(eff.look_nr_color * 0.01f, 0.0f, 3.0f);
	o->nr_keep = 1.0f - fclamp(eff.look_nr_contrast * 0.005f, 0.0f, 0.5f);
	o->inv_2sig_l2 = 1.0f / (2.0f * sig_l * sig_l);
	o->inv_2sig_c2 = 1.0f / (2.0f * sig_c * sig_c);
	o->nr_kcol = nr_col * (0.5f + fclamp(eff.look_nr_color_smooth * 0.005f, 0.0f, 0.5f));
	o->sh_amt = fclamp(eff.look_sharp_amt * 0.012f, 0.0f, 12.0f);
	o->sh_det = 0.35f + fclamp(eff.look_sharp_detail * 0.01f, 0.0f, 3.0f) * 0.65f;
	o->sh_msk = fclamp(eff.look_sharp_mask * 0.0025f, 0.0f, 0.25f);
	o->sh_step = (uint32_t)imax(1, (int)lroundf(fclamp(eff.look_sharp_rad, 0.5f, 20.0f)) >> shift);
	o->opt_vig = (eff.look_opt_vig * 0.01f) + (eff.look_opt_lens ? 0.14f : 0.0f);
	o->opt_vmid = 0.25f + fclamp(eff.look_opt_vig_mid * 0.01f, 0.0f, 1.0f) * 0.85f;
	o->vig = eff.look_vig_amount * 0.01f;
	float mid = 0.25f + fclamp(eff.look_vig_mid * 0.01f, 0.0f, 1.0f) * 0.85f;
	float feath = 0.08f + fclamp(eff.look_vig_feather * 0.01f, 0.0f, 1.0f) * 0.80f;
	float rnd = fclamp(eff.look_vig_round * 0.01f, -1.0f, 1.0f);
	bool p2 = rnd >= 0.0f;
	o->vig_p = p2 ? 2.0f : (2.0f + (-rnd) * 2.5f);
	o->vig_inv_p = 1.0f / o->vig_p;
	o->vig_lo = mid - feath * 0.5f; o->inv_feath = 1.0f / fmaxf(feath, 0.05f);
	o->vig_vhi = fclamp(eff.look_vig_hi * 0.01f, 0.0f, 1.0f);
	o->vig_style = (uint32_t)eff.look_vig_style;
	float g_amt = fclamp(eff.look_grain_amount * 0.0018f, 0.0f, 1.0f);
	float g_rough = 0.4f + fclamp(eff.look_grain_rough * 0.01f, 0.0f, 1.0f) * 0.6f;
	o->g_step = (uint32_t)imax(1, 1 + (int)(fclamp(eff.look_grain_size * 0.01f, 0.0f, 1.0f) * 3.0f));
	o->g_w0 = (1.0f - g_rough * 0.5f) * g_amt; o->g_w1 = (g_rough * 0.5f) * g_amt;
	o->mix_str = fclamp(l->adjust.look_intensity * 0.01f, 0.0f, 1.0f) * fclamp(l->opacity * l->fill_opacity, 0.0f, 1.0f);
	uint32_t fl = 0u;
	bool do_l = o->nr_lum > 1e-4f, do_c = nr_col > 1e-4f, do_o = eff.look_nr_outliers;
	if (do_l || do_c || do_o) fl |= 1u;
	if (do_l) fl |= 2u;
	if (do_c) fl |= 4u;
	if (do_o) fl |= 8u;
	if (o->sh_amt > 1e-4f) fl |= 16u;
	if (fabsf(o->opt_vig) > 1e-4f) fl |= 32u;
	if (fabsf(o->vig) > 1e-4f) fl |= 64u | (p2 ? 128u : 0u);
	if (g_amt > 1e-5f) fl |= 256u;
	o->flags = fl;
	o->halo_r = ((fl & 16u) && o->sh_step <= 3u) ? o->sh_step : ((fl & 1u) ? 1u : 0u);
}

/* pre_step[t] says pre_buf holds tile t's current pre-look pixels at that step. Any other write of the
 * tile's output (a recompose, a CPU or render-thread tile) makes them stale, so it clears the mark
 * first: halo dispatches rewrite a neighbour from pre_buf, and a stale one shows an old composite. */
void compose_look_gpu_forget(uint8_t *pre_step, int pre_nt, const uint32_t *tids, int n) {
	if (!pre_step || !tids) return;
	for (int i = 0; i < n; i++) if ((int)tids[i] < pre_nt) pre_step[tids[i]] = 0;
}

/* The parts of the view tiles that were drawn just now. Zoomed out a view tile holds many canvas tiles, and the others in it
 * already have the look on them: keeping those as "before the look" would grade them again with every change near them. */
static int drawn_parts(const ViewTileStore *vt, const uint32_t *tids, int n, int tw, int th, int step, PlatGpuLookPart *out) {
	int sh = view_step_to_shift(step), side = TILE_SIZE >> sh, mask = (1 << sh) - 1, np = 0;
	uint16_t *have = (uint16_t *)pc_calloc(VIEW_TILE_MAX_SLOTS, sizeof(uint16_t), MEM_SCRATCH);
	for (int pass = 0; pass < 2; pass++) /* counts, then writes: a view tile drawn in full is one part */
		for (int i = 0; i < n; i++) {
			uint32_t s = view_tiles_slot_for_doc(vt, step, tids[i]);
			if (s == VIEW_TILE_NONE || s >= VIEW_TILE_MAX_SLOTS) continue;
			if (!pass) { have[s]++; continue; }
			if (have[s] == UINT16_MAX) continue; /* written in full */
			int tx = (int)(tids[i] % (uint32_t)tw), ty = (int)(tids[i] / (uint32_t)tw), x0 = tx & ~mask, y0 = ty & ~mask;
			bool full = have[s] == (imin(tw, x0 + mask + 1) - x0) * (imin(th, y0 + mask + 1) - y0);
			if (full) have[s] = UINT16_MAX;
			out[np++] = full ? (PlatGpuLookPart){ s, 0, 0, TILE_SIZE } : (PlatGpuLookPart){ s, (tx & mask) * side, (ty & mask) * side, side };
		}
	pc_free(have);
	return np;
}

bool compose_look_gpu_pass(PlatGpuLook **lk, PlatGpuRes *res, ViewTileStore *vt, GpuLutSlot *luts, uint64_t gen,
                           const Document *d, int look_li, const uint32_t *pre_tids, int npre,
                           uint8_t **pre_step, int *pre_nt, int *last_li, int tw, int th, int step, const uint8_t *dirty) {
	if (!lk || !res || !vt || !d || look_li < 0 || look_li >= d->nlayers || npre <= 0) return true;
	int nt = tw * th;
	if (*pre_nt != nt || !*pre_step) { pc_free(*pre_step); *pre_step = (uint8_t *)pc_calloc((size_t)nt, 1, MEM_CACHE); *pre_nt = nt; *last_li = look_li; }
	else if (*last_li != look_li) { memset(*pre_step, 0, (size_t)nt); *last_li = look_li; }
	if (!*lk) *lk = plat_gpu_look_create(res);
	PlatGpuLookPart *parts = (PlatGpuLookPart *)pc_alloc((size_t)npre * sizeof *parts, MEM_SCRATCH);
	int np = drawn_parts(vt, pre_tids, npre, tw, th, step, parts);
	bool copy_ok = *lk && (np == 0 || plat_gpu_look_copy_pre(*lk, res, parts, np));
	pc_free(parts);
	if (!copy_ok) return false;
	for (int i = 0; i < npre; i++) if ((int)pre_tids[i] < nt) (*pre_step)[pre_tids[i]] = (uint8_t)step;
	const Layer *l = d->layers[look_li];
	bool is_3d = false, miss = false;
	uint32_t lut_idx = compose_gpu_ensure_lut(res, luts, gen, l, &is_3d, &miss);
	GpuLookParams lp;
	fill_gpu_look_params(l, d->w, d->h, step, lut_idx, !miss && is_3d, &lp);
	uint32_t *ltids = (uint32_t *)pc_alloc((size_t)(npre * 5) * 2u * sizeof(uint32_t), MEM_SCRATCH);
	uint32_t *lslots = ltids + npre * 5;
	uint8_t *seen = (uint8_t *)pc_calloc((size_t)nt, 1, MEM_SCRATCH);
	int nlook = 0, sh = view_step_to_shift(step);
	int vx0 = INT32_MAX, vy0 = INT32_MAX, vx1 = -1, vy1 = -1;
	for (int i = 0; i < npre; i++) {
		uint32_t t = pre_tids[i];
		if ((int)t < nt && !seen[t]) {
			uint32_t s = view_tiles_slot_for_doc(vt, step, t);
			if (s != VIEW_TILE_NONE) { seen[t] = 1; ltids[nlook] = t; lslots[nlook++] = s; }
		}
	}
	if (lp.halo_r > 0u || (lp.flags & 16u)) {
		static const int DX[4] = { -1, 1, 0, 0 }, DY[4] = { 0, 0, -1, 1 };
		for (int i = 0; i < npre; i++) {
			int tx = (int)(pre_tids[i] % (uint32_t)tw), ty = (int)(pre_tids[i] / (uint32_t)tw);
			for (int k = 0; k < 4; k++) {
				int nx = tx + DX[k], ny = ty + DY[k];
				if (nx < 0 || ny < 0 || nx >= tw || ny >= th) continue;
				uint32_t ni = (uint32_t)(ny * tw + nx);
				if (!seen[ni] && (*pre_step)[ni] == (uint8_t)step && !(dirty && dirty[ni])) {
					uint32_t s = view_tiles_slot_for_doc(vt, step, ni);
					if (s != VIEW_TILE_NONE) { seen[ni] = 1; ltids[nlook] = ni; lslots[nlook++] = s; }
				}
			}
		}
	}
	for (int i = 0; i < nlook; i++) {
		int tx = (int)(ltids[i] % (uint32_t)tw), ty = (int)(ltids[i] / (uint32_t)tw);
		int vx = tx >> sh, vy = ty >> sh;
		if (vx < vx0) vx0 = vx; if (vy < vy0) vy0 = vy;
		if (vx > vx1) vx1 = vx; if (vy > vy1) vy1 = vy;
	}
	bool ok = true;
	if (nlook > 0 && vx1 >= vx0 && vy1 >= vy0) {
		int gx0 = imax(0, vx0 - 1), gy0 = imax(0, vy0 - 1);
		int gw = vx1 - gx0 + 2, gh = vy1 - gy0 + 2;
		uint32_t *vtab = (uint32_t *)pc_alloc((size_t)(gw * gh) * sizeof(uint32_t), MEM_SCRATCH);
		for (int y = 0; y < gh; y++) for (int x = 0; x < gw; x++)
			vtab[y * gw + x] = view_tiles_lookup(vt, sh, gx0 + x, gy0 + y);
		lp.v_shift = (uint32_t)sh; lp.v_vx0 = (uint32_t)gx0; lp.v_vy0 = (uint32_t)gy0;
		lp.v_vw = (uint32_t)gw; lp.v_vh = (uint32_t)gh;
		PC_ZONE_BEGIN_ID(zlk, "gpu.look_spatial", CAT_GPU);
		ok = plat_gpu_look_dispatch(*lk, res, &lp, ltids, lslots, nlook, vtab, gw * gh);
		PC_ZONE_END_ID(zlk);
		pc_free(vtab);
	}
	pc_free(seen); pc_free(ltids);
	return ok;
}

/* What the layers of parent_id below index li compose to over r. A look below li is started from its
 * own backdrop, composed once over what it needs: composing straight through would have every look
 * of a stack compose all those under it again, twice the work per look. */
static void look_backdrop(const Document *d, uint64_t parent_id, int li, Rect r, float *out) {
	size_t n = rect_n(r);
	ComposeNest nest;
	compose_nest_begin(&nest);
	LookSource saved = t_src;
	int from = 0, lj = li - 1;
	while (lj >= 0 && (d->layers[lj]->parent_id != parent_id || d->layers[lj]->clipped || !area_look(d->layers[lj]))) lj--;
	if (lj >= 0 && compose_nest_room()) {
		Rect sr = rect_union(r, adj_look_source_rect(&d->layers[lj]->adjust, r, compose_shift(), d->w, d->h));
		float *px = compose_scratch_slot(SLOT_BACKDROP, rect_n(sr) * 4);
		look_backdrop(d, parent_id, lj, sr, px);
		for (int y = r.y0; y < r.y1; y++)
			memcpy(out + (size_t)(y - r.y0) * rect_w(r) * 4,
				px + ((size_t)(y - sr.y0) * rect_w(sr) + (r.x0 - sr.x0)) * 4, (size_t)rect_w(r) * 4 * sizeof(float));
		t_src = (LookSource){ d->layers[lj], px, sr };
		from = lj;
	} else {
		int gi = parent_id ? doc_find_layer_by_id(d, parent_id) : -1;
		const Layer *g = gi >= 0 ? d->layers[gi] : NULL;
		bool fx = g && g->fx && g->fx->on && g->opacity > 0.0f && g->fx_stack && (g->fx_stack->next + g->fx_stack->nover > 0);
		if (g && g->blend == BLEND_PASS_THROUGH && !fx && compose_nest_room()) look_backdrop(d, g->parent_id, gi, r, out);
		else memset(out, 0, n * 4 * sizeof(float));
	}
	compose_children(d, parent_id, from, li, r, out, compose_scratch_slot(2, n));
	t_src = saved;
	compose_nest_end(&nest);
}

void compose_look_layer(const Document *d, uint64_t parent_id, int li, Rect r, float *io, float mix, const float *cover) {
	const Layer *l = d->layers[li];
	const Adjust *a = &l->adjust;
	int shift = compose_shift();
	size_t n = rect_n(r);
	PC_ZONE_BEGIN("compose.look", CAT_CPU);
	bool area = adj_look_needs_area(a);
	if (area && !g_area_seen) g_area_seen = true;
	if (!area && !(t_src.layer == l && rect_holds(t_src.r, r))) {
		size_t wn = adj_look_work_floats(a, r, shift, d->w, d->h);
		float *work = compose_scratch_slot(SLOT_WORK, wn + n * 4);
		float *done = work + wn;
		memcpy(done, io, n * 4 * sizeof(float));
		adj_look_grade_full(done, (int)n, a);
		adj_look_spatial(done, r, done, r, shift, d->w, d->h, a, work);
		adj_look_mix(io, done, n, a, mix, cover);
		PC_ZONE_END();
		return;
	}
	Rect need = area ? adj_look_source_rect(a, r, shift, d->w, d->h) : r, sr = r;
	float *src, *done;
	bool prepared = t_src.layer == l && rect_holds(t_src.r, need);
	if (prepared) {
		src = t_src.px; sr = t_src.r;
		t_src.layer = NULL; /* graded in place below: good for one use */
	} else {
		if (area && compose_nest_room() && !rect_is_empty(need)) sr = need;
		src = compose_scratch_slot(SLOT_BACKDROP, rect_n(sr) * 4);
		if (sr.x0 == r.x0 && sr.y0 == r.y0 && sr.x1 == r.x1 && sr.y1 == r.y1) memcpy(src, io, n * 4 * sizeof(float));
		else look_backdrop(d, parent_id, li, sr, src);
	}
	size_t wn = adj_look_work_floats(a, r, shift, d->w, d->h);
	float *work = compose_scratch_slot(SLOT_WORK, wn + n * 4);
	done = work + wn;
	adj_look_grade_full(src, (int)rect_n(sr), a);
	if (rect_holds(sr, r)) {
		for (int y = r.y0; y < r.y1; y++)
			memcpy(done + (size_t)(y - r.y0) * rect_w(r) * 4,
				src + ((size_t)(y - sr.y0) * rect_w(sr) + (r.x0 - sr.x0)) * 4, (size_t)rect_w(r) * 4 * sizeof(float));
	} else {
		memcpy(done, io, n * 4 * sizeof(float));
		adj_look_grade_full(done, (int)n, a);
	}
	adj_look_spatial(done, r, src, sr, shift, d->w, d->h, a, work);
	adj_look_mix(io, done, n, a, mix, cover);
	PC_ZONE_END();
}

/* ---- which tiles depend on which ---- */

Rect compose_look_reach(const Document *d, int end_li, Rect r) {
	if (!g_area_seen) return r;
	for (int i = imin(end_li, d->nlayers) - 1; i >= 0; i--)
		if (area_look(d->layers[i])) r = rect_union(r, adj_look_source_rect(&d->layers[i]->adjust, r, 0, d->w, d->h));
	return r;
}

/* The reach of every tile, kept until a look that reads around itself or the canvas changes: an undo
 * that swaps the whole document asks once per tile, and each answer walks all of them. */
static struct { PlatRw lock; uint64_t key; int n, cap; Rect *v; } g_reach;

static uint64_t reach_key(const Document *d, int hi) {
	uint64_t k = 1469598103934665603ULL ^ ((uint64_t)(uint32_t)d->w << 32 | (uint32_t)d->h);
	for (int i = 0; i < hi; i++)
		if (area_look(d->layers[i])) k = (k ^ adjust_fingerprint(&d->layers[i]->adjust)) * 1099511628211ULL;
	return k ? k : 1;
}

Rect compose_look_spread(const Document *d, Rect r) {
	if (!d || !g_area_seen || rect_is_empty(r)) return r;
	int hi = d->nlayers;
	while (hi > 0 && !area_look(d->layers[hi - 1])) hi--;
	if (!hi) return r;
	Rect out = r, b = doc_bounds(d);
	int tw = tile_of(d->w - 1) + 1, n = tw * (tile_of(d->h - 1) + 1);
	uint64_t key = reach_key(d, hi);
	plat_rw_exclusive(&g_reach.lock);
	if (g_reach.key != key || g_reach.n != n) {
		if (g_reach.cap < n) { pc_free(g_reach.v); g_reach.v = pc_alloc(sizeof(Rect) * (size_t)n, MEM_CACHE); g_reach.cap = n; }
		for (int i = 0; i < n; i++) g_reach.v[i] = compose_look_reach(d, hi, rect_isect(tile_rect(i % tw, i / tw), b));
		g_reach.key = key; g_reach.n = n;
	}
	for (int i = 0; i < n; i++)
		if (!rect_is_empty(rect_isect(g_reach.v[i], r))) out = rect_union(out, rect_isect(tile_rect(i % tw, i / tw), b));
	plat_rw_exclusive_done(&g_reach.lock);
	return out;
}
