/* Edit > Cut / Copy / Copy Merged / Paste / Paste in Place, through the platform clipboard. */
#define PC_MEM_TAG MEM_SCRATCH
#include "engine.h"
#include "psd_fx.h"
#include "plat.h"
#include "trace/trace.h"
#include <stdio.h>

/* The region a copy takes: the selection's bounds, the whole canvas for Copy Merged, or the
 * active layer's full content bounds (including pixels outside the canvas, as in Photoshop). */
static Rect copy_rect(Document *d, bool merged) {
	if (d->has_selection) return sel_bounds(d);
	if (merged) return doc_bounds(d);
	const Layer *al = doc_active(d);
	Rect cb = al ? surface_content_bounds(&al->pixels) : rect_make(0, 0, 0, 0);
	if (!rect_is_empty(cb)) return rect_make(cb.x0 + al->ox, cb.y0 + al->oy, cb.x1 + al->ox, cb.y1 + al->oy);
	return doc_bounds(d);
}

/* Straight RGBA8 of r from the active layer (or the composite), cut to the selection. */
static uint8_t *grab(Session *s, Rect r, bool merged) {
	Document *d = s->doc;
	const Layer *al = doc_active(d);
	int w = rect_w(r), h = rect_h(r);
	uint8_t *out = pc_alloc((size_t)w * h * 4, MEM_IO);
	float *buf = xmalloc((size_t)w * 4 * sizeof(float));
	float *sel = d->has_selection ? xmalloc((size_t)w * sizeof(float)) : NULL;
	for (int y = r.y0; y < r.y1; y++) {
		Rect row = rect_make(r.x0, y, r.x1, y + 1);
		if (merged) compose_region(d, row, buf);
		else surface_read_rgba_region(&al->pixels, rect_make(r.x0 - al->ox, y - al->oy, r.x1 - al->ox, y - al->oy + 1), buf);
		if (sel) surface_read_mask_region(&d->selection, row, sel);
		uint8_t *o = out + (size_t)(y - r.y0) * w * 4;
		for (int x = 0; x < w; x++) {
			float a = buf[x * 4 + 3] * (sel ? sel[x] : 1.0f);
			for (int c = 0; c < 3; c++) o[x * 4 + c] = (uint8_t)(fclamp(buf[x * 4 + c], 0, 1) * 255 + 0.5f);
			o[x * 4 + 3] = (uint8_t)(fclamp(a, 0, 1) * 255 + 0.5f);
		}
	}
	xfree(buf);
	xfree(sel);
	return out;
}

static bool copy_to_clipboard(Session *s, bool merged) {
	Rect r = copy_rect(s->doc, merged);
	if (rect_is_empty(r)) {
		snprintf(s->status, sizeof s->status, "Could not copy: the selected area is empty.");
		return false;
	}
	uint8_t *px = grab(s, r, merged);
	bool ok = plat_clipboard_set_image(rect_w(r), rect_h(r), px);
	xfree(px);
	if (!ok) {
		if (s->sv.message) s->sv.message(s->sv.app, "Copy", "Could not put the image on the clipboard.");
		return false;
	}
	s->clip_seq = plat_clipboard_sequence();
	s->clip_x = r.x0;
	s->clip_y = r.y0;
	const Layer *al = doc_active(s->doc);
	if (!merged && al && al->fx && al->fx->n > 0) {
		s->clip_layer_fx = *al->fx;
		s->has_clip_layer_fx = true;
		fx_pats_keep(s->doc, al->fx, s->clip_layer_fx_pats, &s->n_clip_layer_fx_pats);
	} else {
		s->has_clip_layer_fx = false;
		fx_pats_keep(NULL, NULL, s->clip_layer_fx_pats, &s->n_clip_layer_fx_pats);
	}
	snprintf(s->status, sizeof s->status, "Copied %d \xC3\x97 %d px%s", rect_w(r), rect_h(r), merged ? " (merged)" : "");
	return true;
}

bool cmd_can_copy(Session *s) { return s->doc && !s->dragging && (!s->doc->has_selection || !rect_is_empty(sel_bounds(s->doc))); }
bool cmd_can_cut(Session *s) { return cmd_can_copy(s) && doc_layer_can(s->doc, s->doc->active, LOCK_ACT_PAINT, false); }
bool cmd_can_paste(Session *s) { return !s->dragging && plat_clipboard_has_image(); }

void cmd_copy(Session *s) { copy_to_clipboard(s, false); }
void cmd_copy_merged(Session *s) { copy_to_clipboard(s, true); }

void cmd_cut(Session *s) {
	if (!copy_to_clipboard(s, false)) return;
	Layer *l = doc_active_mut(s->doc);
	session_invalidate(s, op_clear(s->doc, l, s->bg));
	history_push(s, "Cut");
}

/* A new layer above the active one holding the image with its top-left at (x, y).
 * If label is NULL, the caller is responsible for pushing the history step. */
static void paste_layer(Session *s, const uint8_t *px, int w, int h, int x, int y, const char *label) {
	Document *d = s->doc;
	Layer l;
	char name[96];
	doc_unique_layer_name(d, "Layer", name, sizeof name);
	layer_init(&l, d, name);
	Rect r = rect_xywh(x, y, w, h);
	float *row = xmalloc((size_t)imax(1, rect_w(r)) * 4 * sizeof(float));
	for (int yy = r.y0; yy < r.y1; yy++) {
		const uint8_t *src = px + ((size_t)(yy - y) * w + (r.x0 - x)) * 4;
		for (int k = 0; k < rect_w(r) * 4; k++) row[k] = src[k] * (1.0f / 255.0f);
		surface_write_rgba_region(&l.pixels, rect_make(r.x0, yy, r.x1, yy + 1), row);
	}
	xfree(row);
	surface_prune(&l.pixels);
	if (s->has_clip_layer_fx && s->clip_seq == plat_clipboard_sequence()) {
		fx_pats_give(d, s->clip_layer_fx_pats, s->n_clip_layer_fx_pats); /* from another document */
		layer_fx_assign(&l, &s->clip_layer_fx);
		if (l.fx->n > 0) l.fx_expanded = true;
		layer_rebuild_fx(d, &l);
	}
	d->active = doc_insert_above_active(d, &l);
	if (d->has_selection) { /* the pasted layer is what is selected now, as in Photoshop */
		sel_none(d);
		s->sel_changed = true;
	}
	Layer *ins = doc_active_mut(d);
	Rect inv = rect_isect((ins && ins->fx) ? rect_union(r, layer_fx_bounds(ins)) : r, doc_bounds(d));
	session_invalidate(s, inv);
	if (label) history_push(s, label);
	snprintf(s->status, sizeof s->status, "Pasted %d \xC3\x97 %d px as %s", w, h, name);
}

static void paste(Session *s, bool in_place) {
	PC_ZONE_BEGIN("edit.paste_image", CAT_CPU);
	int w = 0, h = 0;
	uint8_t *px = NULL;
	if (!plat_clipboard_get_image(&w, &h, &px)) {
		if (s->sv.message) s->sv.message(s->sv.app, "Paste", "The clipboard has no image this program can read.");
		PC_ZONE_END();
		return;
	}
	if (!s->doc) { /* nothing open: a new document the size of the image, as File > New from the clipboard */
		session_new_document(s, w, h, 0, "Clipboard");
		s->paste_cx = w / 2.0;
		s->paste_cy = h / 2.0;
	}
	Document *d = s->doc;
	int x, y;
	if ((in_place || !d->has_selection) && s->clip_seq == plat_clipboard_sequence()) {
		x = s->clip_x;
		y = s->clip_y;
	} else if (d->has_selection) {
		Rect b = sel_bounds(d);
		x = (b.x0 + b.x1 - w) / 2;
		y = (b.y0 + b.y1 - h) / 2;
	} else {
		x = (int)floor(s->paste_cx - w / 2.0);
		y = (int)floor(s->paste_cy - h / 2.0);
	}
	paste_layer(s, px, w, h, x, y, "Paste");
	pc_free(px);
	PC_ZONE_END();
}

void cmd_paste(Session *s) { paste(s, false); }
void cmd_paste_in_place(Session *s) { paste(s, true); }

static void paste_special_masked(Session *s, bool outside) {
	if (!s->doc || !s->doc->has_selection) { paste(s, false); return; }
	int w = 0, h = 0;
	uint8_t *px = NULL;
	if (!plat_clipboard_get_image(&w, &h, &px)) return;
	Document *d = s->doc;
	Surface sm;
	surface_clone(&sm, &d->selection);
	Rect b = sel_bounds(d);
	int x = (b.x0 + b.x1 - w) / 2, y = (b.y0 + b.y1 - h) / 2;
	paste_layer(s, px, w, h, x, y, NULL);
	pc_free(px);
	Layer *l = doc_active_mut(d);
	if (outside) {
		float *buf = xmalloc((size_t)d->w * TILE_SIZE * sizeof(float));
		for (int y0 = 0; y0 < d->h; y0 += TILE_SIZE) {
			Rect band = rect_make(0, y0, d->w, imin(d->h, y0 + TILE_SIZE));
			size_t bn = (size_t)rect_w(band) * rect_h(band);
			surface_read_mask_region(&sm, band, buf);
			for (size_t i = 0; i < bn; i++) buf[i] = 1.0f - buf[i];
			surface_write_mask_region(&l->mask, band, buf);
		}
		xfree(buf);
	} else {
		surface_assign(&l->mask, &sm);
	}
	surface_free(&sm);
	l->has_mask = true;
	l->mask_enabled = true;
	session_invalidate(s, doc_bounds(d));
	history_push(s, outside ? "Paste Outside" : "Paste Into");
}

void cmd_paste_into(Session *s) { paste_special_masked(s, false); }
void cmd_paste_outside(Session *s) { paste_special_masked(s, true); }
