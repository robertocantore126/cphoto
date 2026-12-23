/* What the processor draws of a canvas tile: the layers below the ones that are on the card, or a tile the card cannot
 * do. With thousands of layers that is a few hundred per tile, and a change of one of them had all drawn again. So the
 * stack is cut into sections, and the picture of each is kept with a fingerprint of the layers of it that reach the
 * tile: a change draws its own section again and puts the pictures together.
 *
 * Over an opaque picture c, Normal, Multiply and Screen, at any opacity and through any mask, give a + b c with a and b
 * from the layer only, and one after the other they do too. A section with those is drawn over black and over white:
 * that is all there is to know of it. A section with other modes or an adjustment has no picture of its own; there the
 * picture of everything up to its end is kept. */
#define PC_MEM_TAG MEM_CACHE
#include "compose_gpu_int.h"
#include "compose_gpu_thread.h"
#include "compose_tree.h"
#include "doc.h"
#include "job.h"
#include "lz4.h"
#include "plat.h"
#include "spill.h"
#include "trace/trace.h"

/* ---- the kept pictures ---- */

/* One per section and tile. RGBA; for PIC_MIX the RGB over black and then over white, of each pixel. */
enum { PIC_OWN, PIC_MIX, PIC_ALL /* with everything below it */ };
typedef struct { uint64_t id, fp, use; int tx, ty, w, h; uint8_t level, kind; bool opaque; volatile long refs; size_t bytes, raw_bytes; uint16_t *px; uint8_t *packed; } BelowPic;
enum { WAYS = 4, SETS = 1024, KEEP_MS = 300 };
static struct { PlatRw lock; BelowPic *t[SETS * WAYS]; int64_t bytes; int hand; } g_b;

static void pic_release(BelowPic *p) {
	if (!p || plat_dec(&p->refs) > 0) return;
	spill_account_external(-(int64_t)p->bytes);
	pc_free(p->px); pc_free(p->packed); pc_free(p);
}

static int set_of(const BelowPic *k) {
	uint64_t x = k->id ^ ((uint64_t)(uint32_t)k->tx * 0x9E3779B97F4A7C15ULL) ^ ((uint64_t)(uint32_t)k->ty * 0xBF58476D1CE4E5B9ULL) ^ ((uint64_t)k->level << 8) ^ (uint64_t)k->kind;
	x ^= x >> 33; x *= 0xff51afd7ed558ccdULL; x ^= x >> 33;
	return (int)(x & (SETS - 1)) * WAYS;
}

static bool same_place(const BelowPic *p, const BelowPic *k) { return p && p->id == k->id && p->tx == k->tx && p->ty == k->ty && p->level == k->level && p->kind == k->kind; }

static BelowPic *pic_hold(const BelowPic *k) {
	BelowPic *hit = NULL;
	int s = set_of(k);
	plat_rw_shared(&g_b.lock);
	for (int i = s; i < s + WAYS && !hit; i++) {
		BelowPic *p = g_b.t[i];
		if (same_place(p, k) && p->fp == k->fp && p->w == k->w && p->h == k->h) { hit = p; p->use = plat_ticks(); plat_inc(&p->refs); }
	}
	plat_rw_shared_done(&g_b.lock);
	return hit;
}

static BelowPic *pic_new(const BelowPic *k) {
	BelowPic *p = pc_alloc(sizeof *p, MEM_CACHE);
	*p = *k;
	p->refs = 1; p->raw_bytes = p->bytes = (size_t)k->w * (size_t)k->h * (k->kind == PIC_MIX ? 12u : 8u);
	p->px = pc_alloc(p->bytes, MEM_CACHE); p->packed = NULL;
	spill_account_external((int64_t)p->bytes);
	return p;
}

/* Pack p->px with LZ4 before publishing to g_b: shrinks 512-768 KB tiles 3-6x so 4K viewports fit in 256 MB. */
static void pic_pack(BelowPic *p) {
	if (!p || !p->px || p->packed || p->raw_bytes < 4096u) return;
	uint8_t *tmp = pc_alloc(lz4_bound(p->raw_bytes), MEM_SCRATCH);
	size_t clen = lz4_compress((const uint8_t *)p->px, p->raw_bytes, tmp);
	if (clen > 0 && clen < (p->raw_bytes * 3u) / 4u) {
		p->packed = pc_alloc(clen, MEM_CACHE);
		memcpy(p->packed, tmp, clen);
		pc_free(p->px); p->px = NULL;
		spill_account_external((int64_t)clen - (int64_t)p->bytes);
		p->bytes = clen;
	}
	pc_free(tmp);
}

static const uint16_t *pic_read(const BelowPic *p, size_t *out_mark) {
	if (p->px) { *out_mark = (size_t)-1; return p->px; }
	*out_mark = job_arena_mark();
	uint16_t *dst = (uint16_t *)job_arena_alloc(p->raw_bytes);
	if (!dst) { *out_mark = (size_t)-1; return NULL; }
	size_t n = lz4_decompress(p->packed, p->bytes, (uint8_t *)dst, p->raw_bytes);
	if (n != p->raw_bytes) memset(dst, 0, p->raw_bytes);
	return dst;
}

/* Keeps p if there is room: an eighth of what the layers may use, 256 MB at most. One that was used a moment ago is not
 * put out for it: with more on screen than fits, each would be gone before its turn comes again. */
static void pic_keep(BelowPic *p) {
	enum { OUT = 16, NSLOTS = SETS * WAYS };
	BelowPic *out[OUT + 1]; int n = 0;
	pic_pack(p);
	int64_t cap = spill_active_budget() / 8, most = 256LL << 20;
	if (cap <= 0 || cap > most) cap = most;
	uint64_t rest = plat_tick_freq() * KEEP_MS / 1000;
	int s = set_of(p), at = -1;
	plat_rw_exclusive(&g_b.lock);
	uint64_t now = plat_ticks();
	p->use = now;
	for (int i = s; i < s + WAYS && at < 0; i++) if (same_place(g_b.t[i], p)) at = i;
	for (int i = s; i < s + WAYS && at < 0; i++) if (!g_b.t[i]) at = i;
	for (int i = s; i < s + WAYS && at < 0; i++) if (now > g_b.t[i]->use && now - g_b.t[i]->use > rest) at = i;
	if (at >= 0 && g_b.t[at]) { g_b.bytes -= (int64_t)g_b.t[at]->bytes; out[n++] = g_b.t[at]; g_b.t[at] = NULL; }
	int swept = 0;
	while (at >= 0 && g_b.bytes + (int64_t)p->bytes > cap && n <= OUT && swept < NSLOTS) {
		int idx = g_b.hand; g_b.hand = (g_b.hand + 1) & (NSLOTS - 1); swept++;
		if (g_b.t[idx] && now > g_b.t[idx]->use && now - g_b.t[idx]->use > rest) {
			g_b.bytes -= (int64_t)g_b.t[idx]->bytes; out[n++] = g_b.t[idx]; g_b.t[idx] = NULL;
		}
	}
	if (at >= 0 && g_b.bytes + (int64_t)p->bytes > cap) at = -1;
	if (at >= 0) { g_b.t[at] = p; g_b.bytes += (int64_t)p->bytes; plat_inc(&p->refs); }
	plat_rw_exclusive_done(&g_b.lock);
	for (int i = 0; i < n; i++) pic_release(out[i]);
}

void compose_below_drop(void) {
	for (int i = 0; i < SETS * WAYS; i++) {
		plat_rw_exclusive(&g_b.lock);
		BelowPic *p = g_b.t[i];
		if (p) { g_b.t[i] = NULL; g_b.bytes -= (int64_t)p->bytes; }
		plat_rw_exclusive_done(&g_b.lock);
		pic_release(p);
	}
}

/* ---- the sections ---- */

static int root_lo(const GpuTreeState *t, int k) { return k > 0 ? t->kid_list[t->kid_start[0] + k - 1] + 1 : 0; }

static bool find_cuts(BelowCuts *c, const GpuTreeState *t, const Document *d) {
	int nroots = t->kid_start[1] - t->kid_start[0], n = 0;
	for (int k = 1; k < nroots && n < c->n; k++) {
		int lo = root_lo(t, k);
		if (d->layers[lo]->id == c->id[n] && !d->layers[t->kid_list[t->kid_start[0] + k]]->clipped) c->at[n++] = lo;
	}
	return n == c->n;
}

/* The same cuts as before when they are all still there: moving one makes the pictures on both sides worthless. */
void compose_below_cuts(CompGpu *cg, const Document *d) {
	enum { LEAST = 16 };
	BelowCuts *c = &cg->cuts;
	const GpuTreeState *t = &cg->tree;
	int nroots = t->kid_start[1] - t->kid_start[0], n = d->nlayers;
	c->use = grow_cache_buf(c->use, &c->use_cap, nroots, 256, 1, 0);
	memset(c->use, 0, (size_t)nroots);
	if (c->n > 0 && n < c->nlayers * 2 && n > c->nlayers / 2 && find_cuts(c, t, d)) return;
	int apart = imax(n / BELOW_CUTS, LEAST);
	c->n = 0; c->nlayers = n;
	for (int k = 1; k < nroots && c->n < BELOW_CUTS; k++) {
		int lo = root_lo(t, k);
		if (lo < (c->n ? c->at[c->n - 1] : 0) + apart || d->layers[t->kid_list[t->kid_start[0] + k]]->clipped) continue;
		c->id[c->n] = d->layers[lo]->id; c->at[c->n++] = lo;
	}
}

static bool mixes(BlendMode m) { return m == BLEND_NORMAL || m == BLEND_PASS_THROUGH || m == BLEND_MULTIPLY || m == BLEND_SCREEN; }

static bool planes_mix(const FxStack *f) {
	for (int i = 0; f && i < f->next; i++) if (!mixes(f->ext[i].blend)) return false;
	for (int i = 0; f && i < f->nover; i++) if (!mixes(f->over[i].blend)) return false;
	return true;
}

/* How a root layer, with what is in it, uses the picture below it. What is in a group of its own does not see it. */
static BelowUse root_use(const Document *d, int lo, int root) {
	enum { DEEP = 10 };
	struct { uint64_t id; bool closed; } in[DEEP];
	BelowUse use = BELOW_ALONE;
	int n = 0;
	for (int i = root; i >= lo; i--) {
		const Layer *l = d->layers[i];
		while (n > 0 && in[n - 1].id != l->parent_id) n--;
		bool has_fx = l->fx && l->fx->on && l->opacity > 0.0f && l->fx_stack && (l->fx_stack->next + l->fx_stack->nover > 0);
		bool closed = n > 0 && in[n - 1].closed, group = l->kind == LAYER_GROUP, through = group && l->blend == BLEND_PASS_THROUGH && !has_fx;
		if (l->visible && l->knockout != 0) return BELOW_READS; /* through groups too */
		if (group) {
			if (n == DEEP) return BELOW_READS;
			in[n].id = l->id; in[n++].closed = closed || !through || !l->visible;
		}
		if (!l->visible || closed) continue;
		if (through ? l->opacity * l->fill_opacity >= 1.0f && !(l->has_mask && l->mask_enabled) && layer_blend_if_is_default(l) : compose_layer_flat_ok(d, l, 0)) continue;
		if (l->kind == LAYER_ADJUSTMENT || !layer_blend_if_is_default(l) || !mixes(l->blend) || !planes_mix(l->fx_stack)) return BELOW_READS;
		use = BELOW_MIX;
	}
	return use;
}

/* bit: the job's tile in the tree's layer masks. */
void compose_below_parts(CompGpu *cg, const Document *d, GpuCpuJob *job, uint64_t bit) {
	enum { FEW = 5 };
	BelowCuts *c = &cg->cuts;
	const GpuTreeState *t = &cg->tree;
	uint64_t none = 0xCBF29CE484222325ULL ^ d->id ^ ((uint64_t)d->depth << 40), all = none, h = none, glob = none;
	int cut = 0, n = 0, lo = 0, nroots = t->kid_start[1] - t->kid_start[0];
	bool area_look = false;
	BelowUse use = BELOW_ALONE;
	job->npart = 0;
	for (int k = 0; k <= nroots; k++) {
		int st = k < nroots ? root_lo(t, k) : job->end_li;
		if (st >= job->end_li || (cut < c->n && st == c->at[cut])) {
			int hi = imin(st, job->end_li);
			uint64_t all_fp = area_look ? ((all ^ glob) * 0x100000001b3ULL) : all;
			job->part[job->npart++] = (BelowPart){ lo, hi, d->layers[lo]->id ^ d->layers[hi - 1]->id * 0x9E3779B97F4A7C15ULL, h, all_fp, lo > 0 ? use : BELOW_ALONE, n < FEW };
			if (hi >= job->end_li) return;
			cut++; lo = hi; n = 0; h = none; use = BELOW_ALONE;
		}
		int root = t->kid_list[t->kid_start[0] + k];
		bool any = false;
		for (int i = st; i <= root; i++) {
			const Layer *li = d->layers[i];
			glob = (glob ^ t->lfp[i]) * 0x100000001b3ULL;
			if (li->visible && li->kind == LAYER_ADJUSTMENT && li->adjust.kind == ADJ_PHOTO_LOOK && adj_look_needs_area(&li->adjust)) area_look = true;
			bool here = (t->layer_mask[i] & bit) != 0ULL;
			any |= here; n += here;
			if (here || (li->kind == LAYER_GROUP && any)) { h = (h ^ t->lfp[i]) * 0x100000001b3ULL; all = (all ^ t->lfp[i]) * 0x100000001b3ULL; }
		}
		if (any && use != BELOW_READS) {
			if (!c->use[k]) c->use[k] = (uint8_t)(1 + root_use(d, st, root));
			use = (BelowUse)imax((int)use, c->use[k] - 1);
		}
	}
}

/* ---- drawing ---- */

typedef struct { const GpuCpuJob *j; Rect r; int level, from; bool make[BELOW_CUTS + 1]; BelowPic *pic[BELOW_CUTS + 1]; uint8_t *dst; } Tile1;
typedef struct { CompCache *c; const Document *d; Tile1 *t; int *of; bool ahead; uint64_t ticket; } Batch; /* ahead: only the pictures */

static int level_of(int step) { int L = 0; while (L < 6 && (2 << L) <= step) L++; return L; }
static size_t npix(const Tile1 *t) { return (size_t)rect_w(t->r) * (size_t)rect_h(t->r); }

/* This section over one grey c, alpha a. */
static void draw_part(const Batch *b, const Tile1 *t, const BelowPart *p, float c, float a, float *f) {
	size_t n = npix(t);
	for (size_t i = 0; i < n; i++) { f[i * 4] = f[i * 4 + 1] = f[i * 4 + 2] = c; f[i * 4 + 3] = a; }
	compose_set_band_ctx(NULL, t->j->tx, t->j->ty, t->level, 0, false);
	compose_range_bits(b->d, p->lo, p->hi, t->r, f, f + n * 4u, NULL, 0);
	compose_set_band_ctx(NULL, -1, -1, 0, 0, false);
}

static void part_job(void *ctx, int k) {
	const Batch *b = ctx;
	const Tile1 *t = &b->t[b->of[k] >> 8];
	const BelowPart *p = &t->j->part[b->of[k] & 255];
	BelowPic *pic = t->pic[b->of[k] & 255];
	size_t n = npix(t);
	if (compose_gpu_thread_late(b->ticket)) { pic->fp = 0; return; }
	float *f = compose_scratch(n * 5u);
	if (pic->kind == PIC_MIX) {
		for (int s = 0; s < 2; s++) {
			draw_part(b, t, p, (float)s, 1.0f, f);
			for (size_t i = 0; i < n; i++) for (int c = 0; c < 3; c++) pic->px[i * 6 + (size_t)(s * 3 + c)] = (uint16_t)(fclamp(f[i * 4 + (size_t)c], 0.0f, 1.0f) * 65535.0f + 0.5f);
		}
		return;
	}
	draw_part(b, t, p, 0.0f, 0.0f, f);
	tree_pack_premul_u16(pic->px, f, n);
	pic->opaque = true;
	for (size_t i = 0; i < n && pic->opaque; i++) pic->opaque = pic->px[i * 4 + 3] == 65535;
}

static void put_mix(float *f, const uint16_t *px, size_t n) {
	const float inv = 1.0f / 65535.0f;
	for (size_t i = 0; i < n; i++, f += 4, px += 6) for (int c = 0; c < 3; c++) f[c] = ((float)px[c] + ((float)px[3 + c] - (float)px[c]) * f[c]) * inv;
}

static void write_tile(const Tile1 *t, const float *f) {
	int st = 1 << t->level, w = rect_w(t->r), h = rect_h(t->r);
	for (int y = 0; y < h; y++) {
		int ly0 = (t->r.y0 + y) * st - t->j->ty * TILE_SIZE, ly1 = imin(ly0 + st, TILE_SIZE);
		if (ly1 <= 0 || ly0 >= TILE_SIZE) continue;
		ly0 = imax(0, ly0);
		for (int x = 0; x < w; x++) {
			const float *p = f + ((size_t)y * w + x) * 4u;
			uint32_t px = 0;
			for (int c = 0; c < 4; c++) px |= (uint32_t)iclamp((int)(fclamp(p[c], 0.0f, 1.0f) * 255.0f + 0.5f), 0, 255) << (8 * c);
			int lx0 = imax(0, (t->r.x0 + x) * st - t->j->tx * TILE_SIZE), lx1 = imin(lx0 + st, TILE_SIZE);
			for (int yy = ly0; yy < ly1; yy++) {
				uint32_t *row = (uint32_t *)(t->dst + (size_t)yy * TILE_SIZE * 4u);
				for (int xx = lx0; xx < lx1; xx++) row[xx] = px;
			}
		}
	}
}

static void tile_job(void *ctx, int k) {
	const Batch *b = ctx;
	const Tile1 *t = &b->t[k];
	const GpuCpuJob *j = t->j;
	if (rect_is_empty(t->r)) return;
	int w = rect_w(t->r), h = rect_h(t->r);
	size_t n = (size_t)w * (size_t)h;
	float *f = compose_scratch(n * 5u), *base_alpha = f + n * 4u;
	uint64_t tmp_bits[256];
	const uint64_t *bits = b->c ? cache_tile_bits(b->c, b->d, j->tx, j->ty, 0, tmp_bits, 256) : NULL;
	int words = b->c ? b->c->idx_words : 0;
	/* the level first: r is in its pixels, and the search for a covering layer reads it too */
	compose_set_band_ctx(b->c, j->tx, j->ty, t->level, 0, false);
	if (t->from > 0) {
		size_t mk; const uint16_t *px = pic_read(t->pic[t->from - 1], &mk);
		if (px) tree_unpack_premul_u16(f, px, n); else memset(f, 0, n * 4u * sizeof(float));
		if (mk != (size_t)-1) job_arena_reset(mk);
	} else memset(f, 0, n * 4u * sizeof(float));
	if (!j->npart) compose_range_bits(b->d, j->start_li == 0 && j->is_full ? compose_first_layer_bits(b->d, t->r, bits, words) : j->start_li, j->end_li, t->r, f, base_alpha, bits, words);
	for (int i = t->from; i < j->npart && !compose_gpu_thread_late(b->ticket); i++) {
		const BelowPart *p = &j->part[i];
		if (t->pic[i] && (t->pic[i]->kind == PIC_OWN || t->pic[i]->kind == PIC_MIX)) {
			size_t mk; const uint16_t *px = pic_read(t->pic[i], &mk);
			if (px) {
				if (t->pic[i]->kind == PIC_OWN) compose_u16_over_f32_straight(f, px, w, 0, 0, w, h);
				else put_mix(f, px, n);
			}
			if (mk != (size_t)-1) job_arena_reset(mk);
			continue;
		}
		compose_range_bits(b->d, p->lo, p->hi, t->r, f, base_alpha, bits, words);
		if (t->make[i]) tree_pack_premul_u16(t->pic[i]->px, f, n);
	}
	compose_set_band_ctx(NULL, -1, -1, 0, 0, false);
	write_tile(t, f);
}

/* Which pictures there are, and which to make: the lowest section first (from and to 0), what is above it depends on it. */
static void plan_tile(Tile1 *t, int from, int to, bool ahead) {
	const GpuCpuJob *j = t->j;
	bool have = ahead;
	BelowPic key = { .tx = j->tx, .ty = j->ty, .w = rect_w(t->r), .h = rect_h(t->r), .level = (uint8_t)t->level };
	bool opaque = from > 0 && t->pic[0] && t->pic[0]->opaque;
	for (int i = imin(to, j->npart - 1); i >= from; i--) { /* from the top: below a picture of everything nothing else is needed */
		const BelowPart *p = &j->part[i];
		if (p->few && p->use != BELOW_READS) continue;
		bool opq_i = opaque;
		for (int m = 1; opq_i && m < i; m++) if (j->part[m].use == BELOW_READS) opq_i = false;
		key.kind = p->use == BELOW_ALONE ? PIC_OWN : p->use == BELOW_MIX && opq_i ? PIC_MIX : PIC_ALL;
		key.id = p->id; key.fp = key.kind == PIC_ALL ? p->all_fp : p->fp;
		t->pic[i] = pic_hold(&key);
		if (t->pic[i] && key.kind == PIC_ALL) { t->from = i + 1; return; }
		have |= t->pic[i] && key.kind == PIC_MIX;
		if (!t->pic[i]) { t->pic[i] = pic_new(&key); t->make[i] = true; }
	}
	/* drawn twice, they are for a change: not for a tile that has only just come on screen */
	for (int i = from; i <= to && i < j->npart && !have; i++) if (t->make[i] && t->pic[i]->kind == PIC_MIX) { pic_release(t->pic[i]); t->pic[i] = NULL; t->make[i] = false; }
}

/* The pictures that do not need what is below them, all at once. */
static void make_parts(Batch *b, int njobs, int from, int to) {
	int n = 0;
	for (int k = 0; k < njobs; k++) {
		Tile1 *t = &b->t[k];
		if (rect_is_empty(t->r)) continue;
		plan_tile(t, from, to, b->ahead);
		for (int i = imax(from, t->from); i <= to && i < t->j->npart; i++) if (t->make[i] && t->pic[i]->kind != PIC_ALL) b->of[n++] = k << 8 | i;
	}
	if (n > 0) par_for(n, part_job, b);
}

/* out_rgba NULL: only the pictures of the sections, ahead of a change. With a ticket that is late it is not all there. */
static void draw(CompCache *c, const Document *d, const GpuCpuJob *jobs, int njobs, uint8_t *out_rgba) {
	Tile1 *t = pc_calloc((size_t)njobs, sizeof *t, MEM_SCRATCH);
	int *of = pc_alloc(sizeof *of * (size_t)njobs * (BELOW_CUTS + 1), MEM_SCRATCH);
	for (int k = 0; k < njobs; k++) {
		const GpuCpuJob *j = &jobs[k];
		Rect tr = rect_isect(tile_rect(j->tx, j->ty), rect_make(0, 0, d->w, d->h));
		t[k].j = j; t[k].level = level_of(j->step); t[k].dst = out_rgba ? out_rgba + (size_t)k * TILE_SIZE * TILE_SIZE * 4u : NULL;
		if (out_rgba) memset(t[k].dst, 0, (size_t)TILE_SIZE * TILE_SIZE * 4u);
		if (rect_is_empty(tr)) continue;
		int L = t[k].level, m = (1 << L) - 1;
		t[k].r = rect_make(tr.x0 >> L, tr.y0 >> L, (tr.x1 + m) >> L, (tr.y1 + m) >> L);
	}
	Batch b = { c, d, t, of, !out_rgba, compose_gpu_thread_ticket() };
	make_parts(&b, njobs, 0, 0);
	make_parts(&b, njobs, 1, BELOW_CUTS);
	if (out_rgba) par_for(njobs, tile_job, &b);
	bool whole = out_rgba && !compose_gpu_thread_late(b.ticket);
	for (int k = 0; k < njobs; k++) for (int i = 0; i < t[k].j->npart; i++) if (t[k].pic[i]) {
		if (t[k].make[i] && t[k].pic[i]->fp && (whole || t[k].pic[i]->kind != PIC_ALL)) pic_keep(t[k].pic[i]);
		pic_release(t[k].pic[i]);
	}
	pc_free(of); pc_free(t);
}

void compose_gpu_run_cpu_jobs(CompCache *c, const Document *d, const GpuCpuJob *jobs, int njobs, uint8_t *out_rgba) {
	if (!d || !jobs || njobs <= 0 || !out_rgba) return;
	if (c) { cache_validate_identity(c, d); cache_ensure_index(c, d); }
	if (compose_gpu_tf_note_cpu(d, jobs, njobs)) return;
	draw(c, d, jobs, njobs, out_rgba);
}

void compose_gpu_run_cpu_jobs_bg(const Document *d, const GpuCpuJob *jobs, int njobs, uint8_t *out_rgba) { /* render thread: the UI thread noted the preview */
	if (d && jobs && njobs > 0 && out_rgba) draw(NULL, d, jobs, njobs, out_rgba);
}

/* Nothing is asked for: the pictures of these tiles, for a change of any layer. */
void compose_gpu_warm_below(CompGpu *cg, const Document *d, const uint32_t *tiles, int nt, int tw, int step) {
	enum { AT_ONCE = 4 };
	int th = (d->h + TILE_SIZE - 1) / TILE_SIZE, end = cg->prefix_end;
	if (cg->route != GPU_ROUTE_PARTIAL || end <= 0 || end > d->nlayers) return;
	PC_ZONE_BEGIN("gpu.warm_below", CAT_WORKER);
	for (int i = 0; i < nt && !compose_gpu_thread_cancelled(); i += AT_ONCE) {
		GpuCpuJob job[AT_ONCE];
		int n = imin(AT_ONCE, nt - i);
		compose_gpu_build_masks(&cg->tree, d, tiles + i, n, tw, th, 0);
		compose_below_cuts(cg, d);
		for (int k = 0; k < n; k++) {
			uint32_t t = tiles[i + k];
			job[k] = (GpuCpuJob){ (int)(t % (uint32_t)tw), (int)(t / (uint32_t)tw), 0, end, step, t, false };
			compose_below_parts(cg, d, &job[k], 1ULL << k);
		}
		draw(NULL, d, job, n, NULL);
	}
	PC_ZONE_END();
}
