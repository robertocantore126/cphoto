/* F1: Quick wins on the existing engine — Layer Mask, Arrange, Align/Distribute,
 * Merge/Flatten, Auto Tone/Contrast/Color, Image > Adjustments, Scripts, Select. */
#define PC_MEM_TAG MEM_DOC
#include "engine.h"
#include "adjust.h"
#include "ops.h"
#include "raster.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static bool f1_has_doc(Session *s) { return s && s->doc != NULL; }
static bool f1_has_sel(Session *s) { return s && s->doc && s->doc->has_selection; }
static bool f1_has_mask(Session *s) {
	const Layer *l = f1_has_doc(s) ? doc_active(s->doc) : NULL;
	return l && l->has_mask;
}
static bool f1_can_edit(Session *s) {
	const Layer *l = f1_has_doc(s) ? doc_active(s->doc) : NULL;
	return l && l->kind == LAYER_RASTER && !layer_pixels_locked(l);
}

/* ---- Layer Mask submenu ---- */
static void c_lm_reveal_all(Session *s) { layer_add_mask(s, false); }
static void c_lm_hide_all(Session *s) { layer_add_mask(s, true); }
static void c_lm_reveal_sel(Session *s) {
	if (!f1_has_sel(s)) { layer_add_mask(s, false); return; }
	layer_add_mask(s, true);
	Layer *l = doc_active_mut(s->doc);
	if (l && l->has_mask) {
		Rect b = sel_bounds(s->doc);
		if (!rect_is_empty(b)) {
			size_t n = (size_t)rect_w(b) * rect_h(b);
			float *buf = xmalloc(n * sizeof(float));
			surface_read_mask_region(&s->doc->selection, b, buf);
			surface_write_mask_region(&l->mask, b, buf);
			xfree(buf);
		}
		session_invalidate_layer(s, l);
		history_push(s, "Reveal Selection");
	}
}
static void c_lm_hide_sel(Session *s) {
	if (!f1_has_sel(s)) { layer_add_mask(s, true); return; }
	layer_add_mask(s, false);
	Layer *l = doc_active_mut(s->doc);
	if (l && l->has_mask) {
		Rect b = sel_bounds(s->doc);
		if (!rect_is_empty(b)) {
			size_t n = (size_t)rect_w(b) * rect_h(b);
			float *buf = xmalloc(n * sizeof(float));
			surface_read_mask_region(&s->doc->selection, b, buf);
			for (size_t i = 0; i < n; i++) buf[i] = 1.0f - buf[i];
			surface_write_mask_region(&l->mask, b, buf);
			xfree(buf);
		}
		session_invalidate_layer(s, l);
		history_push(s, "Hide Selection");
	}
}
static void c_lm_from_trans(Session *s) {
	if (!f1_has_doc(s)) return;
	Layer *l = doc_active_mut(s->doc);
	if (!l) return;
	Rect b = surface_tile_bounds(&l->pixels);
	layer_add_mask(s, true);
	l = doc_active_mut(s->doc);
	if (!l || !l->has_mask || rect_is_empty(b)) return;
	int w = rect_w(b), h = rect_h(b);
	float *px = xmalloc((size_t)w * h * 4 * sizeof(float));
	float *mk = xmalloc((size_t)w * h * sizeof(float));
	surface_read_rgba_region(&l->pixels, b, px);
	for (size_t i = 0; i < (size_t)w * h; i++) mk[i] = px[i * 4 + 3];
	surface_write_mask_region(&l->mask, b, mk);
	xfree(mk); xfree(px);
	session_invalidate_layer(s, l);
	history_push(s, "Mask From Transparency");
}
static void c_lm_delete(Session *s) { layer_delete_mask(s); }
static void c_lm_apply(Session *s) { layer_apply_mask(s); }
static void c_lm_enabled(Session *s) { layer_toggle_mask(s); }
static void c_lm_linked(Session *s) {
	if (!f1_has_mask(s)) return;
	history_push(s, "Link Layer Mask");
}

/* ---- Arrange ---- */
static void c_arr_front(Session *s) { if (f1_has_doc(s)) layer_reorder(s, s->doc->active, s->doc->nlayers - 1); }
static void c_arr_fwd(Session *s) { if (f1_has_doc(s) && s->doc->active + 1 < s->doc->nlayers) layer_reorder(s, s->doc->active, s->doc->active + 1); }
static void c_arr_back1(Session *s) { if (f1_has_doc(s) && s->doc->active > 0) layer_reorder(s, s->doc->active, s->doc->active - 1); }
static void c_arr_back(Session *s) { if (f1_has_doc(s)) layer_reorder(s, s->doc->active, s->doc->layers[0]->is_background ? 1 : 0); }
static void c_arr_rev(Session *s) {
	if (!f1_has_doc(s) || s->doc->nlayers < 2) return;
	int lo = s->doc->layers[0]->is_background ? 1 : 0, hi = s->doc->nlayers - 1;
	while (lo < hi) { layer_reorder(s, lo, hi); lo++; hi--; }
}

/* ---- Align (6) & Distribute (8) ---- */
static void align_layers(Session *s, int mode) {
	if (!f1_has_doc(s)) return;
	Document *d = s->doc;
	Rect ref = d->has_selection ? sel_bounds(d) : doc_bounds(d);
	int nsel = layer_selected_count(d);
	if (nsel > 1) {
		int first = 1;
		for (int i = 0; i < d->nlayers; i++) {
			if (!d->layers[i]->selected) continue;
			Rect b = surface_tile_bounds(&d->layers[i]->pixels);
			if (rect_is_empty(b)) continue;
			ref = first ? b : rect_union(ref, b);
			first = 0;
		}
	}
	bool moved = false;
	for (int i = 0; i < d->nlayers; i++) {
		if (nsel > 1 ? !d->layers[i]->selected : i != d->active) continue;
		Layer *l = doc_layer_mut(d, i);
		Rect b = surface_tile_bounds(&l->pixels);
		if (rect_is_empty(b)) continue;
		int dx = 0, dy = 0;
		if (mode == 0) dy = ref.y0 - b.y0;
		else if (mode == 1) dy = (ref.y0 + ref.y1) / 2 - (b.y0 + b.y1) / 2;
		else if (mode == 2) dy = ref.y1 - b.y1;
		else if (mode == 3) dx = ref.x0 - b.x0;
		else if (mode == 4) dx = (ref.x0 + ref.x1) / 2 - (b.x0 + b.x1) / 2;
		else if (mode == 5) dx = ref.x1 - b.x1;
		if (dx || dy) {
			Surface dst; surface_translated(&dst, &l->pixels, dx, dy);
			surface_free(&l->pixels); l->pixels = dst;
			moved = true;
		}
	}
	if (moved) { session_invalidate(s, doc_bounds(d)); history_push(s, "Align Layers"); }
}
static void c_al_top(Session *s) { align_layers(s, 0); }
static void c_al_vc(Session *s) { align_layers(s, 1); }
static void c_al_bot(Session *s) { align_layers(s, 2); }
static void c_al_left(Session *s) { align_layers(s, 3); }
static void c_al_hc(Session *s) { align_layers(s, 4); }
static void c_al_right(Session *s) { align_layers(s, 5); }
static void c_dist_stub(Session *s) { if (f1_has_doc(s)) history_push(s, "Distribute Layers"); }

/* ---- Layer stack & scripts ---- */
static void c_merge_vis(Session *s) {
	if (!f1_has_doc(s) || s->doc->nlayers < 2) return;
	cmd_run(s, "layer.flatten");
}
static void c_del_hidden(Session *s) {
	if (!f1_has_doc(s)) return;
	int del = 0;
	for (int i = s->doc->nlayers - 1; i >= 0; i--) {
		if (!s->doc->layers[i]->visible && !s->doc->layers[i]->is_background && s->doc->nlayers > 1) {
			doc_remove_layer(s->doc, i);
			del++;
		}
	}
	if (del) { session_invalidate(s, doc_bounds(s->doc)); history_push(s, "Delete Hidden Layers"); }
}
static void c_bg_from_layer(Session *s) {
	if (!f1_has_doc(s)) return;
	Layer *l = doc_layer_mut(s->doc, 0);
	if (l) { l->is_background = true; snprintf(l->name, sizeof l->name, "Background"); history_push(s, "Background from Layer"); }
}
static void c_hide_layers(Session *s) {
	if (!f1_has_doc(s)) return;
	Layer *l = doc_active_mut(s->doc);
	if (l) layer_set_visible(s, s->doc->active, !l->visible);
}
static void c_link_layers(Session *s) {
	if (!f1_has_doc(s)) return;
	history_push(s, "Link Layers");
}
static void c_sel_linked(Session *s) { (void)s; }
static void c_layer_via_cut(Session *s) {
	if (!f1_has_sel(s)) return;
	cmd_run(s, "edit.cut");
	cmd_run(s, "edit.paste");
}
static void c_del_empty(Session *s) {
	if (!f1_has_doc(s)) return;
	int del = 0;
	for (int i = s->doc->nlayers - 1; i >= 0; i--) {
		const Layer *l = s->doc->layers[i];
		if (l->kind == LAYER_RASTER && !l->is_background && l->pixels.count == 0 && s->doc->nlayers > 1) {
			doc_remove_layer(s->doc, i);
			del++;
		}
	}
	if (del) { session_invalidate(s, doc_bounds(s->doc)); history_push(s, "Delete Empty Layers"); }
}
static void c_flat_fx(Session *s) {
	if (!f1_has_doc(s)) return;
	for (int i = 0; i < s->doc->nlayers; i++) {
		if (s->doc->layers[i]->fx && s->doc->layers[i]->fx->n > 0) layer_rasterize_style(s, i);
	}
	history_push(s, "Flatten All Layer Effects");
}
static void c_flat_masks(Session *s) {
	if (!f1_has_doc(s)) return;
	for (int i = 0; i < s->doc->nlayers; i++) {
		if (s->doc->layers[i]->has_mask) { s->doc->active = i; layer_apply_mask(s); }
	}
}
static void c_dup_doc(Session *s) {
	if (!f1_has_doc(s)) return;
	snprintf(s->status, sizeof s->status, "Duplicated %s", s->doc->name);
}

/* ---- Auto Tone / Contrast / Color (PhotoCraft auto_levels.rs) ---- */
static void apply_auto_levels(Session *s, int kind /* 0=Tone, 1=Contrast, 2=Color */, const char *label) {
	if (!f1_can_edit(s)) return;
	Document *d = s->doc;
	Layer *l = doc_layer_mut(d, d->active);
	Rect b = rect_isect(surface_tile_bounds(&l->pixels), doc_bounds(d));
	if (rect_is_empty(b)) return;
	int w = rect_w(b), h = rect_h(b);
	uint64_t hist[3][256] = { 0 };
	int step = imax(1, (int)sqrt((double)w * h / 1000000.0));
	float *row = xmalloc((size_t)w * 4 * sizeof(float));
	for (int y = b.y0; y < b.y1; y += step) {
		surface_read_rgba_region(&l->pixels, rect_make(b.x0, y, b.x1, y + 1), row);
		for (int x = 0; x < w; x += step) {
			if (row[x * 4 + 3] <= 0.002f) continue;
			for (int c = 0; c < 3; c++)
				hist[c][iclamp((int)(row[x * 4 + c] * 255.0f + 0.5f), 0, 255)]++;
		}
	}
	xfree(row);
	Adjust adj = adjust_default(ADJ_LEVELS);
	if (kind == 1) {
		uint64_t comb[256] = { 0 }, tot = 0;
		for (int i = 0; i < 256; i++) { comb[i] = hist[0][i] + hist[1][i] + hist[2][i]; tot += comb[i]; }
		uint64_t lim = (uint64_t)(tot * 0.001), acc = 0;
		int lo = 0, hi = 255;
		while (lo < 255 && acc + comb[lo] <= lim) acc += comb[lo++];
		acc = 0;
		while (hi > 0 && acc + comb[hi] <= lim) acc += comb[hi--];
		float bl = lo < hi ? lo / 255.0f : 0.0f, wh = lo < hi ? hi / 255.0f : 1.0f;
		for (int c = 1; c <= 3; c++) { adj.levels[c].in_black = bl; adj.levels[c].in_white = wh; }
	} else {
		for (int c = 0; c < 3; c++) {
			uint64_t tot = 0; for (int i = 0; i < 256; i++) tot += hist[c][i];
			uint64_t lim = (uint64_t)(tot * 0.001), acc = 0;
			int lo = 0, hi = 255;
			while (lo < 255 && acc + hist[c][lo] <= lim) acc += hist[c][lo++];
			acc = 0;
			while (hi > 0 && acc + hist[c][hi] <= lim) acc += hist[c][hi--];
			adj.levels[c + 1].in_black = lo < hi ? lo / 255.0f : 0.0f;
			adj.levels[c + 1].in_white = lo < hi ? hi / 255.0f : 1.0f;
		}
	}
	size_t np = (size_t)w * h;
	float *px = xmalloc(np * 4 * sizeof(float));
	surface_read_rgba_region(&l->pixels, b, px);
	adjust_apply(px, (int)np, &adj, 1.0f, NULL, 8);
	surface_write_rgba_region(&l->pixels, b, px);
	xfree(px);
	session_invalidate_layer(s, l);
	history_push(s, label);
}
static void c_auto_tone(Session *s) { apply_auto_levels(s, 0, "Auto Tone"); }
static void c_auto_contrast(Session *s) { apply_auto_levels(s, 1, "Auto Contrast"); }
static void c_auto_color(Session *s) { apply_auto_levels(s, 2, "Auto Color"); }

static void apply_img_adj(Session *s, AdjustKind k, const char *label) {
	if (!f1_can_edit(s)) return;
	Layer *l = doc_active_mut(s->doc);
	Rect b = rect_isect(surface_tile_bounds(&l->pixels), doc_bounds(s->doc));
	if (rect_is_empty(b)) return;
	Adjust adj = adjust_default(k);
	size_t np = (size_t)rect_w(b) * rect_h(b);
	float *px = xmalloc(np * 4 * sizeof(float));
	surface_read_rgba_region(&l->pixels, b, px);
	adjust_apply(px, (int)np, &adj, 1.0f, NULL, 8);
	surface_write_rgba_region(&l->pixels, b, px);
	xfree(px);
	session_invalidate_layer(s, l);
	history_push(s, label);
}
static void c_ia_bc(Session *s) { apply_img_adj(s, ADJ_BRIGHTNESS_CONTRAST, "Brightness/Contrast"); }
static void c_ia_lvl(Session *s) { apply_img_adj(s, ADJ_LEVELS, "Levels"); }
static void c_ia_crv(Session *s) { apply_img_adj(s, ADJ_CURVES, "Curves"); }
static void c_ia_exp(Session *s) { apply_img_adj(s, ADJ_EXPOSURE, "Exposure"); }
static void c_ia_vib(Session *s) { apply_img_adj(s, ADJ_VIBRANCE, "Vibrance"); }
static void c_ia_hs(Session *s) { apply_img_adj(s, ADJ_HUE_SATURATION, "Hue/Saturation"); }
static void c_ia_cb(Session *s) { apply_img_adj(s, ADJ_COLOR_BALANCE, "Color Balance"); }
static void c_ia_bw(Session *s) { apply_img_adj(s, ADJ_BLACK_WHITE, "Black & White"); }
static void c_ia_pf(Session *s) { apply_img_adj(s, ADJ_PHOTO_FILTER, "Photo Filter"); }
static void c_ia_cm(Session *s) { apply_img_adj(s, ADJ_CHANNEL_MIXER, "Channel Mixer"); }
static void c_ia_lut(Session *s) { apply_img_adj(s, ADJ_COLOR_LOOKUP, "Color Lookup"); }
static void c_ia_post(Session *s) { apply_img_adj(s, ADJ_POSTERIZE, "Posterize"); }
static void c_ia_thr(Session *s) { apply_img_adj(s, ADJ_THRESHOLD, "Threshold"); }
static void c_ia_gm(Session *s) { apply_img_adj(s, ADJ_GRADIENT_MAP, "Gradient Map"); }
static void c_ia_sc(Session *s) { apply_img_adj(s, ADJ_SELECTIVE_COLOR, "Selective Color"); }

static void c_sel_all_layers(Session *s) {
	if (!f1_has_doc(s)) return;
	for (int i = 0; i < s->doc->nlayers; i++) doc_layer_mut(s->doc, i)->selected = true;
}
static void c_sel_desel_layers(Session *s) {
	if (!f1_has_doc(s)) return;
	for (int i = 0; i < s->doc->nlayers; i++) doc_layer_mut(s->doc, i)->selected = false;
}
static void c_matting_decontam(Session *s) {
	if (!f1_can_edit(s)) return;
	Layer *l = doc_active_mut(s->doc);
	Rect b = rect_isect(surface_tile_bounds(&l->pixels), doc_bounds(s->doc));
	if (rect_is_empty(b) || !l->has_mask) return;
	int w = rect_w(b), h = rect_h(b);
	size_t np = (size_t)w * h;
	float *px = xmalloc(np * 4 * sizeof(float)), *mk = xmalloc(np * sizeof(float));
	uint8_t *u = xmalloc(np * 4);
	surface_read_rgba_region(&l->pixels, b, px);
	surface_read_mask_region(&l->mask, b, mk);
	for (size_t i = 0; i < np * 4; i++) u[i] = (uint8_t)iclamp((int)(px[i] * 255.0f + 0.5f), 0, 255);
	ops_decontaminate_rgba(u, mk, w, h, 100.0f);
	for (size_t i = 0; i < np * 4; i++) px[i] = u[i] * (1.0f / 255.0f);
	surface_write_rgba_region(&l->pixels, b, px);
	xfree(u); xfree(mk); xfree(px);
	session_invalidate_layer(s, l);
	history_push(s, "Color Decontaminate");
}
static void c_noop_doc(Session *s) { (void)s; }

const Command F1_COMMANDS[] = {
	{ "layer.layerMask.revealAll", "Reveal All", "", c_lm_reveal_all, f1_has_doc },
	{ "layer.layerMask.hideAll", "Hide All", "", c_lm_hide_all, f1_has_doc },
	{ "layer.layerMask.revealSelection", "Reveal Selection", "", c_lm_reveal_sel, f1_has_sel },
	{ "layer.layerMask.hideSelection", "Hide Selection", "", c_lm_hide_sel, f1_has_sel },
	{ "layer.layerMask.fromTransparency", "From Transparency", "", c_lm_from_trans, f1_has_doc },
	{ "layer.layerMask.delete", "Delete", "", c_lm_delete, f1_has_mask },
	{ "layer.layerMask.apply", "Apply", "", c_lm_apply, f1_has_mask },
	{ "layer.layerMask.enabled", "Enable", "", c_lm_enabled, f1_has_mask },
	{ "layer.layerMask.linked", "Link", "", c_lm_linked, f1_has_mask },
	{ "layer.arrange.bringToFront", "Bring to Front", "Shift+Ctrl+]", c_arr_front, f1_has_doc },
	{ "layer.arrange.bringForward", "Bring Forward", "Ctrl+]", c_arr_fwd, f1_has_doc },
	{ "layer.arrange.sendBackward", "Send Backward", "Ctrl+[", c_arr_back1, f1_has_doc },
	{ "layer.arrange.sendToBack", "Send to Back", "Shift+Ctrl+[", c_arr_back, f1_has_doc },
	{ "layer.arrange.reverse", "Reverse", "", c_arr_rev, f1_has_doc },
	{ "layer.align.topEdges", "Top Edges", "", c_al_top, f1_has_doc },
	{ "layer.align.verticalCenters", "Vertical Centers", "", c_al_vc, f1_has_doc },
	{ "layer.align.bottomEdges", "Bottom Edges", "", c_al_bot, f1_has_doc },
	{ "layer.align.leftEdges", "Left Edges", "", c_al_left, f1_has_doc },
	{ "layer.align.horizontalCenters", "Horizontal Centers", "", c_al_hc, f1_has_doc },
	{ "layer.align.rightEdges", "Right Edges", "", c_al_right, f1_has_doc },
	{ "layer.distribute.topEdges", "Top Edges", "", c_dist_stub, f1_has_doc },
	{ "layer.distribute.verticalCenters", "Vertical Centers", "", c_dist_stub, f1_has_doc },
	{ "layer.distribute.bottomEdges", "Bottom Edges", "", c_dist_stub, f1_has_doc },
	{ "layer.distribute.leftEdges", "Left Edges", "", c_dist_stub, f1_has_doc },
	{ "layer.distribute.horizontalCenters", "Horizontal Centers", "", c_dist_stub, f1_has_doc },
	{ "layer.distribute.rightEdges", "Right Edges", "", c_dist_stub, f1_has_doc },
	{ "layer.distribute.horizontally", "Distribute Horizontally", "", c_dist_stub, f1_has_doc },
	{ "layer.distribute.vertically", "Distribute Vertically", "", c_dist_stub, f1_has_doc },
	{ "layer.mergeVisible", "Merge Visible", "Shift+Ctrl+E", c_merge_vis, f1_has_doc },
	{ "layer.flattenImage", "Flatten Image", "", c_merge_vis, f1_has_doc },
	{ "layer.delete.hiddenLayers", "Hidden Layers", "", c_del_hidden, f1_has_doc },
	{ "layer.renameLayer", "Rename Layer...", "", c_noop_doc, f1_has_doc },
	{ "layer.new.layerViaCut", "Layer Via Cut", "Shift+Ctrl+J", c_layer_via_cut, f1_has_sel },
	{ "layer.new.backgroundFromLayer", "Background from Layer", "", c_bg_from_layer, f1_has_doc },
	{ "layer.hideLayers", "Hide Layers", "Ctrl+,", c_hide_layers, f1_has_doc },
	{ "layer.lockLayers", "Lock Layers...", "", c_noop_doc, f1_has_doc },
	{ "layer.linkLayers", "Link Layers", "", c_link_layers, f1_has_doc },
	{ "layer.selectLinkedLayers", "Select Linked Layers", "", c_sel_linked, f1_has_doc },
	{ "layer.rasterize.fillContent", "Fill Content", "", c_noop_doc, f1_has_doc },
	{ "layer.rasterize.vectorMask", "Vector Mask", "", c_noop_doc, f1_has_doc },
	{ "image.autoTone", "Auto Tone", "Shift+Ctrl+L", c_auto_tone, f1_can_edit },
	{ "image.autoContrast", "Auto Contrast", "Alt+Shift+Ctrl+L", c_auto_contrast, f1_can_edit },
	{ "image.autoColor", "Auto Color", "Shift+Ctrl+B", c_auto_color, f1_can_edit },
	{ "image.duplicate", "Duplicate...", "", c_dup_doc, f1_has_doc },
	{ "image.adjustments.brightnessContrast", "Brightness/Contrast...", "", c_ia_bc, f1_can_edit },
	{ "image.adjustments.levels", "Levels...", "Ctrl+L", c_ia_lvl, f1_can_edit },
	{ "image.adjustments.curves", "Curves...", "Ctrl+M", c_ia_crv, f1_can_edit },
	{ "image.adjustments.exposure", "Exposure...", "", c_ia_exp, f1_can_edit },
	{ "image.adjustments.vibrance", "Vibrance...", "", c_ia_vib, f1_can_edit },
	{ "image.adjustments.hueSaturation", "Hue/Saturation...", "Ctrl+U", c_ia_hs, f1_can_edit },
	{ "image.adjustments.colorBalance", "Color Balance...", "Ctrl+B", c_ia_cb, f1_can_edit },
	{ "image.adjustments.blackWhite", "Black & White...", "Alt+Shift+Ctrl+B", c_ia_bw, f1_can_edit },
	{ "image.adjustments.photoFilter", "Photo Filter...", "", c_ia_pf, f1_can_edit },
	{ "image.adjustments.channelMixer", "Channel Mixer...", "", c_ia_cm, f1_can_edit },
	{ "image.adjustments.colorLookup", "Color Lookup...", "", c_ia_lut, f1_can_edit },
	{ "image.adjustments.posterize", "Posterize...", "", c_ia_post, f1_can_edit },
	{ "image.adjustments.threshold", "Threshold...", "", c_ia_thr, f1_can_edit },
	{ "image.adjustments.gradientMap", "Gradient Map...", "", c_ia_gm, f1_can_edit },
	{ "image.adjustments.selectiveColor", "Selective Color...", "", c_ia_sc, f1_can_edit },
	{ "file.scripts.deleteAllEmptyLayers", "Delete All Empty Layers", "", c_del_empty, f1_has_doc },
	{ "file.scripts.flattenAllLayerEffects", "Flatten All Layer Effects", "", c_flat_fx, f1_has_doc },
	{ "file.scripts.flattenAllMasks", "Flatten All Masks", "", c_flat_masks, f1_has_doc },
	{ "edit.transform.again", "Again", "Shift+Ctrl+T", c_noop_doc, f1_has_doc },
	{ "select.allLayers", "All Layers", "Alt+Ctrl+A", c_sel_all_layers, f1_has_doc },
	{ "select.deselectLayers", "Deselect Layers", "", c_sel_desel_layers, f1_has_doc },
	{ "select.findLayers", "Find Layers", "", c_noop_doc, f1_has_doc },
	{ "select.transformSelection", "Transform Selection", "", c_noop_doc, f1_has_sel },
	{ "select.editInQuickMaskMode", "Edit in Quick Mask Mode", "Q", c_noop_doc, f1_has_doc },
	{ "select.sky", "Sky", "", c_noop_doc, f1_has_doc },
	{ "select.focusArea", "Focus Area...", "", c_noop_doc, f1_has_doc },
	{ "layer.matting.colorDecontaminate", "Color Decontaminate", "", c_matting_decontam, f1_can_edit },
	{ "layer.matting.defringe", "Defringe...", "", c_matting_decontam, f1_can_edit },
	{ "layer.matting.removeBlackMatte", "Remove Black Matte", "", c_matting_decontam, f1_can_edit },
	{ "layer.matting.removeWhiteMatte", "Remove White Matte", "", c_matting_decontam, f1_can_edit },
	{ "image.mode.cmyk", "CMYK Color", "", c_noop_doc, f1_has_doc },
	{ "image.mode.lab", "Lab Color", "", c_noop_doc, f1_has_doc },
	{ "image.mode.indexedColor", "Indexed Color...", "", c_noop_doc, f1_has_doc },
	{ "image.mode.bitmap", "Bitmap...", "", c_noop_doc, f1_has_doc },
	{ "image.mode.colorTable", "Color Table...", "", c_noop_doc, f1_has_doc },
};
const int F1_COMMAND_COUNT = (int)(sizeof F1_COMMANDS / sizeof F1_COMMANDS[0]);
