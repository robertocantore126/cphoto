/* Bounded LRU cache for per-effect FxPlane outputs (CoW Surface tiles).
 * Editing one Layer Style (or changing color/opacity/blend of a solid effect) reuses
 * unchanged effect planes in O(1) instead of rebuilding every blur/distance field on the layer. */
#ifndef PC_PSD_FX_CACHE_H
#define PC_PSD_FX_CACHE_H

#define FX_PLANE_CACHE_SLOTS 32

typedef struct {
	uint64_t key, lru;
	bool valid;
	int nplanes;
	FxPlane planes[2];
} FxPlaneCacheSlot;

static FxPlaneCacheSlot g_fx_pcache[FX_PLANE_CACHE_SLOTS];
static uint64_t g_fx_pcache_lru = 1;
static PlatRw g_fx_pcache_lock;

static uint64_t fxc_fnv(uint64_t h, const void *p, size_t n) {
	const uint8_t *b = (const uint8_t *)p;
	for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 0x100000001b3ULL;
	return h;
}

static uint64_t fxc_shape_key(const Layer *src, const Fx *fx, const Document *d, Rect r, Rect sb) {
	if (!src || src->kind == LAYER_GROUP) return 0ULL;
	uint64_t h = 0xcbf29ce484222325ULL;
	uint64_t mver = (src->has_mask && src->mask_enabled) ? src->mask.ver : 0ULL;
	h = fxc_fnv(h, &src->pixels.ver, sizeof src->pixels.ver);
	h = fxc_fnv(h, &mver, sizeof mver);
	h = fxc_fnv(h, &r, sizeof r);
	h = fxc_fnv(h, &sb, sizeof sb);
	h = fxc_fnv(h, &src->fill_opacity, sizeof src->fill_opacity);
	h = fxc_fnv(h, &src->blend, sizeof src->blend);
	h = fxc_fnv(h, &fx->has_ref, sizeof fx->has_ref);
	if (fx->has_ref) h = fxc_fnv(h, fx->ref, sizeof fx->ref);
	if (d) {
		h = fxc_fnv(h, &d->global_light_angle, sizeof d->global_light_angle);
		h = fxc_fnv(h, &d->global_light_altitude, sizeof d->global_light_altitude);
	}
	return h ? h : 1ULL;
}

static bool fxc_effect_is_solid_recolorable(const FxEffect *e) {
	if (!e || e->has_grad) return false;
	return e->kind == FX_DROP_SHADOW || e->kind == FX_INNER_SHADOW ||
		e->kind == FX_OUTER_GLOW || e->kind == FX_INNER_GLOW ||
		e->kind == FX_COLOR_OVERLAY || e->kind == FX_STROKE || e->kind == FX_SATIN;
}

static uint64_t fxc_effect_key(uint64_t shape_key, const FxEffect *e, int tag) {
	if (!shape_key || !e) return 0ULL;
	FxEffect norm = *e;
	if (fxc_effect_is_solid_recolorable(e)) {
		norm.rgb[0] = norm.rgb[1] = norm.rgb[2] = 0.0f;
		norm.opacity = 1.0f;
		norm.blend = BLEND_NORMAL;
	}
	uint64_t h = fxc_fnv(shape_key, &tag, sizeof tag);
	h = fxc_fnv(h, &norm, sizeof norm);
	return h ? h : 1ULL;
}

static void fxc_plane_clone(FxPlane *dst, const FxPlane *src) {
	*dst = *src;
	surface_clone(&dst->pixels, &src->pixels);
}

static bool fxc_get(uint64_t key, FxStack *st, bool over, const FxEffect *e) {
	if (!key) return false;
	plat_rw_exclusive(&g_fx_pcache_lock);
	for (int i = 0; i < FX_PLANE_CACHE_SLOTS; i++) {
		if (!g_fx_pcache[i].valid || g_fx_pcache[i].key != key) continue;
		g_fx_pcache[i].lru = ++g_fx_pcache_lru;
		int np = g_fx_pcache[i].nplanes;
		FxPlane *arr = over ? st->over : st->ext;
		int *cnt = over ? &st->nover : &st->next;
		if (*cnt + np > FX_MAX_LAYERS) { plat_rw_exclusive_done(&g_fx_pcache_lock); return false; }
		for (int k = 0; k < np; k++) {
			FxPlane *p = &arr[(*cnt)++];
			fxc_plane_clone(p, &g_fx_pcache[i].planes[k]);
			if (e && fxc_effect_is_solid_recolorable(e) && p->is_solid) {
				p->solid_rgb[0] = e->rgb[0]; p->solid_rgb[1] = e->rgb[1]; p->solid_rgb[2] = e->rgb[2];
				p->opacity = e->opacity;
				p->blend = (BlendMode)e->blend;
			}
		}
		plat_rw_exclusive_done(&g_fx_pcache_lock);
		return true;
	}
	plat_rw_exclusive_done(&g_fx_pcache_lock);
	return false;
}

static void fxc_put(uint64_t key, const FxPlane *planes, int nplanes) {
	if (!key || nplanes <= 0 || nplanes > 2) return;
	plat_rw_exclusive(&g_fx_pcache_lock);
	int pick = 0;
	for (int i = 0; i < FX_PLANE_CACHE_SLOTS; i++) {
		if (g_fx_pcache[i].valid && g_fx_pcache[i].key == key) { pick = i; break; }
		if (!g_fx_pcache[i].valid) { pick = i; break; }
		if (g_fx_pcache[i].lru < g_fx_pcache[pick].lru) pick = i;
	}
	if (g_fx_pcache[pick].valid) {
		for (int k = 0; k < g_fx_pcache[pick].nplanes; k++) surface_free(&g_fx_pcache[pick].planes[k].pixels);
	}
	for (int k = 0; k < nplanes; k++) fxc_plane_clone(&g_fx_pcache[pick].planes[k], &planes[k]);
	g_fx_pcache[pick].key = key;
	g_fx_pcache[pick].nplanes = nplanes;
	g_fx_pcache[pick].lru = ++g_fx_pcache_lru;
	g_fx_pcache[pick].valid = true;
	plat_rw_exclusive_done(&g_fx_pcache_lock);
}

#endif
