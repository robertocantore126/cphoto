/* Smart Object contents (Photoshop's model): a Smart Object keeps its source and draws it through
 * its transform and Smart Filters.
 * - Convert to Smart Object on a group or on several layers keeps those layers: they become a
 *   layered document stored inside the Smart Object (.pcc bytes in SmartData.raw), and the source
 *   is their composite.
 * - Edit Contents writes the contents to a file (a layered .pcc) for another window to edit; when
 *   that file is saved, layer_smart_update_from_file takes it back.
 * - Replace Contents and that update keep the transform: the new source goes through the same
 *   mapping as the old one, centred where it was, and keeps the filters and the filter mask. */
#define PC_MEM_TAG MEM_DOC
#include "engine.h"
#include "compose.h"
#include "io.h"
#include "psd_fx.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>
#include "plat.h"

#define MAX_PATH_W 320

static bool read_file_bytes(const wchar_t *path, uint8_t **out, size_t *len) {
	*out = NULL; *len = 0;
	FILE *f = _wfopen(path, L"rb");
	if (!f) return false;
	_fseeki64(f, 0, SEEK_END);
	long long sz = _ftelli64(f);
	_fseeki64(f, 0, SEEK_SET);
	bool ok = sz > 0 && sz <= SMART_RAW_MAX;
	if (ok) {
		*out = xmalloc((size_t)sz);
		ok = fread(*out, 1, (size_t)sz, f) == (size_t)sz;
		if (ok) *len = (size_t)sz;
		else { xfree(*out); *out = NULL; }
	}
	fclose(f);
	return ok;
}

static bool write_file_bytes(const wchar_t *path, const uint8_t *p, size_t n) {
	FILE *f = _wfopen(path, L"wb");
	if (!f) return false;
	bool ok = fwrite(p, 1, n, f) == n;
	return (fclose(f) == 0) && ok;
}

static bool is_pcc_path(const wchar_t *path) {
	const wchar_t *dot = wcsrchr(path, L'.');
	return dot && _wcsicmp(dot, L".pcc") == 0;
}

/* %TEMP%\cphoto-smart\<stem>.pcc, the folder made if needed. */
static bool temp_contents_path(const char *stem, uint64_t id, wchar_t *out, size_t cap) {
	wchar_t dir[MAX_PATH_W];
	if (!plat_temp_dir(L"cphoto-smart", dir, MAX_PATH_W)) return false;
	wchar_t wstem[64] = L"Smart Object";
	if (stem && stem[0]) { /* ASCII letters and digits only: a safe file name in any locale */
		int k = 0;
		for (const char *c = stem; *c && k < 48; c++)
			wstem[k++] = ((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9')) ? (wchar_t)*c : L'_';
		wstem[k] = 0;
	}
	int w = _snwprintf(out, cap, L"%s\\%s-%llu-%lu-%08llx.pcc", dir, wstem,
		(unsigned long long)id, (unsigned long)plat_process_id(), (unsigned long long)(plat_random64() & 0xFFFFFFFFULL));
	return w > 0 && (size_t)w < cap;
}

/* The composite of nd as straight RGBA in a surface of the layer format, banded to bound memory. */
static void composite_into(const Document *nd, Surface *dst) {
	const int band = 256;
	float *buf = xmalloc((size_t)nd->w * band * 4 * sizeof(float));
	for (int y = 0; y < nd->h; y += band) {
		Rect r = rect_make(0, y, nd->w, imin(nd->h, y + band));
		compose_region(nd, r, buf);
		surface_write_rgba_region(dst, r, buf);
	}
	xfree(buf);
	surface_prune(dst);
}

static SmartData *smart_new(const Document *ref, int w, int h) {
	SmartData *sd = xcalloc(1, sizeof *sd);
	sd->refs = 1; sd->src_w = w; sd->src_h = h;
	sd->filters_enabled = true; sd->filters_expanded = true; sd->filter_mask_enabled = true;
	surface_init(&sd->source, ref ? doc_layer_format(ref) : pf_make(MODE_RGB, SAMPLE_U8, true), NULL);
	float one[1] = { 1.0f };
	surface_init(&sd->filter_mask, pf_make(MODE_GRAYSCALE, SAMPLE_U8, false), one);
	double q[4][2] = { { 0, 0 }, { w, 0 }, { w, h }, { 0, h } };
	memcpy(sd->quad, q, sizeof q);
	return sd;
}

/* Contents from a file: a .pcc keeps its layers (its bytes are the contents, its composite the
 * source); anything else is decoded to pixels (smart_load_image). */
bool smart_load_contents(const wchar_t *path, const Document *ref, SmartData **out) {
	*out = NULL;
	if (!is_pcc_path(path)) return smart_load_image(path, ref, out);
	char err[256];
	Document *nd = io_open(path, err, sizeof err);
	if (!nd) return false;
	SmartData *sd = smart_new(ref, nd->w, nd->h);
	composite_into(nd, &sd->source);
	doc_free(nd);
	uint8_t *raw = NULL; size_t raw_len = 0;
	if (!read_file_bytes(path, &raw, &raw_len)) { smart_release(sd); return false; }
	smart_set_raw(sd, raw, raw_len);
	snprintf(sd->ext, sizeof sd->ext, "pcc");
	*out = sd;
	return true;
}

/* nsd takes osd's place: through osd's transform (centred on the old source, the scale kept), with
 * osd's filters and filter mask. */
static void adopt_transform(SmartData *nsd, const SmartData *osd) {
	double ow = osd->src_w, oh = osd->src_h, nw = nsd->src_w, nh = nsd->src_h;
	double sr[4] = { 0.0, 0.0, ow, oh };
	Homography h;
	if (ow > 0 && oh > 0 && homography_rect_to_quad(sr, osd->quad, &h)) {
		double dx = (ow - nw) * 0.5, dy = (oh - nh) * 0.5;
		double c[4][2] = { { dx, dy }, { dx + nw, dy }, { dx + nw, dy + nh }, { dx, dy + nh } };
		for (int i = 0; i < 4; i++) homography_apply(&h, c[i][0], c[i][1], &nsd->quad[i][0], &nsd->quad[i][1]);
	}
	smart_copy_filters(nsd, osd);
	nsd->filters_enabled = osd->filters_enabled; nsd->filters_expanded = osd->filters_expanded;
	nsd->has_filter_mask = osd->has_filter_mask; nsd->filter_mask_enabled = osd->filter_mask_enabled;
	surface_free(&nsd->filter_mask);
	surface_clone(&nsd->filter_mask, &osd->filter_mask);
	memcpy(nsd->link, osd->link, sizeof nsd->link); /* a linked object stays linked (engine_m3.c) */
	nsd->link_mtime = osd->link_mtime;
}

static bool set_contents(Session *s, int idx, SmartData *nsd, const char *hist) {
	Document *d = s->doc;
	Layer *l = doc_layer_mut(d, idx);
	engine_bake_offset(d, l);
	Rect old_b = rect_union(layer_tile_bounds(l), layer_fx_bounds(l));
	adopt_transform(nsd, l->smart);
	smart_release(l->smart);
	l->smart = nsd;
	smart_rebuild_layer(d, l);
	session_refresh_layer_fx(s, l);
	Rect nb = rect_union(layer_tile_bounds(l), layer_fx_bounds(l));
	session_invalidate(s, rect_isect(rect_union(old_b, nb), doc_bounds(d)));
	history_push(s, hist);
	return true;
}

static bool smart_target(const Session *s, int idx) {
	return s && s->doc && idx >= 0 && idx < s->doc->nlayers && s->doc->layers[idx]->kind == LAYER_SMART &&
		s->doc->layers[idx]->smart && doc_layer_can(s->doc, idx, LOCK_ACT_STYLE, false);
}

bool layer_smart_replace_contents(Session *s, int idx, const wchar_t *path) {
	if (!smart_target(s, idx) || !path) return false;
	SmartData *nsd = NULL;
	if (!smart_load_contents(path, s->doc, &nsd)) {
		snprintf(s->status, sizeof s->status, "Could not read the new contents");
		return false;
	}
	bool no_raw = nsd->raw == NULL;
	bool ok = set_contents(s, idx, nsd, "Replace Contents");
	if (ok && no_raw) snprintf(s->status, sizeof s->status, "Replaced contents without original file (over 1 GB or unreadable)");
	return ok;
}

bool layer_smart_update_from_file(Session *s, uint64_t layer_id, const wchar_t *path) {
	if (!s || !s->doc || !path) return false;
	int idx = doc_find_layer_by_id(s->doc, layer_id);
	if (!smart_target(s, idx)) return false;
	SmartData *nsd = NULL;
	if (!smart_load_contents(path, s->doc, &nsd)) return false;
	return set_contents(s, idx, nsd, "Edit Contents");
}

/* The contents as a layered .pcc in the temp folder: the stored document when there is one,
 * else a one-layer document holding the source pixels. */
bool layer_smart_write_edit_file(Session *s, int idx, wchar_t *path, size_t cap) {
	if (!s || !s->doc || idx < 0 || idx >= s->doc->nlayers) return false;
	const Layer *l = s->doc->layers[idx];
	if (l->kind != LAYER_SMART || !l->smart) return false;
	const SmartData *sd = l->smart;
	if (!temp_contents_path(l->name, l->id, path, cap)) return false;
	if (sd->raw && sd->raw_len > 0 && !strcmp(sd->ext, "pcc")) return write_file_bytes(path, sd->raw, sd->raw_len);
	float clear[4] = { 0, 0, 0, 0 };
	Document *nd = doc_new(imax(1, sd->src_w), imax(1, sd->src_h), s->doc->mode, s->doc->depth, clear, l->name);
	doc_remove_layer(nd, 0);
	Layer c;
	layer_init(&c, nd, l->name);
	surface_free(&c.pixels);
	surface_clone(&c.pixels, &sd->source);
	doc_insert_layer(nd, 0, &c);
	nd->active = 0;
	char err[256];
	bool ok = io_save(nd, path, 90, err, sizeof err);
	doc_free(nd);
	return ok;
}

/* What a converted layer covers: its pixels where they show, its effects, or the whole canvas for
 * layers that paint everywhere (adjustments, fills). */
static Rect layer_extent(const Document *d, const Layer *l) {
	if (l->kind == LAYER_ADJUSTMENT || l->kind == LAYER_FILL) return doc_bounds(d);
	Rect r = rect_make(0, 0, 0, 0);
	if (l->kind != LAYER_GROUP) {
		Rect cb = surface_content_bounds(&l->pixels);
		if (!rect_is_empty(cb)) r = rect_make(cb.x0 + l->ox, cb.y0 + l->oy, cb.x1 + l->ox, cb.y1 + l->oy);
	}
	return rect_union(r, layer_fx_bounds(l));
}

/* The layers taken (in stack order), with their groups, as a document of b's size whose origin is
 * b's top-left corner. */
static Document *nested_document(const Document *d, const bool *take, Rect b, const char *name) {
	float clear[4] = { 0, 0, 0, 0 };
	Document *nd = doc_new(rect_w(b), rect_h(b), d->mode, d->depth, clear, name);
	doc_remove_layer(nd, 0);
	nd->dpi = d->dpi;
	if (d->npatterns > 0) { /* pattern effects and fills look their patterns up by id */
		nd->patterns = xmalloc(sizeof *nd->patterns * (size_t)d->npatterns);
		for (int i = 0; i < d->npatterns; i++) { nd->patterns[i] = d->patterns[i]; plat_inc(&nd->patterns[i]->refs); }
		nd->npatterns = d->npatterns;
	}
	for (int i = 0; i < d->nlayers; i++) {
		if (!take[i]) continue;
		Layer c;
		layer_clone(&c, d->layers[i]);
		int p = c.parent_id ? doc_find_layer_by_id(d, c.parent_id) : -1;
		if (p < 0 || !take[p]) c.parent_id = 0;
		c.selected = false;
		doc_insert_layer(nd, nd->nlayers, &c);
	}
	nd->active = nd->nlayers - 1;
	engine_bake_all_offsets(nd); /* the .pcc contents have no offset field */
	engine_doc_translate(nd, -b.x0, -b.y0);
	for (int i = 0; i < nd->nlayers; i++) /* effects are drawn where the layers now are; groups last */
		if (nd->layers[i]->kind != LAYER_GROUP && nd->layers[i]->fx) layer_rebuild_fx(nd, doc_layer_mut(nd, i));
	for (int i = 0; i < nd->nlayers; i++)
		if (nd->layers[i]->kind == LAYER_GROUP && nd->layers[i]->fx) layer_rebuild_fx(nd, doc_layer_mut(nd, i));
	return nd;
}

static bool nested_bytes(const Document *nd, uint64_t id, uint8_t **raw, size_t *len) {
	wchar_t path[MAX_PATH_W];
	if (!temp_contents_path("convert", id, path, sizeof path / sizeof *path)) return false;
	char err[256];
	bool ok = io_save(nd, path, 90, err, sizeof err) && read_file_bytes(path, raw, len);
	plat_file_delete(path);
	return ok;
}

/* Convert to Smart Object on a group or several selected layers: one Smart Object in their place
 * holding them as a layered document, drawn where they were. */
bool layer_convert_selection_to_smart(Session *s) {
	if (!s || !s->doc) return false;
	Document *d = s->doc;
	bool *take = xcalloc((size_t)d->nlayers, sizeof(bool));
	int n = 0, top = -1;
	Rect b = rect_make(0, 0, 0, 0);
	for (int i = 0; i < d->nlayers; i++) {
		if (!layer_in_move_set(d, i)) continue;
		if (d->layers[i]->is_background || !doc_layer_can(d, i, LOCK_ACT_DELETE, false)) {
			snprintf(s->status, sizeof s->status, "Could not convert: a layer is locked or is the Background");
			xfree(take);
			return false;
		}
		take[i] = true; n++; top = i;
	}
	if (n > 0) {
		int *idx = xmalloc(sizeof(int) * (size_t)n), ni = 0;
		for (int i = 0; i < d->nlayers; i++) if (take[i]) idx[ni++] = i;
		session_fx_settle_layers(s, idx, ni);
		xfree(idx);
		for (int i = 0; i < d->nlayers; i++) if (take[i]) b = rect_union(b, layer_extent(d, d->layers[i]));
	}
	if (n == 0 || rect_is_empty(b)) {
		snprintf(s->status, sizeof s->status, "Could not convert: the layers are empty");
		xfree(take);
		return false;
	}
	const Layer *tl = d->layers[top];
	char name[96];
	snprintf(name, sizeof name, "%s", tl->name);
	uint64_t parent = tl->parent_id;
	for (uint64_t p = parent; p != 0;) { /* the new layer sits in the nearest group not taken */
		int pi = doc_find_layer_by_id(d, p);
		if (pi < 0 || !take[pi]) break;
		parent = d->layers[pi]->parent_id;
		p = parent;
	}
	Document *nd = nested_document(d, take, b, name);
	SmartData *sd = smart_new(d, rect_w(b), rect_h(b));
	composite_into(nd, &sd->source);
	uint8_t *raw = NULL; size_t raw_len = 0;
	bool ok = nested_bytes(nd, tl->id, &raw, &raw_len);
	doc_free(nd);
	if (!ok) {
		xfree(raw);
		smart_release(sd);
		xfree(take);
		snprintf(s->status, sizeof s->status, "Could not convert: the contents could not be written");
		return false;
	}
	smart_set_raw(sd, raw, raw_len);
	snprintf(sd->ext, sizeof sd->ext, "pcc");
	double q[4][2] = { { b.x0, b.y0 }, { b.x1, b.y0 }, { b.x1, b.y1 }, { b.x0, b.y1 } };
	memcpy(sd->quad, q, sizeof q);
	Rect inval = rect_make(0, 0, 0, 0);
	for (int i = d->nlayers - 1; i >= 0; i--) {
		if (!take[i]) continue;
		session_invalidate_layer(s, d->layers[i]);
		inval = rect_union(inval, layer_extent(d, d->layers[i]));
		doc_remove_layer(d, i);
	}
	Layer nl;
	layer_init(&nl, d, name);
	nl.kind = LAYER_SMART;
	nl.smart = sd;
	nl.parent_id = parent;
	smart_rebuild_layer(d, &nl);
	int at = doc_insert_layer(d, top - n + 1, &nl);
	layer_select(s, at);
	session_invalidate(s, rect_isect(rect_union(inval, b), doc_bounds(d)));
	session_refresh_ancestor_group_fx(s, parent);
	history_push(s, "Convert to Smart Object");
	xfree(take);
	return true;
}

/* Convert to Layers: a layered Smart Object drawn as is (moved by whole pixels at most, no Smart
 * Filters) gives its layers back, in a group that takes the Smart Object's place, blending, mask
 * and style. Anything else becomes pixels, as Rasterize. */
bool layer_smart_convert_to_layers(Session *s, int idx) {
	if (!smart_target(s, idx)) return false;
	Document *d = s->doc;
	const Layer *l = d->layers[idx];
	const SmartData *sd = l->smart;
	double x0 = sd->quad[0][0], y0 = sd->quad[0][1];
	bool shift = fabs(x0 - floor(x0 + 0.5)) < 1e-6 && fabs(y0 - floor(y0 + 0.5)) < 1e-6 &&
		fabs(sd->quad[1][0] - x0 - sd->src_w) < 1e-6 && fabs(sd->quad[1][1] - y0) < 1e-6 &&
		fabs(sd->quad[2][0] - x0 - sd->src_w) < 1e-6 && fabs(sd->quad[2][1] - y0 - sd->src_h) < 1e-6 &&
		fabs(sd->quad[3][0] - x0) < 1e-6 && fabs(sd->quad[3][1] - y0 - sd->src_h) < 1e-6;
	bool filtered = sd->filters_enabled && sd->n_filters > 0;
	if (!(sd->raw && sd->raw_len > 0 && !strcmp(sd->ext, "pcc")) || !shift || filtered) {
		bool ok = layer_rasterize_smart(s, idx);
		if (ok) snprintf(s->status, sizeof s->status, "Converted to pixels: only a layered Smart Object that is not transformed or filtered gives its layers back");
		return ok;
	}
	wchar_t path[MAX_PATH_W];
	char err[256];
	if (!temp_contents_path("unpack", l->id, path, sizeof path / sizeof *path) || !write_file_bytes(path, sd->raw, sd->raw_len)) return false;
	Document *nd = io_open(path, err, sizeof err);
	if (nd) doc_detach_lazy(nd);
	plat_file_delete(path);
	if (!nd || nd->nlayers == 0) { if (nd) doc_free(nd); return false; }
	for (int i = 0; i < nd->nlayers; i++) {
		if (nd->layers[i]->lazy) {
			snprintf(s->status, sizeof s->status, "Could not convert to layers: layer \"%s\" failed to load", nd->layers[i]->name);
			doc_free(nd);
			return false;
		}
	}
	engine_doc_translate(nd, (int)llround(x0), (int)llround(y0));
	/* fresh ids: a copy of this Smart Object may give the same layers back again */
	uint64_t *old_ids = xmalloc(sizeof(uint64_t) * (size_t)nd->nlayers), *new_ids = xmalloc(sizeof(uint64_t) * (size_t)nd->nlayers);
	for (int i = 0; i < nd->nlayers; i++) { old_ids[i] = nd->layers[i]->id; new_ids[i] = next_id(); }
	Layer g;
	layer_init(&g, d, l->name);
	g.kind = LAYER_GROUP; g.expanded = true;
	g.blend = l->blend; g.opacity = l->opacity; g.fill_opacity = l->fill_opacity;
	g.visible = l->visible; g.clipped = l->clipped; g.parent_id = l->parent_id;
	if (l->has_mask) {
		surface_free(&g.mask); surface_clone(&g.mask, &l->mask);
		g.has_mask = true; g.mask_enabled = l->mask_enabled;
	}
	if (l->fx) layer_fx_assign(&g, l->fx);
	/* one layer or group inside and nothing to carry over: it comes back as itself, unwrapped */
	int tops = 0;
	for (int i = 0; i < nd->nlayers; i++) tops += nd->layers[i]->parent_id == 0;
	bool wrap = tops > 1 || l->blend != BLEND_NORMAL || l->opacity < 1.0f || l->fill_opacity < 1.0f || l->has_mask ||
		l->clipped || (l->fx && l->fx->on && l->fx->n > 0);
	uint64_t top_parent = wrap ? g.id : l->parent_id;
	Rect inval = rect_union(layer_tile_bounds(l), layer_fx_bounds(l));
	session_invalidate_layer(s, l);
	doc_remove_layer(d, idx);
	int n = nd->nlayers;
	for (int i = 0; i < n; i++) {
		Layer c;
		layer_clone(&c, nd->layers[i]);
		c.id = new_ids[i];
		uint64_t np = top_parent;
		for (int k = 0; k < n; k++) if (c.parent_id == old_ids[k]) np = new_ids[k];
		c.parent_id = np;
		c.selected = false;
		inval = rect_union(inval, layer_extent(nd, &c));
		doc_insert_layer(d, idx + i, &c);
	}
	int gi;
	if (wrap) gi = doc_insert_layer(d, idx + n, &g);
	else { layer_free(&g); gi = idx + n - 1; }
	for (int i = idx; i < gi; i++) session_refresh_layer_fx_own(s, doc_layer_mut(d, i)); /* the top once, below */
	session_refresh_layer_fx(s, doc_layer_mut(d, gi));
	xfree(old_ids); xfree(new_ids);
	doc_free(nd);
	layer_select(s, gi);
	session_invalidate(s, rect_isect(inval, doc_bounds(d)));
	history_push(s, "Convert to Layers");
	return true;
}
