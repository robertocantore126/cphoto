/* Whole-view-tile GPU composing from layer small copies (tile_mini) (Plan 2.2, Step 7). */
#define PC_MEM_TAG MEM_CACHE
#include "compose_gpu_vtile.h"
#include "compose_gpu_recipe.h"
#include "compose_gpu_thread.h"
#include "doc.h"
#include "raster.h"
#include "job.h"
#include "spill.h"
#include "plat.h"
#include "trace/trace.h"
#include <string.h>

#define VT_STEP_FLAG 0x10000
#define VT_FEW_LAYERS 8 /* closer in, canvas tiles keep their mips on the card: this way pays only for a few layers, one of them waiting */
#define VT_PIC_BYTES ((size_t)TILE_SIZE * TILE_SIZE * 5u) /* the picture, then its mask */
#define VT_GROUP 32     /* pictures of layers made at once, 8 MB */
#define VT_MAX_ENTRIES 2048 /* slots one dispatch may hold: a view tile with more layers in it is composed the other way */

static uint32_t pack_rgba_v(const float c[4]) {
	return (uint32_t)iclamp((int)(c[0] * 255.0f + 0.5f), 0, 255) |
	       ((uint32_t)iclamp((int)(c[1] * 255.0f + 0.5f), 0, 255) << 8) |
	       ((uint32_t)iclamp((int)(c[2] * 255.0f + 0.5f), 0, 255) << 16) |
	       ((uint32_t)iclamp((int)(c[3] * 255.0f + 0.5f), 0, 255) << 24);
}

bool compose_gpu_vtile_can_use(const Document *d, int step) {
	if (!d || d->depth != SAMPLE_U8 || d->mode != MODE_RGB) return false;
	if (compose_gpu_tf_active() || compose_look_top_gpu_idx(d) >= 0) return false;
	int waiting = 0, rasters = 0;
	for (int i = 0; i < d->nlayers; i++) {
		const Layer *l = d->layers[i];
		if (!l->visible) continue;
		if (step < 16 && l->recipe) { LayerRecipe *r = layer_recipe_hold(l); if (r) waiting++; layer_recipe_release(r); }
		if (l->parent_id != 0 || l->fx_stack != NULL || l->knockout != 0 || !layer_blend_if_is_default(l)) return false;
		if (l->kind == LAYER_RASTER) {
			if (++rasters > VT_FEW_LAYERS && step < 16) return false;
			if (l->pixels.fmt.mode != MODE_RGB || l->pixels.fmt.sample != SAMPLE_U8) return false;
			if (l->has_mask && l->mask_enabled && (l->mask.fmt.sample != SAMPLE_U8 || pf_bpp(l->mask.fmt) != 1)) return false;
		} else if (l->kind == LAYER_FILL) {
			if (l->fill_kind != FILL_SOLID) return false;
			if (l->has_mask && l->mask_enabled && (l->mask.fmt.sample != SAMPLE_U8 || pf_bpp(l->mask.fmt) != 1)) return false;
		} else {
			return false;
		}
	}
	return step >= 16 || (step >= GPU_RECIPE_MIN_STEP && waiting > 0);
}

static bool assemble_rgba_vtile(const Surface *s, int ox, int oy, int vx, int vy, int step, int doc_w, int doc_h, uint8_t *out) {
	bool has_a = s && s->fmt.alpha;
	size_t bpp = has_a ? 4u : 3u;
	if (!has_a && s) {
		uint32_t def = pack_rgba_v((const float[4]){ s->def[0], s->def[1], s->def[2], 1.0f });
		uint32_t *p32 = (uint32_t *)out;
		for (int i = 0; i < TILE_SIZE * TILE_SIZE; i++) p32[i] = def;
	} else {
		memset(out, 0, (size_t)TILE_SIZE * TILE_SIZE * 4u);
	}
	if (!s || s->count == 0) return !has_a;
	int span = TILE_SIZE * step;
	int x0 = vx * span, y0 = vy * span;
	int x1 = imin(x0 + span, doc_w), y1 = imin(y0 + span, doc_h);
	Rect sb = surface_tile_bounds(s);
	if (rect_is_empty(sb)) return !has_a;
	int lx0 = sb.x0 + ox, ly0 = sb.y0 + oy, lx1 = sb.x1 + ox, ly1 = sb.y1 + oy;
	if (lx1 <= x0 || ly1 <= y0 || lx0 >= x1 || ly0 >= y1) return !has_a;
	int px0 = imax(0, (lx0 - x0) / step), py0 = imax(0, (ly0 - y0) / step);
	int px1 = imin(TILE_SIZE, (lx1 - x0 + step - 1) / step), py1 = imin(TILE_SIZE, (ly1 - y0 + step - 1) / step);
	bool any = !has_a;
	int last_tx = INT32_MIN, last_ty = INT32_MIN;
	const uint8_t *mini = NULL;
	for (int py = py0; py < py1; py++) {
		int Y = y0 + py * step;
		if (Y >= y1) break;
		int ly = Y - oy, ty = tile_of(ly), my = (ly & 255) / MINI_STEP;
		uint8_t *row = out + (size_t)py * TILE_SIZE * 4u;
		for (int px = px0; px < px1; px++) {
			int X = x0 + px * step;
			if (X >= x1) break;
			int lx = X - ox, tx = tile_of(lx);
			if (tx != last_tx || ty != last_ty) {
				last_tx = tx; last_ty = ty;
				Tile *t = surface_tile_get(s, tx, ty);
				mini = t ? tile_mini(t) : NULL;
			}
			if (!mini) continue;
			const uint8_t *p = mini + ((size_t)my * MINI + (size_t)((lx & 255) / MINI_STEP)) * bpp;
			if (!has_a) {
				row[(size_t)px * 4u + 0] = p[0]; row[(size_t)px * 4u + 1] = p[1];
				row[(size_t)px * 4u + 2] = p[2]; row[(size_t)px * 4u + 3] = 255u;
			} else if (p[3]) {
				memcpy(row + (size_t)px * 4u, p, 4u); any = true;
			}
		}
	}
	return any;
}

static bool assemble_g8_vtile(const Surface *s, int ox, int oy, int vx, int vy, int step, int doc_w, int doc_h, uint8_t *out) {
	uint8_t def = (uint8_t)iclamp((int)(s->def[0] * 255.0f + 0.5f), 0, 255);
	memset(out, def, (size_t)TILE_SIZE * TILE_SIZE);
	if (!s || s->count == 0) return def != 255;
	int span = TILE_SIZE * step;
	int x0 = vx * span, y0 = vy * span;
	int x1 = imin(x0 + span, doc_w), y1 = imin(y0 + span, doc_h);
	int last_tx = INT32_MIN, last_ty = INT32_MIN;
	const uint8_t *mini = NULL;
	for (int py = 0; py < TILE_SIZE; py++) {
		int Y = y0 + py * step;
		if (Y >= y1) break;
		int ly = Y - oy, ty = tile_of(ly), my = (ly & 255) / MINI_STEP;
		uint8_t *row = out + (size_t)py * TILE_SIZE;
		for (int px = 0; px < TILE_SIZE; px++) {
			int X = x0 + px * step;
			if (X >= x1) break;
			int lx = X - ox, tx = tile_of(lx);
			if (tx != last_tx || ty != last_ty) {
				last_tx = tx; last_ty = ty;
				Tile *t = surface_tile_get(s, tx, ty);
				mini = t ? tile_mini(t) : NULL;
			}
			if (mini) row[px] = mini[(size_t)my * MINI + (size_t)((lx & 255) / MINI_STEP)];
		}
	}
	return true;
}

typedef struct { uint32_t buf, slot; bool gray; } VtTemp;
typedef struct { const Layer *l; bool px, any; bool mask, mask_any; } VtLayer; /* px, mask: a picture of it is wanted; any: it has something */

typedef struct {
	PlatGpuRes *res;
	const Document *d;
	int step;
	GpuResEntry *entries; int nentries;
	VtTemp *temps; int ntemps;
	GpuResRange *ranges;
	uint32_t *tkeys, *oslots; int nvt;
	VtLayer *in; int nin;
	uint8_t *px; /* VT_GROUP pictures and masks */
	int vx, vy;
} VtRun;

static void make_picture(void *vp, int k) {
	const VtRun *v = (const VtRun *)vp;
	VtLayer *y = &v->in[k];
	const Layer *l = y->l;
	uint8_t *out = v->px + (size_t)(k % VT_GROUP) * VT_PIC_BYTES;
	if (y->px) y->any = assemble_rgba_vtile(&l->pixels, l->ox, l->oy, v->vx, v->vy, v->step, v->d->w, v->d->h, out);
	if (y->mask && (y->any || !y->px)) y->mask_any = assemble_g8_vtile(&l->mask, l->ox, l->oy, v->vx, v->vy, v->step, v->d->w, v->d->h, out + VT_PIC_BYTES - TILE_SIZE * TILE_SIZE);
}

/* The layers that reach into the view tile. */
static void find_layers(VtRun *v) {
	int span = TILE_SIZE * v->step;
	Rect vr = rect_isect(rect_make(v->vx * span, v->vy * span, (v->vx + 1) * span, (v->vy + 1) * span), doc_bounds(v->d));
	v->nin = 0;
	for (int li = 0; li < v->d->nlayers; li++) {
		const Layer *l = v->d->layers[li];
		if (!l->visible || (l->opacity * l->fill_opacity <= 0.0f && !(li + 1 < v->d->nlayers && v->d->layers[li + 1]->clipped))) continue;
		bool solid = l->kind == LAYER_FILL || (!l->pixels.fmt.alpha && l->pixels.count == 0);
		if (!solid) {
			layer_ensure_loaded(l);
			if (l->pixels.fmt.alpha && l->pixels.def[3] <= 0.0f && !l->clipped && !(li + 1 < v->d->nlayers && v->d->layers[li + 1]->clipped)) {
				Rect b = surface_tile_bounds(&l->pixels);
				if (rect_is_empty(rect_isect(rect_make(b.x0 + l->ox, b.y0 + l->oy, b.x1 + l->ox, b.y1 + l->oy), vr))) continue;
			}
		}
		v->in[v->nin++] = (VtLayer){ .l = l, .px = !solid, .mask = l->has_mask && l->mask_enabled };
	}
}

static bool take_slot(VtRun *v, bool gray, uint32_t *b, uint32_t *s) {
	if (!(gray ? plat_gpu_res_alloc_gray_slot(v->res, b, s) : plat_gpu_res_alloc_slot(v->res, b, s))) return false;
	v->temps[v->ntemps++] = (VtTemp){ *b, *s, gray };
	return true;
}

/* One layer's entry; its picture is made, unless the card draws it from its recipe. */
static bool add_layer(VtRun *v, CompGpu *cg, const VtLayer *y, const uint8_t *px, uint32_t rbuf, uint32_t rslot, bool recipe) {
	const Layer *l = y->l;
	GpuResEntry en = { .op = GPU_OP_RASTER, .blend = (uint32_t)l->blend, .opacity = l->opacity * l->fill_opacity, .flags = l->clipped ? CG_FLAG_CLIP : 0u };
	(void)cg;
	if (l->kind == LAYER_FILL) { en.op = GPU_OP_FILL_SOLID; en.buf = pack_rgba_v(l->fill_rgb); en.flags |= CG_FLAG_SOLID; }
	else if (!l->pixels.fmt.alpha && l->pixels.count == 0) {
		en.op = GPU_OP_FILL_SOLID; en.buf = pack_rgba_v((const float[4]){ l->pixels.def[0], l->pixels.def[1], l->pixels.def[2], 1.0f }); en.flags |= CG_FLAG_SOLID;
	} else if (recipe) { en.buf = rbuf; en.slot = rslot; }
	else if (!y->any) { /* nothing here, but a layer clipped to it must not take the one below */
		if (l->clipped) return true;
		en.op = GPU_OP_FILL_SOLID; en.flags |= CG_FLAG_SOLID; en.buf = 0; en.opacity = 0.0f; en.blend = 0;
	} else {
		if (!take_slot(v, false, &en.buf, &en.slot)) return false;
		plat_gpu_res_upload_tile(v->res, en.buf, en.slot, px);
	}
	if (y->mask_any) {
		if (!take_slot(v, true, &en.mask_buf, &en.mask_slot)) return false;
		plat_gpu_res_upload_gray_tile(v->res, en.mask_buf, en.mask_slot, px + VT_PIC_BYTES - TILE_SIZE * TILE_SIZE);
		en.flags |= CG_FLAG_MASK | CG_FLAG_MASK_G8;
	}
	v->entries[v->nentries++] = en;
	return true;
}

/* The entries of one view tile. */
static bool add_tile(VtRun *v, CompGpu *cg) {
	for (int g = 0; g < v->nin; g += VT_GROUP) {
		int n = imin(VT_GROUP, v->nin - g);
		uint32_t rb[VT_GROUP], rs[VT_GROUP]; bool rec[VT_GROUP];
		for (int k = 0; k < n; k++) {
			VtLayer *y = &v->in[g + k];
			rec[k] = false;
			if (!y->px || !y->l->pixels.may_defer) continue;
			LayerRecipe *r = y->l->pixels.fmt.alpha ? layer_recipe_hold(y->l) : NULL;
			uint64_t gen = 0; GpuLutSlot *luts = compose_gpu_luts(cg, &gen);
			rec[k] = gpu_recipe_view_tile(compose_gpu_recipe_cache(cg), v->res, luts, gen, r, y->l->ox, y->l->oy, v->vx, v->vy, v->step, false, &rb[k], &rs[k]);
			layer_recipe_release(r);
			if (rec[k]) y->px = false;
			if (rec[k] || layer_pixels_wait(y->l)) layer_recipe_shown(y->l);
		}
		for (int k = 0; k < n; k++) if (v->in[g + k].px) { /* a tile's small copy may be new: all at once first, this is most of the work */
			const Layer *l = v->in[g + k].l; int span = TILE_SIZE * v->step;
			if (l->pixels.count > 4) surface_minis_make(&l->pixels, rect_make(v->vx * span - l->ox, v->vy * span - l->oy, (v->vx + 1) * span - l->ox, (v->vy + 1) * span - l->oy));
		}
		VtRun part = *v; part.in = v->in + g;
		par_for(n, make_picture, &part);
		for (int k = 0; k < n; k++) if (!add_layer(v, cg, &v->in[g + k], v->px + (size_t)k * VT_PIC_BYTES, rb[k], rs[k], rec[k])) return false;
	}
	return true;
}

static volatile long g_close; /* view tiles closer in than 1/16 were made this way */
bool compose_gpu_vtile_close_taken(void) { return g_close && plat_xchg(&g_close, 0) != 0; }

static bool vt_flush(VtRun *v, CompGpu *cg, CompCache *c, ViewTileStore *vt) {
	int sh = view_step_to_shift(v->step);
	plat_gpu_res_upload_end(v->res);
	bool cancelled = compose_gpu_thread_cancelled();
	bool ok = cancelled || v->nvt == 0 || plat_gpu_res_compose_slots(v->res, v->d->w, v->d->h, v->entries, v->nentries, v->ranges, v->nvt, v->tkeys, v->oslots, v->nvt, v->step | VT_STEP_FLAG);
	if (ok && !cancelled && !compose_gpu_thread_cancelled()) {
		if (v->nvt > 0 && v->step < 16) plat_xchg(&g_close, 1);
		for (int i = 0; i < v->nvt; i++) view_tiles_mark_vtile_ready(vt, sh, (int)(v->tkeys[i] & 65535u), (int)(v->tkeys[i] >> 16), c ? c->gpu_dirty : NULL);
	}
	for (int i = 0; i < v->ntemps; i++) {
		if (v->temps[i].gray) plat_gpu_res_free_gray_slot(v->res, v->temps[i].buf, v->temps[i].slot);
		else plat_gpu_res_free_slot(v->res, v->temps[i].buf, v->temps[i].slot);
	}
	v->nvt = v->nentries = v->ntemps = 0;
	gpu_recipe_batch(compose_gpu_recipe_cache(cg));
	plat_gpu_res_upload_begin(v->res);
	return ok;
}

int compose_gpu_vtile_sync(CompGpu *cg, CompCache *c, const Document *d, ViewTileStore *vt,
                           int step, int vtx0, int vty0, int vtx1, int vty1, uint64_t t0, uint64_t budget) {
	PlatGpuRes *res = compose_gpu_res(cg);
	if (!res || !d || !vt || !compose_gpu_vtile_can_use(d, step)) return VTILE_OTHER;
	int sh = view_step_to_shift(step), vx0 = vtx0 >> sh, vy0 = vty0 >> sh, vx1 = vtx1 >> sh, vy1 = vty1 >> sh, max_vt = (vx1 - vx0 + 1) * (vy1 - vy0 + 1);
	if (vtx1 < vtx0 || vty1 < vty0 || max_vt <= 0) return VTILE_DONE;
	if (!view_tiles_holds(vt, d->id, d->w, d->h)) return VTILE_FAILED;
	PC_ZONE_BEGIN("gpu.vtile_sync", CAT_UI);
	VtRun v = { .res = res, .d = d, .step = step };
	v.entries = (GpuResEntry *)pc_alloc(sizeof *v.entries * VT_MAX_ENTRIES, MEM_SCRATCH);
	v.temps = (VtTemp *)pc_alloc(sizeof *v.temps * VT_MAX_ENTRIES * 2, MEM_SCRATCH);
	v.ranges = (GpuResRange *)pc_alloc(sizeof *v.ranges * (size_t)max_vt, MEM_SCRATCH);
	v.tkeys = (uint32_t *)pc_alloc(sizeof *v.tkeys * (size_t)max_vt * 2u, MEM_SCRATCH); v.oslots = v.tkeys + max_vt;
	v.in = (VtLayer *)pc_alloc(sizeof *v.in * (size_t)imax(1, d->nlayers), MEM_SCRATCH);
	v.px = (uint8_t *)pc_alloc((size_t)VT_GROUP * VT_PIC_BYTES, MEM_SCRATCH);
	int how = VTILE_DONE;
	gpu_recipe_batch(compose_gpu_recipe_cache(cg));
	plat_gpu_res_upload_begin(res);
	for (v.vy = vy0; v.vy <= vy1 && how == VTILE_DONE; v.vy++) for (v.vx = vx0; v.vx <= vx1; v.vx++) {
		if (compose_gpu_thread_cancelled()) { how = VTILE_CANCELLED; break; }
		if (view_tiles_is_ready(vt, sh, v.vx, v.vy)) continue;
		if (budget > 0 && v.nvt > 0 && plat_ticks() - t0 >= budget) break;
		find_layers(&v);
		if (v.nin > VT_MAX_ENTRIES) { how = VTILE_OTHER; break; }
		if (v.nentries + v.nin > VT_MAX_ENTRIES / 2 && !vt_flush(&v, cg, c, vt)) { how = VTILE_FAILED; break; }
		int start = v.nentries;
		uint32_t slot = view_tiles_acquire(vt, sh, v.vx, v.vy);
		if (slot == VIEW_TILE_NONE) { how = VTILE_FAILED; break; }
		if (!add_tile(&v, cg)) { v.nentries = start; how = VTILE_OTHER; break; } /* the pool is full */
		v.ranges[v.nvt] = (GpuResRange){ (uint32_t)start, (uint32_t)(v.nentries - start) };
		v.tkeys[v.nvt] = (uint32_t)v.vx | ((uint32_t)v.vy << 16);
		v.oslots[v.nvt++] = slot;
	}
	if (!vt_flush(&v, cg, c, vt)) how = VTILE_FAILED;
	else if (compose_gpu_thread_cancelled()) how = VTILE_CANCELLED;
	plat_gpu_res_upload_end(res);
	pc_free(v.px); pc_free(v.in); pc_free(v.tkeys); pc_free(v.ranges); pc_free(v.temps); pc_free(v.entries);
	PC_ZONE_END();
	return how;
}
