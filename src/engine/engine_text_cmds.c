/* M2 Type commands that change the document (L5): point vs paragraph text, orientation, the Warp
 * Text parameters, Lorem Ipsum, and Find and Replace across the text layers. Every one of them
 * changes the document through one history step (docs/RULES.md 4). */
#define PC_MEM_TAG MEM_DOC
#include "engine.h"
#include "doc_text.h"
#include <math.h>
#include <stdio.h>
#include "ops.h"
#include "ops_vector.h"
#include <string.h>

static Layer *active_text(Session *s) {
	if (!s || !s->doc) return NULL;
	Layer *l = doc_active_mut(s->doc);
	return (l && l->kind == LAYER_TEXT && l->text) ? l : NULL;
}

static bool report(Session *s, const char *msg) {
	if (s) snprintf(s->status, sizeof s->status, "%s", msg);
	return false;
}

/* Rebuilds one text layer's pixels and pushes the one history step of the command. */
static bool text_changed(Session *s, Layer *l, const char *label) {
	Rect r = layer_text_rebuild(s, l);
	session_invalidate(s, rect_isect(r, doc_bounds(s->doc)));
	session_refresh_layer_fx(s, l);
	history_push(s, label);
	return true;
}

/* Type > Convert to Paragraph Text / Convert to Point Text. A paragraph box starts as wide as the
 * text already is (its content bounds), which is what Photoshop gives a converted layer. */
bool text_set_box(Session *s, bool paragraph) {
	Layer *l = active_text(s);
	if (!l) return report(s, "Select a text layer first");
	TextData *td = layer_text_mut(l);
	if (!paragraph) {
		td->wrap_width = 0.0f;
		return text_changed(s, l, "Convert to Point Text");
	}
	if (td->wrap_width <= 0.0f) {
		Rect b = surface_content_bounds(&l->pixels);
		double w = rect_w(b) > 8 ? (double)rect_w(b) : 400.0;
		td->wrap_width = (float)w;
	}
	return text_changed(s, l, "Convert to Paragraph Text");
}

/* Type > Orientation > Horizontal / Vertical. */
bool text_set_orientation(Session *s, bool vertical) {
	Layer *l = active_text(s);
	if (!l) return report(s, "Select a text layer first");
	TextData *td = layer_text_mut(l);
	td->vertical = vertical;
	return text_changed(s, l, vertical ? "Vertical Type" : "Horizontal Type");
}

/* Type > Warp Text...: 0 clears the warp; style is the WarpKind in ops.h plus one. */
bool text_set_warp(Session *s, int style, float bend, float h_dist, float v_dist) {
	Layer *l = active_text(s);
	if (!l) return report(s, "Select a text layer first");
	TextData *td = layer_text_mut(l);
	td->warp_style = style > 0 ? style : 0;
	td->warp_bend = bend;
	td->warp_h = h_dist;
	td->warp_v = v_dist;
	return text_changed(s, l, style > 0 ? "Warp Text" : "Remove Warp");
}

/* Type > Create Work Path and Type > Convert to Shape: the font's own outlines (GDI, through the
 * engine's callback) become path anchors. */
static bool glyph_path(Session *s, const Layer *l, PathData *pd) {
	if (!s->sv.text_glyph_path) return false;
	float dpi = s->doc->dpi > 0.0f ? s->doc->dpi : 72.0f;
	return s->sv.text_glyph_path(s->sv.app, l->text, dpi, pd);
}

bool text_to_work_path(Session *s) {
	Layer *l = active_text(s);
	if (!l) return report(s, "Select a text layer first");
	Document *d = s->doc;
	if (d->npaths >= DOC_MAX_PATHS) return report(s, "The Paths panel is full");
	PathData *pd = xcalloc(1, sizeof *pd);
	if (!glyph_path(s, l, pd) || pd->nsub <= 0) { xfree(pd); return report(s, "Could not read the font's outlines"); }
	snprintf(pd->name, sizeof pd->name, "%s", "Work Path");
	pd->refs = 1;
	d->paths[d->npaths++] = pd;
	history_push(s, "Create Work Path");
	return true;
}

bool text_to_shape(Session *s) {
	Layer *l = active_text(s);
	if (!l) return report(s, "Select a text layer first");
	Document *d = s->doc;
	if (!doc_layer_can(d, d->active, LOCK_ACT_STYLE, false)) return report(s, "The layer is locked");
	PathData *pd = xcalloc(1, sizeof *pd);
	if (!glyph_path(s, l, pd) || pd->nsub <= 0) { xfree(pd); return report(s, "Could not read the font's outlines"); }
	/* our reference goes to the shape: path_retain/path_release count on the same pointer */
	pd->refs = 1;
	ShapeData sd;
	memset(&sd, 0, sizeof sd);
	sd.kind = SHAPE_CUSTOM;
	sd.custom_path = pd;
	sd.fill_kind = 1;
	sd.stroke_kind = 0;
	memcpy(sd.fill_rgb, l->text ? l->text->color : (const float[4]){ 0, 0, 0, 1 }, sizeof sd.fill_rgb);
	Rect pb = op_path_bounds(pd);
	sd.x = (float)pb.x0; sd.y = (float)pb.y0;
	sd.w = (float)rect_w(pb); sd.h = (float)rect_h(pb);
	Rect old_b = layer_tile_bounds(l);
	text_release(l->text);
	l->text = NULL;
	l->kind = LAYER_SHAPE;
	*layer_shape_mut(l) = sd; /* a new one: it holds nothing yet */
	l->shape->refs = 1;
	layer_shape_rebuild(d, l);
	session_invalidate(s, rect_isect(rect_union(old_b, layer_tile_bounds(l)), doc_bounds(d)));
	session_refresh_layer_fx(s, l);
	history_push(s, "Convert to Shape");
	return true;
}

static const char LOREM[] =
	"Lorem ipsum dolor sit amet, consectetur adipiscing elit, sed do eiusmod tempor incididunt ut "
	"labore et dolore magna aliqua. Ut enim ad minim veniam, quis nostrud exercitation ullamco "
	"laboris nisi ut aliquip ex ea commodo consequat.";

/* The shell inserts the same paragraph at the typing caret (app_type_cmds.c). */
const char *text_lorem(void) { return LOREM; }

/* Type > Paste Lorem Ipsum. at = insertion byte offset (the caret while typing); !have_at appends. */
bool text_insert_lorem(Session *s, size_t at, bool have_at) {
	if (!s || !s->doc) return false;
	Layer *l = active_text(s);
	if (!l) {
		/* no text layer: a new point text at the middle of the document, as Photoshop does */
		double cx = s->doc->w * 0.5, cy = s->doc->h * 0.5;
		TextData td;
		text_data_init(&td);
		td.x = cx - 300.0;
		td.y = cy;
		TextRun st;
		text_run_from_defaults(&td, &st);
		text_insert(&td, 0, LOREM, strlen(LOREM), &st);
		bool ok = layer_new_text(s, &td);
		text_data_free(&td);
		if (!ok) return report(s, "Could not create the text layer");
		session_invalidate(s, doc_bounds(s->doc));
		return true;
	}
	TextData copy;
	text_data_init(&copy);
	text_data_copy(&copy, l->text);
	size_t pos = (have_at && at <= copy.text_len) ? at : copy.text_len;
	TextRun st;
	text_style_at(&copy, pos, &st);
	text_insert(&copy, pos, LOREM, strlen(LOREM), &st);
	bool ok = layer_text_set(s, s->doc->active, &copy, true);
	text_data_free(&copy);
	if (!ok) return report(s, "Could not change the text layer");
	return true;
}

/* edit.findAndReplaceText: every match in every text layer, one history step. The runs and
 * paragraphs are kept: each hit is deleted and the replacement inserted in their place. */
int text_find_replace_all(Session *s, const char *find, const char *repl, int *out_count) {
	if (out_count) *out_count = 0;
	if (!s || !s->doc || !find || !find[0]) return 0;
	int total = 0;
	const size_t flen = strlen(find);
	const size_t rlen = repl ? strlen(repl) : 0;
	for (int i = 0; i < s->doc->nlayers; i++) {
		Layer *l = doc_layer_mut(s->doc, i);
		if (!l || l->kind != LAYER_TEXT || !l->text) continue;
		TextData copy;
		text_data_init(&copy);
		text_data_copy(&copy, l->text);
		int hits = 0;
		size_t pos = 0;
		while (pos + flen <= copy.text_len) {
			if (memcmp(copy.text + pos, find, flen) != 0) { pos++; continue; }
			TextRun st;
			text_style_at(&copy, pos, &st);
			text_delete(&copy, pos, pos + flen);
			if (rlen > 0) text_insert(&copy, pos, repl, rlen, &st);
			hits++;
			pos += rlen;
		}
		if (hits == 0) { text_data_free(&copy); continue; }
		if (!layer_text_set(s, i, &copy, false)) { text_data_free(&copy); continue; }
		total += hits;
		text_data_free(&copy);
	}
	if (out_count) *out_count = total;
	if (total > 0) history_push(s, "Find and Replace Text");
	else report(s, "No text layer contains that text");
	return total;
}
