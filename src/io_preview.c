/* Parallel/lazy FX rebuild on document open and flattened .pcc v19 preview I/O (L4). */
#define PC_MEM_TAG MEM_IO
#include "io_tiles.h"
#include "compose.h"
#include "psd_fx.h"
#include "lz4.h"
#include "job.h"
#include "trace/trace.h"
#include <string.h>

typedef struct {
	const Document *d;
	Layer **layers;
} FxRebuildCtx;

static void fx_rebuild_worker(void *p, int i) {
	FxRebuildCtx *c = (FxRebuildCtx *)p;
	par_serial_nested_begin(); /* the layers are the parallel unit: their filters run inline */
	layer_rebuild_fx(c->d, c->layers[i]);
	par_serial_nested_end();
}

static bool layer_needs_fx_on_open(const Document *d, int i) {
	const Layer *l = d->layers[i];
	return layer_supports_fx(l) && l->fx && l->fx->on && l->fx->n > 0;
}

void doc_rebuild_all_fx_par(Document *d) {
	if (!d || d->nlayers <= 0) return;
	PC_ZONE_BEGIN("io.pcc.fx_rebuild", CAT_IO);
	Layer **leafs = xmalloc((size_t)d->nlayers * sizeof(Layer *));
	int *grps = xmalloc((size_t)d->nlayers * sizeof(int));
	int nleaf = 0, ngrp = 0;
	for (int i = 0; i < d->nlayers; i++) {
		if (!layer_needs_fx_on_open(d, i)) continue;
		const Layer *l = d->layers[i];
		if (!l->visible || l->opacity <= 0.0f || !doc_layer_ancestors_visible(d, i)) {
			doc_layer_mut(d, i)->fx_dirty = true;
			continue;
		}
		if (l->kind == LAYER_GROUP) {
			grps[ngrp++] = i;
		} else {
			leafs[nleaf++] = doc_layer_mut(d, i);
		}
	}
	if (nleaf > 0) {
		FxRebuildCtx ctx = { d, leafs };
		par_for(nleaf, fx_rebuild_worker, &ctx);
	}
	if (ngrp > 0) {
		TreeCache tc;
		tree_cache_init(&tc, tree_cache_default_budget());
		compose_fx_set_tree(&tc);
		for (int k = 0; k < ngrp; k++)
			layer_rebuild_fx(d, doc_layer_mut(d, grps[k]));
		compose_fx_set_tree(NULL);
		tree_cache_free(&tc);
	}
	xfree(leafs);
	xfree(grps);
	PC_ZONE_END();
}

static bool wr_all(FILE *f, const void *p, size_t n) { return fwrite(p, 1, n, f) == n; }
static bool rd_all(FILE *f, void *p, size_t n) { return fread(p, 1, n, f) == n; }

bool pcc_write_doc_preview(FILE *f, const Document *d) {
	if (!f || !d) return false;
	uint8_t *own = NULL;
	const uint8_t *rgba = NULL;
	int pw = 0, ph = 0;
	if (d->preview && d->preview->rgba && d->preview->w > 0 && d->preview->h > 0) {
		rgba = d->preview->rgba;
		pw = d->preview->w;
		ph = d->preview->h;
	} else {
		int shift = 0, lim = cphoto_env_opt_in("CPHOTO_OLD_PREVIEW_512") ? 512 : 1024;
		while (shift < 10 && ((d->w >> shift) > lim || (d->h >> shift) > lim)) shift++;
		pw = imax(1, (d->w + (1 << shift) - 1) >> shift);
		ph = imax(1, (d->h + (1 << shift) - 1) >> shift);
		own = xmalloc((size_t)pw * (size_t)ph * 4);
		compose_make_doc_preview(d, shift, pw, ph, own);
		rgba = own;
	}
	size_t raw_len = (size_t)pw * (size_t)ph * 4;
	size_t bound = lz4_bound(raw_len);
	uint8_t *packed = xmalloc(bound);
	size_t n = lz4_compress(rgba, raw_len, packed);
	uint8_t has = 1, kind = (n > 0 && n < raw_len) ? 2 : 0;
	const uint8_t *payload = kind == 2 ? packed : rgba;
	uint32_t plen = (uint32_t)(kind == 2 ? n : raw_len);
	uint32_t crc = crc32_ieee(payload, plen);
	int32_t dims[2] = { pw, ph };
	bool ok = wr_all(f, &has, 1) && wr_all(f, dims, sizeof dims) && wr_all(f, &kind, 1) &&
		wr_all(f, &plen, 4) && wr_all(f, &crc, 4) && wr_all(f, payload, plen);
	xfree(packed);
	xfree(own);
	return ok;
}

bool pcc_read_doc_preview(FILE *f, Document *d) {
	if (!f || !d) return false;
	uint8_t has = 0;
	if (!rd_all(f, &has, 1)) return false;
	if (!has) return true;
	int32_t dims[2] = { 0, 0 };
	uint8_t kind = 0;
	uint32_t plen = 0, crc = 0;
	if (!rd_all(f, dims, sizeof dims) || !rd_all(f, &kind, 1) || !rd_all(f, &plen, 4) || !rd_all(f, &crc, 4))
		return false;
	if (dims[0] <= 0 || dims[1] <= 0 || dims[0] > 2048 || dims[1] > 2048 || plen == 0 || plen > (16u << 20))
		return false;
	size_t raw_len = (size_t)dims[0] * (size_t)dims[1] * 4;
	uint8_t *payload = xmalloc(plen);
	if (!rd_all(f, payload, plen) || crc32_ieee(payload, plen) != crc) {
		xfree(payload);
		return false;
	}
	uint8_t *rgba = xmalloc(raw_len);
	bool ok = (kind == 0) ? (plen == raw_len && (memcpy(rgba, payload, raw_len), true))
		: (kind == 2 && lz4_decompress(payload, plen, rgba, raw_len) == raw_len);
	xfree(payload);
	if (!ok) {
		xfree(rgba);
		return false;
	}
	DocPreview *pv = xcalloc(1, sizeof *pv);
	pv->refs = 1;
	pv->w = dims[0];
	pv->h = dims[1];
	pv->rgba = rgba;
	doc_preview_release(d->preview);
	d->preview = pv;
	return true;
}

/* Legacy v11..v23 on-disk SmartFilterEntry layout (exact POD without heap pointers). */
typedef struct {
	int kind;
	bool enabled;
	float opacity;
	BlendMode blend;
	char name[48];
	uint8_t params[SMART_PARAM_BYTES];
} SmartFilterDiskV11;

bool pcc_wr_smart_filter_base(FILE *f, const SmartFilterEntry *fe) {
	SmartFilterDiskV11 disk;
	memset(&disk, 0, sizeof disk);
	disk.kind = fe->kind;
	disk.enabled = fe->enabled;
	disk.opacity = fe->opacity;
	disk.blend = fe->blend;
	memcpy(disk.name, fe->name, sizeof disk.name);
	memcpy(disk.params, fe->params, SMART_PARAM_BYTES);
	return wr_all(f, &disk, sizeof disk);
}

bool pcc_rd_smart_filter_base(FILE *f, SmartFilterEntry *fe) {
	SmartFilterDiskV11 disk;
	if (!rd_all(f, &disk, sizeof disk)) return false;
	memset(fe, 0, sizeof *fe);
	fe->kind = disk.kind;
	fe->enabled = disk.enabled;
	fe->opacity = disk.opacity;
	fe->blend = disk.blend;
	memcpy(fe->name, disk.name, sizeof fe->name);
	fe->name[sizeof fe->name - 1] = 0;
	memcpy(fe->params, disk.params, SMART_PARAM_BYTES);
	return true;
}

bool pcc_wr_smart_filters_v24(FILE *f, const SmartData *sm, TileCodec *codec) {
	bool ok = true;
	for (int k = 0; ok && k < sm->n_filters && k < SMART_MAX_FILTERS; k++) {
		const SmartFilterEntry *fe = &sm->filters[k];
		uint8_t fl = (fe->has_region ? 1u : 0u) | (fe->has_mask ? 2u : 0u) | (fe->mask_enabled ? 4u : 0u);
		ok = wr_all(f, &fl, 1);
		if (ok && fe->has_region) {
			int32_t reg[4] = { fe->region.x0, fe->region.y0, fe->region.x1, fe->region.y1 };
			ok = wr_all(f, reg, sizeof reg);
		}
		if (ok && fe->has_mask) {
			uint8_t def = fe->mask.defbytes[0];
			int32_t mc = fe->mask.count;
			ok = wr_all(f, &def, 1) && wr_all(f, &mc, 4) && pcc_write_tiles(f, &fe->mask, codec);
		}
	}
	return ok;
}

bool pcc_rd_smart_filters_v24(FILE *f, SmartData *sm, TileReadBatch *batch, TileInterner *in) {
	bool ok = true;
	for (int k = 0; ok && k < sm->n_filters && k < SMART_MAX_FILTERS; k++) {
		SmartFilterEntry *fe = &sm->filters[k];
		uint8_t fl = 0;
		ok = rd_all(f, &fl, 1);
		fe->has_region = (fl & 1u) != 0;
		fe->has_mask = (fl & 2u) != 0;
		fe->mask_enabled = (fl & 4u) != 0;
		if (ok && fe->has_region) {
			int32_t reg[4] = { 0 };
			ok = rd_all(f, reg, sizeof reg);
			fe->region = rect_make(reg[0], reg[1], reg[2], reg[3]);
		}
		if (ok && fe->has_mask) {
			uint8_t def = 255; int32_t mc = 0;
			ok = rd_all(f, &def, 1) && rd_all(f, &mc, 4);
			float fv = def / 255.0f;
			surface_init(&fe->mask, pf_make(MODE_GRAYSCALE, SAMPLE_U8, false), &fv);
			if (ok) ok = pcc_batch_read_tiles(f, &fe->mask, mc, batch, in);
		}
	}
	return ok;
}
