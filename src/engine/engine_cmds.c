/* Extra command registry entries for M1-M4 commands (engine_image, tools, select, edit, etc.). */
#define PC_MEM_TAG MEM_DOC
#include "engine.h"

static bool always_ok(Session *s) { (void)s; return true; }
static bool has_doc(Session *s) { return s && s->doc != NULL; }
static bool has_sel(Session *s) { return s && s->doc && s->doc->has_selection; }
static bool can_reselect(Session *s) { return has_doc(s) && !s->doc->has_selection && s->doc->has_prev_selection; }
static bool can_fade(Session *s) { return engine_can_fade(s); }
static bool can_toggle_last(Session *s) { return has_doc(s) && s->nhist > 1; }
static bool can_paste_into(Session *s) { return has_sel(s) && cmd_can_paste(s); }
static bool can_load_sel(Session *s) { return has_doc(s) && (s->doc->nchannels > 0 || doc_active(s->doc) != NULL); }
static bool can_edit_px(Session *s) {
	if (!has_doc(s)) return false;
	const Layer *l = doc_active(s->doc);
	if (!l || !l->visible || !doc_layer_ancestors_visible(s->doc, s->doc->active)) return false;
	return doc_layer_can(s->doc, s->doc->active, LOCK_ACT_PAINT, session_paints_mask(s, l));
}
static bool can_stroke(Session *s) { return can_edit_px(s) && has_sel(s); }

static void c_rot_180(Session *s) { session_rotate_canvas_90(s, 2); }
static void c_rot_90cw(Session *s) { session_rotate_canvas_90(s, 1); }
static void c_rot_90ccw(Session *s) { session_rotate_canvas_90(s, 3); }
static void c_flip_ch(Session *s) { cmd_run(s, "image.flipCanvasHorizontal"); }
static void c_flip_cv(Session *s) { cmd_run(s, "image.flipCanvasVertical"); }
static void c_reveal_all(Session *s) { session_reveal_all(s); }
static void c_mode_rgb(Session *s) { session_convert_mode(s, MODE_RGB); }
static void c_mode_gray(Session *s) { session_convert_mode(s, MODE_GRAYSCALE); }
static void c_bits8(Session *s) { session_convert_depth(s, SAMPLE_U8); }
static void c_bits16(Session *s) { session_convert_depth(s, SAMPLE_U16); }
static void c_bits32(Session *s) { session_convert_depth(s, SAMPLE_F32); }
static void c_crop_sel(Session *s) {
	if (!s || !s->doc || !s->doc->has_selection) return;
	Rect r = sel_bounds(s->doc);
	if (!rect_is_empty(r)) session_crop_rect(s, r, true, false, "Crop");
}
static void c_tf_rot180(Session *s) { engine_transform_flip_rotate_layer(s, false, false, 180.0, "Rotate 180"); }
static void c_tf_rot90cw(Session *s) { engine_transform_flip_rotate_layer(s, false, false, 90.0, "Rotate 90 CW"); }
static void c_tf_rot90ccw(Session *s) { engine_transform_flip_rotate_layer(s, false, false, -90.0, "Rotate 90 CCW"); }
static void c_tf_fliph(Session *s) { engine_transform_flip_rotate_layer(s, true, false, 0.0, "Flip Horizontal"); }
static void c_tf_flipv(Session *s) { engine_transform_flip_rotate_layer(s, false, true, 0.0, "Flip Vertical"); }

static void c_reselect(Session *s) { engine_select_reselect(s); }
static void c_expand(Session *s) { engine_select_expand(s, 5.0f); }
static void c_contract(Session *s) { engine_select_contract(s, 5.0f, false); }
static void c_border(Session *s) { engine_select_border(s, 5.0f); }
static void c_smooth(Session *s) { engine_select_smooth(s, 5.0f); }
static void c_feather(Session *s) { engine_select_feather(s, 5.0f, false); }
static void c_grow(Session *s) { engine_select_grow(s, 32.0f); }
static void c_similar(Session *s) { engine_select_similar(s, 32.0f); }
static void c_color_range(Session *s) {
	ColorRangeOptions o = { CR_SAMPLED, { s->fg[0], s->fg[1], s->fg[2] }, 40.0f, false, 100.0f, false };
	engine_select_color_range(s, &o);
}
static void c_subject(Session *s) { engine_select_subject(s); }
static void c_save_sel(Session *s) { engine_save_selection(s, NULL, -1, 0); }
static void c_load_sel(Session *s) { engine_load_selection(s, s->doc && s->doc->nchannels > 0 ? 0 : -1, false, SEL_NEW); }
static void c_toggle_last(Session *s) {
	if (s->hist_pos > 0) history_undo(s);
	else if (s->hist_pos < s->nhist - 1) history_redo(s);
}
static void c_fade(Session *s) { engine_fade_commit(s, 0.5f, BLEND_NORMAL); }
static void c_fill_adv(Session *s) { engine_fill_advanced(s, 0, s->fg, 1.0f, BLEND_NORMAL, false, 1.0f, 0.0f); }
static void c_stroke(Session *s) { engine_stroke_selection(s, 3.0f, 0, s->fg, 1.0f, BLEND_NORMAL, false); }
static void c_def_pat(Session *s) { engine_define_pattern(s); }
static void c_purge_undo(Session *s) { engine_purge(s, 0); }
static void c_purge_clip(Session *s) { engine_purge(s, 1); }
static void c_purge_hist(Session *s) { engine_purge(s, 2); }
static void c_purge_all(Session *s) { engine_purge(s, 3); }

static bool active_not_bg(Session *s) {
	const Layer *l = s && s->doc ? doc_active(s->doc) : NULL;
	return l && doc_layer_can(s->doc, s->doc->active, LOCK_ACT_DELETE, false);
}
static bool can_group_layers(Session *s) {
	if (active_not_bg(s)) return true;
	if (!s || !s->doc || layer_selected_count(s->doc) < 2) return false;
	for (int i = 0; i < s->doc->nlayers; i++) {
		if (layer_is_selected(s->doc, i) && !s->doc->layers[i]->is_background &&
			doc_layer_can(s->doc, i, LOCK_ACT_STYLE, false))
			return true;
	}
	return false;
}
static bool active_is_group(Session *s) {
	const Layer *l = s && s->doc ? doc_active(s->doc) : NULL;
	return l && l->kind == LAYER_GROUP && doc_layer_can(s->doc, s->doc->active, LOCK_ACT_STYLE, false);
}
static bool active_can_fx(Session *s) {
	const Layer *l = s && s->doc ? doc_active(s->doc) : NULL;
	return layer_supports_fx(l) && l->fx && l->fx->n > 0;
}
static bool can_paste_fx(Session *s) {
	const Layer *l = s && s->doc ? doc_active(s->doc) : NULL;
	return layer_supports_fx(l) && s->has_clip_fx;
}
static bool doc_has_any_fx(Session *s) {
	if (!s || !s->doc) return false;
	for (int i = 0; i < s->doc->nlayers; i++)
		if (s->doc->layers[i]->fx && s->doc->layers[i]->fx->n > 0) return true;
	return false;
}
static void c_group_new_from(Session *s) { /* several selected: all of them, else the active layer */
	if (!s->doc) return;
	if (layer_selected_count(s->doc) > 1) layer_group_selected(s);
	else layer_new_group(s, NULL, BLEND_PASS_THROUGH, 1.0f, true);
}
static void c_ungroup(Session *s) { if (s->doc) layer_ungroup(s, s->doc->active); }
static void c_merge_group(Session *s) { if (s->doc) layer_merge_group(s, s->doc->active); }
static void c_fx_copy(Session *s) { if (s->doc) layer_fx_copy(s, s->doc->active); }
static void c_fx_paste(Session *s) { if (s->doc) layer_fx_paste(s, s->doc->active); }
static void c_fx_create_layers(Session *s) { if (s->doc) layer_fx_create_layers(s, s->doc->active); }
static void c_fx_hide_all(Session *s) {
	if (!s->doc) return;
	bool any_on = false;
	for (int i = 0; i < s->doc->nlayers && !any_on; i++)
		if (s->doc->layers[i]->fx && s->doc->layers[i]->fx->on && s->doc->layers[i]->fx->n > 0) any_on = true;
	doc_fx_hide_all(s, any_on);
}
static void c_fx_rasterize(Session *s) { if (s->doc) layer_rasterize_style(s, s->doc->active); }
static bool adj_ex_ok(Session *s) { return has_doc(s); }
static bool tone_ex_ok(Session *s) { return can_edit_px(s); }
static void c_adj_color_lookup(Session *s) { layer_new_adjustment(s, ADJ_COLOR_LOOKUP); }
static void c_adj_photo_look(Session *s) { layer_new_adjustment(s, ADJ_PHOTO_LOOK); }
static void c_tone_equalize(Session *s) { session_tone_equalize(s); }

static bool smart_ok(Session *s) { return has_doc(s); }
static bool active_is_smart(Session *s) {
	const Layer *l = smart_ok(s) ? doc_active(s->doc) : NULL;
	return l && l->kind == LAYER_SMART;
}
static bool active_can_smart(Session *s) {
	const Layer *l = smart_ok(s) ? doc_active(s->doc) : NULL;
	if (!l || !doc_layer_can(s->doc, s->doc->active, LOCK_ACT_STYLE, false)) return false;
	if (l->kind == LAYER_GROUP || layer_selected_count(s->doc) > 1) return true; /* kept as layers inside */
	return l->kind != LAYER_SMART &&
		(l->kind == LAYER_RASTER || l->kind == LAYER_FILL || l->kind == LAYER_TEXT || l->kind == LAYER_SHAPE);
}
static bool active_smart_has_filters(Session *s) {
	return active_is_smart(s) && doc_active(s->doc)->smart && doc_active(s->doc)->smart->n_filters > 0;
}
static bool active_smart_has_fmask(Session *s) {
	return active_is_smart(s) && doc_active(s->doc)->smart && doc_active(s->doc)->smart->has_filter_mask;
}
static bool active_is_text(Session *s) {
	return s->doc && doc_active(s->doc)->kind == LAYER_TEXT;
}
static bool active_is_shape(Session *s) {
	return s->doc && doc_active(s->doc)->kind == LAYER_SHAPE;
}
static bool rasterize_any_ok(Session *s) {
	return s->doc && (true || true || true);
}
static void c_text_rasterize(Session *s) { if (s->doc) layer_rasterize_text(s, s->doc->active); }
static void c_shape_rasterize(Session *s) { if (s->doc) layer_rasterize_shape(s, s->doc->active); }
static void c_sel_to_shape(Session *s) { selection_to_shape_layer(s, 1.25f); }
static void c_sel_to_path(Session *s) { selection_to_path(s, 1.25f); }
static bool has_path(Session *s) { return s->doc && s->doc->npaths > 0; }
static void c_path_to_shape(Session *s) { if (s->doc && s->doc->npaths > 0) path_to_shape_layer(s, s->doc->active_path, 1, NULL); }
static void c_smart_convert(Session *s) {
	if (!s->doc) return;
	if (doc_active(s->doc)->kind == LAYER_GROUP || layer_selected_count(s->doc) > 1) layer_convert_selection_to_smart(s);
	else layer_convert_to_smart(s, s->doc->active);
}
static void c_smart_to_layers(Session *s) { if (s->doc) layer_smart_convert_to_layers(s, s->doc->active); }
static void c_smart_via_copy(Session *s) { if (s->doc) layer_new_smart_via_copy(s, s->doc->active); }
static void c_smart_reset_tf(Session *s) { if (s->doc) layer_smart_reset_transform(s, s->doc->active); }
static void c_smart_rasterize(Session *s) { if (s->doc) layer_rasterize_smart(s, s->doc->active); }
static void c_rasterize_layer(Session *s) {
	if (!s->doc) return;
	const Layer *l = doc_active(s->doc);
	if (l->kind == LAYER_SMART) layer_rasterize_smart(s, s->doc->active);
	else if (l->kind == LAYER_TEXT) layer_rasterize_text(s, s->doc->active);
	else if (l->kind == LAYER_SHAPE) layer_rasterize_shape(s, s->doc->active);
	else if (l->fx && l->fx->n > 0) layer_rasterize_style(s, s->doc->active);
}
static void c_rasterize_all(Session *s) {
	if (!s->doc) return;
	for (int i = 0; i < s->doc->nlayers; i++) {
		LayerKind k = s->doc->layers[i]->kind;
		if (k == LAYER_SMART) layer_rasterize_smart(s, i);
		else if (k == LAYER_TEXT) layer_rasterize_text(s, i);
		else if (k == LAYER_SHAPE) layer_rasterize_shape(s, i);
	}
}
static void c_sf_toggle_all(Session *s) { if (s->doc) layer_smart_toggle_all_filters(s, s->doc->active); }
static void c_sf_del_mask(Session *s) { if (s->doc) layer_smart_delete_filter_mask(s, s->doc->active); }
static void c_sf_tog_mask(Session *s) { if (s->doc) layer_smart_toggle_filter_mask(s, s->doc->active); }
static void c_sf_clear(Session *s) { if (s->doc) layer_smart_clear_filters(s, s->doc->active); }

static void c_assign_profile(Session *s) {
	if (!s || !s->doc) return;
	doc_set_icc(s->doc, NULL, 0, "sRGB IEC61966-2.1");
	snprintf(s->status, sizeof s->status, "Assigned profile: %s", s->doc->icc_name);
	history_push(s, "Assign Profile");
}

static void c_convert_profile(Session *s) {
	if (!s || !s->doc) return;
	Document *d = s->doc;
	if (d->icc_data && d->icc_size > 0 && !strstr(d->icc_name, "sRGB") && (d->depth != SAMPLE_U8 || d->mode != MODE_RGB)) {
		snprintf(s->status, sizeof s->status, "Convert to Profile needs an 8-bit RGB document");
		return;
	}
	if (d->icc_data && d->icc_size > 0 && !strstr(d->icc_name, "sRGB")) {
		for (int i = 0; i < d->nlayers; i++) {
			Layer *l = doc_layer_mut(d, i);
			if (l->kind != LAYER_RASTER) continue;
			Rect tb = surface_tile_bounds(&l->pixels);
			if (rect_is_empty(tb)) continue;
			int rw = rect_w(tb), rh = rect_h(tb);
			size_t np = (size_t)rw * rh;
			float *fbuf = xmalloc(np * 4 * sizeof(float));
			uint8_t *ubuf = xmalloc(np * 4);
			surface_read_rgba_region(&l->pixels, tb, fbuf);
			for (size_t k = 0; k < np * 4; k++) ubuf[k] = (uint8_t)iclamp((int)lroundf(fbuf[k] * 255.0f), 0, 255);
			if (plat_icc_convert_rgba(ubuf, rw, rh, d->icc_data, d->icc_size, NULL, 0)) {
				for (size_t k = 0; k < np * 4; k++) fbuf[k] = ubuf[k] * (1.0f / 255.0f);
				surface_write_rgba_region(&l->pixels, tb, fbuf);
			}
			xfree(ubuf);
			xfree(fbuf);
		}
		session_invalidate(s, doc_bounds(d));
	}
	doc_set_icc(d, NULL, 0, "sRGB IEC61966-2.1");
	snprintf(s->status, sizeof s->status, "Converted to profile: %s", d->icc_name);
	history_push(s, "Convert to Profile");
}

const Command EXTRA_COMMANDS[] = {
	{ "image.mode.rgb", "RGB Color", "", c_mode_rgb, has_doc },
	{ "image.mode.grayscale", "Grayscale", "", c_mode_gray, has_doc },
	{ "image.mode.bits8", "8 Bits/Channel", "", c_bits8, has_doc },
	{ "image.mode.bits16", "16 Bits/Channel", "", c_bits16, has_doc },
	{ "image.mode.bits32", "32 Bits/Channel", "", c_bits32, has_doc },
	{ "image.crop", "Crop", "", c_crop_sel, has_sel },
	{ "image.rotation.180", "Rotate Canvas 180", "", c_rot_180, has_doc },
	{ "image.rotation.90cw", "Rotate Canvas 90 Clockwise", "", c_rot_90cw, has_doc },
	{ "image.rotation.90ccw", "Rotate Canvas 90 Counter Clockwise", "", c_rot_90ccw, has_doc },
	{ "image.imageRotation.180", "180", "", c_rot_180, has_doc },
	{ "image.imageRotation.90cw", "90 Clockwise", "", c_rot_90cw, has_doc },
	{ "image.imageRotation.90ccw", "90 Counter Clockwise", "", c_rot_90ccw, has_doc },
	{ "image.imageRotation.flipCanvasHorizontal", "Flip Canvas Horizontal", "", c_flip_ch, has_doc },
	{ "image.imageRotation.flipCanvasVertical", "Flip Canvas Vertical", "", c_flip_cv, has_doc },
	{ "image.revealAll", "Reveal All", "", c_reveal_all, has_doc },
	{ "edit.transform.rot180", "Rotate 180", "", c_tf_rot180, has_doc },
	{ "edit.transform.rot90cw", "Rotate 90 Clockwise", "", c_tf_rot90cw, has_doc },
	{ "edit.transform.rot90ccw", "Rotate 90 Counter Clockwise", "", c_tf_rot90ccw, has_doc },
	{ "edit.transform.flipH", "Flip Horizontal", "", c_tf_fliph, has_doc },
	{ "edit.transform.flipV", "Flip Vertical", "", c_tf_flipv, has_doc },
	{ "edit.transform.rotate180", "Rotate 180", "", c_tf_rot180, has_doc },
	{ "edit.transform.rotate90Cw", "Rotate 90 Clockwise", "", c_tf_rot90cw, has_doc },
	{ "edit.transform.rotate90Ccw", "Rotate 90 Counter Clockwise", "", c_tf_rot90ccw, has_doc },
	{ "edit.transform.flipHorizontal", "Flip Horizontal", "", c_tf_fliph, has_doc },
	{ "edit.transform.flipVertical", "Flip Vertical", "", c_tf_flipv, has_doc },
	{ "edit.toggleLastState", "Toggle Last State", "Ctrl+Alt+Z", c_toggle_last, can_toggle_last },
	{ "edit.fade", "Fade...", "Ctrl+Shift+F", c_fade, can_fade },
	{ "edit.pasteSpecial.pasteInPlace", "Paste in Place", "Ctrl+Shift+V", cmd_paste_in_place, cmd_can_paste },
	{ "edit.pasteSpecial.pasteInto", "Paste Into", "Ctrl+Alt+Shift+V", cmd_paste_into, can_paste_into },
	{ "edit.pasteSpecial.pasteOutside", "Paste Outside", "", cmd_paste_outside, can_paste_into },
	{ "edit.fill", "Fill...", "Shift+F5", c_fill_adv, can_edit_px },
	{ "edit.stroke", "Stroke...", "", c_stroke, can_stroke },
	{ "edit.definePattern", "Define Pattern...", "", c_def_pat, has_doc },
	{ "edit.purge.undo", "Undo", "", c_purge_undo, has_doc },
	{ "edit.purge.clipboard", "Clipboard", "", c_purge_clip, always_ok },
	{ "edit.purge.histories", "Histories", "", c_purge_hist, has_doc },
	{ "edit.purge.all", "All", "", c_purge_all, has_doc },
	{ "select.reselect", "Reselect", "Ctrl+Shift+D", c_reselect, can_reselect },
	{ "select.convertToShape", "Convert to Shape", "", c_sel_to_shape, has_sel },
	{ "select.makeWorkPath", "Make Work Path from Selection", "", c_sel_to_path, has_sel },
	{ "path.toShape", "Create Vector Shape from Path", "", c_path_to_shape, has_path },
	{ "select.colorRange", "Color Range...", "", c_color_range, has_doc },
	{ "select.subject", "Subject", "", c_subject, has_doc },
	{ "select.modify.border", "Border...", "", c_border, has_sel },
	{ "select.modify.smooth", "Smooth...", "", c_smooth, has_sel },
	{ "select.modify.expand", "Expand...", "", c_expand, has_sel },
	{ "select.modify.contract", "Contract...", "", c_contract, has_sel },
	{ "select.modify.feather", "Feather...", "Shift+F6", c_feather, has_sel },
	{ "select.grow", "Grow", "", c_grow, has_sel },
	{ "select.similar", "Similar", "", c_similar, has_sel },
	{ "select.saveSelection", "Save Selection...", "", c_save_sel, has_doc },
	{ "select.loadSelection", "Load Selection...", "", c_load_sel, can_load_sel },
	{ "layer.new.groupFromLayers", "Group from Layers...", "", c_group_new_from, can_group_layers },
	{ "layer.groupLayers", "Group Layers", "Ctrl+G", c_group_new_from, can_group_layers },
	{ "layer.ungroupLayers", "Ungroup Layers", "Shift+Ctrl+G", c_ungroup, active_is_group },
	{ "layer.mergeGroup", "Merge Group", "", c_merge_group, active_is_group },
	{ "layer.layerStyle.copyLayerStyle", "Copy Layer Style", "", c_fx_copy, active_can_fx },
	{ "layer.layerStyle.pasteLayerStyle", "Paste Layer Style", "", c_fx_paste, can_paste_fx },
	{ "layer.layerStyle.createLayer", "Create Layer", "", c_fx_create_layers, active_can_fx },
	{ "layer.layerStyle.hideAllEffects", "Hide All Effects", "", c_fx_hide_all, doc_has_any_fx },
	{ "layer.rasterize.layerStyle", "Rasterize Layer Style", "", c_fx_rasterize, active_can_fx },
	{ "layer.adjustment.colorLookup", "New Adjustment Layer: Color Lookup", "", c_adj_color_lookup, adj_ex_ok },
	{ "layer.adjustment.photoLook", "New Adjustment Layer: Photo Look", "", c_adj_photo_look, adj_ex_ok },
	{ "image.adjustments.equalize", "Equalize", "", c_tone_equalize, tone_ex_ok },
	{ "filter.convertForSmartFilters", "Convert for Smart Filters", "", c_smart_convert, active_can_smart },
	{ "layer.smartObjects.convertToSmartObject", "Convert to Smart Object", "", c_smart_convert, active_can_smart },
	{ "layer.smartObjects.newSmartObjectViaCopy", "New Smart Object via Copy", "", c_smart_via_copy, active_is_smart },
	{ "layer.smartObjects.resetTransform", "Reset Transform", "", c_smart_reset_tf, active_is_smart },
	{ "layer.smartObjects.convertToLayers", "Convert to Layers", "", c_smart_to_layers, active_is_smart },
	{ "layer.smartObjects.rasterize", "Rasterize", "", c_smart_rasterize, active_is_smart },
	{ "layer.rasterize.type", "Type", "", c_text_rasterize, active_is_text },
	{ "type.rasterizeTypeLayer", "Rasterize Type Layer", "", c_text_rasterize, active_is_text },
	{ "layer.rasterize.shape", "Shape", "", c_shape_rasterize, active_is_shape },
	{ "layer.rasterize.smartObject", "Smart Object", "", c_smart_rasterize, active_is_smart },
	{ "layer.rasterize.layer", "Layer", "", c_rasterize_layer, rasterize_any_ok },
	{ "layer.rasterize.allLayers", "All Layers", "", c_rasterize_all, rasterize_any_ok },
	{ "layer.smartFilter.disableSmartFilters", "Disable Smart Filters", "", c_sf_toggle_all, active_smart_has_filters },
	{ "layer.smartFilter.deleteFilterMask", "Delete Filter Mask", "", c_sf_del_mask, active_smart_has_fmask },
	{ "layer.smartFilter.disableFilterMask", "Disable Filter Mask", "", c_sf_tog_mask, active_smart_has_fmask },
	{ "layer.smartFilter.clearSmartFilters", "Clear Smart Filters", "", c_sf_clear, active_smart_has_filters },
	{ "edit.assignProfile", "Assign Profile...", "", c_assign_profile, has_doc },
	{ "edit.convertToProfile", "Convert to Profile...", "", c_convert_profile, has_doc },
};
const int EXTRA_COMMAND_COUNT = (int)(sizeof EXTRA_COMMANDS / sizeof EXTRA_COMMANDS[0]);
