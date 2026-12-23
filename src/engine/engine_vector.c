/* Engine operations for Type (TO7), Shapes (TO8), and Pen/Paths (TO9). */
#define PC_MEM_TAG MEM_DOC
#include "engine.h"
#include "doc_text.h"
#include "ops_vector.h"
#include "psd_fx.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static void format_text_layer_name(const TextData *td, char *out, size_t cap) {
	if (!td || !td->text || !td->text[0]) { snprintf(out, cap, "Text Layer"); return; }
	size_t j = 0;
	for (size_t i = 0; td->text[i] && j + 1 < cap && j < 48; i++) {
		char c = td->text[i];
		if (c == '\r' || c == '\n' || c == '\t') c = ' ';
		out[j++] = c;
	}
	out[j] = 0;
}

static bool bytes_zero(const uint8_t *p, size_t n) {
	const uint64_t *q = (const uint64_t *)p;
	for (size_t i = 0; i < n / 8; i++) if (q[i]) return false;
	return true;
}

/* Writes an 8-bit straight RGBA render into an RGBA8 layer one tile at a time and touches only
 * the tiles whose bytes differ: a keystroke changes a few lines, so the rest stay shared with
 * history and need no recompose. Tiles the render no longer covers are dropped. Returns the
 * changed area. (A full clear + float write cost ~48 ms per keystroke on a 200-line note.) */
static Rect write_text_tiles(Surface *sf, const uint8_t *rgba, int w, int h, int rx, int ry) {
	Rect nr = (rgba && w > 0 && h > 0) ? rect_xywh(rx, ry, w, h) : rect_make(0, 0, 0, 0);
	Rect changed = rect_make(0, 0, 0, 0);
	int ndrop = 0;
	int (*drop)[2] = xmalloc(sizeof(int[2]) * (size_t)(sf->count + 1));
	for (int i = 0; i < sf->cap; i++) {
		if (!sf->slots[i].t) continue;
		if (rect_is_empty(rect_isect(tile_rect(sf->slots[i].x, sf->slots[i].y), nr))) {
			drop[ndrop][0] = sf->slots[i].x;
			drop[ndrop][1] = sf->slots[i].y;
			ndrop++;
		}
	}
	for (int i = 0; i < ndrop; i++) {
		surface_drop_tile(sf, drop[i][0], drop[i][1]);
		changed = rect_union(changed, tile_rect(drop[i][0], drop[i][1]));
	}
	xfree(drop);
	if (rect_is_empty(nr)) return changed;
	const size_t tb = (size_t)TILE_SIZE * TILE_SIZE * 4;
	uint8_t *buf = xmalloc(tb);
	for (int ty = tile_of(nr.y0); ty <= tile_of(nr.y1 - 1); ty++) {
		for (int tx = tile_of(nr.x0); tx <= tile_of(nr.x1 - 1); tx++) {
			Rect tr = tile_rect(tx, ty), ir = rect_isect(tr, nr);
			memset(buf, 0, tb);
			for (int y = ir.y0; y < ir.y1; y++)
				memcpy(buf + ((size_t)(y - tr.y0) * TILE_SIZE + (size_t)(ir.x0 - tr.x0)) * 4,
					rgba + ((size_t)(y - ry) * (size_t)w + (size_t)(ir.x0 - rx)) * 4, (size_t)rect_w(ir) * 4);
			bool empty = bytes_zero(buf, tb);
			Tile *old = surface_tile_get(sf, tx, ty);
			if (!old) {
				if (empty) continue;
			} else {
				const uint8_t *p = tile_pin(old);
				bool same = memcmp(p, buf, tb) == 0;
				tile_unpin(old);
				if (same) continue;
				if (empty) {
					surface_drop_tile(sf, tx, ty);
					changed = rect_union(changed, tr);
					continue;
				}
			}
			Tile *t = surface_tile_mut(sf, tx, ty);
			uint8_t *p = tile_pin_mut(t);
			memcpy(p, buf, tb);
			tile_unpin_mut(t);
			changed = rect_union(changed, tr);
		}
	}
	xfree(buf);
	return changed;
}

void text_translate(TextData *td, double dx, double dy) {
	if (!td || (dx == 0.0 && dy == 0.0)) return;
	if (!td->has_persp) {
		td->x += dx;
		td->y += dy;
		return;
	}
	for (int c = 0; c < 3; c++) {
		td->persp[c] += dx * td->persp[6 + c];
		td->persp[3 + c] += dy * td->persp[6 + c];
	}
}

void text_apply_homography(TextData *td, const Homography *h) {
	if (!td || !h) return;
	double w = fabs(h->m[8]) > 1e-12 ? h->m[8] : 1.0;
	bool affine = fabs(h->m[6] / w) < 1e-6 && fabs(h->m[7] / w) < 1e-6;
	if (affine && !td->has_persp) {
		double h00 = h->m[0] / w, h01 = h->m[1] / w, tx = h->m[2] / w;
		double h10 = h->m[3] / w, h11 = h->m[4] / w, ty = h->m[5] / w;
		double nx = h00 * td->x + h01 * td->y + tx;
		double ny = h10 * td->x + h11 * td->y + ty;
		double a = td->mat[0], b = td->mat[1], c = td->mat[2], d2 = td->mat[3];
		td->x = nx; td->y = ny;
		td->mat[0] = h00 * a + h01 * b;
		td->mat[1] = h10 * a + h11 * b;
		td->mat[2] = h00 * c + h01 * d2;
		td->mat[3] = h10 * c + h11 * d2;
		return;
	}
	Homography cur;
	memcpy(cur.m, td->persp, sizeof cur.m);
	Homography nxt = homography_mul(h, &cur);
	double nw = fabs(nxt.m[8]) > 1e-12 ? nxt.m[8] : 1.0;
	for (int i = 0; i < 9; i++) td->persp[i] = nxt.m[i] / nw;
	td->has_persp = true;
}

/* Warp Text: the rasterised glyphs go through the style's Bezier patch over their bitmap's box
 * (ops_warp_style.c, PhotoCraft geom/warp.rs), so the text stays editable and the warp runs
 * again on every rebuild. warp_style is the WarpKind itself (0 = none, 1 = Arc ... as the
 * dialog lists them). Each output pixel is inverted through the patch and sampled bilinearly
 * (premultiplied). */
static void warp_text_bitmap(const TextData *td, uint8_t **rgba, int *w, int *h, int *rx, int *ry) {
	if (!rgba || !*rgba || td->warp_style <= 0 || *w <= 0 || *h <= 0) return;
	StyleWarp sw;
	if (!style_warp_init(&sw, (WarpKind)td->warp_style, td->warp_bend, td->warp_h, td->warp_v, false /* the dialog has no orientation: Horizontal */,
		0.0, 0.0, (double)*w, (double)*h)) return;
	double bx0, by0, bx1, by1;
	style_warp_bounds(&sw, &bx0, &by0, &bx1, &by1);
	int ox = (int)floor(bx0) - 1, oy = (int)floor(by0) - 1;
	int DW = (int)ceil(bx1) + 1 - ox, DH = (int)ceil(by1) + 1 - oy;
	if (DW <= 0 || DH <= 0 || (int64_t)DW * DH > (int64_t)1 << 28) return;
	const int W = *w, H = *h;
	const uint8_t *src = *rgba;
	uint8_t *dst = xcalloc((size_t)DW * (size_t)DH, 4);
	for (int y = 0; y < DH; y++) {
		double uv[3] = { 0, 0, 0 };
		for (int x = 0; x < DW; x++) {
			double sx, sy;
			if (!style_warp_invert(&sw, ox + x + 0.5, oy + y + 0.5, &sx, &sy, uv)) continue;
			sx -= 0.5; sy -= 0.5;
			int sx0 = (int)floor(sx), sy0 = (int)floor(sy);
			float fx = (float)(sx - sx0), fy = (float)(sy - sy0);
			float acc[4] = { 0, 0, 0, 0 };
			for (int dy = 0; dy <= 1; dy++) {
				int yy = sy0 + dy;
				if (yy < 0 || yy >= H) continue;
				for (int dx = 0; dx <= 1; dx++) {
					int xx = sx0 + dx;
					if (xx < 0 || xx >= W) continue;
					float wt = (dx ? fx : 1.0f - fx) * (dy ? fy : 1.0f - fy);
					const uint8_t *p = src + ((size_t)yy * (size_t)W + (size_t)xx) * 4;
					float a = (float)p[3] / 255.0f;
					acc[0] += (float)p[0] * a * wt; acc[1] += (float)p[1] * a * wt;
					acc[2] += (float)p[2] * a * wt; acc[3] += a * wt;
				}
			}
			uint8_t *d = dst + ((size_t)y * (size_t)DW + (size_t)x) * 4;
			if (acc[3] > 1e-6f) {
				d[0] = (uint8_t)iclamp((int)lroundf(acc[0] / acc[3]), 0, 255);
				d[1] = (uint8_t)iclamp((int)lroundf(acc[1] / acc[3]), 0, 255);
				d[2] = (uint8_t)iclamp((int)lroundf(acc[2] / acc[3]), 0, 255);
			}
			d[3] = (uint8_t)iclamp((int)lroundf(acc[3] * 255.0f), 0, 255);
		}
	}
	xfree(*rgba);
	*rgba = dst; *w = DW; *h = DH; *rx += ox; *ry += oy;
}

/* The glyphs as a bitmap (empty for no text). UI thread only: Direct2D's factory is single threaded. */
void layer_text_draw(Session *s, const TextData *td, TextBitmap *out) {
	memset(out, 0, sizeof *out);
	if (!s->sv.rasterize_text || !td->text || !td->text[0]) return;
	float dpi = s->doc->dpi > 0.0f ? s->doc->dpi : 72.0f;
	if (s->sv.rasterize_text(s->sv.app, td, dpi, &out->rgba, &out->w, &out->h, &out->x, &out->y) && out->w > 0 && out->h > 0) return;
	xfree(out->rgba);
	memset(out, 0, sizeof *out);
}

/* The bitmap into the layer's pixels, through its Warp Text and perspective; takes the bitmap.
 * Returns the area whose pixels changed. Any thread. */
Rect layer_text_write(Layer *l, TextBitmap *tb) {
	uint8_t *rgba = tb->rgba;
	int w = tb->w, h = tb->h, rx = tb->x, ry = tb->y;
	warp_text_bitmap(l->text, &rgba, &w, &h, &rx, &ry);
	Surface *sf = &l->pixels;
	bool fast = sf->fmt.mode == MODE_RGB && sf->fmt.sample == SAMPLE_U8 && sf->fmt.alpha && bytes_zero(sf->defbytes, 8);
	Rect changed;
	if (l->text->has_persp) {
		changed = layer_tile_bounds(l);
		surface_clear(sf);
		if (rgba) {
			Surface tmp;
			surface_init(&tmp, sf->fmt, NULL);
			if (fast) write_text_tiles(&tmp, rgba, w, h, rx, ry);
			else {
				float *fpx = xmalloc((size_t)w * h * 4 * sizeof(float));
				for (size_t i = 0; i < (size_t)w * h * 4; i++) fpx[i] = rgba[i] / 255.0f;
				surface_write_rgba_region(&tmp, rect_xywh(rx, ry, w, h), fpx);
				xfree(fpx);
			}
			Homography ph;
			memcpy(ph.m, l->text->persp, sizeof ph.m);
			Surface warped;
			op_warp_surface(&warped, &tmp, rect_xywh(rx, ry, w, h), &ph, INTERP_BICUBIC);
			surface_free(&tmp);
			surface_prune(&warped);
			surface_free(sf);
			*sf = warped;
		}
		changed = rect_union(changed, layer_tile_bounds(l));
	} else if (fast) {
		changed = write_text_tiles(sf, rgba, w, h, rx, ry);
	} else {
		changed = layer_tile_bounds(l);
		surface_clear(sf);
		if (rgba) {
			float *fpx = xmalloc((size_t)w * h * 4 * sizeof(float));
			for (size_t i = 0; i < (size_t)w * h * 4; i++) fpx[i] = rgba[i] / 255.0f;
			surface_write_rgba_region(sf, rect_xywh(rx, ry, w, h), fpx);
			xfree(fpx);
		}
		surface_prune(sf);
		changed = rect_union(changed, layer_tile_bounds(l));
	}
	xfree(rgba);
	memset(tb, 0, sizeof *tb);
	return changed;
}

Rect layer_text_rebuild(Session *s, Layer *l) {
	if (!s || !s->doc || !l || l->kind != LAYER_TEXT || !l->text) return rect_make(0, 0, 0, 0);
	TextBitmap tb;
	layer_text_draw(s, l->text, &tb);
	Rect changed = layer_text_write(l, &tb);
	session_refresh_layer_fx(s, l);
	return changed;
}

static uint64_t insert_text_layer(Session *s, const TextData *td, bool push_hist) {
	if (!s || !s->doc || !td) return 0;
	Document *d = s->doc;
	Layer l;
	char nm[96];
	format_text_layer_name(td, nm, sizeof nm);
	layer_init(&l, d, nm);
	l.kind = LAYER_TEXT;
	TextData *nt = layer_text_mut(&l);
	text_data_copy(nt, td);
	layer_text_rebuild(s, &l);
	d->active = doc_insert_above_active(d, &l);
	uint64_t id = d->layers[d->active]->id;
	session_invalidate_layer(s, d->layers[d->active]);
	if (push_hist) history_push(s, "Type Layer");
	return id;
}

bool layer_new_text(Session *s, const TextData *td) {
	return insert_text_layer(s, td, true) != 0;
}

uint64_t layer_text_begin(Session *s, const TextData *td) {
	return insert_text_layer(s, td, false);
}

void layer_text_discard(Session *s, uint64_t layer_id) {
	if (!s || !s->doc || !layer_id) return;
	int idx = doc_find_layer_by_id(s->doc, layer_id);
	if (idx < 0) return;
	Rect b = layer_tile_bounds(s->doc->layers[idx]);
	doc_remove_layer(s->doc, idx);
	session_invalidate(s, rect_isect(b, doc_bounds(s->doc)));
}

void layer_text_commit(Session *s, uint64_t layer_id, const char *label) {
	if (!s || !s->doc || !layer_id) return;
	int idx = doc_find_layer_by_id(s->doc, layer_id);
	if (idx >= 0) {
		Layer *l = doc_layer_mut(s->doc, idx);
		if (l->kind == LAYER_TEXT && l->text && (!strcmp(l->name, "Text Layer") || !l->name[0]))
			format_text_layer_name(l->text, l->name, sizeof l->name);
	}
	history_push(s, label ? label : "Type Layer");
}

bool layer_text_set(Session *s, int idx, const TextData *td, bool commit) {
	if (!s || !s->doc || !td) return false;
	Document *d = s->doc;
	if (idx < 0 || idx >= d->nlayers || !doc_layer_can(d, idx, LOCK_ACT_STYLE, false)) return false;
	Layer *l = doc_layer_mut(d, idx);
	if (l->kind != LAYER_TEXT) return false;
	Rect old_b = layer_tile_bounds(l);
	char auto_name[96];
	format_text_layer_name(l->text, auto_name, sizeof auto_name); /* the name the old text gave */
	bool named_by_text = !l->name[0] || !strcmp(l->name, "Text Layer") || !strcmp(l->name, auto_name);
	TextData *nt = layer_text_mut(l);
	text_data_copy(nt, td);
	/* like Photoshop, the name follows the text until the user renames the layer */
	if (commit && named_by_text) format_text_layer_name(td, l->name, sizeof l->name);
	Rect changed = layer_text_rebuild(s, l);
	if (l->fx && l->fx->on) changed = rect_union(changed, rect_union(old_b, layer_tile_bounds(l))); /* effects spread */
	session_invalidate(s, rect_isect(changed, doc_bounds(d)));
	if (commit) history_push(s, "Edit Type");
	return true;
}

bool layer_rasterize_text(Session *s, int idx) {
	if (!s || !s->doc) return false;
	Document *d = s->doc;
	if (idx < 0 || idx >= d->nlayers || !doc_layer_can(d, idx, LOCK_ACT_STYLE, false)) return false;
	Layer *l = doc_layer_mut(d, idx);
	if (l->kind != LAYER_TEXT) return false;
	engine_bake_offset(d, l);
	text_release(l->text);
	l->text = NULL;
	l->kind = LAYER_RASTER;
	session_invalidate_layer(s, l);
	history_push(s, "Rasterize Type");
	return true;
}

static bool shape_inside(const Document *d, const ShapeData *sd, int dx, int dy) {
	float pad = sd->stroke_width + 4.0f, x = sd->x + (float)dx, y = sd->y + (float)dy;
	return x - pad >= 0.0f && y - pad >= 0.0f && x + sd->w + pad <= (float)d->w && y + sd->h + pad <= (float)d->h;
}

static void note_whole(const Document *d, Layer *l) {
	bool whole = shape_inside(d, l->shape, 0, 0);
	if (whole || l->shape->whole_ver) layer_shape_mut(l)->whole_ver = whole ? l->pixels.ver : 0;
}

void layer_shape_rebuild(const Document *d, Layer *l) {
	if (!d || !l || l->kind != LAYER_SHAPE || !l->shape) return;
	op_rasterize_shape_surface(d, l->shape, &l->pixels);
	surface_prune(&l->pixels);
	note_whole(d, l);
}

/* A shape is drawn no further than the canvas, but a move takes along what goes past its edge: whole_ver
 * is the version of the pixels that miss nothing. old_ver: the pixels' version before they were moved as
 * they are, 0 when they were cut too. True: drawn again. */
bool layer_shape_after_move(const Document *d, Layer *l, int dx, int dy, uint64_t old_ver) {
	if (!d || !l || l->kind != LAYER_SHAPE || !l->shape) return false;
	bool was_in = shape_inside(d, l->shape, -dx, -dy);
	if (old_ver ? was_in || l->shape->whole_ver == old_ver : was_in && shape_inside(d, l->shape, 0, 0)) {
		layer_shape_mut(l)->whole_ver = old_ver ? l->pixels.ver : 0;
		return false;
	}
	op_shape_surface_later(d, layer_shape_mut(l), &l->pixels); /* 5 to 30 ms each: not while the button is let go */
	note_whole(d, l);
	return true;
}

bool layer_new_shape(Session *s, const ShapeData *sd, const char *name) {
	if (!s || !s->doc || !sd) return false;
	Document *d = s->doc;
	Layer l;
	char nm[96];
	if (name && name[0]) snprintf(nm, sizeof nm, "%s", name);
	else doc_unique_layer_name(d, "Shape", nm, sizeof nm);
	layer_init(&l, d, nm);
	l.kind = LAYER_SHAPE;
	ShapeData *ns = layer_shape_mut(&l);
	*ns = *sd;
	ns->refs = 1;
	ns->custom_path = path_retain(sd->custom_path);
	layer_shape_rebuild(d, &l);
	d->active = doc_insert_above_active(d, &l);
	session_invalidate_layer(s, d->layers[d->active]);
	history_push(s, nm);
	return true;
}

bool layer_shape_set(Session *s, int idx, const ShapeData *sd, bool commit) {
	if (!s || !s->doc || !sd) return false;
	Document *d = s->doc;
	if (idx < 0 || idx >= d->nlayers || !doc_layer_can(d, idx, LOCK_ACT_STYLE, false)) return false;
	Layer *l = doc_layer_mut(d, idx);
	if (l->kind != LAYER_SHAPE) return false;
	Rect old_b = layer_tile_bounds(l);
	ShapeData *ns = layer_shape_mut(l);
	PathData *cp = path_retain(sd->custom_path);
	path_release(ns->custom_path);
	*ns = *sd;
	ns->refs = 1;
	ns->custom_path = cp;
	layer_shape_rebuild(d, l);
	session_refresh_layer_fx(s, l);
	Rect nb = layer_tile_bounds(l);
	session_invalidate(s, rect_isect(rect_union(old_b, nb), doc_bounds(d)));
	if (commit) history_push(s, "Edit Shape");
	return true;
}

bool layer_rasterize_shape(Session *s, int idx) {
	if (!s || !s->doc) return false;
	Document *d = s->doc;
	if (idx < 0 || idx >= d->nlayers || !doc_layer_can(d, idx, LOCK_ACT_STYLE, false)) return false;
	Layer *l = doc_layer_mut(d, idx);
	if (l->kind != LAYER_SHAPE) return false;
	engine_bake_offset(d, l);
	shape_release(l->shape);
	l->shape = NULL;
	l->kind = LAYER_RASTER;
	session_invalidate_layer(s, l);
	history_push(s, "Rasterize Shape");
	return true;
}

int doc_add_path(Session *s, const char *name) {
	if (!s || !s->doc) return -1;
	Document *d = s->doc;
	if (d->npaths >= DOC_MAX_PATHS) return -1;
	PathData *p = xcalloc(1, sizeof *p);
	p->refs = 1;
	if (name && name[0]) snprintf(p->name, sizeof p->name, "%s", name);
	else snprintf(p->name, sizeof p->name, "Path %d", d->npaths + 1);
	int idx = d->npaths++;
	d->paths[idx] = p;
	d->active_path = idx;
	return idx;
}

bool doc_delete_path(Session *s, int p_idx) {
	if (!s || !s->doc) return false;
	Document *d = s->doc;
	if (p_idx < 0 || p_idx >= d->npaths) return false;
	path_release(d->paths[p_idx]);
	for (int i = p_idx; i + 1 < d->npaths; i++) d->paths[i] = d->paths[i + 1];
	d->npaths--;
	if (d->active_path >= d->npaths) d->active_path = imax(0, d->npaths - 1);
	history_push(s, "Delete Path");
	return true;
}

bool path_add_anchor(Session *s, int p_idx, float ax, float ay, float ix, float iy, float ox, float oy, bool has_handles, bool smooth) {
	if (!s || !s->doc) return false;
	Document *d = s->doc;
	if (p_idx < 0 || p_idx >= d->npaths) return false;
	PathData *pd = doc_path_mut(d, p_idx);
	if (!pd) return false;
	if (pd->nsub == 0 || pd->subs[pd->nsub - 1].closed) {
		if (pd->nsub >= PATH_MAX_SUBPATHS) return false;
		memset(&pd->subs[pd->nsub], 0, sizeof pd->subs[0]);
		pd->nsub++;
	}
	PathSubpath *sp = &pd->subs[pd->nsub - 1];
	if (sp->n >= PATH_MAX_ANCHORS) return false;
	PathAnchor *a = &sp->pts[sp->n++];
	a->ax = ax; a->ay = ay;
	a->ix = has_handles ? ix : ax; a->iy = has_handles ? iy : ay;
	a->ox = has_handles ? ox : ax; a->oy = has_handles ? oy : ay;
	a->has_in = has_handles; a->has_out = has_handles; a->smooth = smooth;
	history_push(s, "Add Anchor Point");
	return true;
}

bool path_close_subpath(Session *s, int p_idx) {
	if (!s || !s->doc) return false;
	PathData *pd = doc_path_mut(s->doc, p_idx);
	if (!pd || pd->nsub <= 0) return false;
	PathSubpath *sp = &pd->subs[pd->nsub - 1];
	if (sp->n < 2 || sp->closed) return false;
	sp->closed = true;
	history_push(s, "Close Path");
	return true;
}

bool path_move_anchor(Session *s, int p_idx, int sub, int pt, float ax, float ay, int handle_mode) {
	if (!s || !s->doc) return false;
	PathData *pd = doc_path_mut(s->doc, p_idx);
	if (!pd || sub < 0 || sub >= pd->nsub) return false;
	PathSubpath *sp = &pd->subs[sub];
	if (pt < 0 || pt >= sp->n) return false;
	PathAnchor *a = &sp->pts[pt];
	if (handle_mode == 0) {
		float dx = ax - a->ax, dy = ay - a->ay;
		a->ax = ax; a->ay = ay;
		a->ix += dx; a->iy += dy;
		a->ox += dx; a->oy += dy;
	} else if (handle_mode == 1) {
		a->ix = ax; a->iy = ay; a->has_in = true;
		if (a->smooth) { a->ox = 2 * a->ax - ax; a->oy = 2 * a->ay - ay; a->has_out = true; }
	} else if (handle_mode == 2) {
		a->ox = ax; a->oy = ay; a->has_out = true;
		if (a->smooth) { a->ix = 2 * a->ax - ax; a->iy = 2 * a->ay - ay; a->has_in = true; }
	}
	return true;
}

bool path_delete_anchor(Session *s, int p_idx, int sub, int pt) {
	if (!s || !s->doc) return false;
	PathData *pd = doc_path_mut(s->doc, p_idx);
	if (!pd || sub < 0 || sub >= pd->nsub) return false;
	PathSubpath *sp = &pd->subs[sub];
	if (pt < 0 || pt >= sp->n) return false;
	for (int i = pt; i + 1 < sp->n; i++) sp->pts[i] = sp->pts[i + 1];
	sp->n--;
	if (sp->n < 2) sp->closed = false;
	history_push(s, "Delete Anchor Point");
	return true;
}

bool path_to_selection(Session *s, int p_idx, SelOp op, bool aa) {
	if (!s || !s->doc) return false;
	Document *d = s->doc;
	if (p_idx < 0 || p_idx >= d->npaths || !d->paths[p_idx]) return false;
	op_path_to_selection(d, d->paths[p_idx], op, aa);
	sel_normalize(d);
	s->sel_changed = true;
	history_push(s, "Make Selection");
	return true;
}

bool path_fill(Session *s, int p_idx) {
	if (!s || !s->doc) return false;
	Document *d = s->doc;
	Layer *l = doc_active_mut(d);
	if (!l || !doc_layer_can(d, d->active, LOCK_ACT_PAINT, false) || p_idx < 0 || p_idx >= d->npaths || !d->paths[p_idx]) return false;
	op_rasterize_path_fill(d, d->paths[p_idx], &l->pixels, s->fg);
	session_refresh_layer_fx(s, l);
	session_invalidate(s, rect_isect(op_path_bounds(d->paths[p_idx]), doc_bounds(d)));
	history_push(s, "Fill Path");
	return true;
}

bool path_stroke(Session *s, int p_idx, float width) {
	if (!s || !s->doc) return false;
	Document *d = s->doc;
	Layer *l = doc_active_mut(d);
	if (!l || !doc_layer_can(d, d->active, LOCK_ACT_PAINT, false) || p_idx < 0 || p_idx >= d->npaths || !d->paths[p_idx]) return false;
	op_rasterize_path_stroke(d, d->paths[p_idx], &l->pixels, width > 0 ? width : 2.0f, s->fg);
	session_refresh_layer_fx(s, l);
	session_invalidate(s, doc_bounds(d));
	history_push(s, "Stroke Path");
	return true;
}

static void shape_init_from_session(const Session *s, ShapeData *sd, const PathData *pd, int fill_kind) {
	memset(sd, 0, sizeof *sd);
	sd->refs = 1;
	sd->kind = SHAPE_CUSTOM;
	sd->sides = 5;
	sd->inner_ratio = 0.45f;
	sd->fill_kind = iclamp(fill_kind, 0, 2);
	memcpy(sd->fill_rgb, s->fg, sizeof sd->fill_rgb);
	if (s->grad.has_custom && s->grad.custom.nc >= 2) sd->fill_grad = s->grad.custom;
	else op_gradient_init_preset(&sd->fill_grad, s->grad.preset, s->fg, s->bg);
	sd->fill_grad.has_vec = false;
	sd->stroke_kind = 0;
	memcpy(sd->stroke_rgb, s->bg, sizeof sd->stroke_rgb);
	sd->stroke_width = 2.0f;
	if (pd) {
		Rect b = op_path_bounds(pd);
		sd->x = (float)b.x0; sd->y = (float)b.y0;
		sd->w = (float)imax(1, rect_w(b)); sd->h = (float)imax(1, rect_h(b));
	}
}

bool selection_to_path(Session *s, float tolerance) {
	if (!s || !s->doc || !s->doc->has_selection) return false;
	Document *d = s->doc;
	PathData *pd = xcalloc(1, sizeof *pd);
	if (!op_selection_to_path(d, pd, tolerance > 0.0f ? tolerance : 1.25f)) {
		xfree(pd);
		return false;
	}
	int idx = -1;
	for (int i = 0; i < d->npaths; i++)
		if (d->paths[i] && strcmp(d->paths[i]->name, "Work Path") == 0) { idx = i; break; }
	if (idx >= 0) {
		path_release(d->paths[idx]);
		d->paths[idx] = pd;
	} else if (d->npaths < DOC_MAX_PATHS) {
		idx = d->npaths++;
		d->paths[idx] = pd;
	} else {
		idx = d->npaths - 1;
		path_release(d->paths[idx]);
		d->paths[idx] = pd;
	}
	d->active_path = idx;
	history_push(s, "Make Work Path");
	return true;
}

bool path_to_shape_layer(Session *s, int p_idx, int fill_kind, const char *name) {
	if (!s || !s->doc) return false;
	Document *d = s->doc;
	if (p_idx < 0 || p_idx >= d->npaths || !d->paths[p_idx] || d->paths[p_idx]->nsub <= 0) return false;
	PathData *copy = xmalloc(sizeof *copy);
	*copy = *d->paths[p_idx];
	copy->refs = 1;
	ShapeData sd;
	shape_init_from_session(s, &sd, copy, fill_kind);
	sd.custom_path = copy;
	char nm[96];
	if (name && name[0]) snprintf(nm, sizeof nm, "%s", name);
	else doc_unique_layer_name(d, "Vector Shape", nm, sizeof nm);
	bool ok = layer_new_shape(s, &sd, nm);
	path_release(copy);
	return ok;
}

bool selection_to_shape_layer(Session *s, float tolerance) {
	if (!s || !s->doc || !s->doc->has_selection) return false;
	Document *d = s->doc;
	PathData *pd = xcalloc(1, sizeof *pd);
	if (!op_selection_to_path(d, pd, tolerance > 0.0f ? tolerance : 1.25f)) {
		xfree(pd);
		return false;
	}
	ShapeData sd;
	shape_init_from_session(s, &sd, pd, 1);
	sd.custom_path = pd;
	char nm[96];
	doc_unique_layer_name(d, "Vector Shape", nm, sizeof nm);
	bool ok = layer_new_shape(s, &sd, nm);
	path_release(pd);
	return ok;
}

bool shape_sync_from_path(Session *s, int layer_idx, int p_idx, bool commit) {
	if (!s || !s->doc) return false;
	Document *d = s->doc;
	if (layer_idx < 0 || layer_idx >= d->nlayers || p_idx < 0 || p_idx >= d->npaths) return false;
	const Layer *l = d->layers[layer_idx];
	const PathData *src = d->paths[p_idx];
	if (!l || l->kind != LAYER_SHAPE || !l->shape || !src) return false;
	ShapeData sd = *l->shape;
	sd.kind = SHAPE_CUSTOM;
	PathData *copy = xmalloc(sizeof *copy);
	*copy = *src;
	copy->refs = 1;
	sd.custom_path = copy;
	Rect b = op_path_bounds(copy);
	sd.x = (float)b.x0; sd.y = (float)b.y0;
	sd.w = (float)imax(1, rect_w(b)); sd.h = (float)imax(1, rect_h(b));
	bool ok = layer_shape_set(s, layer_idx, &sd, commit);
	path_release(copy);
	return ok;
}
