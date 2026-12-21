#define PC_MEM_TAG MEM_DOC
#include "engine.h"
#include "ops_vector.h"
#include "io.h"
#include <stdio.h>
#include <wchar.h>
#include "plat.h"
#include "trace/trace.h"

static const struct { const char *name, *icon, *key; } TOOLS[TOOL_COUNT] = {
	[TOOL_MOVE] = { "Move Tool", "move", "V" },
	[TOOL_RECT_MARQUEE] = { "Rectangular Marquee Tool", "square-dashed", "M" },
	[TOOL_ELLIPSE_MARQUEE] = { "Elliptical Marquee Tool", "ellipse-dashed", "M" },
	[TOOL_LASSO] = { "Lasso Tool", "lasso", "L" },
	[TOOL_POLY_LASSO] = { "Polygonal Lasso Tool", "pentagon", "L" },
	[TOOL_CROP] = { "Crop Tool", "crop", "C" },
	[TOOL_PERSPECTIVE_CROP] = { "Perspective Crop Tool", "perspective-crop", "C" },
	[TOOL_BRUSH] = { "Brush Tool", "brush", "B" },
	[TOOL_PENCIL] = { "Pencil Tool", "pencil", "B" },
	[TOOL_ERASER] = { "Eraser Tool", "eraser", "E" },
	[TOOL_GRADIENT] = { "Gradient Tool", "gradient", "G" },
	[TOOL_BUCKET] = { "Paint Bucket Tool", "paint-bucket", "G" },
	[TOOL_EYEDROPPER] = { "Eyedropper Tool", "pipette", "I" },
	[TOOL_HAND] = { "Hand Tool", "hand", "H" },
	[TOOL_ZOOM] = { "Zoom Tool", "zoom-in", "Z" },
	[TOOL_WAND] = { "Magic Wand Tool", "wand-sparkles", "W" },
	[TOOL_MAG_LASSO] = { "Magnetic Lasso Tool", "lasso-magnetic", "L" },
	[TOOL_OBJECT_SELECT] = { "Object Selection Tool", "square-dashed-mouse-pointer", "W" },
	[TOOL_QUICK_SELECT] = { "Quick Selection Tool", "wand-sparkles", "W" },
	[TOOL_SPOT_HEALING] = { "Spot Healing Brush Tool", "bandage", "J" },
	[TOOL_REMOVE] = { "Remove Tool", "bandage-sparkle", "J" },
	[TOOL_HEALING] = { "Healing Brush Tool", "bandage", "J" },
	[TOOL_CLONE_STAMP] = { "Clone Stamp Tool", "stamp", "S" },
	[TOOL_BLUR] = { "Blur Tool", "droplet", "" },
	[TOOL_SHARPEN] = { "Sharpen Tool", "triangle", "" },
	[TOOL_SMUDGE] = { "Smudge Tool", "pointer", "" },
	[TOOL_DODGE] = { "Dodge Tool", "lollipop", "O" },
	[TOOL_BURN] = { "Burn Tool", "flame", "O" },
	[TOOL_SPONGE] = { "Sponge Tool", "cloud", "O" },
	[TOOL_ROTATE_VIEW] = { "Rotate View Tool", "compass", "R" },
	[TOOL_TYPE] = { "Type Tool", "type", "T" },
	[TOOL_TYPE_VERT] = { "Vertical Type Tool", "type", "T" },
	[TOOL_TYPE_MASK] = { "Horizontal Type Mask Tool", "type-mask", "T" },
	[TOOL_SHAPE_RECT] = { "Rectangle Tool", "rectangle-horizontal", "U" },
	[TOOL_SHAPE_ELLIPSE] = { "Ellipse Tool", "circle", "U" },
	[TOOL_SHAPE_TRIANGLE] = { "Triangle Tool", "triangle", "U" },
	[TOOL_SHAPE_POLYGON] = { "Polygon Tool", "pentagon", "U" },
	[TOOL_SHAPE_STAR] = { "Star Tool", "star", "U" },
	[TOOL_SHAPE_LINE] = { "Line Tool", "line", "U" },
	[TOOL_SHAPE_CUSTOM] = { "Custom Shape Tool", "cloud", "U" },
	[TOOL_PEN] = { "Pen Tool", "pen-tool", "P" },
	[TOOL_PEN_FREEFORM] = { "Freeform Pen Tool", "pen-freeform", "P" },
	[TOOL_PEN_ADD] = { "Add Anchor Point Tool", "pen-add-anchor", "" },
	[TOOL_PEN_DEL] = { "Delete Anchor Point Tool", "pen-delete-anchor", "" },
	[TOOL_PEN_CONVERT] = { "Convert Point Tool", "convert-point", "" },
	[TOOL_PATH_SEL] = { "Path Selection Tool", "mouse-pointer-2", "A" },
	[TOOL_DIRECT_SEL] = { "Direct Selection Tool", "direct-select", "A" },
	[TOOL_FEATHER_ERASER] = { "Feather Eraser Tool", "eraser", "E" },
	[TOOL_BLEND_ERASER] = { "Blend Eraser Tool", "blend", "E" },
};
const char *tool_name(Tool t) { return TOOLS[t].name; }
const char *tool_icon(Tool t) { return TOOLS[t].icon; }
const char *tool_key(Tool t) { return TOOLS[t].key; }

static void status(Session *s, const char *fmt, const char *arg) {
	snprintf(s->status, sizeof s->status, fmt, arg ? arg : "");
}

void session_init(Session *s, Services sv) {
	memset(s, 0, sizeof *s);
	s->sv = sv;
	s->auto_raster_pos = -1; /* 0 is a real history state, so the "no rasterize owed" value is explicit */
	default_colors(s);
	brush_default(&s->brush);
	brush_default(&s->pencil);
	s->pencil.size = 1;
	s->pencil.aliased = true;
	brush_default(&s->eraser);
	s->eraser.erase = true;
	s->eraser.size = 100.0f;
	s->eraser.hardness = 0.0f;
	brush_default(&s->feather_eraser);
	s->feather_eraser.erase = true;
	s->feather_eraser.eraser_kind = ERASE_FEATHER;
	s->feather_eraser.size = 150.0f;
	s->feather_eraser.feather = 300.0f;
	s->feather_eraser.opacity = 1.0f;
	s->feather_eraser.flow = 0.60f;
	s->feather_eraser.spacing = 0.20f;
	s->feather_eraser.smoothing = 0.25f;
	s->feather_eraser.breakup = 0.0f;
	brush_default(&s->blend_eraser);
	s->blend_eraser.erase = true;
	s->blend_eraser.eraser_kind = ERASE_BLEND;
	s->blend_eraser.size = 300.0f;
	s->blend_eraser.hardness = 0.0f;
	s->blend_eraser.opacity = 1.0f;
	s->blend_eraser.flow = 0.25f;
	s->blend_eraser.spacing = 0.10f;
	s->blend_eraser.smoothing = 0.10f;
	s->blend_eraser.blend_tone = BLEND_TONE_SHADOWS;
	s->blend_eraser.blend_softness = 40.0f;
	s->blend_eraser.blend_grain = 0.0f;
	s->bucket = (BucketOptions){ 32.0f, true, true, false, BLEND_NORMAL, 1.0f };
	s->grad = (GradientOptions){ GRAD_LINEAR, false, true, BLEND_NORMAL, 1.0f, true, 0, true, false, { 0 } }; /* has_custom: only once the stops are edited */
	op_gradient_init_preset(&s->grad.custom, 0, s->fg, s->bg);
	s->wand = (WandOptions){ 32.0f, true, true, false };
	s->last_fill_opacity = 1.0f;
	s->last_fill_scale = 1.0f;
	s->last_stroke_width = 1.0f;
	s->last_stroke_opacity = 1.0f;
	s->sel_op = SEL_NEW;
	s->sel_aa = true;
	s->jpeg_quality = 90;
	s->tool = TOOL_BRUSH;
	brush_default(&s->retouch_brush);
	s->clone_aligned = true;
	s->dodge_range = 1;
	s->dodge_exposure = 0.5f;
	s->dodge_protect = true;
	s->quick_size = 24.0f;
	s->mag_width = 12.0f;
	s->mag_contrast = 10.0f;
	s->mag_frequency = 57.0f;
	s->sponge_vibrance = true;
	s->focus_strength = 0.5f;
	s->focus_protect = true;
	s->smudge_strength = 0.5f;
	s->smudge_mode = BLEND_NORMAL;
	s->chan_rgb_vis[0] = s->chan_rgb_vis[1] = s->chan_rgb_vis[2] = true;
	s->active_channel = -1;
	s->active_snap = -1;
}

/* ---------------- document + history ---------------- */

static void snapshots_clear(Session *s) {
	for (int i = 0; i < s->nsnaps; i++) doc_free(s->snaps[i].doc);
	s->nsnaps = 0;
	s->active_snap = -1;
}

static void history_clear(Session *s) {
	for (int i = 0; i < s->nhist; i++) doc_free_fields(&s->hist[i].doc);
	s->nhist = s->hist_pos = 0;
	snapshots_clear(s);
}

void session_close_document(Session *s) {
	cache_async_stop(&s->cache);
	doc_lazy_prefetch_wait();
	tool_cancel(s);
	engine_transform_chain_drop(s);
	history_clear(s);
	doc_reclaim_wait();
	s->fade_eligible = s->fade_arm = false;
	surface_free(&s->fade_orig);
	if (s->doc) {
		doc_free(s->doc);
		cache_free(&s->cache);
		smart_tile_cache_clear(); /* its stage tiles belong to the closed document's Smart Objects */
		spill_pool_drain();       /* and the recycled tile buffers go back to the system */
	}
	s->doc = NULL;
	s->modified = false;
	s->mask_edit = false;   /* a wish about this document's layer, not the next one's */
	s->auto_layer_id = 0;
	s->auto_raster_pos = -1;
}

void session_set_document(Session *s, Document *d, const char *label) {
	session_close_document(s);
	s->doc = d;
	cache_init(&s->cache, d->w, d->h);
	if (d->preview) cache_seed_preview(&s->cache, d);
	doc_clone_into(&s->hist[0].doc, d);
	snprintf(s->hist[0].label, sizeof s->hist[0].label, "%s", label);
	s->nhist = 1;
	s->hist_pos = 0;
	s->saved_pos = 0; /* the state the file was opened at */
	s->chan_rgb_vis[0] = s->chan_rgb_vis[1] = s->chan_rgb_vis[2] = true;
	s->active_channel = -1;
	s->active_snap = -1;
	{
		s->snaps[0].doc = doc_clone(d);
		snprintf(s->snaps[0].name, sizeof s->snaps[0].name, "%s", label && label[0] ? label : "Open");
		s->nsnaps = 1;
	}
	s->modified = false;
}

void session_new_document(Session *s, int w, int h, int bg_kind, const char *name) {
	float white[4] = { 1, 1, 1, 1 }, black[4] = { 0, 0, 0, 1 };
	const float *bg = bg_kind == 0 ? white : bg_kind == 1 ? black : bg_kind == 3 ? s->bg : NULL;
	Document *d = doc_new(w, h, MODE_RGB, SAMPLE_U8, bg, name);
	session_set_document(s, d, "New");
	status(s, "Created %s", name);
}

void session_lock_warn(Session *s, const char *msg) {
	if (!s || !msg) return;
	s->lock_warn_ms = now_ms();
	snprintf(s->lock_warn_msg, sizeof s->lock_warn_msg, "%s", msg);
	snprintf(s->status, sizeof s->status, "%s", msg);
}

bool session_open_path(Session *s, const wchar_t *path) {
	char err[256];
	Document *d = io_open(path, err, sizeof err);
	if (!d) {
		if (s->sv.message) s->sv.message(s->sv.app, "Open", err);
		return false;
	}
	session_set_document(s, d, "Open");
	/* An import that left something out says so in the status bar rather than only in the report. */
	const char *notes = io_last_import_notes();
	if (notes && notes[0]) snprintf(s->status, sizeof s->status, "Opened %s: %s", d->name, notes);
	else status(s, "Opened %s", d->name);
	return true;
}

static void doc_detach_lazy_in_place(Document *d) {
	if (!d) return;
	for (int i = 0; i < d->nlayers; i++) {
		Layer *l = (Layer *)d->layers[i];
		if (!l || !l->lazy) continue;
		layer_ensure_loaded(l);
		LayerLazy *lz = l->lazy;
		if (l->lazy_state == 3) {
			if (lz->close_handle && lz->ctx) lz->close_handle(lz->ctx);
			continue;
		}
		l->lazy = NULL;
		l->lazy_state = 2;
		layer_lazy_release(lz);
	}
}

static void collect_lazy_doc(const Document *d, Layer ***arr, int *n, int *cap) {
	for (int i = 0; d && i < d->nlayers; i++) {
		const Layer *l = d->layers[i];
		if (!l || !l->lazy || l->lazy_state != 0) continue;
		if (*n == *cap) { *cap = *cap ? *cap * 2 : 32; *arr = xrealloc(*arr, sizeof(Layer *) * (size_t)*cap); }
		(*arr)[(*n)++] = (Layer *)l;
	}
}

static void session_detach_lazy(Session *s) {
	if (!s) return;
	doc_lazy_prefetch_wait();
	Layer **todo = NULL; int ntodo = 0, cap = 0;
	collect_lazy_doc(s->doc, &todo, &ntodo, &cap);
	for (int i = 0; i < s->nhist; i++) collect_lazy_doc(&s->hist[i].doc, &todo, &ntodo, &cap);
	for (int i = 0; i < s->nsnaps; i++) collect_lazy_doc(s->snaps[i].doc, &todo, &ntodo, &cap);
	if (ntodo > 1) doc_load_layers_batch(todo, ntodo, false, false);
	xfree(todo);
	doc_detach_lazy_in_place(s->doc);
	for (int i = 0; i < s->nhist; i++) doc_detach_lazy_in_place(&s->hist[i].doc);
	for (int i = 0; i < s->nsnaps; i++) doc_detach_lazy_in_place(s->snaps[i].doc);
}

bool session_save_path(Session *s, const wchar_t *path) {
	char err[256];
	if (!s->doc) return false;
	cache_async_wait(&s->cache);
	for (int i = 0; i < s->doc->nlayers; i++)
		if (s->doc->layers[i]->smart_dirty) smart_rebuild_layer_force(s->doc, doc_layer_mut(s->doc, i));
	engine_xf_bake_wait(s);
	session_detach_lazy(s);
	if (io_is_native(path)) engine_bake_all_offsets(s->doc); /* the .pcc file has no offset field */
	if (!io_save(s->doc, path, s->jpeg_quality, err, sizeof err)) {
		if (s->sv.message) s->sv.message(s->sv.app, "Save", err);
		return false;
	}
	if (io_is_native(path)) {
		wcsncpy(s->doc->path, path, 519);
		const wchar_t *b = wcsrchr(path, L'\\');
		b = b ? b + 1 : path;
		plat_utf16_to_utf8(b, s->doc->name, sizeof s->doc->name);
		s->modified = false;
		/* the state the file now holds: Undo, then Redo back to it, leaves the title clean. With a
		 * snapshot selected the file holds the snapshot, which is no state of the history. */
		s->saved_pos = s->active_snap >= 0 ? -1 : s->hist_pos;
	}
	status(s, "Saved %s", s->doc->name);
	return true;
}

/* Bytes a history state holds that the state after it does not share: what dropping it frees.
 * Layers and tiles are copy-on-write, so an unchanged layer is the same Layer* and an untouched
 * tile the same Tile*; only the tiles a later edit replaced count (a stroke costs its few tiles,
 * not the whole layer). */
static int64_t surface_delta_bytes(const Surface *a, const Surface *b) {
	int64_t n = 0, tb = (int64_t)surface_tile_bytes(a);
	for (int k = 0; k < a->cap; k++) {
		Tile *t = a->slots[k].t;
		if (t && (!b || surface_tile_get(b, a->slots[k].x, a->slots[k].y) != t)) n += tb;
	}
	return n;
}

static const Layer *history_find_layer(const Document *d, int hint, uint64_t id) {
	for (int k = 0; k < 3; k++) { /* same index, or shifted by one insert/delete */
		int j = hint + (k == 0 ? 0 : k == 1 ? 1 : -1);
		if (j >= 0 && j < d->nlayers && d->layers[j]->id == id) return d->layers[j];
	}
	for (int i = 0; i < d->nlayers; i++) if (d->layers[i]->id == id) return d->layers[i];
	return NULL;
}

static int64_t smart_delta_bytes(const SmartData *a, const SmartData *b) {
	if (!a || a == b) return 0;
	int64_t n = surface_delta_bytes(&a->source, b ? &b->source : NULL);
	if (a->has_filter_mask)
		n += surface_delta_bytes(&a->filter_mask, (b && b->has_filter_mask) ? &b->filter_mask : NULL);
	for (int k = 0; k < a->n_filters && k < SMART_MAX_FILTERS; k++) {
		if (a->filters[k].has_mask)
			n += surface_delta_bytes(&a->filters[k].mask,
				(b && k < b->n_filters && b->filters[k].has_mask) ? &b->filters[k].mask : NULL);
	}
	if (a->raw && a->raw_len > 0 && (!b || b->raw != a->raw)) n += (int64_t)a->raw_len;
	return n;
}

static int64_t fx_stack_delta_bytes(const FxStack *a, const FxStack *b) {
	if (!a || a == b) return 0;
	int64_t n = 0;
	for (int k = 0; k < a->next; k++) {
		if (!a->ext[k].no_pixels)
			n += surface_delta_bytes(&a->ext[k].pixels, (b && k < b->next && !b->ext[k].no_pixels) ? &b->ext[k].pixels : NULL);
	}
	for (int k = 0; k < a->nover; k++) {
		if (!a->over[k].no_pixels)
			n += surface_delta_bytes(&a->over[k].pixels, (b && k < b->nover && !b->over[k].no_pixels) ? &b->over[k].pixels : NULL);
	}
	return n;
}

static int64_t history_delta_bytes(const Document *older, const Document *newer) {
	if (!older) return 0;
	int64_t b = 0;
	for (int i = 0; i < older->nlayers; i++) {
		const Layer *l = older->layers[i];
		const Layer *m = newer ? history_find_layer(newer, i, l->id) : NULL;
		if (m == l) continue;
		b += surface_delta_bytes(&l->pixels, m ? &m->pixels : NULL);
		if (l->has_mask) b += surface_delta_bytes(&l->mask, (m && m->has_mask) ? &m->mask : NULL);
		b += smart_delta_bytes(l->smart, m ? m->smart : NULL);
		b += fx_stack_delta_bytes(l->fx_stack, m ? m->fx_stack : NULL);
	}
	for (int i = 0; i < older->nchannels; i++)
		b += surface_delta_bytes(&older->channels[i].data, (newer && i < newer->nchannels) ? &newer->channels[i].data : NULL);
	if (older->has_selection)
		b += surface_delta_bytes(&older->selection, (newer && newer->has_selection) ? &newer->selection : NULL);
	if (older->has_prev_selection)
		b += surface_delta_bytes(&older->prev_selection, (newer && newer->has_prev_selection) ? &newer->prev_selection : NULL);
	return b;
}

static int64_t history_total_bytes(const Session *s) {
	int64_t total = 0;
	for (int i = 0; i < s->nhist; i++) total += s->hist[i].bytes;
	return total;
}

static void history_drop_oldest(Session *s, bool sync_free) {
	if (s->nhist <= 0) return;
	if (sync_free) doc_free_fields(&s->hist[0].doc);
	else doc_free_fields_later(&s->hist[0].doc);
	memmove(&s->hist[0], &s->hist[1], sizeof(HistState) * (size_t)(s->nhist - 1));
	s->nhist--;
	s->saved_pos = s->saved_pos > 0 ? s->saved_pos - 1 : -1;
	PC_COUNT(C_HIST_EXPIRED, 1);
}

static void history_push_impl(Session *s, const char *label) {
	if (!s->doc) return;
	doc_hot_settle(s->doc); /* the command's layer writes are done */
	s->fade_eligible = s->fade_arm; /* only the step right after the recording can be faded */
	s->fade_arm = false;
	for (int i = s->hist_pos + 1; i < s->nhist; i++) doc_free_fields_later(&s->hist[i].doc);
	s->nhist = s->hist_pos + 1;
	if (s->saved_pos > s->hist_pos) s->saved_pos = -1; /* that edit threw the saved state away */
	if (s->nhist == HISTORY_STATES) history_drop_oldest(s, false);
	doc_clone_into(&s->hist[s->nhist].doc, s->doc);
	s->hist[s->nhist].id = next_id();
	s->hist[s->nhist].bytes = 0; /* shares everything with the document until the next edit */
	if (s->nhist > 0) s->hist[s->nhist - 1].bytes = history_delta_bytes(&s->hist[s->nhist - 1].doc, &s->hist[s->nhist].doc);
	snprintf(s->hist[s->nhist].label, sizeof s->hist[s->nhist].label, "%s", label);
	s->nhist++;
	/* History budget on the bytes only history holds, plus the global spill-pressure guard; always
	 * keep HIST_MIN_LEVELS. Expired states are freed on the reclaim thread. */
	SpillStats ss;
	spill_stats(&ss);
	int64_t hist_budget = ss.budget > 0 ? (ss.budget / 2 > (512LL << 20) ? ss.budget / 2 : (512LL << 20)) : (2LL << 30);
	int64_t pressure = ss.resident + ss.scratch_used;
	while (s->nhist > HIST_MIN_LEVELS + 1 && (history_total_bytes(s) > hist_budget || (ss.budget > 0 && pressure > ss.budget * 2))) {
		pressure -= s->hist[0].bytes;
		history_drop_oldest(s, false);
	}
	s->hist_pos = s->nhist - 1;
	s->cache.hist_cur_id = s->hist[s->hist_pos].id;
	s->active_snap = -1;
	s->modified = true;
	s->edit_serial++;
	trace_gauge(G_HISTORY_BYTES, (double)history_total_bytes(s));
	PC_LOG(PC_LOG_HISTORY, "push '%s' states=%d bytes=%lld budget=%lld", label ? label : "", s->nhist, (long long)history_total_bytes(s), (long long)hist_budget);
}

void history_group_begin(Session *s) {
	if (s->hist_group_depth++ == 0) s->hist_group_step = -1;
}

void history_group_end(Session *s, const char *label) {
	if (s->hist_group_depth <= 0) return;
	if (--s->hist_group_depth == 0 && label && s->hist_group_step >= 0 && s->hist_group_step < s->nhist)
		snprintf(s->hist[s->hist_group_step].label, sizeof s->hist[0].label, "%s", label);
}

void history_push(Session *s, const char *label) {
	if (s->hist_group_depth > 0 && s->hist_group_step >= 0 && s->hist_group_step == s->hist_pos && s->hist_pos == s->nhist - 1) {
		history_amend(s); /* a later push of the same group: the group's one step takes it */
		return;
	}
	PC_ZONE_BEGIN("history.push", CAT_CPU);
	PC_ZONE_NOTE("%s (state %d)", label ? label : "", s->nhist);
	history_push_impl(s, label);
	if (s->hist_group_depth > 0 && s->hist_group_step < 0) s->hist_group_step = s->hist_pos;
	PC_COUNT(C_HISTORY_PUSH, 1);
	PC_ZONE_END();
}

void history_amend(Session *s) {
	if (!s->doc || s->nhist <= 0 || s->hist_pos != s->nhist - 1) return;
	doc_free_fields(&s->hist[s->hist_pos].doc);
	doc_clone_into(&s->hist[s->hist_pos].doc, s->doc);
	s->hist[s->hist_pos].id = next_id();
	s->hist[s->hist_pos].bytes = 0;
	if (s->hist_pos > 0) s->hist[s->hist_pos - 1].bytes = history_delta_bytes(&s->hist[s->hist_pos - 1].doc, &s->hist[s->hist_pos].doc);
	if (s->saved_pos == s->hist_pos) s->saved_pos = -1; /* the state changed under the file */
	s->cache.hist_cur_id = s->hist[s->hist_pos].id;
	s->edit_serial++;
	trace_gauge(G_HISTORY_BYTES, (double)history_total_bytes(s));
}

static void restore(Session *s, int pos) {
	engine_transform_chain_drop(s);
	PC_ZONE_BEGIN("history.restore", CAT_CPU);
	PC_ZONE_NOTE("to state %d \"%s\" from %d, %d layers", pos, s->hist[pos].label, s->hist_pos, s->doc->nlayers);
	Document *cur = s->doc;
	/* H5: the picture of the state being left, while lvl[0] still shows it (saved below if worth it) */
	bool was_clean = s->hist_pos >= 0 && s->hist_pos < s->nhist && cache_hist_clean(&s->cache);
	int left_pos = s->hist_pos;
	Document old = *cur;
	doc_clone_into(cur, &s->hist[pos].doc);
	/* name and path belong to the file, not to the history state */
	memcpy(cur->name, old.name, sizeof cur->name);
	memcpy(cur->path, old.path, sizeof cur->path);
	engine_xf_bake_wait(s); /* R2.1: a restored state may still carry a live transform */
	if (old.w != cur->w || old.h != cur->h || old.mode != cur->mode || old.depth != cur->depth)
		session_resize_cache(s);
	else {
		/* lvl[0] keeps the old picture until the next compose: try the swap into a scratch-free
		 * decision first, then file the left state's picture if coming back would cost more */
		bool swapped = false;
		if (was_clean && cache_hist_worth(&s->cache, true)) {
			/* the swap overwrites lvl[0]; keep the left picture first when a swap is possible */
			if (cache_hist_has(&s->cache, cur, s->hist[pos].id))
				cache_hist_save(&s->cache, &old, s->hist[left_pos].id, &s->hist[left_pos].doc);
			swapped = cache_hist_try_swap(&s->cache, cur, s->hist[pos].id);
		}
		if (!swapped) {
			session_invalidate_diff(s, &old, cur);
			if (was_clean && cache_hist_worth(&s->cache, false))
				cache_hist_save(&s->cache, &old, s->hist[left_pos].id, &s->hist[left_pos].doc);
		}
	}
	doc_free_fields(&old);
	s->hist_pos = pos;
	s->cache.hist_cur_id = s->hist[pos].id;
	s->edit_serial++;
	s->active_snap = -1;
	s->sel_changed = true;
	/* clean only on the state the file itself holds: undoing onto any other state is a difference */
	s->modified = (pos != s->saved_pos);
	PC_ZONE_END();
}

bool history_undo(Session *s) {
	if (!s->doc || s->dragging || s->hist_pos <= 0) return false;
	s->fade_eligible = s->fade_arm = false;
	status(s, "Undo %s", s->hist[s->hist_pos].label);
	restore(s, s->hist_pos - 1);
	return true;
}

bool history_redo(Session *s) {
	if (!s->doc || s->dragging || s->hist_pos >= s->nhist - 1) return false;
	s->fade_eligible = s->fade_arm = false;
	restore(s, s->hist_pos + 1);
	status(s, "Redo %s", s->hist[s->hist_pos].label);
	return true;
}

void history_jump(Session *s, int pos) {
	if (!s->doc || s->dragging || pos < 0 || pos >= s->nhist) return;
	if (pos == s->hist_pos && s->active_snap < 0) return;
	s->fade_eligible = s->fade_arm = false;
	restore(s, pos);
	s->active_snap = -1;
}

/* An auto-rasterize is a history step of its own, so Undo can bring the Smart Object back (see
 * session_auto_rasterize). When the action that asked for it made no step of its own - a
 * cancelled or empty stroke, a command that refused - the rasterize is not an action either:
 * put the state before it back and forget the step it pushed. */
void session_auto_raster_settle(Session *s, bool force_drop) {
	if (!s || s->auto_raster_pos < 0) return;
	int pos = s->auto_raster_pos;
	s->auto_raster_pos = -1;
	if (!force_drop && s->hist_pos > pos + 1) return; /* the action kept a step: keep the rasterize */
	if (!s->doc || pos + 1 != s->hist_pos || s->hist_pos >= s->nhist) return; /* history moved: leave it */
	restore(s, pos);
	for (int i = pos + 1; i < s->nhist; i++) doc_free_fields(&s->hist[i].doc);
	s->nhist = pos + 1;
	if (s->saved_pos > pos) s->saved_pos = -1;
	s->modified = s->auto_raster_was_modified;
}

bool history_new_snapshot(Session *s, const char *name) {
	if (!s || !s->doc || s->nsnaps >= MAX_SNAPSHOTS) return false;
	int idx = s->nsnaps++;
	s->snaps[idx].doc = doc_clone(s->doc);
	if (name && name[0]) snprintf(s->snaps[idx].name, sizeof s->snaps[idx].name, "%s", name);
	else snprintf(s->snaps[idx].name, sizeof s->snaps[idx].name, "Snapshot %d", idx);
	s->active_snap = idx;
	return true;
}

void history_select_snapshot(Session *s, int idx) {
	if (!s || !s->doc || s->dragging || idx < 0 || idx >= s->nsnaps) return;
	engine_transform_chain_drop(s);
	Document *cur = s->doc;
	Document *d = doc_clone(s->snaps[idx].doc);
	memcpy(d->name, cur->name, sizeof d->name);
	memcpy(d->path, cur->path, sizeof d->path);
	s->doc = d;
	if (cur->w != d->w || cur->h != d->h || cur->mode != d->mode || cur->depth != d->depth)
		session_resize_cache(s);
	else
		session_invalidate_diff(s, cur, d);
	doc_free(cur);
	s->active_snap = idx;
	s->edit_serial++;
	s->modified = true;
	s->saved_pos = -1; /* the history state no longer describes this document */
	s->fade_eligible = s->fade_arm = false;
	s->sel_changed = true;
}

void history_delete_snapshot(Session *s, int idx) {
	if (!s || idx < 0 || idx >= s->nsnaps) return;
	doc_free(s->snaps[idx].doc);
	if (idx + 1 < s->nsnaps)
		memmove(&s->snaps[idx], &s->snaps[idx + 1], sizeof(HistSnapshot) * (size_t)(s->nsnaps - idx - 1));
	s->nsnaps--;
	if (s->active_snap == idx) s->active_snap = -1;
	else if (s->active_snap > idx) s->active_snap--;
}

void session_invalidate(Session *s, Rect r) {
	if (!s->doc || rect_is_empty(r)) return;
	if (s->doc->preview) { doc_preview_release(s->doc->preview); s->doc->preview = NULL; }
	r = compose_look_spread(s->doc, r);
	cache_invalidate(&s->cache, r); s->damage = rect_union(s->damage, r);
}

/* ---------------- tools ---------------- */

void session_set_tool(Session *s, Tool t) {
	if (s->dragging) tool_cancel(s);
	if (s->poly_active && t != TOOL_POLY_LASSO && t != TOOL_MAG_LASSO) { s->poly_active = false; s->nlasso = 0; s->nmag_preview = 0; }
	s->tool = t;
	if (t == TOOL_OBJECT_SELECT) engine_ai_prewarm();
}

BrushSettings *session_brush(Session *s) {
	switch (s->tool) {
	case TOOL_BRUSH: return &s->brush;
	case TOOL_PENCIL: return &s->pencil;
	case TOOL_ERASER: return &s->eraser;
	case TOOL_FEATHER_ERASER: return &s->feather_eraser;
	case TOOL_BLEND_ERASER: return &s->blend_eraser;
	default: return engine_is_retouch_tool(s->tool) ? &s->retouch_brush : NULL;
	}
}

SelOp sel_op_for_mods(Session *s, int mods) {
	bool sh = mods & KMOD_SHIFT, alt = mods & KMOD_ALT;
	if (sh && alt) return SEL_INTERSECT;
	if (sh) return SEL_ADD;
	if (alt) return SEL_SUB;
	return s->sel_op;
}

void session_record_fade(Session *s, const Layer *l, const Surface *orig, bool is_mask) {
	(void)orig;
	if (!s || !l) return;
	s->fade_layer_id = l->id;
	s->fade_mask = is_mask;
	s->fade_arm = true;
}

static Layer *edit_begin(Session *s, Layer *stand);
static void edit_end(Session *s, const Layer *t);
static bool can_edit_pixels_ex(Session *s, const char *tool, bool new_layer_ok);
static bool can_edit_pixels(Session *s, const char *tool) { return can_edit_pixels_ex(s, tool, true); }
static void drop_auto_layer(Session *s); /* defined with tool_cancel */

bool session_has_doc(const Session *s) { return s && s->doc != NULL && !s->dragging; }
bool session_can_edit_pixels(Session *s, const char *what) { return can_edit_pixels(s, what); }
bool session_can_edit_existing_pixels(Session *s, const char *what) { return can_edit_pixels_ex(s, what, false); }
Layer *session_edit_begin(Session *s, Layer *stand) { return edit_begin(s, stand); }
void session_edit_end(Session *s, const Layer *t) { edit_end(s, t); }
void session_status(Session *s, const char *fmt, const char *arg) { status(s, fmt, arg); }

/* The layer mask is being painted instead of the pixels (Photoshop's mask thumbnail). */
/* Painting, fills and filters go to the layer's mask: the one test for it */
bool session_paints_mask(const Session *s, const Layer *l) { return s->mask_edit && l && l->has_mask; }

int session_active_channel(const Session *s) {
	int c = s->active_channel;
	const Document *d = s->doc;
	if (!d) return -1;
	if (c == -2) { const Layer *l = doc_active(d); return l && l->has_mask ? -2 : -1; }
	if (c >= 100) return c - 100 < d->nchannels ? c : -1;
	return c;
}

/* What a pixel command or tool writes to: the active layer, or with its mask targeted a stand-in
 * layer whose pixels are the mask (Photoshop sends Fill, Clear, Invert, the bucket and the
 * gradient to the mask). The stand-in is Background-like: no alpha, so Clear fills with the
 * background colour and a fill writes the colour's grey. edit_end hands the surface back. */
static Layer *edit_begin(Session *s, Layer *stand) {
	Layer *l = doc_active_mut(s->doc);
	engine_bake_offset(s->doc, l); /* fills, clears and gradients write in document coordinates */
	if (!session_paints_mask(s, l)) {
		session_record_fade(s, l, &l->pixels, false);
		return l;
	}
	*stand = *l;
	stand->pixels = l->mask;
	stand->is_background = true;
	stand->kind = LAYER_RASTER;
	memset(&stand->locks, 0, sizeof stand->locks);
	session_record_fade(s, l, &l->mask, true);
	return stand;
}

static void edit_end(Session *s, const Layer *t) {
	Layer *l = doc_active_mut(s->doc);
	if (t != l) l->mask = t->pixels;
}

static bool ancestors_lock_pixels(const Document *d, const Layer *l) {
	uint64_t pid = l->parent_id;
	for (int hop = 0; hop < 32 && pid != 0; hop++) {
		int p = doc_find_layer_by_id(d, pid);
		if (p < 0) break;
		if (d->layers[p]->locks.pixels) return true;
		pid = d->layers[p]->parent_id;
	}
	return false;
}

/* Why a tool that changes existing pixels refuses on a layer that has none to change. */
static void refuse_no_pixels(Session *s, const Layer *l, const char *tool) {
	if (l->kind == LAYER_SMART)
		snprintf(s->status, sizeof s->status, "The %s cannot change a Smart Object: paint on its layer mask, edit its contents, or rasterize it", tool);
	else if (l->kind == LAYER_TEXT || l->kind == LAYER_SHAPE)
		snprintf(s->status, sizeof s->status, "The %s cannot change a %s layer: paint on its layer mask or rasterize it", tool,
			l->kind == LAYER_TEXT ? "type" : "shape");
	else
		snprintf(s->status, sizeof s->status, "The %s has no pixels to change on this layer: paint on its mask instead", tool);
}

static bool can_edit_pixels_ex(Session *s, const char *tool, bool new_layer_ok) {
	Document *d = s->doc;
	Layer *l = doc_active_mut(d);
	char msg[200];
	if (!l) return false;
	if (!l->visible || !doc_layer_ancestors_visible(d, d->active)) {
		snprintf(msg, sizeof msg, "Could not use the %s because the target %s is hidden.",
			tool, l->visible ? "layer's group" : "layer");
		if (s->sv.message) s->sv.message(s->sv.app, "cphoto", msg);
		return false;
	}
	/* a mask belongs to its layer, so an adjustment layer's mask is editable even though its
	 * content is not */
	bool mask = session_paints_mask(s, l);
	if (mask) {
		if (doc_layer_can(d, d->active, LOCK_ACT_PAINT, true)) return true;
	} else if (l->kind == LAYER_GROUP) {
		snprintf(s->status, sizeof s->status, "Could not use the %s because a layer group is selected.", tool);
		return false;
	} else if (doc_layer_can(d, d->active, LOCK_ACT_PAINT, false)) {
		return true;
	} else if (session_auto_rasterize(s)) { /* a Smart Object becomes pixels, then the tool runs */
		return true;
	} else if (doc_layer_can(d, d->active, LOCK_ACT_STYLE, false) && !l->locks.pixels && !ancestors_lock_pixels(d, l)) {
		if (!new_layer_ok) { refuse_no_pixels(s, l, tool); return false; }
		/* text, shapes, fills, adjustments and smart objects hold no paintable pixels: paint on a
		 * new layer just above, as notes expect (the stroke's undo step takes the layer away too) */
		Layer nl;
		char name[96];
		doc_unique_layer_name(d, "Layer", name, sizeof name);
		layer_init(&nl, d, name);
		s->auto_layer_id = nl.id;
		d->active = doc_insert_above_active(d, &nl);
		return true;
	}
	/* a layer the user locked: say so clearly in the status bar, never in a dialog */
	bool own_locked = l->locks.all || (!mask && l->locks.pixels);
	const char *why = !own_locked ? "parent group is locked"
		: (l->locks.all || mask) ? "layer is locked (click lock icon to unlock)"
		: "pixels are locked (click lock icon to unlock)";
	char lmsg[128];
	snprintf(lmsg, sizeof lmsg, "The %s cannot paint: %s", tool, why);
	session_lock_warn(s, lmsg);
	return false;
}

static void lasso_snap(const Session *s, double x, double y, double *ox, double *oy) {
	*ox = x; *oy = y;
	if (!s || !s->doc) return;
	op_mag_lasso_snap(s->doc, doc_active((Document *)s->doc), x, y,
		s->mag_width > 0 ? s->mag_width : 12.0f, s->mag_contrast > 0 ? s->mag_contrast : 10.0f, ox, oy);
}

bool session_lasso_pop_point(Session *s) {
	if (!s || !s->poly_active || s->nlasso <= 2) return false;
	s->nlasso--;
	s->nmag_preview = 0;
	s->sel_changed = true;
	return true;
}

static void lasso_add(Session *s, double x, double y) {
	if (s->nlasso + 1 > s->caplasso) {
		s->caplasso = s->caplasso ? s->caplasso * 2 : 256;
		s->lasso = xrealloc(s->lasso, sizeof(float) * 2 * s->caplasso);
	}
	s->lasso[2 * s->nlasso] = (float)x;
	s->lasso[2 * s->nlasso + 1] = (float)y;
	s->nlasso++;
}

static void sample_color(Session *s, double x, double y, bool to_bg) {
	render_thread_wait_deadline(50.0);
	float c[4];
	op_sample(s->doc, doc_active(s->doc), (int)floor(x), (int)floor(y), s->sample_all || s->tool != TOOL_EYEDROPPER, c);
	if (c[3] <= 0) return; /* transparent: Photoshop leaves the colour */
	float *dst = to_bg ? s->bg : s->fg;
	dst[0] = c[0]; dst[1] = c[1]; dst[2] = c[2]; dst[3] = 1;
}

static Rect marquee_rect(Session *s) {
	double x0 = fmin(s->ax, s->px), y0 = fmin(s->ay, s->py), x1 = fmax(s->ax, s->px), y1 = fmax(s->ay, s->py);
	return rect_make((int)lround(x0), (int)lround(y0), (int)lround(x1), (int)lround(y1));
}

static void move_down(Session *s, Document *d, Layer *l, double x, double y, int mods) {
	/* Photoshop: Ctrl inverts Auto-Select for this drag. With Auto-Select on (cphoto's default),
	 * Ctrl+drag moves the selected layer even where another layer covers it or it has no pixel. */
	bool pick = s->move_auto_select != ((mods & KMOD_CTRL) != 0);
	s->move_pre_ok = false; /* nothing to restore until the pixels are cloned below */
	s->move_marquee = s->move_marquee_whole = (mods & KMOD_ALT) != 0; /* Alt+drag, from anywhere */
	if (s->move_marquee) {
		s->move_marquee_add = (mods & KMOD_SHIFT) != 0;
		s->dragging = true;
		s->drag_tool = TOOL_MOVE;
		return;
	}
	if (pick) { /* auto-select the topmost layer showing a pixel here; empty canvas starts a marquee */
		int i = layer_pick_at(d, (int)floor(x), (int)floor(y)); /* locked and hidden ones are clicked through */
		if (i < 0) {
			s->move_marquee = true;
			s->move_marquee_add = (mods & KMOD_SHIFT) != 0;
			s->dragging = true;
			s->drag_tool = TOOL_MOVE;
			return;
		}
		if (s->move_auto_select_group) {
			for (int guard = 0; guard < 32 && d->layers[i]->parent_id != 0; guard++) {
				int g = doc_find_layer_by_id(d, d->layers[i]->parent_id);
				if (g < 0) break;
				i = g;
			}
		}
		if (mods & KMOD_SHIFT) {
			if (!layer_is_selected(d, i)) layer_select_toggle(s, i);
		} else if (!layer_is_selected(d, i)) {
			layer_select(s, i); /* one of several selected keeps them */
		}
		l = doc_active_mut(d);
	}
	if (!doc_layer_can(d, d->active, LOCK_ACT_MOVE, false)) {
		session_lock_warn(s, "The layer is locked: it cannot move");
		return;
	}
	/* several selected layers, or a group, move as a set (PhotoCraft, Photoshop), never through a selection */
	s->move_group = layer_selected_count(d) > 1 || (l->kind == LAYER_GROUP);
	int lo = d->active, hi = d->active;
	if (s->move_group) {
		xfree(s->move_idx);
		xfree(s->move_base);
		s->move_idx = xmalloc(sizeof(int) * (size_t)d->nlayers);
		s->move_base = xmalloc(sizeof(int) * 2 * (size_t)d->nlayers);
		s->move_n = 0;
		for (int k = 0; k < d->nlayers; k++) {
			if (!layer_in_move_set(d, k)) continue;
			const Layer *m = d->layers[k];
			if (!doc_layer_can(d, k, LOCK_ACT_MOVE, false)) {
				session_lock_warn(s, "A selected layer is locked: they cannot move");
				return;
			}
			lo = imin(lo, k);
			hi = imax(hi, k);
			if (m->kind != LAYER_GROUP || m->has_mask || m->fx_stack != NULL || (m->fx && m->fx->on && m->fx->n > 0))
				s->move_idx[s->move_n++] = k;
		}
		if (s->move_n == 0) return; /* an empty group: nothing to move */
		for (int k = 0; k < s->move_n; k++) {
			const Layer *m = d->layers[s->move_idx[k]];
			s->move_base[2 * k] = m->ox; s->move_base[2 * k + 1] = m->oy;
		}
	}
	s->move_has_sel = !s->move_group && d->has_selection && !(l->kind == LAYER_SMART) &&
		!(l->kind == LAYER_TEXT) &&
		!(l->kind == LAYER_SHAPE);
	/* op_move reads the selection in document coordinates: a retained Move offset is put into
	 * the pixels first (the picture does not change, so nothing to invalidate) */
	if (s->move_has_sel && (l->ox || l->oy)) engine_bake_offset(d, l);
	if (!s->move_group) { s->move_old_ox = l->ox; s->move_old_oy = l->oy; }
	surface_clone(&s->move_pre, &l->pixels);
	s->move_pre_ok = true;
	if (s->move_has_sel) surface_clone(&s->move_sel_pre, &d->selection);
	s->move_dx = s->move_dy = 0;
	s->move_last = rect_make(0, 0, 0, 0);
	s->move_src = s->move_group ? move_set_bounds(d, s->move_idx, s->move_n) : layer_tile_bounds(l);
	if (l->kind == LAYER_ADJUSTMENT || l->kind == LAYER_FILL ||
		l->pixels.def[pf_channels(l->pixels.fmt) - 1] > 0)
		s->move_src = doc_bounds(d);
	else if (s->move_group) {
		for (int k = 0; k < s->move_n; k++) {
			const Layer *ml = d->layers[s->move_idx[k]];
			if (ml->kind == LAYER_ADJUSTMENT || ml->kind == LAYER_FILL ||
				ml->pixels.def[pf_channels(ml->pixels.fmt) - 1] > 0) {
				s->move_src = doc_bounds(d);
				break;
			}
		}
	}
	if (!s->move_has_sel) s->move_last = s->move_src; /* the first step leaves it */
	s->dragging = true;
	s->drag_tool = TOOL_MOVE;
	/* only these layers change until release: keep what lies below them (compose.c backdrop) */
	if (!compose_gpu_view_active()) cache_backdrop_begin_range(&s->cache, d, lo, hi);
}

static FxGradient grad_drag_make(Session *s, double x, double y) {
	if (!s->grad.has_custom || s->grad.custom.nc <= 0)
		op_gradient_init_preset(&s->grad.custom, s->grad.preset, s->fg, s->bg);
	FxGradient g = s->grad.custom;
	g.style = (int)s->grad.type;
	g.reverse = s->grad.reverse;
	g.dither = s->grad.dither;
	g.has_vec = true;
	g.x0 = (float)s->ax; g.y0 = (float)s->ay;
	g.x1 = (float)x; g.y1 = (float)y;
	return g;
}

static void grad_preview_update(Session *s, double x, double y) {
	Document *d = s->doc;
	if (!d || !s->grad.non_destructive) return;
	if (fabs(x - s->ax) + fabs(y - s->ay) < 1.0) return;
	FxGradient g = grad_drag_make(s, x, y);
	if (s->grad_prev_id == 0) {
		char name[96];
		doc_unique_layer_name(d, "Gradient Fill", name, sizeof name);
		Layer l;
		layer_init(&l, d, name);
		l.kind = LAYER_FILL;
		l.fill_kind = FILL_GRADIENT;
		l.fill_grad = g;
		memcpy(l.fill_rgb, s->fg, 3 * sizeof(float)); l.fill_rgb[3] = 1.0f;
		memcpy(l.fill_pat_fg, s->fg, sizeof l.fill_pat_fg);
		memcpy(l.fill_pat_bg, s->bg, sizeof l.fill_pat_bg);
		if (d->has_selection) {
			l.has_mask = true; l.mask_enabled = true;
			surface_assign(&l.mask, &d->selection);
		}
		int idx = doc_insert_above_active(d, &l);
		s->grad_prev_id = d->layers[idx]->id;
		session_invalidate(s, doc_bounds(d));
		return;
	}
	int idx = doc_find_layer_by_id(d, s->grad_prev_id);
	if (idx >= 0) {
		Layer next = *d->layers[idx];
		next.fill_grad = g;
		layer_fill_set(s, idx, &next, false);
	}
}

static void grad_preview_revert(Session *s) {
	Document *d = s->doc;
	if (!d || s->grad_prev_id == 0) { s->grad_prev_id = 0; s->grad_prev_new = false; return; }
	int idx = doc_find_layer_by_id(d, s->grad_prev_id);
	if (idx >= 0) {
		if (s->grad_prev_new) {
			doc_remove_layer(d, idx);
			if (d->nlayers > 0) d->active = iclamp(s->grad_prev_active, 0, d->nlayers - 1);
		} else {
			doc_layer_mut(d, idx)->fill_grad = s->grad_prev_saved;
		}
		session_invalidate(s, doc_bounds(d));
	}
	s->grad_prev_id = 0;
	s->grad_prev_new = false;
}

static void grad_preview_begin(Session *s) {
	Document *d = s->doc;
	s->dragging = true;
	s->drag_tool = TOOL_GRADIENT;
	s->grad_prev_id = 0;
	s->grad_prev_new = true;
	s->grad_prev_active = d->active;
	if (!s->grad.non_destructive) return;
	const Layer *cur = doc_active(d);
	if (cur && cur->kind == LAYER_FILL && cur->fill_kind == FILL_GRADIENT) {
		s->grad_prev_id = cur->id;
		s->grad_prev_new = false;
		s->grad_prev_saved = cur->fill_grad;
	}
}

/* Paint Bucket: one shot, applied where the press lands. A press outside the canvas fills nothing. */
static void bucket_down(Session *s, Document *d, double x, double y) {
	if (!can_edit_pixels(s, "paint bucket")) return;
	Layer stand, *t = edit_begin(s, &stand);
	Rect r = op_bucket(d, t, (int)floor(x), (int)floor(y), s->fg, &s->bucket);
	edit_end(s, t);
	if (!rect_is_empty(r)) {
		session_invalidate(s, r);
		session_refresh_layer_fx(s, doc_active_mut(d));
		history_push(s, "Paint Bucket");
	} else {
		/* The layer can_edit_pixels made for it goes again: it was never in history, so it stayed
		 * as a layer no Undo step could reach. */
		drop_auto_layer(s);
		s->auto_layer_id = 0;
	}
}

static void tool_down_impl(Session *s, double x, double y, float pressure, int mods) {
	if (!s->doc || s->dragging) return;
	Document *d = s->doc;
	const Layer *l = doc_active(d);
	s->ax = s->px = x;
	s->ay = s->py = y;
	if (engine_retouch_down(s, x, y, pressure, mods)) return;
	switch (s->tool) {
	case TOOL_BRUSH: case TOOL_PENCIL: case TOOL_ERASER:
	case TOOL_FEATHER_ERASER: case TOOL_BLEND_ERASER: {
		if ((mods & KMOD_ALT) && !tool_is_eraser(s->tool)) { /* Alt: eyedropper while painting */
			sample_color(s, x, y, false);
			s->dragging = true;
			s->drag_tool = TOOL_EYEDROPPER;
			return;
		}
		/* the eraser removes what is there: on a layer without paintable pixels it refuses rather
		 * than erase an empty new layer */
		if (!can_edit_pixels_ex(s, tool_is_eraser(s->tool) ? "eraser" : s->tool == TOOL_PENCIL ? "pencil" : "brush",
			!tool_is_eraser(s->tool))) return;
		BrushSettings b = *session_brush(s);
		memcpy(b.color, s->fg, sizeof b.color);
		Layer *ml = doc_active_mut(d);
		engine_bake_offset(d, ml); /* the stroke is in document coordinates */
		bool mask = session_paints_mask(s, ml);
		Surface *target = mask ? &ml->mask : &ml->pixels;
		if (mask) {
			stroke_begin_mask(&s->stroke, &b, &ml->mask, d->has_selection ? &d->selection : NULL, doc_bounds(d));
		} else {
			bool alpha_lock = doc_layer_alpha_locked(d, d->active);
			stroke_begin(&s->stroke, &b, &ml->pixels, d->has_selection ? &d->selection : NULL, doc_bounds(d), alpha_lock);
			if (b.erase && (ml->is_background || alpha_lock)) {
				s->stroke.erase_to_color = true;
				memcpy(s->stroke.erase_color, s->bg, sizeof s->bg);
				s->stroke.erase_color[3] = 1;
			}
		}
		if (s->symmetry.mode != SYM_NONE) {
			SymmetryConfig sym = s->symmetry;
			if (sym.cx == 0.0 && sym.cy == 0.0) { sym.cx = d->w * 0.5; sym.cy = d->h * 0.5; }
			stroke_set_symmetry(&s->stroke, sym);
		}
		s->dragging = true;
		s->drag_tool = s->tool;
		/* only the active layer changes until release: over a deep stack, keep what lies below it
		 * composed once (the Move tool's backdrop), so a dab composes the layer and those above, not
		 * all of them; tool_up / tool_cancel end it */
		if (d->active >= 16 && !compose_gpu_view_active()) cache_backdrop_begin(&s->cache, d, d->active);
		if ((mods & KMOD_SHIFT) && s->has_last_paint) { /* Shift-click: straight line from the last stroke */
			StrokePoint a = { s->last_paint_x, s->last_paint_y, pressure, 0, s->pen_tilt_x, s->pen_tilt_y, s->pen_rotation };
			Rect sr = rect_isect(stroke_add(&s->stroke, a, target), doc_bounds(d));
			if (!rect_is_empty(sr)) { cache_invalidate_layer(&s->cache, d, ml, sr); s->damage = rect_union(s->damage, sr); }
		}
		StrokePoint p = { x, y, pressure, 0, s->pen_tilt_x, s->pen_tilt_y, s->pen_rotation };
		Rect sr = rect_isect(stroke_add(&s->stroke, p, target), doc_bounds(d));
		if (!rect_is_empty(sr)) { cache_invalidate_layer(&s->cache, d, ml, sr); s->damage = rect_union(s->damage, sr); }
		return;
	}
	case TOOL_MOVE:
		move_down(s, d, doc_active_mut(d), x, y, mods);
		return;
	case TOOL_RECT_MARQUEE: case TOOL_ELLIPSE_MARQUEE: case TOOL_LASSO: case TOOL_OBJECT_SELECT: case TOOL_QUICK_SELECT:
		s->dragging = true;
		s->drag_tool = s->tool;
		s->drag_op = sel_op_for_mods(s, mods);
		if (s->tool == TOOL_LASSO) { s->nlasso = 0; lasso_add(s, x, y); }
		if (s->tool == TOOL_QUICK_SELECT) {
			s->quick_npts = 0;
			if (s->quick_cap < 64) {
				s->quick_cap = 64;
				s->quick_pts = xrealloc(s->quick_pts, (size_t)s->quick_cap * 2 * sizeof(float));
			}
			s->quick_pts[0] = (float)x;
			s->quick_pts[1] = (float)y;
			s->quick_npts = 1;
		}
		return;
	case TOOL_POLY_LASSO: case TOOL_MAG_LASSO:
		if (s->tool == TOOL_MAG_LASSO) lasso_snap(s, x, y, &x, &y);
		if (!s->poly_active) {
			s->poly_active = true;
			s->drag_tool = s->tool;
			s->nlasso = 0;
			s->drag_op = sel_op_for_mods(s, mods);
			lasso_add(s, x, y);
		} else if (s->nlasso >= 3) {
			/* clicking near the first point closes the polygon */
			double fx = s->lasso[0] - x, fy = s->lasso[1] - y;
			if (fx * fx + fy * fy <= 16.0) { tool_double_click(s, x, y); return; }
		}
		lasso_add(s, x, y); /* the rubber-band point follows the pointer */
		return;
	case TOOL_WAND: {
		op_magic_wand(d, doc_active(d), (int)floor(x), (int)floor(y), &s->wand, sel_op_for_mods(s, mods));
		sel_push_if_changed(s, "Magic Wand");
		return;
	}
	case TOOL_GRADIENT:
		if (!can_edit_pixels(s, "gradient tool")) return;
		grad_preview_begin(s);
		return;
	case TOOL_BUCKET:
		bucket_down(s, d, x, y);
		return;
	case TOOL_EYEDROPPER:
		sample_color(s, x, y, (mods & KMOD_ALT) != 0);
		s->dragging = true;
		s->drag_tool = TOOL_EYEDROPPER;
		return;
	default:
		return;
	}
}

static void tool_move_impl(Session *s, double x, double y, float pressure, int mods) {
	if (!s->doc) return;
	if (s->poly_active && s->nlasso > 0) { /* rubber band */
		if (s->tool == TOOL_MAG_LASSO && s->nlasso >= 2) {
			double sx, sy;
			lasso_snap(s, x, y, &sx, &sy);
			double ax = s->lasso[2 * (s->nlasso - 2)], ay = s->lasso[2 * (s->nlasso - 2) + 1];
			double dist = hypot(sx - ax, sy - ay);
			double step_d = fmax(6.0, 48.0 - 0.42 * fclamp(s->mag_frequency, 1.0f, 100.0f));
			if (!s->mag_preview) s->mag_preview = xmalloc(sizeof(float) * 2 * 64);
			s->nmag_preview = op_mag_lasso_trace(s->doc, doc_active(s->doc), ax, ay, sx, sy,
				s->mag_width, s->mag_contrast, s->mag_preview, 48);
			if (dist >= step_d && s->nmag_preview > 0) {
				s->nlasso--;
				for (int k = 0; k < s->nmag_preview; k++)
					lasso_add(s, s->mag_preview[k * 2], s->mag_preview[k * 2 + 1]);
				lasso_add(s, sx, sy);
				s->nmag_preview = 0;
			} else {
				s->lasso[2 * (s->nlasso - 1)] = (float)sx;
				s->lasso[2 * (s->nlasso - 1) + 1] = (float)sy;
			}
		} else {
			s->lasso[2 * (s->nlasso - 1)] = (float)x;
			s->lasso[2 * (s->nlasso - 1) + 1] = (float)y;
		}
		s->sel_changed = true;
	}
	if (!s->dragging) return;
	Document *d = s->doc;
	const Layer *l = doc_active(d);
	switch (s->drag_tool) {
	case TOOL_BRUSH: case TOOL_PENCIL: case TOOL_ERASER:
	case TOOL_FEATHER_ERASER: case TOOL_BLEND_ERASER: {
		Layer *ml = doc_active_mut(d);
		StrokePoint p = { x, y, pressure, 0, s->pen_tilt_x, s->pen_tilt_y, s->pen_rotation };
		Rect sr = rect_isect(stroke_add(&s->stroke, p, s->stroke.mask_mode ? &ml->mask : &ml->pixels), doc_bounds(d));
		if (!rect_is_empty(sr)) { cache_invalidate_layer(&s->cache, d, ml, sr); s->damage = rect_union(s->damage, sr); }
		break;
	}
	case TOOL_MOVE: {
		if (s->move_marquee) break;
		double dxf = x - s->ax, dyf = y - s->ay;
		if (mods & KMOD_SHIFT) { if (fabs(dxf) > fabs(dyf)) dyf = 0; else dxf = 0; }
		int dx = (int)lround(dxf), dy = (int)lround(dyf);
		if (dx == s->move_dx && dy == s->move_dy) break;
		s->move_dx = dx;
		s->move_dy = dy;
		Rect r;
		if (s->move_has_sel) {
			Layer *ml = doc_active_mut(d);
			r = op_move(&ml->pixels, &s->move_pre, &s->move_sel_pre, dx, dy, doc_bounds(d));
		} else if (s->move_group) { /* a set: every layer in it shown shifted until release */
			Rect db = doc_bounds(d);
			bool per_layer = s->move_n <= 64 && memcmp(&s->move_src, &db, sizeof db) != 0;
			for (int k = 0; k < s->move_n; k++) {
				Layer *ml = doc_layer_mut(d, s->move_idx[k]);
				if (per_layer) session_invalidate_layer(s, ml);
				ml->ox = s->move_base[2 * k] + dx; ml->oy = s->move_base[2 * k + 1] + dy;
				if (per_layer) session_invalidate_layer(s, ml);
			}
			r = move_shown_rect(s, dx, dy);
			if (per_layer) { s->move_last = r; break; }
		} else { /* whole layer: shown shifted, no pixel touched until release (layer_commit_offset) */
			Layer *ml = doc_active_mut(d);
			ml->ox = s->move_old_ox + dx;
			ml->oy = s->move_old_oy + dy;
			r = move_shown_rect(s, dx, dy);
		}
		session_invalidate(s, rect_union(r, s->move_last));
		s->move_last = r;
		if (s->move_has_sel) {
			Surface moved;
			surface_translated(&moved, &s->move_sel_pre, dx, dy);
			surface_free(&d->selection);
			d->selection = moved;
			s->sel_changed = true;
		}
		break;
	}
	case TOOL_LASSO:
		lasso_add(s, x, y);
		s->sel_changed = true;
		break;
	case TOOL_QUICK_SELECT:
		if (s->quick_npts > 0) {
			float lx = s->quick_pts[(s->quick_npts - 1) * 2];
			float ly = s->quick_pts[(s->quick_npts - 1) * 2 + 1];
			float min_step = fmax2(2.0f, s->quick_size * 0.25f);
			if ((x - lx) * (x - lx) + (y - ly) * (y - ly) >= min_step * min_step) {
				if (s->quick_npts >= s->quick_cap) {
					s->quick_cap *= 2;
					s->quick_pts = xrealloc(s->quick_pts, (size_t)s->quick_cap * 2 * sizeof(float));
				}
				s->quick_pts[s->quick_npts * 2] = (float)x;
				s->quick_pts[s->quick_npts * 2 + 1] = (float)y;
				s->quick_npts++;
			}
		}
		s->sel_changed = true;
		break;
	case TOOL_RECT_MARQUEE: case TOOL_ELLIPSE_MARQUEE: case TOOL_OBJECT_SELECT:
		s->sel_changed = true;
		break;
	case TOOL_GRADIENT:
		grad_preview_update(s, x, y);
		s->sel_changed = true;
		break;
	case TOOL_EYEDROPPER:
		sample_color(s, x, y, (mods & KMOD_ALT) != 0 && s->tool == TOOL_EYEDROPPER);
		break;
	default:
		if (engine_is_retouch_tool(s->drag_tool)) engine_retouch_move(s, x, y, pressure, mods);
		break;
	}
	s->px = x;
	s->py = y;
}

static void quick_select_finish(Session *s) {
	Document *d = s->doc;
	if (s->quick_npts > 0) {
		SelOp qop = (s->drag_op == SEL_NEW && d->has_selection) ? SEL_ADD : s->drag_op;
		render_thread_wait_deadline(50.0);
		op_quick_select(d, doc_active(d), s->quick_pts, s->quick_npts, s->quick_size, s->quick_sample_all, qop);
		sel_push_if_changed(s, "Quick Selection");
	}
	s->quick_npts = 0;
}

static void tool_up_paint(Session *s) {
	Document *d = s->doc;
	const Layer *l = doc_active(d);
	PC_ZONE_BEGIN("tool.up.stroke_commit", CAT_CPU);
	bool painted = s->stroke.ndabs > 0;
	s->has_last_paint = true;
	s->last_paint_x = s->stroke.last.x;
	s->last_paint_y = s->stroke.last.y;
	Tool t = s->drag_tool;
	if (painted) {
		PC_ZONE_BEGIN_ID(fd, "tool.up.fade", CAT_CPU);
		session_record_fade(s, l, &s->stroke.pre, s->stroke.mask_mode);
		PC_ZONE_END_ID(fd);
	}
	PC_ZONE_BEGIN_ID(se, "tool.up.stroke_end", CAT_CPU);
	stroke_end(&s->stroke);
	PC_ZONE_END_ID(se);
	if (painted) {
		PC_ZONE_BEGIN_ID(fx, "tool.up.fx_refresh", CAT_CPU);
		session_refresh_layer_fx(s, doc_active_mut(d));
		PC_ZONE_END_ID(fx);
		PC_ZONE_BEGIN_ID(hp, "tool.up.history", CAT_CPU);
		history_push(s, tool_name(t));
		PC_ZONE_END_ID(hp);
	}
	PC_ZONE_END();
}

/* A plain raster layer can keep its Move offset: compose, picking, copying and saving all read it,
 * and every pixel command bakes it first. Layers with effects, smart data or a live transform
 * still translate on release, because their planes and caches are built in layer-local space. */
static bool move_retain_offset(const Layer *l, bool enabled) {
	if (!enabled || !l || l->kind != LAYER_RASTER || l->is_background) return false;
	if (l->fx || l->fx_stack || l->lazy || l->xf.active) return false;
	return true;
}

typedef struct { Layer **ls; int *dxy; Rect *old_b; } MoveCommitJob;

static void move_commit_raster_worker(void *ctx, int i) {
	MoveCommitJob *job = ctx;
	Layer *l = job->ls[i];
	int dx = l->ox, dy = l->oy;
	job->dxy[2 * i] = dx; job->dxy[2 * i + 1] = dy;
	job->old_b[i] = layer_tile_bounds(l);
	Surface moved;
	surface_translated(&moved, &l->pixels, dx, dy);
	surface_free(&l->pixels);
	l->pixels = moved;
	if (l->has_mask) {
		Surface mm;
		surface_translated(&mm, &l->mask, dx, dy);
		surface_free(&l->mask);
		l->mask = mm;
	}
	layer_fill_translate(l, dx, dy);
	if (l->kind == LAYER_TEXT && l->text) text_translate(layer_text_mut(l), (double)dx, (double)dy);
	else if (l->kind == LAYER_SHAPE && l->shape) shape_translate(layer_shape_mut(l), (float)dx, (float)dy);
	else if (l->kind == LAYER_SMART) layer_smart_offset(l, dx, dy);
	l->ox = l->oy = 0;
}

void session_tile_mem_note(const Session *s, char *out, size_t cap) {
	SpillStats st; spill_stats(&st);
	int64_t doc_t = 0;
	if (s && s->doc) {
		for (int i = 0; i < s->doc->nlayers; i++)
			doc_t += s->doc->layers[i]->pixels.count + s->doc->layers[i]->mask.count;
	}
	int64_t hist_t = st.live > doc_t ? st.live - doc_t : 0;
	snprintf(out, cap, "tiles doc=%lld other=%lld res=%lldMB pack=%lldMB",
		(long long)doc_t, (long long)hist_t, (long long)(st.resident >> 20), (long long)(st.packed_bytes >> 20));
}

static void tool_up_move(Session *s) {
	if (s->move_marquee) {
		s->move_marquee = false;
		Rect box = marquee_rect(s);
		if (rect_w(box) >= 2 || rect_h(box) >= 2)
			if (layer_select_in_rect(s, box, s->move_marquee_add, s->move_auto_select_group, s->move_marquee_whole) == 0 && s->move_marquee_whole)
				snprintf(s->status, sizeof s->status, "No layer is fully inside the rectangle");
		return;
	}
	Document *d = s->doc;
	const Layer *l = doc_active(d);
	PC_ZONE_BEGIN("tool.up.move_commit", CAT_CPU);
	if (s->move_group) { /* every layer of the set was shown shifted: translate each once */
		bool whole = (s->move_dx % TILE_SIZE) == 0 && (s->move_dy % TILE_SIZE) == 0;
		bool *retain = xmalloc((size_t)s->move_n);
		bool retain_on = cphoto_env_opt_in("CPHOTO_LIVE_MOVE");
		int nret = 0;
		for (int k = 0; k < s->move_n; k++) {
			retain[k] = move_retain_offset(d->layers[s->move_idx[k]], retain_on);
			if (retain[k]) nret++;
		}
		PC_ZONE_BEGIN_ID(mo, "move.commit_offset", CAT_CPU);
		PC_ZONE_NOTE_ID(mo, "%d layers whole_tile=%d retained=%d", s->move_n, (int)whole, nret);
		if (s->move_n >= 4) {
			Layer **par_ls = xmalloc((size_t)s->move_n * sizeof(Layer *));
			int np = 0;
			bool all_kinds = !cphoto_env_opt_in("CPHOTO_MOVE_SERIAL_COMMIT");
			for (int k = 0; k < s->move_n; k++) {
				if (retain[k]) continue;
				Layer *ml = doc_layer_mut(d, s->move_idx[k]);
				if (!(ml->ox || ml->oy) || ml->fx || ml->fx_stack) continue;
				if (ml->kind == LAYER_RASTER || (all_kinds && (ml->kind == LAYER_TEXT || ml->kind == LAYER_SHAPE || ml->kind == LAYER_SMART || ml->kind == LAYER_FILL)))
					par_ls[np++] = ml;
			}
			if (np >= 4) {
				MoveCommitJob job = { par_ls, xmalloc((size_t)np * 2 * sizeof(int)), xmalloc((size_t)np * sizeof(Rect)) };
				par_for(np, move_commit_raster_worker, &job);
				/* the worker zeroed ox/oy, so layer_commit_offset below returns at once: run its rebuilds here */
				for (int k = 0; k < np; k++)
					if (par_ls[k]->kind != LAYER_RASTER) layer_commit_offset_after(s, par_ls[k], job.dxy[2 * k], job.dxy[2 * k + 1], job.old_b[k]);
				xfree(job.dxy); xfree(job.old_b);
			}
			xfree(par_ls);
		}
		for (int k = 0; k < s->move_n; k++)
			if (!retain[k]) layer_commit_offset(s, doc_layer_mut(d, s->move_idx[k]));
		xfree(retain);
		PC_ZONE_END_ID(mo);
		if (s->move_dx || s->move_dy) {
			int ngrp = 0;
			PC_ZONE_BEGIN_ID(mg, "move.group_fx", CAT_CPU);
			uint64_t done_pid = 0;
			for (int k = 0; k < s->move_n; k++) {
				uint64_t pid = d->layers[s->move_idx[k]]->parent_id;
				if (!pid || pid == done_pid) continue;
				int pg = doc_find_layer_by_id(d, pid);
				if (pg >= 0 && !layer_in_move_set(d, pg)) {
					session_refresh_ancestor_group_fx_bg(s, pid);
					done_pid = pid;
					ngrp++;
				}
			}
			PC_ZONE_NOTE_ID(mg, "%d groups", ngrp);
			PC_ZONE_END_ID(mg);
		}
	} else if (l->ox || l->oy) { /* translate once; the composite already shows this, so nothing to invalidate */
		uint64_t pid = l->parent_id;
		bool whole = (l->ox % TILE_SIZE) == 0 && (l->oy % TILE_SIZE) == 0;
		bool retain = move_retain_offset(l, cphoto_env_opt_in("CPHOTO_LIVE_MOVE"));
		PC_ZONE_BEGIN_ID(mo, "move.commit_offset", CAT_CPU);
		PC_ZONE_NOTE_ID(mo, "1 layer whole_tile=%d retained=%d", (int)whole, (int)retain);
		if (!retain) layer_commit_offset(s, doc_active_mut(d));
		PC_ZONE_END_ID(mo);
		PC_ZONE_BEGIN_ID(mg, "move.group_fx", CAT_CPU);
		PC_ZONE_NOTE_ID(mg, "%d groups", pid ? 1 : 0);
		session_refresh_ancestor_group_fx_bg(s, pid);
		PC_ZONE_END_ID(mg);
	} else if (s->move_has_sel && (s->move_dx || s->move_dy)) {
		session_refresh_layer_fx(s, doc_active_mut(d));
	}
	surface_free(&s->move_pre);
	s->move_pre_ok = false;
	if (s->move_has_sel) surface_free(&s->move_sel_pre);
	if (s->move_dx || s->move_dy) {
		PC_ZONE_BEGIN_ID(hp, "tool.up.history", CAT_CPU);
		history_push(s, "Move");
		PC_ZONE_END_ID(hp);
	}
	{ char mn[128]; session_tile_mem_note(s, mn, sizeof mn); PC_ZONE_NOTE("%s", mn); }
	PC_ZONE_END();
}

static void tool_up_impl(Session *s, double x, double y, int mods) {
	(void)mods; /* the release itself has no modifier behaviour yet */
	if (!s->doc || !s->dragging) return;
	Document *d = s->doc;
	s->px = x;
	s->py = y;
	s->dragging = false;
	if (s->cache.edit_active && !compose_gpu_view_active()) {
		PC_ZONE_BEGIN("tool.up.flush", CAT_CPU);
		Rect fl = cache_update(&s->cache, d);
		if (!rect_is_empty(fl)) s->cache.refined = rect_union(s->cache.refined, fl);
		PC_ZONE_END();
	}
	PC_ZONE_BEGIN_ID(bd, "tool.up.backdrop_end", CAT_CPU);
	cache_backdrop_end(&s->cache);
	PC_ZONE_END_ID(bd);
	switch (s->drag_tool) {
	case TOOL_BRUSH: case TOOL_PENCIL: case TOOL_ERASER:
	case TOOL_FEATHER_ERASER: case TOOL_BLEND_ERASER:
		tool_up_paint(s);
		break;
	case TOOL_MOVE:
		tool_up_move(s);
		break;
	case TOOL_RECT_MARQUEE: case TOOL_ELLIPSE_MARQUEE: {
		Rect r = marquee_rect(s);
		if (rect_w(r) < 1 || rect_h(r) < 1) { /* a click without a drag deselects */
			if (s->drag_op == SEL_NEW && d->has_selection) { sel_none(d); history_push(s, "Deselect"); }
		} else {
			if (s->drag_tool == TOOL_RECT_MARQUEE) sel_rect(d, r, s->drag_op);
			else sel_ellipse(d, r, s->drag_op, s->sel_aa);
			history_push(s, s->drag_tool == TOOL_RECT_MARQUEE ? "Rectangular Marquee" : "Elliptical Marquee");
		}
		s->sel_changed = true;
		break;
	}
	case TOOL_OBJECT_SELECT: {
		Rect r = marquee_rect(s);
		bool had_sel = d->has_selection;
		Rect res;
		render_thread_wait_deadline(50.0);
		if (rect_w(r) < 4 && rect_h(r) < 4)
			res = op_object_select_point_cached(d, &s->cache, s->ai_sample_all, (int)floor(x), (int)floor(y), s->drag_op, s->sel_aa);
		else
			res = op_object_select_box_cached(d, &s->cache, s->ai_sample_all, r, s->drag_op, s->sel_aa);
		if (!rect_is_empty(res) || (had_sel && !d->has_selection)) {
			s->sel_changed = true;
			history_push(s, "Object Selection");
		}
		break;
	}
	case TOOL_LASSO:
		if (s->nlasso >= 3) {
			sel_polygon(d, s->lasso, s->nlasso, s->drag_op, s->sel_aa);
			history_push(s, "Lasso");
		} else if (s->drag_op == SEL_NEW && d->has_selection) {
			sel_none(d);
			history_push(s, "Deselect");
		}
		s->nlasso = 0;
		s->sel_changed = true;
		break;
	case TOOL_QUICK_SELECT:
		quick_select_finish(s);
		break;
	case TOOL_GRADIENT: {
		if (fabs(x - s->ax) + fabs(y - s->ay) < 1.0) {
			grad_preview_revert(s);
			drop_auto_layer(s); /* a click draws nothing: the layer made for it goes too */
			break;
		}
		if (s->grad.non_destructive) {
			FxGradient g = grad_drag_make(s, x, y);
			if (s->grad_prev_id != 0) {
				int idx = doc_find_layer_by_id(d, s->grad_prev_id);
				if (idx >= 0) {
					Layer *ml = doc_layer_mut(d, idx);
					ml->fill_grad = g;
					session_invalidate(s, doc_bounds(d));
					session_refresh_layer_fx(s, ml);
					history_push(s, s->grad_prev_new ? "Gradient Fill" : "Modify Fill Layer");
				}
			} else {
				layer_new_fill(s, FILL_GRADIENT, NULL, &g, 0, 1.0f, 0.0f);
			}
			s->grad_prev_id = 0;
			s->grad_prev_new = false;
			break;
		}
		/* an unedited preset follows the current Foreground/Background colours */
		if (!s->grad.has_custom || s->grad.custom.nc <= 0) op_gradient_init_preset(&s->grad.custom, s->grad.preset, s->fg, s->bg);
		Layer stand, *t = edit_begin(s, &stand);
		Rect r = op_gradient(d, t, (float)s->ax, (float)s->ay, (float)x, (float)y, s->fg, s->bg, &s->grad);
		edit_end(s, t);
		session_invalidate(s, r);
		session_refresh_layer_fx(s, doc_active_mut(d));
		history_push(s, "Gradient");
		s->sel_changed = true;
		break;
	}
	default:
		if (engine_is_retouch_tool(s->drag_tool)) engine_retouch_up(s, x, y, mods);
		break;
	}
}

void tool_down(Session *s, double x, double y, float pressure, int mods) {
	engine_xf_bake_wait(s);
	cache_async_wait(&s->cache);
	PC_ZONE_BEGIN("tool.down", CAT_CPU);
	if (s->doc) PC_ZONE_NOTE("%s on layer %d of %d, view level %d, at %.0f,%.0f", tool_name(s->tool), s->doc->active,
		s->doc->nlayers, s->cache.preview_level, x, y);
	s->auto_layer_id = 0;
	tool_down_impl(s, x, y, pressure, mods);
	PC_COUNT(C_INPUT_EVENTS, 1);
	PC_ZONE_END();
}

void tool_move(Session *s, double x, double y, float pressure, int mods) {
	cache_async_wait(&s->cache);
	PC_ZONE_BEGIN("tool.move", CAT_CPU);
	tool_move_impl(s, x, y, pressure, mods);
	PC_COUNT(C_INPUT_EVENTS, 1);
	PC_ZONE_END();
}

void tool_up(Session *s, double x, double y, int mods) {
	cache_async_wait(&s->cache);
	PC_ZONE_BEGIN("tool.up", CAT_CPU);
	if (s->doc) PC_ZONE_NOTE("%s on layer %d of %d", tool_name(s->drag_tool), s->doc->active, s->doc->nlayers);
	tool_up_impl(s, x, y, mods);
	s->auto_layer_id = 0; /* the stroke's undo step owns the layer now */
	session_auto_raster_settle(s, false); /* a stroke that made no step takes the rasterize back */
	PC_COUNT(C_INPUT_EVENTS, 1);
	PC_ZONE_END();
}

void tool_double_click(Session *s, double x, double y) {
	(void)x; (void)y;
	if (!s->doc || !s->poly_active) return;
	/* drop the rubber-band point (and a duplicate from the double click) */
	if (s->nlasso > 0) s->nlasso--;
	if (s->nlasso >= 3) {
		sel_polygon(s->doc, s->lasso, s->nlasso, s->drag_op, s->sel_aa);
		history_push(s, s->tool == TOOL_MAG_LASSO ? "Magnetic Lasso" : "Polygonal Lasso");
	}
	s->poly_active = false;
	s->nlasso = 0;
	s->sel_changed = true;
}

/* The layer an auto-layer action made for a stroke or a one-shot op goes again when that action
 * changed nothing: it was never in history, so leaving it makes a layer Undo cannot reach. */
static void drop_auto_layer(Session *s) {
	Document *d = s ? s->doc : NULL;
	if (!d || !s->auto_layer_id || d->nlayers <= 1) return;
	if (!doc_active(d) || doc_active(d)->id != s->auto_layer_id) return;
	int i = d->active;
	session_invalidate_layer(s, d->layers[i]);
	doc_remove_layer(d, i);
	d->active = iclamp(i - 1, 0, d->nlayers - 1);
}

void tool_cancel(Session *s) {
	if (s->poly_active) { s->poly_active = false; s->nlasso = 0; s->sel_changed = true; }
	if (!s->dragging || !s->doc) { s->dragging = false; session_auto_raster_settle(s, true); return; }
	Document *d = s->doc;
	const Layer *l = doc_active(d);
	s->dragging = false;
	cache_backdrop_end(&s->cache);
	switch (s->drag_tool) {
	case TOOL_BRUSH: case TOOL_PENCIL: case TOOL_ERASER:
	case TOOL_FEATHER_ERASER: case TOOL_BLEND_ERASER: {
		Layer *ml = doc_active_mut(d);
		session_invalidate(s, s->stroke.bounds);
		Surface *target = s->stroke.mask_mode ? &ml->mask : &ml->pixels;
		surface_assign(target, &s->stroke.pre);
		stroke_end(&s->stroke);
		break;
	}
	case TOOL_MOVE:
		/* A marquee drag (Alt+drag, or a drag that started on empty canvas) changes no pixel, so
		 * there is nothing to put back. Restoring anyway handed the layer whatever the last move
		 * had left behind - an emptied surface, or one already freed - and the stale move_group /
		 * move_n zeroed the offsets of the previous move's layers. */
		if (!s->move_pre_ok) break;
		/* the original place too: move_last only holds the last step's area */
		session_invalidate(s, rect_union(s->move_last, s->move_has_sel ? s->move_last : s->move_src));
		for (int k = 0; s->move_group && k < s->move_n; k++) {
			Layer *ml = doc_layer_mut(d, s->move_idx[k]);
			ml->ox = s->move_base[2 * k]; ml->oy = s->move_base[2 * k + 1];
		}
		{
			Layer *ml = doc_active_mut(d);
			ml->ox = s->move_old_ox; ml->oy = s->move_old_oy;
			surface_free(&ml->pixels);
			ml->pixels = s->move_pre;
			memset(&s->move_pre, 0, sizeof s->move_pre); /* one owner: no aliasing to free twice */
		}
		if (s->move_has_sel) {
			surface_free(&d->selection);
			d->selection = s->move_sel_pre;
			memset(&s->move_sel_pre, 0, sizeof s->move_sel_pre);
		}
		s->move_pre_ok = false;
		break;
	case TOOL_GRADIENT:
		grad_preview_revert(s);
		break;
	default:
		if (engine_is_retouch_tool(s->drag_tool)) engine_retouch_cancel(s);
		break;
	}
	/* the layer the first dab made to paint on goes with the stroke (it was never in history) */
	drop_auto_layer(s);
	s->auto_layer_id = 0;
	s->nlasso = 0;
	s->sel_changed = true;
	session_auto_raster_settle(s, true); /* no stroke, no rasterize */
}

/* ---------------- colours ---------------- */

void swap_colors(Session *s) {
	float t[4];
	memcpy(t, s->fg, sizeof t);
	memcpy(s->fg, s->bg, sizeof t);
	memcpy(s->bg, t, sizeof t);
}

void default_colors(Session *s) {
	float b[4] = { 0, 0, 0, 1 }, w[4] = { 1, 1, 1, 1 };
	memcpy(s->fg, b, sizeof b);
	memcpy(s->bg, w, sizeof w);
}

/* ---------------- layer panel operations ---------------- */


void layer_set_visible(Session *s, int i, bool v) {
	cache_async_wait(&s->cache);
	if (!s->doc || i < 0 || i >= s->doc->nlayers || s->doc->layers[i]->visible == v) return;
	uint64_t gid = s->doc->layers[i]->id;
	bool is_group = s->doc->layers[i]->kind == LAYER_GROUP;
	Layer *l = doc_layer_meta_mut(s->doc, i);
	l->visible = v;
	session_invalidate_layer(s, l);
	if (v && is_group) {
		Layer **todo = NULL; int ntodo = 0, cap = 0;
		for (int k = 0; k < s->doc->nlayers; k++) {
			const Layer *ck = s->doc->layers[k];
			if (k != i && doc_is_descendant(s->doc, k, gid) && ck->lazy && ck->lazy_state == 0 &&
				ck->visible && ck->opacity > 0.0f && doc_layer_ancestors_visible(s->doc, k)) {
				if (ntodo == cap) { cap = cap ? cap * 2 : 16; todo = xrealloc(todo, sizeof(Layer *) * (size_t)cap); }
				todo[ntodo++] = (Layer *)ck;
			}
		}
		if (ntodo > 1) doc_load_layers_batch(todo, ntodo, false, false);
		xfree(todo);
		for (int k = 0; k < s->doc->nlayers; k++) {
			const Layer *ck = s->doc->layers[k];
			if (k != i && doc_is_descendant(s->doc, k, gid) && (ck->fx_dirty || ck->smart_dirty) &&
				ck->visible && ck->opacity > 0.0f && doc_layer_ancestors_visible(s->doc, k)) {
				Layer *mk = doc_layer_mut(s->doc, k);
				if (mk->smart_dirty) { smart_rebuild_layer(s->doc, mk); session_invalidate_layer(s, mk); }
				if (mk->fx_dirty) session_refresh_layer_fx(s, mk);
			}
		}
		l = doc_layer_meta_mut(s->doc, i);
	}
	if (v && l->opacity > 0.0f && l->smart_dirty) { smart_rebuild_layer(s->doc, l); session_invalidate_layer(s, l); }
	if (v && l->opacity > 0.0f && l->fx_dirty) session_refresh_layer_fx(s, l);
	else session_refresh_ancestor_group_fx(s, l->parent_id);
	history_push(s, v ? "Show Layer" : "Hide Layer");
}

/* The layer as the current history state holds it (NULL when it is not there): a commit pushes a
 * step only when the value differs from it. Comparing with the value before the call would drop the
 * commit that ends a slider drag, whose live updates (commit false) already set the value. */
static const Layer *hist_layer(const Session *s, uint64_t id) {
	if (s->hist_pos < 0 || s->hist_pos >= s->nhist) return NULL;
	const Document *h = &s->hist[s->hist_pos].doc;
	int k = doc_find_layer_by_id(h, id);
	return k >= 0 ? h->layers[k] : NULL;
}

void layer_set_opacity(Session *s, int i, float o, bool commit) {
	cache_async_wait(&s->cache);
	if (!s->doc || i < 0 || i >= s->doc->nlayers || !doc_layer_can(s->doc, i, LOCK_ACT_STYLE, false)) return;
	o = fclamp(o, 0, 1);
	/* a slider drag (commit false) leaves a parent group's effects as they were: rebuilding them
	 * from the whole group costs ~250 ms per tick on a 40-layer group; the release rebuilds them */
	bool grp_done = false;
	if (s->doc->layers[i]->opacity != o) {
		Layer *l = doc_layer_meta_mut(s->doc, i);
		l->opacity = o;
		session_invalidate_layer(s, l);
		if (l->visible && o > 0.0f && l->smart_dirty) { smart_rebuild_layer(s->doc, l); session_invalidate_layer(s, l); }
		if (l->visible && o > 0.0f && l->fx_dirty) { session_refresh_layer_fx(s, l); grp_done = true; }
		else if (commit) { session_refresh_ancestor_group_fx(s, l->parent_id); grp_done = true; }
	}
	const Layer *was = commit ? hist_layer(s, s->doc->layers[i]->id) : NULL;
	if (commit && (!was || was->opacity != s->doc->layers[i]->opacity)) {
		if (!grp_done) session_refresh_ancestor_group_fx(s, s->doc->layers[i]->parent_id);
		history_push(s, "Layer Opacity");
	}
}

void layer_set_fill(Session *s, int i, float o, bool commit) {
	cache_async_wait(&s->cache);
	if (!s->doc || i < 0 || i >= s->doc->nlayers || !doc_layer_can(s->doc, i, LOCK_ACT_STYLE, false)) return;
	o = fclamp(o, 0, 1);
	bool grp_done = false; /* as in layer_set_opacity */
	if (s->doc->layers[i]->fill_opacity != o) {
		Layer *l = doc_layer_meta_mut(s->doc, i);
		l->fill_opacity = o;
		session_invalidate_layer(s, l);
		/* Drop Shadow / Outer Glow knockout and Outside Stroke planes depend on Fill;
		 * defer full FX rebuild during live slider drags (commit == false) as in layer_set_opacity */
		if (commit && l->fx && l->fx->on && l->fx->n > 0) { session_refresh_layer_fx(s, l); grp_done = true; }
		else if (l->visible && o > 0.0f && l->fx_dirty) { session_refresh_layer_fx(s, l); grp_done = true; }
		else if (commit) { session_refresh_ancestor_group_fx(s, l->parent_id); grp_done = true; }
	}
	const Layer *was = commit ? hist_layer(s, s->doc->layers[i]->id) : NULL;
	if (commit && (!was || was->fill_opacity != s->doc->layers[i]->fill_opacity)) {
		if (!grp_done) session_refresh_ancestor_group_fx(s, s->doc->layers[i]->parent_id);
		history_push(s, "Fill Opacity");
	}
}

void layer_set_blend(Session *s, int i, BlendMode m) {
	cache_async_wait(&s->cache);
	if (!s->doc || i < 0 || i >= s->doc->nlayers || s->doc->layers[i]->blend == m || !doc_layer_can(s->doc, i, LOCK_ACT_STYLE, false)) return;
	Layer *l = doc_layer_meta_mut(s->doc, i);
	l->blend = m;
	session_invalidate_layer(s, l);
	if (l->fx && l->fx->on) session_refresh_layer_fx(s, l);
	else session_refresh_ancestor_group_fx(s, l->parent_id);
	history_push(s, "Blending Change");
}

void layer_select(Session *s, int i) {
	if (!s->doc || i < 0 || i >= s->doc->nlayers) return;
	if (s->doc->active != i) s->mask_edit = false; /* a new layer starts on its pixels */
	s->doc->active = i;
	s->doc->multi_owner = 0; /* one layer selected again */
}

void layer_rename(Session *s, int i, const char *name) {
	if (!s->doc || i < 0 || i >= s->doc->nlayers || !name[0] || strcmp(s->doc->layers[i]->name, name) == 0 ||
		!doc_layer_can(s->doc, i, LOCK_ACT_STYLE, false)) return;
	snprintf(doc_layer_meta_mut(s->doc, i)->name, sizeof s->doc->layers[i]->name, "%s", name);
	history_push(s, "Rename Layer");
}

void layer_reorder(Session *s, int from, int to) {
	Document *d = s->doc;
	if (!d || from == to || from < 0 || from >= d->nlayers) return;
	if (d->layers[from]->kind == LAYER_GROUP) {
		layer_group_reorder(s, from, to);
		return;
	}
	to = iclamp(to, 0, d->nlayers - 1);
	if (d->layers[to]->is_background || !doc_layer_can(d, from, LOCK_ACT_DELETE, false)) return;
	int above_orig = (to > from) ? (to + 1) : to;
	if (above_orig < d->nlayers) {
		const Layer *ab = d->layers[above_orig];
		uint64_t tpid = (ab->kind == LAYER_GROUP && ab->expanded) ? ab->id : ab->parent_id;
		int pg = tpid ? doc_find_layer_by_id(d, tpid) : -1;
		if (pg >= 0 && !doc_layer_can(d, pg, LOCK_ACT_STYLE, false)) {
			snprintf(s->status, sizeof s->status, "Cannot move into a locked group");
			return;
		}
	}
	uint64_t old_pid = d->layers[from]->parent_id;
	for (int i = imin(from, to); i <= imax(from, to); i++) session_invalidate_layer(s, d->layers[i]);
	doc_move_layer(d, from, to);
	d->active = to;
	{ /* joins or leaves a group by where it landed */
		d->active = layer_settle_parent(d, to);
		session_invalidate_layer(s, d->layers[d->active]);
	}
	session_refresh_ancestor_group_fx(s, old_pid);
	if (d->layers[d->active]->parent_id != old_pid)
		session_refresh_ancestor_group_fx(s, d->layers[d->active]->parent_id);
	history_push(s, "Layer Order");
}

/* ---------------- layer masks ---------------- */

/* A mask changes what the layer shows anywhere in the document, not only where its tiles are. */
static void mask_invalidate(Session *s) { session_invalidate(s, doc_bounds(s->doc)); }

static void mask_drop(Layer *l) {
	if (!l->has_mask) return;
	surface_free(&l->mask);
	float shown[1] = { 1.0f };
	surface_init(&l->mask, pf_make(MODE_GRAYSCALE, SAMPLE_U8, false), shown);
	l->has_mask = false;
	l->mask_enabled = false;
}

void layer_add_mask(Session *s, bool hide_all) {
	Document *d = s->doc;
	Layer *l = d ? doc_active_mut(d) : NULL;
	if (!l || l->has_mask || !doc_layer_can(d, d->active, LOCK_ACT_STYLE, false)) return;
	engine_bake_offset(d, l); /* the selection below is in document coordinates */
	l->has_mask = true;
	l->mask_enabled = true;
	/* what the mask reads where it has no tile: hidden, outside the document too, or shown */
	float def[1] = { d->has_selection || hide_all ? 0.0f : 1.0f };
	surface_free(&l->mask);
	surface_init(&l->mask, pf_make(MODE_GRAYSCALE, SAMPLE_U8, false), def);
	if (d->has_selection) engine_mask_from(&l->mask, &d->selection, sel_bounds(d), MASK_FROM_GRAY);
	s->mask_edit = true;
	session_refresh_layer_fx(s, l);
	mask_invalidate(s);
	history_push(s, "Add Layer Mask");
}

void layer_delete_mask(Session *s) {
	Layer *l = s->doc ? doc_active_mut(s->doc) : NULL;
	if (!l || !l->has_mask || !doc_layer_can(s->doc, s->doc->active, LOCK_ACT_STYLE, false)) return;
	mask_drop(l);
	s->mask_edit = false;
	session_refresh_layer_fx(s, l);
	mask_invalidate(s);
	history_push(s, "Delete Layer Mask");
}

void layer_apply_mask(Session *s) {
	Document *d = s->doc;
	Layer *l = d ? doc_active_mut(d) : NULL;
	if (!l || !l->has_mask || !doc_layer_can(d, d->active, LOCK_ACT_PAINT, false)) return;
	engine_bake_offset(d, l); /* the mask is read in document coordinates */
	Rect r = rect_isect(surface_tile_bounds(&l->pixels), doc_bounds(d));
	if (!rect_is_empty(r) && l->kind == LAYER_RASTER) {
		size_t n = (size_t)rect_w(r) * rect_h(r);
		float *buf = xmalloc(n * 4 * sizeof(float));
		float *cov = xmalloc(n * sizeof(float));
		surface_read_rgba_region(&l->pixels, r, buf);
		surface_read_mask_region(&l->mask, r, cov);
		for (size_t i = 0; i < n; i++) buf[i * 4 + 3] *= cov[i];
		surface_write_rgba_region(&l->pixels, r, buf);
		xfree(buf);
		xfree(cov);
	}
	mask_drop(l);
	s->mask_edit = false;
	session_refresh_layer_fx(s, l);
	mask_invalidate(s);
	history_push(s, "Apply Layer Mask");
}

void layer_toggle_mask(Session *s) {
	Layer *l = s->doc ? doc_active_mut(s->doc) : NULL;
	if (!l || !l->has_mask || !doc_layer_can(s->doc, s->doc->active, LOCK_ACT_STYLE, false)) return;
	l->mask_enabled = !l->mask_enabled;
	session_refresh_layer_fx(s, l);
	mask_invalidate(s);
	history_push(s, l->mask_enabled ? "Enable Layer Mask" : "Disable Layer Mask");
}

/* An adjustment layer edits the stack below it: no pixels, so the whole canvas can change. */
void layer_new_adjustment(Session *s, AdjustKind kind) {
	Adjust a = adjust_default(kind);
	layer_new_adjustment_with(s, &a);
}

/* A new adjustment layer holding a above the active layer, as one history step. */
void layer_new_adjustment_with(Session *s, const Adjust *a) {
	Document *d = s->doc;
	if (!d || !a || a->kind == ADJ_NONE) return;
	Layer l;
	layer_init(&l, d, adjust_name(a->kind));
	l.kind = LAYER_ADJUSTMENT;
	l.adjust = *a;
	adj_lut_prepare(&l.adjust);
	d->active = doc_insert_above_active(d, &l);
	session_invalidate(s, doc_bounds(d));
	history_push(s, "New Adjustment Layer");
}

/* Whether layer l's parameters differ from the last history state: a slider applies every value
 * live without committing, so by the release the layer already holds the final value and only
 * the history knows where the edit started. */
static bool adjust_unrecorded(const Session *s, const Layer *l) {
	const Document *h = &s->hist[s->hist_pos].doc;
	for (int k = 0; h && k < h->nlayers; k++)
		if (h->layers[k]->id == l->id) return !adjust_equal(&h->layers[k]->adjust, &l->adjust);
	return true;
}

void layer_adjust_set(Session *s, int i, const Adjust *a, bool commit) {
	Document *d = s->doc;
	if (!d || i < 0 || i >= d->nlayers || !doc_layer_can(d, i, LOCK_ACT_STYLE, false)) return;
	Layer *l = doc_layer_mut(d, i);
	if (l->kind != LAYER_ADJUSTMENT) return;
	if (!adjust_equal(&l->adjust, a)) {
		l->adjust = *a;
		adj_lut_prepare(&l->adjust);
		session_invalidate(s, doc_bounds(d));
	}
	if (commit && adjust_unrecorded(s, l)) {
		char label[64];
		snprintf(label, sizeof label, "Modify %s Layer", adjust_name(l->adjust.kind)); /* Photoshop's entry */
		history_push(s, label);
	}
}

void layer_toggle_lock(Session *s, int i, int which) {
	if (!s->doc || i < 0 || i >= s->doc->nlayers) return;
	const Layer *cl = s->doc->layers[i];
	if (cl->is_background) return;
	if (cl->kind == LAYER_GROUP && (which == 0 || which == 1)) return;
	if (which != 3 && cl->locks.all) return;
	Locks *k = &doc_layer_meta_mut(s->doc, i)->locks;
	bool *f = which == 0 ? &k->transparent : which == 1 ? &k->pixels : which == 2 ? &k->position : &k->all;
	*f = !*f;
	history_push(s, "Lock Layer");
}

void layer_unlock_all(Session *s, int i) {
	if (!s || !s->doc || i < 0 || i >= s->doc->nlayers) return;
	Document *d = s->doc;
	Layer *l = doc_layer_mut(d, i);
	if (l->is_background) {
		l->is_background = false;
		memset(&l->locks, 0, sizeof l->locks);
		snprintf(l->name, sizeof l->name, "Layer 0");
		if (!l->pixels.fmt.alpha) {
			Surface conv;
			surface_convert_format(&conv, &l->pixels, pf_make(d->mode, d->depth, true));
			surface_free(&l->pixels);
			l->pixels = conv;
		}
		history_push(s, "Layer From Background");
		return;
	}
	if (!l->locks.all && !l->locks.pixels && !l->locks.position && !l->locks.transparent) return;
	memset(&l->locks, 0, sizeof l->locks);
	history_push(s, "Unlock Layer");
}

/* ---------------- commands ---------------- */

static bool has_doc(Session *s) { return s->doc != NULL && !s->dragging; }
static bool has_sel(Session *s) { return has_doc(s) && s->doc->has_selection; }
static bool can_undo(Session *s) { return has_doc(s) && s->hist_pos > 0; }
static bool can_redo(Session *s) { return has_doc(s) && s->hist_pos < s->nhist - 1; }
static bool layer_editable(Session *s) {
	if (!has_doc(s)) return false;
	const Layer *l = doc_active(s->doc);
	if (!l || !l->visible || !doc_layer_ancestors_visible(s->doc, s->doc->active)) return false;
	return doc_layer_can(s->doc, s->doc->active, LOCK_ACT_PAINT, session_paints_mask(s, l)) || session_can_auto_rasterize(s);
}
static bool not_bottom(Session *s) { return has_doc(s) && s->doc->active > 0 && doc_layer_can(s->doc, s->doc->active, LOCK_ACT_DELETE, false); }
static bool not_top(Session *s) { return has_doc(s) && s->doc->active < s->doc->nlayers - 1 && doc_layer_can(s->doc, s->doc->active, LOCK_ACT_DELETE, false); }
static bool many_layers(Session *s) { return has_doc(s) && s->doc->nlayers > 1 && doc_layer_can(s->doc, s->doc->active, LOCK_ACT_STYLE, false); }
static bool active_is_bg(Session *s) { return has_doc(s) && doc_active(s->doc)->is_background; }

static void c_new(Session *s) { if (s->sv.new_document_dialog) s->sv.new_document_dialog(s->sv.app); }
static void c_open(Session *s) {
	wchar_t p[520];
	if (s->sv.pick_open_path && s->sv.pick_open_path(s->sv.app, p, 520)) session_open_path(s, p);
}
static void c_save_as(Session *s) {
	wchar_t p[520];
	char name[260];
	snprintf(name, sizeof name, "%s", s->doc->name);
	char *dot = strrchr(name, '.');
	if (dot) *dot = 0;
	if (s->sv.pick_save_path && s->sv.pick_save_path(s->sv.app, p, 520, name, false)) session_save_path(s, p);
}
static void c_save(Session *s) {
	if (s->doc->path[0] && io_is_native(s->doc->path)) session_save_path(s, s->doc->path);
	else c_save_as(s);
}
static void c_export(Session *s) {
	wchar_t p[520];
	char name[260];
	snprintf(name, sizeof name, "%s", s->doc->name);
	char *dot = strrchr(name, '.');
	if (dot) *dot = 0;
	if (s->sv.pick_save_path && s->sv.pick_save_path(s->sv.app, p, 520, name, true)) session_save_path(s, p);
}
/* File > Save a Copy: writes the file and keeps the document's own path, name and dirty flag. */
static void c_save_a_copy(Session *s) {
	wchar_t p[520];
	char name[260], err[256];
	snprintf(name, sizeof name, "%s", s->doc->name);
	char *dot = strrchr(name, '.');
	if (dot) *dot = 0;
	if (!s->sv.pick_save_path || !s->sv.pick_save_path(s->sv.app, p, 520, name, false)) return;
	cache_async_wait(&s->cache);
	for (int i = 0; i < s->doc->nlayers; i++)
		if (s->doc->layers[i]->smart_dirty) smart_rebuild_layer_force(s->doc, doc_layer_mut(s->doc, i));
	engine_xf_bake_wait(s);
	session_detach_lazy(s);
	if (io_is_native(p)) engine_bake_all_offsets(s->doc);
	if (!io_save(s->doc, p, s->jpeg_quality, err, sizeof err)) {
		if (s->sv.message) s->sv.message(s->sv.app, "Save a Copy", err);
		return;
	}
	status(s, "%s", "Saved a copy");
}

/* File > Revert: reads the file again, so the edits are gone (the shell asks first). */
static void c_revert(Session *s) {
	if (!s->doc->path[0] || !io_is_native(s->doc->path)) { status(s, "%s", "Revert needs a document saved to a file"); return; }
	if (!session_open_path(s, s->doc->path)) status(s, "%s", "Could not reopen the file");
}

/* Type > Update All Text Layers: rebuilds every text layer's pixels from its runs. */
static void c_update_all_text(Session *s) {
	int n = 0;
	for (int i = 0; i < s->doc->nlayers; i++) {
		Layer *l = doc_layer_mut(s->doc, i);
		if (l->kind == LAYER_TEXT && l->text) { layer_text_rebuild(s, l); n++; }
	}
	if (!n) { status(s, "%s", "No text layers to update"); return; }
	session_invalidate(s, doc_bounds(s->doc));
	session_refresh_layer_fx(s, doc_active_mut(s->doc));
	history_push(s, "Update All Text Layers");
}

static void c_type_paragraph(Session *s) { text_set_box(s, true); }
static void c_type_point(Session *s) { text_set_box(s, false); }
static void c_type_vertical(Session *s) { text_set_orientation(s, true); }
static void c_type_horizontal(Session *s) { text_set_orientation(s, false); }
static void c_type_work_path(Session *s) { text_to_work_path(s); }
static void c_type_to_shape(Session *s) { text_to_shape(s); }

static void c_close(Session *s) { session_close_document(s); }
static void c_undo(Session *s) { history_undo(s); }
static void c_redo(Session *s) { history_redo(s); }

static void fill_with(Session *s, const float rgba[4]) {
	Layer stand, *t = edit_begin(s, &stand);
	Rect r = op_fill(s->doc, t, rgba, BLEND_NORMAL, 1.0f, false);
	edit_end(s, t);
	session_invalidate(s, r);
	session_refresh_layer_fx(s, doc_active_mut(s->doc));
	history_push(s, "Fill");
}
static void c_fill_fg(Session *s) { fill_with(s, s->fg); }
static void c_fill_bg(Session *s) { fill_with(s, s->bg); }
static void c_clear(Session *s) {
	Layer stand, *t = edit_begin(s, &stand);
	Rect r = op_clear(s->doc, t, s->bg);
	edit_end(s, t);
	session_invalidate(s, r);
	session_refresh_layer_fx(s, doc_active_mut(s->doc));
	history_push(s, "Clear");
}

static void c_sel_all(Session *s) { sel_all(s->doc); s->sel_changed = true; history_push(s, "Select All"); }
static void c_deselect(Session *s) { sel_none(s->doc); s->sel_changed = true; history_push(s, "Deselect"); }
static void c_inverse(Session *s) { sel_invert(s->doc); s->sel_changed = true; history_push(s, "Select Inverse"); }

static void c_layer_new(Session *s) {
	Document *d = s->doc;
	Layer l;
	char name[96];
	doc_unique_layer_name(d, "Layer", name, sizeof name);
	layer_init(&l, d, name);
	d->active = doc_insert_above_active(d, &l);
	cache_invalidate(&s->cache, rect_make(0, 0, 0, 0));
	history_push(s, "New Layer");
}
static void c_layer_dup(Session *s) {
	Document *d = s->doc;
	if (layer_selected_count(d) > 1) {
		layer_duplicate_selected(s);
		return;
	}
	const Layer *src = doc_active(d);
	if (src && src->kind == LAYER_GROUP) {
		layer_group_duplicate(s, d->active);
		return;
	}
	Layer l;
	layer_clone(&l, src);
	l.id = next_id();
	l.is_background = false;
	memset(&l.locks, 0, sizeof l.locks);
	snprintf(l.name, sizeof l.name, "%.85s copy", src->name);
	d->active = doc_insert_above_active(d, &l);
	session_invalidate_layer(s, &l);
	session_refresh_ancestor_group_fx(s, d->layers[d->active]->parent_id);
	history_push(s, "Duplicate Layer");
}
static void c_layer_delete(Session *s) {
	Document *d = s->doc;
	if (d->nlayers <= 1) return;
	if (layer_selected_count(d) > 1) { layer_delete_selected(s); return; }
	const Layer *act = doc_active(d);
	if (!act || !doc_layer_can(d, d->active, LOCK_ACT_DELETE, false)) {
		session_lock_warn(s, "Layer is locked: it cannot be deleted");
		return;
	}
	if (act->kind == LAYER_GROUP) {
		layer_group_delete(s, d->active);
		return;
	}
	uint64_t pid = act->parent_id;
	session_invalidate_layer(s, act);
	for (int k = d->active + 1; k < d->nlayers && d->layers[k]->clipped; k++)
		session_invalidate_layer(s, d->layers[k]);
	doc_remove_layer(d, d->active);
	session_refresh_ancestor_group_fx(s, pid);
	history_push(s, "Delete Layer");
}
static void c_layer_up(Session *s) { layer_reorder(s, s->doc->active, s->doc->active + 1); }
static void c_layer_down(Session *s) {
	Document *d = s->doc;
	int from = d->active;
	int target = (d->layers[from]->kind == LAYER_GROUP) ? doc_group_span(d, from) - 1 : from - 1;
	if (target < 0 || d->layers[target]->is_background) return;
	layer_reorder(s, from, target);
}
static void c_layer_clip(Session *s) {
	Document *d = s->doc;
	if (d->active == 0 || d->layers[d->active]->is_background) return;
	if (!doc_layer_can(d, d->active, LOCK_ACT_STYLE, false)) {
		session_lock_warn(s, "Layer is locked: cannot change clipping mask");
		return;
	}
	Layer *l = doc_active_mut(d);
	l->clipped = !l->clipped;
	session_invalidate_layer(s, l);
	session_refresh_ancestor_group_fx(s, l->parent_id);
	history_push(s, l->clipped ? "Create Clipping Mask" : "Release Clipping Mask");
}
static void c_from_bg(Session *s) {
	/* The same conversion the Layers panel's unlock takes. A Background has no alpha channel, and
	 * a layer that keeps that format can never hold a transparent pixel. */
	layer_unlock_all(s, s->doc->active);
}

typedef struct {
	const Document *doc;
	Surface *dst;
	Rect r;
	int tx0, ty0, ntx;
	Tile **tiles;
	bool over_white;
} ComposeTilesJob;

static void compose_tiles_worker(void *ctx, int i) {
	ComposeTilesJob *j = ctx;
	Tile *dt = j->tiles[i];
	if (!dt) return;
	int tx = j->tx0 + (i % j->ntx), ty = j->ty0 + (i / j->ntx);
	Rect tr = rect_isect(tile_rect(tx, ty), j->r);
	int w = rect_w(tr), h = rect_h(tr);
	size_t n = (size_t)w * (size_t)h;
	float *buf = compose_scratch(n * 4);
	adj_look_set_exact(true);
	compose_region(j->doc, tr, buf);
	adj_look_set_exact(false);
	if (j->over_white) {
		for (size_t k = 0; k < n; k++) {
			float *p = buf + k * 4;
			float a = fclamp(p[3], 0.0f, 1.0f), ia = 1.0f - a;
			p[0] = p[0] * a + ia; p[1] = p[1] * a + ia; p[2] = p[2] * a + ia; p[3] = 1.0f;
		}
	}
	uint8_t *t = tile_pin_mut(dt);
	PixelFormat fmt = j->dst->fmt;
	int ch = pf_channels(fmt);
	bool rgba8 = fmt.mode == MODE_RGB && fmt.sample == SAMPLE_U8 && fmt.alpha;
	for (int y = tr.y0; y < tr.y1; y++) {
		const float *row = buf + (size_t)(y - tr.y0) * (size_t)w * 4;
		size_t base = ((size_t)(y & (TILE_SIZE - 1)) * TILE_SIZE + (tr.x0 & (TILE_SIZE - 1))) * (size_t)ch;
		if (rgba8) {
			raster_pack_rgba8_simd(t + base, row, w);
		} else {
			float px[MAX_CHANNELS];
			for (int x = 0; x < w; x++, row += 4, base += (size_t)ch) {
				pf_from_rgba(fmt, row, px);
				for (int c = 0; c < ch; c++) write_sample(t, fmt.sample, base + (size_t)c, px[c]);
			}
		}
	}
	tile_unpin_mut(dt);
}

static void compose_doc_to_surface_par(const Document *src_doc, Surface *dst_sf, Rect r, bool over_white) {
	if (rect_is_empty(r)) return;
	int tx0 = tile_of(r.x0), ty0 = tile_of(r.y0);
	int tx1 = tile_of(r.x1 - 1), ty1 = tile_of(r.y1 - 1);
	int ntx = tx1 - tx0 + 1, nty = ty1 - ty0 + 1, nt = ntx * nty;
	bool rgba8 = dst_sf->fmt.mode == MODE_RGB && dst_sf->fmt.sample == SAMPLE_U8 && dst_sf->fmt.alpha;
	Tile *stk[128];
	Tile **tiles = nt <= 128 ? stk : xmalloc((size_t)nt * sizeof(Tile *));
	int work = 0;
	for (int ty = ty0; ty <= ty1; ty++) {
		for (int tx = tx0; tx <= tx1; tx++) {
			int idx = (ty - ty0) * ntx + (tx - tx0);
			Rect tr = rect_isect(tile_rect(tx, ty), r);
			if (rect_is_empty(tr)) { tiles[idx] = NULL; continue; }
			if (rgba8 && rect_w(tr) == TILE_SIZE && rect_h(tr) == TILE_SIZE) {
				Tile *direct = compose_find_direct_rgba8_tile(src_doc, tr, NULL, 0);
				if (direct) {
					tile_retain(direct);
					surface_put_tile(dst_sf, tx, ty, direct);
					tiles[idx] = NULL;
					continue;
				}
			}
			tiles[idx] = surface_tile_mut(dst_sf, tx, ty);
			work++;
		}
	}
	if (work > 0) {
		ComposeTilesJob job = { src_doc, dst_sf, r, tx0, ty0, ntx, tiles, over_white };
		if (nt == 1) compose_tiles_worker(&job, 0);
		else par_for(nt, compose_tiles_worker, &job);
	}
	if (tiles != stk) xfree(tiles);
}

/* Composite the active layer into the one below (Merge Down). */
static void c_merge_down(Session *s) {
	Document *d = s->doc;
	int i = d->active;
	if (i >= 0 && i < d->nlayers && d->layers[i]->kind == LAYER_GROUP) {
		layer_merge_group(s, i);
		return;
	}
	if (i <= 0) return;
	const Layer *up = d->layers[i];
	const Layer *lo_c = d->layers[i - 1];
	if (!doc_layer_can(d, i, LOCK_ACT_DELETE, false) || !doc_layer_can(d, i - 1, LOCK_ACT_PAINT, false)) {
		snprintf(s->status, sizeof s->status, "Layer or lower layer is locked or not raster");
		return;
	}
	Layer *lo = doc_layer_mut(d, i - 1);
	engine_bake_offset(d, lo); /* the composite is written in document coordinates */
	if (up->visible) {
		Rect r = (up->kind == LAYER_ADJUSTMENT || up->kind == LAYER_FILL) ? doc_bounds(d) : rect_isect(layer_tile_bounds(up), doc_bounds(d));
		if (lo->has_mask) r = rect_isect(rect_union(r, layer_tile_bounds(lo)), doc_bounds(d));
		if (!rect_is_empty(r)) {
			/* a two-layer document with the lower layer as is, to reuse the compositor */
			Document tmp = *d;
			Layer p0 = *lo, p1 = *up;
			p0.parent_id = 0; p1.parent_id = 0;
			p0.blend = BLEND_NORMAL; p0.opacity = 1; p0.fill_opacity = 1; p0.clipped = false; p0.visible = true;
			memset(&p0.fx, 0, sizeof p0.fx);
			memset(&p0.fx_stack, 0, sizeof p0.fx_stack);
			surface_clone(&p0.pixels, &lo->pixels);
			if (lo->has_mask) surface_clone(&p0.mask, &lo->mask);
			const Layer *pair[2] = { &p0, &p1 };
			tmp.layers = pair; tmp.llist = NULL;
			tmp.nlayers = 2; tmp.kids = NULL; tmp.kids_lock = 0; tmp.hot = NULL; tmp.hot_lock = 0; /* the copy owns neither */
			compose_doc_to_surface_par(&tmp, &lo->pixels, r, false); doc_hot_free(&tmp);
			surface_free(&p0.pixels);
			if (lo->has_mask) surface_free(&p0.mask);
			if (lo->has_mask) mask_drop(lo); /* the composite already has both masks */
			session_invalidate(s, r);
			session_refresh_layer_fx(s, lo);
		} else {
			cache_invalidate(&s->cache, rect_make(0, 0, 0, 0));
		}
	} else {
		cache_invalidate(&s->cache, rect_make(0, 0, 0, 0));
	}
	uint64_t pid = lo_c->parent_id;
	doc_remove_layer(d, i);
	d->active = i - 1;
	session_refresh_ancestor_group_fx(s, pid);
	history_push(s, "Merge Down");
}

static void c_flatten(Session *s) {
	Document *d = s->doc;
	Rect db = doc_bounds(d);
	Layer bg;
	layer_init(&bg, d, "Background");
	bg.is_background = true;
	bg.locks.position = bg.locks.transparent = true;
	compose_doc_to_surface_par(d, &bg.pixels, db, true);
	while (d->nlayers) doc_remove_layer(d, d->nlayers - 1);
	doc_insert_layer(d, 0, &bg);
	d->active = 0;
	session_invalidate(s, db);
	history_push(s, "Flatten Image");
}

typedef struct { int kind; } AdjCtx;

static void adjust_rect(Surface *sf, const Surface *sel_sf, Rect r, int kind) {
	if (rect_is_empty(r)) return;
	size_t n = (size_t)rect_w(r) * rect_h(r);
	float *buf = xmalloc(n * 4 * sizeof(float));
	float *sel = sel_sf ? xmalloc(n * sizeof(float)) : NULL;
	surface_read_rgba_region(sf, r, buf);
	if (sel_sf) surface_read_mask_region(sel_sf, r, sel);
	for (size_t i = 0; i < n; i++) {
		float *p = buf + i * 4, o[3];
		if (kind == 0) { o[0] = 1 - p[0]; o[1] = 1 - p[1]; o[2] = 1 - p[2]; }
		else { float g = 0.299f * p[0] + 0.587f * p[1] + 0.114f * p[2]; o[0] = o[1] = o[2] = g; }
		float c = sel ? sel[i] : 1.0f;
		for (int k = 0; k < 3; k++) p[k] += (o[k] - p[k]) * c;
	}
	surface_write_rgba_region(sf, r, buf);
	xfree(buf);
	xfree(sel);
}

static void adjust_layer(Session *s, int kind, const char *label) {
	Document *d = s->doc;
	Layer stand, *l = edit_begin(s, &stand);
	/* a mask has no tiles where it is untouched white, so on a mask the whole canvas counts */
	Rect extent = l == &stand ? doc_bounds(d) : surface_tile_bounds(&l->pixels);
	Rect r = d->has_selection ? sel_bounds(d) : rect_isect(extent, doc_bounds(d));
	if (rect_is_empty(r)) { edit_end(s, l); return; }
	if (!d->has_selection && l != &stand && l->pixels.def[3] == 0.0f) {
		Rect db = doc_bounds(d);
		int cap = l->pixels.cap, ntiles = 0;
		TileSlot *slots = l->pixels.slots;
		int32_t stk[512];
		int32_t *heap = l->pixels.count > 256 ? xmalloc(sizeof(int32_t) * 2 * (size_t)l->pixels.count) : NULL;
		int32_t *coords = heap ? heap : stk;
		for (int k = 0; k < cap; k++) if (slots[k].t) { coords[ntiles * 2] = slots[k].x; coords[ntiles * 2 + 1] = slots[k].y; ntiles++; }
		for (int t = 0; t < ntiles; t++) adjust_rect(&l->pixels, NULL, rect_isect(tile_rect(coords[t * 2], coords[t * 2 + 1]), db), kind);
		xfree(heap);
		edit_end(s, l);
		session_invalidate_layer(s, doc_active(d));
	} else {
		adjust_rect(&l->pixels, d->has_selection ? &d->selection : NULL, r, kind);
		edit_end(s, l);
		session_invalidate(s, r);
	}
	session_refresh_layer_fx(s, doc_active_mut(d));
	history_push(s, label);
}
static void c_invert(Session *s) { adjust_layer(s, 0, "Invert"); }
static void c_desaturate(Session *s) { adjust_layer(s, 1, "Desaturate"); }

typedef struct {
	const Surface *src;
	Rect db;
	int tx0, ty0, ntx, bpp;
	size_t tile_bytes;
	Tile **tiles;
	uint8_t *work;
	bool horizontal;
} FlipTilesJob;

static void flip_tile_worker(void *ctx, int i) {
	FlipTilesJob *j = ctx;
	if (!j->work[i]) return;
	int tx = j->tx0 + (i % j->ntx), ty = j->ty0 + (i / j->ntx);
	Rect tr = rect_isect(tile_rect(tx, ty), j->db);
	Rect sr = j->horizontal
		? rect_make(j->db.x0 + j->db.x1 - tr.x1, tr.y0, j->db.x0 + j->db.x1 - tr.x0, tr.y1)
		: rect_make(tr.x0, j->db.y0 + j->db.y1 - tr.y1, tr.x1, j->db.y0 + j->db.y1 - tr.y0);
	Tile *dt = tile_new(j->tile_bytes);
	uint8_t *dst = tile_pin_mut(dt);
	int bpp = j->bpp;
	bool full = rect_w(tr) == TILE_SIZE && rect_h(tr) == TILE_SIZE;
	if (!full) {
		bool zero = true;
		for (int b = 0; b < bpp; b++) if (j->src->defbytes[b]) zero = false;
		if (zero) memset(dst, 0, j->tile_bytes);
		else for (size_t p = 0; p < (size_t)TILE_SIZE * TILE_SIZE; p++) memcpy(dst + p * (size_t)bpp, j->src->defbytes, (size_t)bpp);
	}
	for (int sty = tile_of(sr.y0); sty <= tile_of(sr.y1 - 1); sty++) {
		for (int stx = tile_of(sr.x0); stx <= tile_of(sr.x1 - 1); stx++) {
			Rect ps = rect_isect(tile_rect(stx, sty), sr);
			if (rect_is_empty(ps)) continue;
			Tile *st = surface_tile_get(j->src, stx, sty);
			int rw = rect_w(ps);
			if (!st) {
				if (!full) continue;
				int dx0 = j->horizontal ? (j->db.x0 + j->db.x1 - ps.x1) : ps.x0;
				for (int sy = ps.y0; sy < ps.y1; sy++) {
					int dy = j->horizontal ? sy : (j->db.y0 + j->db.y1 - 1 - sy);
					uint8_t *drow = dst + ((size_t)(dy & (TILE_SIZE - 1)) * TILE_SIZE + (dx0 & (TILE_SIZE - 1))) * (size_t)bpp;
					for (int k = 0; k < rw; k++) memcpy(drow + (size_t)k * bpp, j->src->defbytes, (size_t)bpp);
				}
				continue;
			}
			const uint8_t *src = tile_pin(st);
			if (j->horizontal) {
				int dx0 = j->db.x0 + j->db.x1 - ps.x1;
				for (int y = ps.y0; y < ps.y1; y++) {
					const uint8_t *srow = src + ((size_t)(y & (TILE_SIZE - 1)) * TILE_SIZE + (ps.x0 & (TILE_SIZE - 1))) * (size_t)bpp;
					uint8_t *drow = dst + ((size_t)(y & (TILE_SIZE - 1)) * TILE_SIZE + (dx0 & (TILE_SIZE - 1))) * (size_t)bpp;
					if (bpp == 4) {
						const uint32_t *s32 = (const uint32_t *)srow;
						uint32_t *d32 = (uint32_t *)drow;
						for (int k = 0; k < rw; k++) d32[k] = s32[rw - 1 - k];
					} else {
						for (int k = 0; k < rw; k++) memcpy(drow + (size_t)k * bpp, srow + (size_t)(rw - 1 - k) * bpp, (size_t)bpp);
					}
				}
			} else {
				for (int sy = ps.y0; sy < ps.y1; sy++) {
					int dy = j->db.y0 + j->db.y1 - 1 - sy;
					const uint8_t *srow = src + ((size_t)(sy & (TILE_SIZE - 1)) * TILE_SIZE + (ps.x0 & (TILE_SIZE - 1))) * (size_t)bpp;
					uint8_t *drow = dst + ((size_t)(dy & (TILE_SIZE - 1)) * TILE_SIZE + (ps.x0 & (TILE_SIZE - 1))) * (size_t)bpp;
					memcpy(drow, srow, (size_t)rw * (size_t)bpp);
				}
			}
			tile_unpin(st);
		}
	}
	tile_unpin_mut(dt);
	j->tiles[i] = dt;
}

static bool flip_uniform_tile(const Surface *sf, Rect sr, Tile **out_t) {
	int bpp = pf_bpp(sf->fmt);
	if (bpp > 16) return false;
	Tile *first = NULL;
	uint8_t val[16] = { 0 };
	for (int sty = tile_of(sr.y0); sty <= tile_of(sr.y1 - 1); sty++) {
		for (int stx = tile_of(sr.x0); stx <= tile_of(sr.x1 - 1); stx++) {
			Tile *st = surface_tile_get(sf, stx, sty);
			if (!st) return false;
			TileMeta m;
			tile_meta_get(sf, st, &m);
			if (!m.uniform) return false;
			if (!first) { first = st; memcpy(val, m.uniform_px, (size_t)bpp); }
			else if (memcmp(val, m.uniform_px, (size_t)bpp) != 0) return false;
		}
	}
	if (!first) return false;
	*out_t = first;
	return true;
}

static void flip_surface(Surface *sf, Rect db, bool horizontal, bool prune) {
	if (rect_is_empty(db)) return;
	Surface out;
	surface_init(&out, sf->fmt, sf->def);
	int tx0 = tile_of(db.x0), ty0 = tile_of(db.y0);
	int tx1 = tile_of(db.x1 - 1), ty1 = tile_of(db.y1 - 1);
	int ntx = tx1 - tx0 + 1, nty = ty1 - ty0 + 1, nt = ntx * nty;
	Tile *tstk[128];
	uint8_t wstk[128];
	Tile **tiles = nt <= 128 ? tstk : xcalloc((size_t)nt, sizeof(Tile *));
	uint8_t *work = nt <= 128 ? wstk : xcalloc((size_t)nt, 1);
	if (nt <= 128) { memset(tiles, 0, (size_t)nt * sizeof(Tile *)); memset(work, 0, (size_t)nt); }
	int active = 0;
	for (int ty = ty0; ty <= ty1; ty++) {
		for (int tx = tx0; tx <= tx1; tx++) {
			int idx = (ty - ty0) * ntx + (tx - tx0);
			Rect tr = rect_isect(tile_rect(tx, ty), db);
			if (rect_is_empty(tr)) continue;
			Rect sr = horizontal
				? rect_make(db.x0 + db.x1 - tr.x1, tr.y0, db.x0 + db.x1 - tr.x0, tr.y1)
				: rect_make(tr.x0, db.y0 + db.y1 - tr.y1, tr.x1, db.y0 + db.y1 - tr.y0);
			if (!surface_has_tiles_in(sf, sr)) continue;
			Tile *uni = NULL;
			if (rect_w(tr) == TILE_SIZE && rect_h(tr) == TILE_SIZE && flip_uniform_tile(sf, sr, &uni)) {
				tile_retain(uni);
				surface_put_tile(&out, tx, ty, uni);
				continue;
			}
			work[idx] = 1;
			active++;
		}
	}
	if (active > 0) {
		FlipTilesJob job = { sf, db, tx0, ty0, ntx, pf_bpp(sf->fmt), surface_tile_bytes(sf), tiles, work, horizontal };
		if (nt == 1) flip_tile_worker(&job, 0);
		else par_for(nt, flip_tile_worker, &job);
		for (int i = 0; i < nt; i++)
			if (tiles[i]) surface_put_tile(&out, tx0 + (i % ntx), ty0 + (i / ntx), tiles[i]);
	}
	if (tiles != tstk) xfree(tiles);
	if (work != wstk) xfree(work);
	surface_free(sf);
	*sf = out;
	if (prune) surface_prune(sf);
}

static void c_flip(Session *s, bool horizontal) {
	Document *d = s->doc;
	Rect db = doc_bounds(d);
	engine_bake_all_offsets(d); /* flip_surface mirrors stored pixels: a kept Move offset first */
	Homography fh = horizontal
		? (Homography){{ -1.0, 0.0, (double)d->w, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0 }}
		: (Homography){{ 1.0, 0.0, 0.0, 0.0, -1.0, (double)d->h, 0.0, 0.0, 1.0 }};
	for (int i = 0; i < d->nlayers; i++) {
		const Layer *ro = d->layers[i];
		bool has_px = ro->kind == LAYER_RASTER && ro->pixels.count > 0;
		bool has_smart = ro->kind == LAYER_SMART && ro->smart;
		bool has_text = ro->kind == LAYER_TEXT && ro->text;
		bool has_shape = ro->kind == LAYER_SHAPE && ro->shape;
		if (!has_px && !has_smart && !has_text && !has_shape && !ro->has_mask) continue;
		Layer *l = doc_layer_mut(d, i);
		if (has_px) flip_surface(&l->pixels, db, horizontal, !l->is_background);
		else if (has_smart) {
			SmartData *sd = layer_smart_mut(l);
			for (int k = 0; k < 4; k++) {
				if (horizontal) sd->quad[k][0] = (double)d->w - sd->quad[k][0];
				else sd->quad[k][1] = (double)d->h - sd->quad[k][1];
			}
			if (sd->has_filter_mask) flip_surface(&sd->filter_mask, db, horizontal, false);
			smart_rebuild_layer(d, l);
		} else if (has_text) {
			text_apply_homography(layer_text_mut(l), &fh);
			layer_text_rebuild(s, l);
		} else if (has_shape) {
			shape_transform(layer_shape_mut(l), &fh, false);
			layer_shape_rebuild(d, l);
		}
		if (l->has_mask) flip_surface(&l->mask, db, horizontal, false); /* the mask follows its layer */
	}
	sel_none(d);
	session_invalidate(s, db);
	session_refresh_all_fx(s);
	history_push(s, horizontal ? "Flip Canvas Horizontal" : "Flip Canvas Vertical");
}
static bool active_has_fx(Session *s) { const Layer *l = has_doc(s) ? doc_active(s->doc) : NULL; return l && l->fx && l->fx->n > 0 && doc_layer_can(s->doc, s->doc->active, LOCK_ACT_STYLE, false); }
static void c_fx_clear(Session *s) { if (s->doc) layer_fx_clear(s, s->doc->active); }
static bool active_has_mask(Session *s) { return has_doc(s) && doc_active(s->doc)->has_mask && doc_layer_can(s->doc, s->doc->active, LOCK_ACT_STYLE, false); }
/* Photoshop: the Background takes no mask, and a layer has one layer mask at most. */
static bool can_add_mask(Session *s) {
	if (!has_doc(s)) return false;
	const Layer *l = doc_active(s->doc);
	return !l->has_mask && !l->is_background && doc_layer_can(s->doc, s->doc->active, LOCK_ACT_STYLE, false);
}
/* Apply bakes the mask into pixels; an adjustment layer has none to bake into. */
static bool can_apply_mask(Session *s) { return active_has_mask(s) && doc_layer_can(s->doc, s->doc->active, LOCK_ACT_PAINT, false); }
static void c_mask_reveal(Session *s) { layer_add_mask(s, false); }
static void c_mask_hide(Session *s) { layer_add_mask(s, true); }
static void c_mask_delete(Session *s) { layer_delete_mask(s); }
static void c_mask_apply(Session *s) { layer_apply_mask(s); }
static void c_mask_toggle(Session *s) { layer_toggle_mask(s); }

static void c_adj_levels(Session *s) { layer_new_adjustment(s, ADJ_LEVELS); }
static void c_adj_curves(Session *s) { layer_new_adjustment(s, ADJ_CURVES); }
static void c_adj_photo_filter(Session *s) { layer_new_adjustment(s, ADJ_PHOTO_FILTER); }
static void c_adj_channel_mixer(Session *s) { layer_new_adjustment(s, ADJ_CHANNEL_MIXER); }
static void c_adj_selective_color(Session *s) { layer_new_adjustment(s, ADJ_SELECTIVE_COLOR); }

/* Gradient Map starts from the current foreground and background colours, as Photoshop's does, so
 * the layer is built here rather than by layer_new_adjustment: one history entry, the colours in
 * it. */
static void c_adj_gradient_map(Session *s) {
	Document *d = s->doc;
	if (!d) return;
	Layer l;
	layer_init(&l, d, adjust_name(ADJ_GRADIENT_MAP));
	l.kind = LAYER_ADJUSTMENT;
	l.adjust = adjust_default(ADJ_GRADIENT_MAP);
	memcpy(l.adjust.grad_stop[0], s->fg, 3 * sizeof(float));
	memcpy(l.adjust.grad_stop[1], s->bg, 3 * sizeof(float));
	d->active = doc_insert_above_active(d, &l);
	session_invalidate(s, doc_bounds(d));
	history_push(s, "New Adjustment Layer");
}
static void c_adj_bright_contrast(Session *s) { layer_new_adjustment(s, ADJ_BRIGHTNESS_CONTRAST); }
static void c_adj_hue_sat(Session *s) { layer_new_adjustment(s, ADJ_HUE_SATURATION); }
static void c_adj_invert(Session *s) { layer_new_adjustment(s, ADJ_INVERT); }
static void c_adj_desaturate(Session *s) { layer_new_adjustment(s, ADJ_DESATURATE); }
static void c_adj_exposure(Session *s) { layer_new_adjustment(s, ADJ_EXPOSURE); }
static void c_adj_vibrance(Session *s) { layer_new_adjustment(s, ADJ_VIBRANCE); }
static void c_adj_color_balance(Session *s) { layer_new_adjustment(s, ADJ_COLOR_BALANCE); }
static void c_adj_black_white(Session *s) { layer_new_adjustment(s, ADJ_BLACK_WHITE); }
static void c_adj_posterize(Session *s) { layer_new_adjustment(s, ADJ_POSTERIZE); }
static void c_adj_threshold(Session *s) { layer_new_adjustment(s, ADJ_THRESHOLD); }
static void c_flip_h(Session *s) { c_flip(s, true); }
static void c_flip_v(Session *s) { c_flip(s, false); }
static void c_swap(Session *s) { swap_colors(s); }
static void c_default_colors(Session *s) { default_colors(s); }
static bool always(Session *s) { (void)s; return true; }

const Command COMMANDS[] = {
	{ "file.new", "New...", "Ctrl+N", c_new, always },
	{ "file.open", "Open...", "Ctrl+O", c_open, always },
	{ "file.close", "Close", "Ctrl+W", c_close, has_doc },
	{ "file.closeAll", "Close All", "Ctrl+Alt+W", c_close, has_doc },
	{ "file.saveACopy", "Save a Copy...", "Ctrl+Alt+S", c_save_a_copy, has_doc },
	{ "file.revert", "Revert", "F12", c_revert, has_doc },
	{ "file.save", "Save", "Ctrl+S", c_save, has_doc },
	{ "file.saveAs", "Save As...", "Shift+Ctrl+S", c_save_as, has_doc },
	{ "file.export", "Export As PNG/JPEG...", "Alt+Shift+Ctrl+W", c_export, has_doc },
	{ "edit.undo", "Undo", "Ctrl+Z", c_undo, can_undo },
	{ "edit.redo", "Redo", "Shift+Ctrl+Z", c_redo, can_redo },
	{ "edit.cut", "Cut", "Ctrl+X", cmd_cut, cmd_can_cut },
	{ "edit.copy", "Copy", "Ctrl+C", cmd_copy, cmd_can_copy },
	{ "edit.copyMerged", "Copy Merged", "Shift+Ctrl+C", cmd_copy_merged, cmd_can_copy },
	{ "edit.paste", "Paste", "Ctrl+V", cmd_paste, cmd_can_paste },
	{ "edit.pasteInPlace", "Paste in Place", "Shift+Ctrl+V", cmd_paste_in_place, cmd_can_paste },
	{ "edit.fillForeground", "Fill with Foreground", "Alt+Backspace", c_fill_fg, layer_editable },
	{ "edit.fillBackground", "Fill with Background", "Ctrl+Backspace", c_fill_bg, layer_editable },
	{ "edit.clear", "Clear", "Delete", c_clear, layer_editable },
	{ "image.adjustments.invert", "Invert", "Ctrl+I", c_invert, layer_editable },
	{ "image.adjustments.desaturate", "Desaturate", "Shift+Ctrl+U", c_desaturate, layer_editable },
	{ "image.flipCanvasHorizontal", "Flip Canvas Horizontal", "", c_flip_h, has_doc },
	{ "image.flipCanvasVertical", "Flip Canvas Vertical", "", c_flip_v, has_doc },
	{ "layer.new", "New Layer", "Shift+Ctrl+N", c_layer_new, has_doc },
	{ "type.updateAllTextLayers", "Update All Text Layers", "", c_update_all_text, has_doc },
	{ "type.convertToParagraphText", "Convert to Paragraph Text", "", c_type_paragraph, has_doc },
	{ "type.convertToPointText", "Convert to Point Text", "", c_type_point, has_doc },
	{ "type.orientation.vertical", "Vertical", "", c_type_vertical, has_doc },
	{ "type.orientation.horizontal", "Horizontal", "", c_type_horizontal, has_doc },
	{ "type.createWorkPath", "Create Work Path", "", c_type_work_path, has_doc },
	{ "type.convertToShape", "Convert to Shape", "", c_type_to_shape, has_doc },
	{ "layer.duplicate", "Duplicate Layer", "Ctrl+J", c_layer_dup, has_doc },
	{ "layer.delete", "Delete Layer", "", c_layer_delete, many_layers },
	{ "layer.fromBackground", "Layer from Background", "", c_from_bg, active_is_bg },
	{ "layer.clippingMask", "Create/Release Clipping Mask", "Alt+Ctrl+G", c_layer_clip, not_bottom },
	{ "layer.bringForward", "Bring Forward", "Ctrl+]", c_layer_up, not_top },
	{ "layer.sendBackward", "Send Backward", "Ctrl+[", c_layer_down, not_bottom },
	{ "layer.mergeDown", "Merge Down", "Ctrl+E", c_merge_down, not_bottom },
	{ "layer.flatten", "Flatten Image", "", c_flatten, has_doc },
	{ "layer.adjustment.levels", "New Adjustment Layer: Levels", "", c_adj_levels, has_doc },
	{ "layer.adjustment.curves", "New Adjustment Layer: Curves", "", c_adj_curves, has_doc },
	{ "layer.adjustment.photoFilter", "New Adjustment Layer: Photo Filter", "", c_adj_photo_filter, has_doc },
	{ "layer.adjustment.channelMixer", "New Adjustment Layer: Channel Mixer", "", c_adj_channel_mixer, has_doc },
	{ "layer.adjustment.selectiveColor", "New Adjustment Layer: Selective Color", "", c_adj_selective_color, has_doc },
	{ "layer.adjustment.gradientMap", "New Adjustment Layer: Gradient Map", "", c_adj_gradient_map, has_doc },
	{ "layer.adjustment.brightnessContrast", "New Adjustment Layer: Brightness/Contrast", "", c_adj_bright_contrast, has_doc },
	{ "layer.adjustment.hueSaturation", "New Adjustment Layer: Hue/Saturation", "", c_adj_hue_sat, has_doc },
	{ "layer.adjustment.invert", "New Adjustment Layer: Invert", "", c_adj_invert, has_doc },
	{ "layer.adjustment.desaturate", "New Adjustment Layer: Desaturate", "", c_adj_desaturate, has_doc },
	{ "layer.adjustment.exposure", "New Adjustment Layer: Exposure", "", c_adj_exposure, has_doc },
	{ "layer.adjustment.vibrance", "New Adjustment Layer: Vibrance", "", c_adj_vibrance, has_doc },
	{ "layer.adjustment.colorBalance", "New Adjustment Layer: Color Balance", "", c_adj_color_balance, has_doc },
	{ "layer.adjustment.blackWhite", "New Adjustment Layer: Black & White", "", c_adj_black_white, has_doc },
	{ "layer.adjustment.posterize", "New Adjustment Layer: Posterize", "", c_adj_posterize, has_doc },
	{ "layer.adjustment.threshold", "New Adjustment Layer: Threshold", "", c_adj_threshold, has_doc },
	{ "layer.mask.revealAll", "Layer Mask: Reveal All", "", c_mask_reveal, can_add_mask },
	{ "layer.mask.hideAll", "Layer Mask: Hide All", "", c_mask_hide, can_add_mask },
	{ "layer.mask.delete", "Delete Layer Mask", "", c_mask_delete, active_has_mask },
	{ "layer.mask.apply", "Apply Layer Mask", "", c_mask_apply, can_apply_mask },
	{ "layer.mask.toggle", "Disable/Enable Layer Mask", "", c_mask_toggle, active_has_mask },
	{ "layer.style.clear", "Clear Layer Style", "", c_fx_clear, active_has_fx },
	{ "select.all", "All", "Ctrl+A", c_sel_all, has_doc },
	{ "select.deselect", "Deselect", "Ctrl+D", c_deselect, has_sel },
	{ "select.inverse", "Inverse", "Shift+Ctrl+I", c_inverse, has_doc },
	{ "color.swap", "Switch Foreground and Background Colors", "X", c_swap, always },
	{ "color.default", "Default Foreground and Background Colors", "D", c_default_colors, always },
};
const int COMMAND_COUNT = sizeof COMMANDS / sizeof COMMANDS[0];

extern const Command F1_COMMANDS[];
extern const int F1_COMMAND_COUNT;

const Command *cmd_find(const char *id) {
	for (int i = 0; i < COMMAND_COUNT; i++) if (strcmp(COMMANDS[i].id, id) == 0) return &COMMANDS[i];
	for (int i = 0; i < EXTRA_COMMAND_COUNT; i++) if (strcmp(EXTRA_COMMANDS[i].id, id) == 0) return &EXTRA_COMMANDS[i];
	for (int i = 0; i < F1_COMMAND_COUNT; i++) if (strcmp(F1_COMMANDS[i].id, id) == 0) return &F1_COMMANDS[i];
	return NULL;
}

bool cmd_enabled(Session *s, const char *id) {
	const Command *c = cmd_find(id);
	return c && (!c->enabled || c->enabled(s));
}

bool cmd_run(Session *s, const char *id) {
	cache_async_wait(&s->cache);
	if (id && strcmp(id, "edit.undo") != 0 && strcmp(id, "edit.redo") != 0) engine_xf_bake_wait(s);
	const Command *c = cmd_find(id);
	if (!c || (c->enabled && !c->enabled(s))) return false;
	if (s->dragging && s->drag_tool == TOOL_MOVE) return false; /* the moving layer is shown shifted until release */
	static ZoneSite sites[512];
	int idx = (c >= COMMANDS && c < COMMANDS + COMMAND_COUNT)
		? (int)(c - COMMANDS)
		: (c >= EXTRA_COMMANDS && c < EXTRA_COMMANDS + EXTRA_COMMAND_COUNT)
			? COMMAND_COUNT + (int)(c - EXTRA_COMMANDS)
			: COMMAND_COUNT + EXTRA_COMMAND_COUNT + (int)(c - F1_COMMANDS);
	ZoneSite *site = idx < 512 ? &sites[idx] : NULL;
	if (site && !site->name) { site->name = c->id; site->cat = CAT_CPU; }
	uint64_t t0 = site ? trace_zone_begin(site) : 0;
	if (c->enabled == layer_editable) session_auto_rasterize(s); /* Fill, Clear, Invert... on a Smart Object */
	c->run(s);
	session_auto_raster_settle(s, false); /* a command that refused takes the rasterize back */
	if (site) trace_zone_end(site, t0);
	trace_mark("command", CAT_UI, c->id);
	PC_COUNT(C_COMMANDS, 1);
	return true;
}

