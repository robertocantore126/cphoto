#define PC_MEM_TAG MEM_DOC
#include "engine_media.h"
#include "engine_smart.h"
#include "engine_fx_later.h"
#include "engine_move_commit.h"
#include "engine_defer.h"
#include "raster_defer.h"
#include "doc_recipe.h"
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
	[TOOL_SHAPE_FLOWER] = { "Flower Tool", "shape-flower", "U" },
	[TOOL_SHAPE_RING] = { "Ring Tool", "shape-ring", "U" },
	[TOOL_SHAPE_SPIRAL] = { "Spiral Tool", "shape-spiral", "U" },
	[TOOL_SHAPE_WAVE] = { "Wave Tool", "shape-wave", "U" },
	[TOOL_MEDIA] = { "Paint Brush Tool", "brush", "" },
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
	engine_media_init(s);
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
	defer_fill_stop();
	doc_lazy_prefetch_wait();
	session_save_finish(s);
	tool_cancel(s);
	engine_transform_chain_drop(s);
	history_clear(s);
	doc_reclaim_wait();
	s->fade_eligible = s->fade_arm = false;
	surface_free(&s->fade_orig);
	if (s->doc) {
		doc_free(s->doc);
		cache_free(&s->cache);
		smart_stages_clear();     /* they belong to the closed document's Smart Objects */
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
	session_save_finish(s); /* it may be writing this very file */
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

/* Bytes a history state holds that the state after it does not share: what dropping it frees.
 * Layers and tiles are copy-on-write, so an unchanged layer is the same Layer* and an untouched
 * tile the same Tile*; only the tiles a later edit replaced count (a stroke costs its few tiles,
 * not the whole layer). */
static int64_t surface_delta_bytes(const Surface *a, const Surface *b) {
	int64_t n = 0, tb = (int64_t)surface_tile_bytes(a);
	for (int k = 0; k < a->cap; k++) {
		Tile *t = a->slots[k].t;
		if (t && !tile_is_deferred(t) && (!b || surface_tile_get(b, a->slots[k].x, a->slots[k].y) != t)) n += tb;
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

enum { DELTA_AT_ONCE = 256 };
typedef struct { const Document *older, *newer; volatile int64_t bytes; } DeltaJob;
static void delta_layers(void *ctx, int part) {
	DeltaJob *j = ctx;
	const Document *older = j->older, *newer = j->newer;
	int64_t b = 0;
	for (int i = part * DELTA_AT_ONCE; i < imin(older->nlayers, (part + 1) * DELTA_AT_ONCE); i++) {
		const Layer *l = older->layers[i];
		const Layer *m = newer ? history_find_layer(newer, i, l->id) : NULL;
		if (m == l) continue;
		b += surface_delta_bytes(&l->pixels, m ? &m->pixels : NULL);
		if (l->has_mask) b += surface_delta_bytes(&l->mask, (m && m->has_mask) ? &m->mask : NULL);
		b += smart_delta_bytes(l->smart, m ? m->smart : NULL);
		b += fx_stack_delta_bytes(l->fx_stack, m ? m->fx_stack : NULL);
	}
	plat_add64(&j->bytes, b);
}

static int64_t history_delta_bytes(const Document *older, const Document *newer) {
	if (!older) return 0;
	DeltaJob j = { older, newer, 0 };
	par_for((older->nlayers + DELTA_AT_ONCE - 1) / DELTA_AT_ONCE, delta_layers, &j);
	int64_t b = j.bytes;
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
	session_fx_later_kick();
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
	s->modified = s->saving || pos != s->saved_pos;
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
	session_fx_later_kick();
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
	case TOOL_MEDIA: return &s->media_brush[s->media];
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

