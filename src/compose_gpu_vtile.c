/* Whole-view-tile GPU composing from layer small copies (tile_mini) (Plan 2.2, Step 7). */
#define PC_MEM_TAG MEM_CACHE
#include "compose_gpu_vtile.h"
#include "compose_gpu_recipe.h"
#include "doc.h"
#include "raster.h"
#include "spill.h"
#include "plat.h"
#include "trace/trace.h"
#include <string.h>

#define VT_STEP_FLAG 0x10000

static uint32_t pack_rgba_v(const float c[4]) {
	return (uint32_t)iclamp((int)(c[0] * 255.0f + 0.5f), 0, 255) |
	       ((uint32_t)iclamp((int)(c[1] * 255.0f + 0.5f), 0, 255) << 8) |
	       ((uint32_t)iclamp((int)(c[2] * 255.0f + 0.5f), 0, 255) << 16) |
	       ((uint32_t)iclamp((int)(c[3] * 255.0f + 0.5f), 0, 255) << 24);
}

bool compose_gpu_vtile_can_use(const Document *d, int step) {
	if (!d || d->depth != SAMPLE_U8 || d->mode != MODE_RGB) return false;
	if (compose_gpu_tf_active() || compose_look_top_gpu_idx(d) >= 0) return false;
	bool any_recipe = false;
	for (int i = 0; i < d->nlayers; i++) {
		const Layer *l = d->layers[i];
		if (!l->visible) continue;
		if (l->recipe) any_recipe = true;
		if (l->parent_id != 0 || l->fx_stack != NULL || l->knockout != 0 || !layer_blend_if_is_default(l)) return false;
		if (l->kind == LAYER_RASTER) {
			if (l->pixels.fmt.mode != MODE_RGB || l->pixels.fmt.sample != SAMPLE_U8) return false;
			if (l->has_mask && l->mask_enabled && (l->mask.fmt.sample != SAMPLE_U8 || pf_bpp(l->mask.fmt) != 1)) return false;
		} else if (l->kind == LAYER_FILL) {
			if (l->fill_kind != FILL_SOLID) return false;
			if (l->has_mask && l->mask_enabled && (l->mask.fmt.sample != SAMPLE_U8 || pf_bpp(l->mask.fmt) != 1)) return false;
		} else {
			return false;
		}
	}
	return step >= (any_recipe ? 4 : 16);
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

bool compose_gpu_vtile_sync(CompGpu *cg, CompCache *c, const Document *d, ViewTileStore *vt,
                            int step, int vtx0, int vty0, int vtx1, int vty1,
                            uint64_t t0, uint64_t budget) {
	if (!cg || !d || !vt || !compose_gpu_vtile_can_use(d, step)) return false;
	PlatGpuRes *res = compose_gpu_res(cg);
	if (!res) return false;
	PC_ZONE_BEGIN("gpu.vtile_sync", CAT_UI);
	int sh = view_step_to_shift(step);
	int vvx0 = vtx0 >> sh, vvy0 = vty0 >> sh, vvx1 = vtx1 >> sh, vvy1 = vty1 >> sh;
	int max_vt = (vvx1 - vvx0 + 1) * (vvy1 - vvy0 + 1);
	if (max_vt <= 0) { PC_ZONE_END(); return true; }
	uint32_t *tkeys = (uint32_t *)pc_alloc((size_t)max_vt * 2u * sizeof(uint32_t), MEM_SCRATCH);
	uint32_t *oslots = tkeys + max_vt;
	GpuResRange *ranges = (GpuResRange *)pc_alloc((size_t)max_vt * sizeof(GpuResRange), MEM_SCRATCH);
	int ecap = 256, nentries = 0, tcap = 128, ntemps = 0, nvt = 0;
	GpuResEntry *entries = (GpuResEntry *)pc_alloc((size_t)ecap * sizeof(GpuResEntry), MEM_SCRATCH);
	VtTemp *temps = (VtTemp *)pc_alloc((size_t)tcap * sizeof(VtTemp), MEM_SCRATCH);
	uint8_t *rgba_tmp = (uint8_t *)pc_alloc((size_t)TILE_SIZE * TILE_SIZE * 4u, MEM_SCRATCH);
	uint8_t *g8_tmp = (uint8_t *)pc_alloc((size_t)TILE_SIZE * TILE_SIZE, MEM_SCRATCH);
	bool ok = true;
	plat_gpu_res_upload_begin(res);
	for (int vy = vvy0; vy <= vvy1 && ok; vy++) for (int vx = vvx0; vx <= vvx1 && ok; vx++) {
		if (view_tiles_is_ready(vt, sh, vx, vy)) continue;
		uint32_t out_s = view_tiles_acquire(vt, sh, vx, vy);
		if (out_s == VIEW_TILE_NONE) { ok = false; break; }
		int start = nentries;
		for (int li = 0; li < d->nlayers; li++) {
			const Layer *l = d->layers[li];
			if (!l->visible || l->opacity * l->fill_opacity <= 0.0f) continue;
			GpuResEntry en = { 0 };
			en.blend = (uint32_t)l->blend;
			en.opacity = l->opacity * l->fill_opacity;
			if (l->clipped) en.flags |= 2u;
			if (l->kind == LAYER_FILL) {
				en.op = GPU_OP_FILL_SOLID; en.buf = pack_rgba_v(l->fill_rgb); en.flags |= 8u;
			} else if (!l->pixels.fmt.alpha && l->pixels.count == 0) {
				en.op = GPU_OP_FILL_SOLID; en.buf = pack_rgba_v((const float[4]){ l->pixels.def[0], l->pixels.def[1], l->pixels.def[2], 1.0f }); en.flags |= 8u;
			} else if (l->recipe != NULL) {
				uint32_t b = 0, s = 0; uint64_t lgen = 0;
				GpuLutSlot *luts = compose_gpu_luts(cg, &lgen);
				if (!gpu_recipe_eval_vtile(compose_gpu_recipe_cache(cg), res, luts, lgen, d, l, vx, vy, step, &b, &s)) continue;
				en.op = GPU_OP_RASTER; en.buf = b; en.slot = s;
			} else {
				if (!assemble_rgba_vtile(&l->pixels, l->ox, l->oy, vx, vy, step, d->w, d->h, rgba_tmp)) continue;
				uint32_t b = 0, s = 0;
				if (!plat_gpu_res_alloc_slot(res, &b, &s)) { ok = false; break; }
				plat_gpu_res_upload_tile(res, b, s, rgba_tmp);
				if (ntemps == tcap) { tcap *= 2; temps = (VtTemp *)xrealloc(temps, (size_t)tcap * sizeof(VtTemp)); }
				temps[ntemps++] = (VtTemp){ b, s, false };
				en.op = GPU_OP_RASTER; en.buf = b; en.slot = s;
			}
			if (l->has_mask && l->mask_enabled && assemble_g8_vtile(&l->mask, l->ox, l->oy, vx, vy, step, d->w, d->h, g8_tmp)) {
				uint32_t mb = 0, ms = 0;
				if (!plat_gpu_res_alloc_gray_slot(res, &mb, &ms)) { ok = false; break; }
				plat_gpu_res_upload_gray_tile(res, mb, ms, g8_tmp);
				if (ntemps == tcap) { tcap *= 2; temps = (VtTemp *)xrealloc(temps, (size_t)tcap * sizeof(VtTemp)); }
				temps[ntemps++] = (VtTemp){ mb, ms, true };
				en.flags |= 1u | 32u; en.mask_buf = mb; en.mask_slot = ms;
			}
			if (nentries == ecap) { ecap *= 2; entries = (GpuResEntry *)xrealloc(entries, (size_t)ecap * sizeof(GpuResEntry)); }
			entries[nentries++] = en;
		}
		if (!ok) break;
		ranges[nvt] = (GpuResRange){ (uint32_t)start, (uint32_t)(nentries - start) };
		tkeys[nvt] = (uint32_t)vx | ((uint32_t)vy << 16);
		oslots[nvt] = out_s;
		nvt++;
		if (budget > 0 && plat_ticks() - t0 >= budget) break;
	}
	plat_gpu_res_upload_end(res);
	if (ok && nvt > 0) {
		ok = plat_gpu_res_compose_slots(res, d->w, d->h, entries, nentries, ranges, nvt, tkeys, oslots, nvt, step | VT_STEP_FLAG);
		if (ok) {
			for (int i = 0; i < nvt; i++)
				view_tiles_mark_vtile_ready(vt, sh, (int)(tkeys[i] & 65535u), (int)(tkeys[i] >> 16), c ? c->gpu_dirty : NULL);
		}
	}
	for (int i = 0; i < ntemps; i++) {
		if (temps[i].gray) plat_gpu_res_free_gray_slot(res, temps[i].buf, temps[i].slot);
		else plat_gpu_res_free_slot(res, temps[i].buf, temps[i].slot);
	}
	pc_free(g8_tmp); pc_free(rgba_tmp); pc_free(temps); pc_free(entries); pc_free(ranges); pc_free(tkeys);
	PC_ZONE_END();
	return ok;
}
