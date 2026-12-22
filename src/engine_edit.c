#define PC_MEM_TAG MEM_DOC
#include "engine.h"
#include "ops_recipe.h"
#include "plat.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

void engine_fill_advanced(Session *s, int kind, const float color[4], float opacity, BlendMode mode, bool preserve_alpha, float pat_scale, float pat_angle) {
	if (!s || !s->doc || !session_can_edit_pixels(s, "fill")) return;
	s->last_fill_kind = kind;
	s->last_fill_opacity = opacity;
	s->last_fill_mode = mode;
	s->last_fill_preserve = preserve_alpha;
	s->last_fill_scale = pat_scale;
	s->last_fill_angle = pat_angle;
	if (kind != 3 && !s->doc->has_selection && !session_paints_mask(s, doc_active(s->doc))) {
		Layer *al = doc_active_mut(s->doc);
		engine_bake_offset(s->doc, al);
		if (layer_recipe_eligible(al)) {
			float c[4] = { 0, 0, 0, 1 };
			if (kind == 0) memcpy(c, s->fg, sizeof c);
			else if (kind == 1) memcpy(c, s->bg, sizeof c);
			else if (kind == 2 && color) memcpy(c, color, sizeof c);
			else if (kind == 5) c[0] = c[1] = c[2] = 0.5f;
			else if (kind == 6) c[0] = c[1] = c[2] = 1.0f;
			RecipeNode n = { .kind = RECIPE_FILL, .enabled = true, .area = doc_bounds(s->doc),
				.fill_opacity = opacity, .fill_blend = mode, .preserve_alpha = preserve_alpha || al->locks.transparent };
			memcpy(n.fill_rgba, c, sizeof n.fill_rgba);
			session_record_fade(s, al, &al->pixels, false);
			ops_recipe_append(al, &n);
			session_invalidate(s, n.area);
			session_refresh_layer_fx(s, al);
			history_push(s, "Fill");
			return;
		}
	}
	Layer stand, *t = session_edit_begin(s, &stand);
	Rect r = rect_make(0, 0, 0, 0);
	if (kind == 3) {
		PatternTile pat;
		op_pattern_generate(s->custom_pat.rgba ? PAT_CUSTOM : PAT_CHECKER, &s->custom_pat, s->fg, s->bg, &pat);
		r = op_fill_pattern(s->doc, t, &pat, pat_scale, pat_angle, mode, opacity, preserve_alpha);
		pattern_tile_free(&pat);
	} else {
		float c[4] = { 0, 0, 0, 1 };
		if (kind == 0) memcpy(c, s->fg, sizeof c);
		else if (kind == 1) memcpy(c, s->bg, sizeof c);
		else if (kind == 2 && color) memcpy(c, color, sizeof c);
		else if (kind == 5) c[0] = c[1] = c[2] = 0.5f;
		else if (kind == 6) c[0] = c[1] = c[2] = 1.0f;
		r = op_fill(s->doc, t, c, mode, opacity, preserve_alpha);
	}
	session_edit_end(s, t);
	session_invalidate(s, r);
	session_refresh_layer_fx(s, doc_active_mut(s->doc));
	history_push(s, "Fill");
}

void engine_stroke_selection(Session *s, float width, int position, const float color[4], float opacity, BlendMode mode, bool preserve_alpha) {
	if (!s || !s->doc || !s->doc->has_selection || !session_can_edit_pixels(s, "stroke")) return;
	s->last_stroke_width = width;
	s->last_stroke_pos = position;
	s->last_stroke_opacity = opacity;
	s->last_stroke_mode = mode;
	const float *c = color ? color : s->fg;
	Layer stand, *t = session_edit_begin(s, &stand);
	Rect r = op_stroke_selection(s->doc, t, width, position, c, mode, opacity, preserve_alpha);
	session_edit_end(s, t);
	session_invalidate(s, r);
	session_refresh_layer_fx(s, doc_active_mut(s->doc));
	history_push(s, "Stroke");
}

void engine_define_pattern(Session *s) {
	if (!s || !s->doc) return;
	Document *d = s->doc;
	Rect r = d->has_selection ? sel_bounds(d) : doc_bounds(d);
	PatternTile next = { 0 };
	if (!op_define_pattern(d, doc_active(d), r, &next)) return;
	pattern_tile_free(&s->custom_pat);
	s->custom_pat = next;
	char msg[96];
	snprintf(msg, sizeof msg, "Defined pattern %d x %d", next.w, next.h);
	session_status(s, "%s", msg);
}

bool engine_can_fade(const Session *s) {
	if (!s || !s->doc || !s->fade_eligible || s->hist_pos < 1 || s->hist_pos >= s->nhist) return false;
	const Layer *l = doc_active((Document *)s->doc);
	return l && l->id == s->fade_layer_id;
}

static const Layer *fade_doc_layer(const Document *hd, uint64_t id) {
	if (!hd) return NULL;
	for (int i = 0; i < hd->nlayers; i++)
		if (hd->layers[i]->id == id) return hd->layers[i];
	return NULL;
}

static void fade_apply_surface(Session *s, float opacity, BlendMode mode) {
	if (!engine_can_fade(s)) return;
	Document *d = s->doc;
	Layer *l = doc_active_mut(d);
	const Layer *bl = fade_doc_layer(&s->hist[s->hist_pos - 1].doc, s->fade_layer_id);
	const Layer *al = fade_doc_layer(&s->hist[s->hist_pos].doc, s->fade_layer_id);
	if (!bl || !al) return;
	if (!s->fade_mask && l->recipe) ops_recipe_commit_deferred(l);
	const Surface *before_sf = s->fade_mask ? &bl->mask : &bl->pixels;
	const Surface *after_sf = s->fade_mask ? &al->mask : &al->pixels;
	Surface *dst_sf = s->fade_mask ? &l->mask : &l->pixels;
	Rect rb = (!s->fade_mask && bl->recipe) ? bl->recipe->bounds : surface_content_bounds(before_sf);
	Rect ra = (!s->fade_mask && al->recipe) ? al->recipe->bounds : surface_content_bounds(after_sf);
	Rect r = rect_union(rb, ra);
	if (s->fade_mask) r = rect_isect(r, doc_bounds(d));
	if (rect_is_empty(r)) return;
	size_t np = (size_t)rect_w(r) * (size_t)rect_h(r);
	float *orig = xmalloc_try(np * 4 * sizeof(float));
	float *after = xmalloc_try(np * 4 * sizeof(float));
	if (!orig || !after) { xfree(orig); xfree(after); return; }
	if (!s->fade_mask && bl->recipe) ops_recipe_eval_rect(bl->recipe, r, orig); else surface_read_rgba_region(before_sf, r, orig);
	if (!s->fade_mask && al->recipe) ops_recipe_eval_rect(al->recipe, r, after); else surface_read_rgba_region(after_sf, r, after);
	float t = fclamp(opacity, 0.0f, 1.0f);
	for (size_t i = 0; i < np; i++) {
		float *op = orig + i * 4, *ap = after + i * 4;
		float blended[4];
		if (mode == BLEND_NORMAL) {
			float a = op[3] + (ap[3] - op[3]) * t;
			if (a > 1e-6f) {
				for (int c = 0; c < 3; c++) {
					float pm = op[c] * op[3] + (ap[c] * ap[3] - op[c] * op[3]) * t;
					blended[c] = fclamp(pm / a, 0.0f, 1.0f);
				}
			} else {
				blended[0] = blended[1] = blended[2] = 0.0f;
			}
			blended[3] = a;
		} else {
			composite(mode, op, ap, t, blended);
		}
		memcpy(ap, blended, sizeof blended);
	}
	surface_write_rgba_region(dst_sf, r, after);
	xfree(after); xfree(orig);
	session_invalidate(s, rect_isect(r, doc_bounds(d)));
}

void engine_fade_preview(Session *s, float opacity, BlendMode mode) {
	if (false) return;
	fade_apply_surface(s, opacity, mode);
}

void engine_fade_cancel(Session *s) {
	if (!engine_can_fade(s)) return;
	Document *d = s->doc;
	Layer *l = doc_active_mut(d);
	const Layer *al = fade_doc_layer(&s->hist[s->hist_pos].doc, s->fade_layer_id);
	if (!al) return;
	surface_assign(s->fade_mask ? &l->mask : &l->pixels, s->fade_mask ? &al->mask : &al->pixels);
	if (!s->fade_mask) {
		layer_recipe_clear(l);
		l->recipe = layer_recipe_retain(al->recipe);
	}
	session_invalidate(s, doc_bounds(d));
}

void engine_fade_commit(Session *s, float opacity, BlendMode mode) {
	if (!engine_can_fade(s)) return;
	fade_apply_surface(s, opacity, mode);
	session_refresh_layer_fx(s, doc_active_mut(s->doc));
	history_push(s, "Fade");
	s->fade_eligible = false;
}

void engine_purge(Session *s, int what) {
	if (!s || !s->doc) return;
	if (what == 1 || what == 3) {
		uint8_t zero[4] = { 0, 0, 0, 0 };
		plat_clipboard_set_image(1, 1, zero);
	}
	if (what == 0) {
		if (s->nhist > 1) {
			Document cur;
			doc_clone_into(&cur, s->doc);
			char lbl[64];
			snprintf(lbl, sizeof lbl, "%s", s->hist[s->hist_pos].label);
			for (int i = 0; i < s->nhist; i++) doc_free_fields(&s->hist[i].doc);
			s->hist[0].doc = cur;
			snprintf(s->hist[0].label, sizeof s->hist[0].label, "%s", lbl);
			s->nhist = 1;
			s->hist_pos = 0;
			s->saved_pos = s->modified ? -1 : 0;
		}
		s->fade_eligible = false;
	} else if (what == 2 || what == 3) {
		Document cur;
		doc_clone_into(&cur, s->doc);
		for (int i = 0; i < s->nhist; i++) doc_free_fields(&s->hist[i].doc);
		s->hist[0].doc = cur;
		snprintf(s->hist[0].label, sizeof s->hist[0].label, "Current");
		s->nhist = 1;
		s->hist_pos = 0;
		s->saved_pos = s->modified ? -1 : 0;
		s->fade_eligible = false;
		if (what == 3) cache_invalidate_all(&s->cache);
	}
	session_status(s, "Purged memory", NULL);
}
