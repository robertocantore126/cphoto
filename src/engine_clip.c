/* Edit > Cut / Copy / Copy Merged / Paste / Paste in Place, through the platform clipboard. */
#define PC_MEM_TAG MEM_SCRATCH
#include "engine.h"
#include "engine_fx_later.h"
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
static uint8_t *grab(const Document *d, Rect r, bool merged) {
	const Layer *al = doc_active(d);
	int w = rect_w(r), h = rect_h(r);
	/* A document-sized copy: out of memory refuses the copy, it never ends the app. */
	uint8_t *out = pc_try_alloc((size_t)w * h * 4, MEM_IO);
	float *buf = xmalloc_try((size_t)w * 4 * sizeof(float));
	float *sel = d->has_selection ? xmalloc_try((size_t)w * sizeof(float)) : NULL;
	if (!out || !buf || (d->has_selection && !sel)) {
		pc_free(out);
		xfree(buf);
		xfree(sel);
		return NULL;
	}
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

typedef struct { Document *doc; Rect r; bool merged; } ClipPicture; /* doc: a snapshot nobody changes */
enum { CLIP_NOW = 256 * 256 };

static uint8_t *picture_make(void *vp) { const ClipPicture *p = vp; return grab(p->doc, p->r, p->merged); }
static void picture_drop(void *vp) { ClipPicture *p = vp; doc_free(p->doc); xfree(p); }

/* r on the clipboard: a small picture at once, a larger one when a program asks for it. */
static bool put_picture(Session *s, Rect r, bool merged) {
	if (merged) session_fx_settle_visible(s);
	int w = rect_w(r), h = rect_h(r);
	if ((int64_t)w * h > CLIP_NOW) {
		ClipPicture *p = xmalloc(sizeof *p);
		*p = (ClipPicture){ doc_clone(s->doc), r, merged };
		return plat_clipboard_offer_image(w, h, picture_make, p, picture_drop);
	}
	uint8_t *px = grab(s->doc, r, merged);
	bool ok = px && plat_clipboard_set_image(w, h, px);
	pc_free(px);
	return ok;
}

static void clip_layers_clear(Session *s) {
	if (!s || !s->clip_layers) return;
	for (int i = 0; i < s->clip_nlayers; i++) layer_free(&s->clip_layers[i]);
	xfree(s->clip_layers);
	s->clip_layers = NULL;
	s->clip_nlayers = 0;
}

static int find_paste_slot(const Document *d, uint64_t *out_pid) {
	int ins_base = d->active + 1;
	uint64_t pid = d->layers[d->active]->parent_id;
	while (pid != 0) {
		int pg = doc_find_layer_by_id(d, pid);
		if (pg < 0 || doc_layer_can(d, pg, LOCK_ACT_STYLE, false)) break;
		ins_base = pg + 1;
		pid = d->layers[pg]->parent_id;
	}
	*out_pid = pid;
	return ins_base;
}

static bool insert_cloned_layers(Session *s, const Layer *src, int n, bool rename_top, const char *hist_label) {
	if (!s || !s->doc || !src || n <= 0) return false;
	Document *d = s->doc;
	uint64_t out_pid = 0;
	int ins_base = find_paste_slot(d, &out_pid);
	uint64_t *old_ids = xmalloc((size_t)n * sizeof(uint64_t));
	uint64_t *new_ids = xmalloc((size_t)n * sizeof(uint64_t));
	bool *is_top = xcalloc((size_t)n, 1);
	for (int k = 0; k < n; k++) {
		old_ids[k] = src[k].id;
		new_ids[k] = next_id();
	}
	for (int k = 0; k < d->nlayers; k++)
		if (d->layers[k]->selected) doc_layer_meta_mut(d, k)->selected = false;
	int top_sel = ins_base;
	for (int k = 0; k < n; k++) {
		Layer cp;
		layer_clone(&cp, &src[k]);
		cp.id = new_ids[k];
		cp.is_background = false;
		memset(&cp.locks, 0, sizeof cp.locks);
		bool remapped = false;
		for (int m = 0; m < n; m++)
			if (cp.parent_id == old_ids[m]) { cp.parent_id = new_ids[m]; remapped = true; break; }
		if (!remapped) {
			cp.parent_id = out_pid;
			is_top[k] = true;
			if (rename_top) snprintf(cp.name, sizeof cp.name, "%.85s copy", src[k].name);
		}
		cp.selected = is_top[k];
		doc_insert_layer(d, ins_base + k, &cp);
		if (is_top[k]) top_sel = ins_base + k;
	}
	d->active = top_sel;
	d->multi_owner = d->layers[top_sel]->id;
	if (d->has_selection) { sel_none(d); s->sel_changed = true; }
	for (int k = ins_base; k < ins_base + n; k++) {
		Layer *ml = doc_layer_mut(d, k);
		if (ml->fx && ml->fx->on && ml->fx->n > 0) layer_rebuild_fx(d, ml);
		session_invalidate_layer(s, ml);
	}
	session_refresh_ancestor_group_fx(s, out_pid);
	xfree(is_top);
	xfree(new_ids);
	xfree(old_ids);
	if (hist_label) history_push(s, hist_label);
	return true;
}

bool layer_duplicate_selected(Session *s) {
	if (!s || !s->doc) return false;
	Document *d = s->doc;
	int n = 0;
	for (int k = 0; k < d->nlayers; k++) if (layer_in_move_set(d, k)) n++;
	if (n <= 0) return false;
	Layer *tmp = xcalloc((size_t)n, sizeof *tmp);
	int j = 0;
	for (int k = 0; k < d->nlayers; k++)
		if (layer_in_move_set(d, k)) layer_clone(&tmp[j++], d->layers[k]);
	bool ok = insert_cloned_layers(s, tmp, n, true, "Duplicate Layers");
	for (int k = 0; k < n; k++) layer_free(&tmp[k]);
	xfree(tmp);
	return ok;
}

static bool copy_layers_to_clipboard(Session *s) {
	Document *d = s->doc;
	int n = 0;
	for (int k = 0; k < d->nlayers; k++) if (layer_in_move_set(d, k)) n++;
	if (n <= 0) return false;
	clip_layers_clear(s);
	s->clip_layers = xcalloc((size_t)n, sizeof *s->clip_layers);
	int j = 0;
	Rect r = rect_make(0, 0, 0, 0);
	for (int k = 0; k < d->nlayers; k++) {
		if (!layer_in_move_set(d, k)) continue;
		const Layer *ml = d->layers[k];
		layer_clone(&s->clip_layers[j++], ml);
		if (ml->kind != LAYER_GROUP) {
			Rect cb = surface_content_bounds(&ml->pixels);
			if (!rect_is_empty(cb)) r = rect_union(r, rect_make(cb.x0 + ml->ox, cb.y0 + ml->oy, cb.x1 + ml->ox, cb.y1 + ml->oy));
		}
	}
	s->clip_nlayers = n;
	r = rect_isect(r, doc_bounds(d));
	bool no_image = false; /* the layers are copied, the picture for other programs is not */
	if (!rect_is_empty(r)) {
		no_image = !put_picture(s, r, true);
		s->clip_x = r.x0; s->clip_y = r.y0;
	}
	s->clip_seq = plat_clipboard_sequence();
	s->has_clip_layer_fx = false;
	const Layer *al = doc_active(d);
	if (no_image)
		snprintf(s->status, sizeof s->status, "Copied %d layer%s for cphoto only: no image for other programs", n, n == 1 ? "" : "s");
	else if (al && al->kind == LAYER_GROUP && layer_selected_count(d) <= 1)
		snprintf(s->status, sizeof s->status, "Copied group \"%s\" (%d layers)", al->name, n);
	else
		snprintf(s->status, sizeof s->status, "Copied %d layer%s", n, n == 1 ? "" : "s");
	return true;
}

static bool copy_to_clipboard(Session *s, bool merged) {
	if (!merged && !s->doc->has_selection) return copy_layers_to_clipboard(s);
	clip_layers_clear(s);
	const Layer *al = doc_active(s->doc);
	bool eff_merged = merged || (al && al->kind == LAYER_GROUP);
	Rect r = copy_rect(s->doc, eff_merged);
	if (rect_is_empty(r)) {
		snprintf(s->status, sizeof s->status, "Could not copy: the selected area is empty.");
		return false;
	}
	bool ok = put_picture(s, r, eff_merged);
	if (!ok) {
		if (s->sv.message) s->sv.message(s->sv.app, "Copy", "Could not put the image on the clipboard.");
		return false;
	}
	s->clip_seq = plat_clipboard_sequence();
	s->clip_x = r.x0;
	s->clip_y = r.y0;
	if (!eff_merged && al && al->fx && al->fx->n > 0) {
		s->clip_layer_fx = *al->fx;
		s->has_clip_layer_fx = true;
		fx_pats_keep(s->doc, al->fx, s->clip_layer_fx_pats, &s->n_clip_layer_fx_pats);
	} else {
		s->has_clip_layer_fx = false;
		fx_pats_keep(NULL, NULL, s->clip_layer_fx_pats, &s->n_clip_layer_fx_pats);
	}
	snprintf(s->status, sizeof s->status, "Copied %d \xC3\x97 %d px%s", rect_w(r), rect_h(r), eff_merged ? " (merged)" : "");
	return true;
}

bool cmd_can_copy(Session *s) { return s->doc && !s->dragging && (!s->doc->has_selection || !rect_is_empty(sel_bounds(s->doc))); }
bool cmd_can_cut(Session *s) {
	if (!cmd_can_copy(s)) return false;
	const Layer *al = doc_active(s->doc);
	if (!s->doc->has_selection && (layer_selected_count(s->doc) > 1 || (al && al->kind == LAYER_GROUP)))
		return s->doc->nlayers > 1 && doc_layer_can(s->doc, s->doc->active, LOCK_ACT_DELETE, false);
	return doc_layer_can(s->doc, s->doc->active, LOCK_ACT_PAINT, false);
}
bool cmd_can_paste(Session *s) {
	if (s->dragging) return false;
	if (s->doc && s->clip_nlayers > 0 && s->clip_seq == plat_clipboard_sequence()) return true;
	return plat_clipboard_has_image();
}

void cmd_copy(Session *s) { copy_to_clipboard(s, false); }
void cmd_copy_merged(Session *s) { copy_to_clipboard(s, true); }

void cmd_cut(Session *s) {
	if (!copy_to_clipboard(s, false)) return;
	Document *d = s->doc;
	const Layer *al = doc_active(d);
	if (!d->has_selection && (layer_selected_count(d) > 1 || (al && al->kind == LAYER_GROUP))) {
		if (d->nlayers <= 1) return;
		if (layer_selected_count(d) > 1) layer_delete_selected(s);
		else layer_group_delete(s, d->active);
		return;
	}
	Layer *l = doc_active_mut(d);
	session_invalidate(s, op_clear(d, l, s->bg));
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
	if (l.pixels.fmt.mode == MODE_RGB && l.pixels.fmt.sample == SAMPLE_U8 && l.pixels.fmt.alpha && w > 0 && h > 0) {
		int tx0 = floor_div(r.x0, TILE_SIZE), ty0 = floor_div(r.y0, TILE_SIZE);
		int tx1 = floor_div(r.x1 - 1, TILE_SIZE), ty1 = floor_div(r.y1 - 1, TILE_SIZE);
		for (int ty = ty0; ty <= ty1; ty++) {
			for (int tx = tx0; tx <= tx1; tx++) {
				Rect tr = rect_isect(tile_rect(tx, ty), r);
				if (rect_is_empty(tr)) continue;
				int rw = rect_w(tr);
				bool any = false;
				for (int yy = tr.y0; yy < tr.y1 && !any; yy++) {
					const uint8_t *sp = px + ((size_t)(yy - y) * w + (tr.x0 - x)) * 4;
					for (int xx = 0; xx < rw; xx++) if (sp[xx * 4 + 3]) { any = true; break; }
				}
				if (!any) continue;
				Tile *tt = surface_tile_mut(&l.pixels, tx, ty);
				uint8_t *dst = tile_pin_mut(tt);
				for (int yy = tr.y0; yy < tr.y1; yy++) {
					const uint8_t *sp = px + ((size_t)(yy - y) * w + (tr.x0 - x)) * 4;
					uint8_t *dp = dst + ((size_t)(yy & 255) * TILE_SIZE + (tr.x0 & 255)) * 4;
					memcpy(dp, sp, (size_t)rw * 4);
				}
				tile_unpin_mut(tt);
			}
		}
	} else {
		float *row = xmalloc((size_t)imax(1, rect_w(r)) * 4 * sizeof(float));
		for (int yy = r.y0; yy < r.y1; yy++) {
			const uint8_t *src = px + ((size_t)(yy - y) * w + (r.x0 - x)) * 4;
			for (int k = 0; k < rect_w(r) * 4; k++) row[k] = src[k] * (1.0f / 255.0f);
			surface_write_rgba_region(&l.pixels, rect_make(r.x0, yy, r.x1, yy + 1), row);
		}
		xfree(row);
		surface_prune(&l.pixels);
	}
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
	if (s->doc && s->clip_nlayers > 0 && s->clip_seq == plat_clipboard_sequence()) {
		if (insert_cloned_layers(s, s->clip_layers, s->clip_nlayers, true, "Paste")) {
			snprintf(s->status, sizeof s->status, "Pasted %d layer%s", s->clip_nlayers, s->clip_nlayers == 1 ? "" : "s");
			PC_ZONE_END();
			return;
		}
	}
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
