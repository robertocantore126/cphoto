/* Right-click in the Paint mode: the closed shape under the pointer, filled or selected (ops_area.c finds it). */
#define PC_MEM_TAG MEM_DOC
#include "engine_media.h"
#include <math.h>
#include <string.h>

/* A pixel line is hard and must be whole; a pencil's is soft, with paper showing through it. */
static const AreaOptions PIXEL_LINE = { 24, 0, false }, PENCIL_LINE = { 36, 4, true };

static bool find(Session *s, int x, int y, bool pencil, Surface *mask, Rect *r) {
	AreaFound f = op_closed_area(s->doc, doc_active(s->doc), x, y, pencil ? &PENCIL_LINE : &PIXEL_LINE, mask, r);
	if (f == AREA_OPEN) session_status(s, "This shape is not closed: its outline has a gap", NULL);
	if (f == AREA_TOO_BIG) session_status(s, "This shape is too large to find: use the Magic Wand", NULL);
	return f == AREA_CLOSED;
}

/* fg over the layer where mask is, through the selection and Lock Transparency. */
static void lay_color(Session *s, Layer *l, const Surface *mask, Rect all) {
	const Document *d = s->doc;
	bool locked = doc_layer_alpha_locked(d, d->active);
	size_t n = (size_t)TILE_SIZE * TILE_SIZE;
	float *px = xmalloc(n * 6 * sizeof(float)), *k = px + n * 4, *sel = k + n;
	for (int ty = tile_of(all.y0); ty <= tile_of(all.y1 - 1); ty++) for (int tx = tile_of(all.x0); tx <= tile_of(all.x1 - 1); tx++) {
		Rect r = rect_isect(tile_rect(tx, ty), all);
		int m = rect_w(r) * rect_h(r);
		surface_read_mask_region(mask, r, k);
		if (d->has_selection) surface_read_mask_region(&d->selection, r, sel);
		surface_read_rgba_region(&l->pixels, r, px);
		bool any = false;
		for (int i = 0; i < m; i++) {
			float a = d->has_selection ? k[i] * sel[i] : k[i], *p = px + (size_t)i * 4;
			if (a <= 0 || (locked && p[3] <= 0)) continue;
			any = true;
			float out = locked ? p[3] : a + p[3] * (1 - a), had = locked ? 1 - a : p[3] * (1 - a) / out;
			for (int c = 0; c < 3; c++) p[c] = p[c] * had + s->fg[c] * (1 - had);
			p[3] = out;
		}
		if (any) surface_write_rgba_region(&l->pixels, r, px);
	}
	xfree(px);
}

bool session_area_fill(Session *s, double x, double y, bool pencil) {
	if (!s->doc || s->dragging) return false;
	Surface mask;
	Rect r;
	if (!find(s, (int)floor(x), (int)floor(y), pencil, &mask, &r)) return false;
	bool ok = session_can_edit_pixels(s, "fill");
	Layer *l = ok ? doc_active_mut(s->doc) : NULL;
	if (ok && session_paints_mask(s, l)) {
		session_status(s, "Fill colors the layer, not its mask: click the layer's picture first", NULL);
		ok = false;
	}
	if (ok) {
		engine_bake_offset(s->doc, l);
		lay_color(s, l, &mask, r);
		session_invalidate(s, r);
		session_refresh_layer_fx(s, l);
		history_push(s, "Fill Shape");
	}
	surface_free(&mask);
	return ok;
}

static void mask_fn(void *ctx, Rect r, float *out) { surface_read_mask_region(ctx, r, out); }

bool session_area_select(Session *s, double x, double y, SelOp op) {
	if (!s->doc || s->dragging) return false;
	Surface mask;
	Rect r;
	if (!find(s, (int)floor(x), (int)floor(y), true, &mask, &r)) return false;
	Surface *sel = &s->doc->selection;
	if (op == SEL_NEW && !memcmp(&sel->fmt, &mask.fmt, sizeof mask.fmt)) { /* its tiles as they are */
		surface_free(sel);
		*sel = mask;
		s->doc->has_selection = true;
	} else {
		sel_apply_shape(s->doc, r, mask_fn, &mask, op);
		surface_free(&mask);
	}
	sel_push_if_changed(s, "Select Shape");
	return true;
}
