/* M3: Place/Linked Smart Objects, stack modes, Combine Shapes, layer locks, matting
 * (Defringe, Remove Black/White Matte), Duplicate and Export As. The dialogs live in the
 * shell; every function here changes the document in one history step. */
#define PC_MEM_TAG MEM_DOC
#include "engine.h"
#include "engine_fx_later.h"
#include "raster_defer.h"
#include "io.h"
#include "ops_vector.h"
#include "plat.h"
#include "trace/trace.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

/* ---------------------------------------------------------------- stack modes */

/* The Smart Object's contents as a document (its stored .pcc), or NULL for pixel-only contents. */
static Document *smart_contents_doc(Session *s, int idx) {
	const Layer *l = s->doc->layers[idx];
	if (!l->smart || !l->smart->raw || l->smart->raw_len == 0 || strcmp(l->smart->ext, "pcc") != 0) return NULL;
	wchar_t path[520];
	char err[256];
	if (!layer_smart_write_edit_file(s, idx, path, sizeof path / sizeof *path)) return NULL;
	Document *nd = io_open(path, err, sizeof err);
	return nd; /* the temp file stays until the process ends: io_open may keep it mapped */
}

/* The plain composite of the stored contents into the Smart Object's own (unshared) source. */
static void smart_recompose(Document *nd, SmartData *sd) {
	int w = sd->src_w, h = sd->src_h;
	const int band = 128;
	float *buf = xmalloc((size_t)imax(w, 1) * band * 4 * sizeof(float));
	for (int y = 0; y < h; y += band) {
		Rect r = rect_make(0, y, w, imin(h, y + band));
		compose_region(nd, r, buf);
		surface_write_rgba_region(&sd->source, r, buf);
	}
	xfree(buf);
}

static const char *const STACK_NAMES[] = { "None", "Entropy", "Kurtosis", "Maximum", "Mean", "Median",
	"Minimum", "Range", "Skewness", "Standard Deviation", "Summation", "Variance" };
/* the menu order is alphabetical, the enum order is not */
static const StackModeKind STACK_KINDS[] = { STACK_ENTROPY, STACK_KURTOSIS, STACK_MAX, STACK_MEAN,
	STACK_MEDIAN, STACK_MIN, STACK_RANGE, STACK_SKEWNESS, STACK_STDDEV, STACK_SUM, STACK_VARIANCE };

/* Photoshop stacks the layers' pixels: pixel, type, shape and Smart Object layers, not groups,
 * adjustments or fills (they have none of their own). */
static bool stack_layer(const Layer *l) {
	return l->visible && (l->kind == LAYER_RASTER || l->kind == LAYER_TEXT || l->kind == LAYER_SHAPE || l->kind == LAYER_SMART);
}

typedef struct {
	const Document *nd;
	const int *li;
	int n, w, h, rows, y0;
	StackModeKind kind;
	float *out; /* bands of rows x w, one per task */
} StackJob;

static void stack_band(void *vc, int b) {
	StackJob *c = vc;
	int y0 = c->y0 + b * c->rows, y1 = imin(c->h, y0 + c->rows);
	if (y0 >= y1) return;
	size_t np = (size_t)c->w * (size_t)(y1 - y0);
	float **in = xmalloc((size_t)c->n * sizeof *in);
	for (int k = 0; k < c->n; k++) {
		in[k] = xmalloc(np * 4 * sizeof(float));
		surface_read_rgba_region(&c->nd->layers[c->li[k]]->pixels, rect_make(0, y0, c->w, y1), in[k]);
	}
	ops_stack_mode_rgba((const float *const *)in, c->n, np, c->kind, c->out + (size_t)b * c->rows * c->w * 4);
	for (int k = 0; k < c->n; k++) xfree(in[k]);
	xfree(in);
}

/* Stack Mode over the contents' layers, in row bands on the job system, into sd->source. */
static void smart_stack(Document *nd, SmartData *sd, const int *li, int n, int kind) {
	StackJob c = { nd, li, n, sd->src_w, sd->src_h, 0, 0, STACK_KINDS[(kind - 1) % 11], NULL };
	/* each band holds n inputs: keep one band of all inputs near 16 MB */
	c.rows = iclamp((int)((16u << 20) / ((size_t)imax(c.w, 1) * 16u * (size_t)n)), 1, 256);
	int per = imax(par_threads(), 1);
	c.out = xmalloc((size_t)per * c.rows * imax(c.w, 1) * 4 * sizeof(float));
	for (c.y0 = 0; c.y0 < c.h; c.y0 += per * c.rows) {
		par_for(per, stack_band, &c);
		int y1 = imin(c.h, c.y0 + per * c.rows);
		surface_write_rgba_region(&sd->source, rect_make(0, c.y0, c.w, y1), c.out);
	}
	xfree(c.out);
}

bool m3_stack_mode(Session *s, int kind /* 0 = None, 1..11 = the menu order */) {
	if (!s || !s->doc || kind < 0 || kind > 11) return false;
	int idx = s->doc->active;
	if (idx < 0 || idx >= s->doc->nlayers) return false;
	const Layer *cl = s->doc->layers[idx];
	if (cl->kind != LAYER_SMART || !cl->smart) {
		snprintf(s->status, sizeof s->status, "Stack Mode needs a Smart Object");
		return false;
	}
	Document *nd = smart_contents_doc(s, idx);
	if (!nd) {
		snprintf(s->status, sizeof s->status, "Stack Mode: this Smart Object holds one image, not layers");
		return false;
	}
	int *li = xmalloc((size_t)imax(nd->nlayers, 1) * sizeof *li), n = 0;
	for (int i = 0; i < nd->nlayers; i++) if (stack_layer(nd->layers[i])) li[n++] = i;
	if (kind > 0 && n < 2) {
		snprintf(s->status, sizeof s->status, "Stack Mode: the Smart Object needs two or more pixel layers");
		xfree(li); doc_free(nd);
		return false;
	}
	Rect ob = layer_tile_bounds(cl);
	Layer *l = doc_layer_mut(s->doc, idx);
	SmartData *sd = layer_smart_mut(l); /* the history keeps the old source */
	if (kind == 0) smart_recompose(nd, sd);
	else smart_stack(nd, sd, li, n, kind);
	sd->stack_mode = kind;
	xfree(li);
	doc_free(nd);
	smart_rebuild_layer(s->doc, l);
	session_refresh_layer_fx(s, l);
	session_invalidate(s, rect_isect(rect_union(ob, layer_tile_bounds(l)), doc_bounds(s->doc)));
	char label[96];
	snprintf(label, sizeof label, "Stack Mode: %s", STACK_NAMES[kind]);
	history_push(s, label);
	return true;
}

int m3_stack_mode_of(const Session *s) {
	const Layer *l = s && s->doc ? doc_active(s->doc) : NULL;
	return l && l->kind == LAYER_SMART && l->smart ? l->smart->stack_mode : -1;
}

/* ---------------------------------------------------------------- Combine Shapes */

static const char *const COMBINE_LABELS[] = { "Unite Shapes", "Subtract Front Shape",
	"Intersect Shape Areas", "Exclude Overlapping Shapes", "Merge Shape Components" };
static const uint8_t COMBINE_OPS[] = { PATH_OP_COMBINE, PATH_OP_SUBTRACT, PATH_OP_INTERSECT, PATH_OP_EXCLUDE };

/* Layer > Combine Shapes on two or more selected shape layers. Port of PhotoCraft
 * engine-core/src/cmd/vector_cmds/shape.rs merge_shape_layers: the layers merge into the top-most
 * one (its fill, stroke, style and name stay); the bottom layer's components keep their
 * operations and every component of the layers above takes `op` (Merge Shape Components keeps
 * each one's own, with each layer's first component combined). The path stays exact and editable:
 * the rasterizer folds the components (ops_vector.c point_in_polys). Two differences from
 * PhotoCraft: a component's JOIN subpaths (its holes) stay JOIN, so a letter keeps its counter,
 * and Merge does not bake the result into one outline (it draws the same). */
bool m3_combine_shapes(Session *s, int op) {
	if (!s || !s->doc || op < 0 || op > 4) return false;
	Document *d = s->doc;
	int idx[64], n = 0;
	for (int i = 0; i < d->nlayers && n < 64; i++)
		if (layer_is_selected(d, i) && d->layers[i]->kind == LAYER_SHAPE && d->layers[i]->shape) idx[n++] = i;
	if (n < 2) {
		snprintf(s->status, sizeof s->status, "Combine Shapes needs two or more shape layers selected");
		return false;
	}
	if (op == 4)
		for (int k = 0; k < n; k++)
			/* rewriting a shape's geometry: the locks a transform obeys (LOCK_ACT_PAINT is raster-only
			 * and refused every shape layer, so the merge never ran) */
			if (!doc_layer_can(d, idx[k], LOCK_ACT_TRANSFORM, false)) {
				snprintf(s->status, sizeof s->status, "Merge Shape Components: a selected shape layer is locked");
				return false;
			}
	PathData *acc = xcalloc(1, sizeof *acc), *tmp = xmalloc(sizeof *tmp);
	bool full = false;
	for (int k = 0; k < n && !full; k++)
		for (int i = 0; i < shape_count(d->layers[idx[k]]->shape) && !full; i++) {
			op_shape_to_path(shape_item(d->layers[idx[k]]->shape, i), tmp); /* Rectangle, Ellipse... become their outline */
			if (!acc->nsub) { *acc = *tmp; continue; }
			for (int j = 0; j < tmp->nsub; j++) {
				if (acc->nsub >= PATH_MAX_SUBPATHS) { full = true; break; }
				PathSubpath *sp = &acc->subs[acc->nsub++];
				*sp = tmp->subs[j];
				bool starts = j == 0 || sp->op != PATH_OP_JOIN;
				if (op < 4) { if (starts) sp->op = k ? COMBINE_OPS[op] : PATH_OP_COMBINE; } /* the shapes of one Vector layer stay together */
				else if (j == 0) sp->op = PATH_OP_COMBINE;
			}
		}
	xfree(tmp);
	if (full) {
		xfree(acc);
		snprintf(s->status, sizeof s->status, "Combine Shapes: more than %d subpaths", PATH_MAX_SUBPATHS);
		return false;
	}
	acc->refs = 1;
	snprintf(acc->name, sizeof acc->name, "Combined");
	int keep = idx[n - 1];
	Rect old_b = rect_make(0, 0, 0, 0);
	for (int k = 0; k < n; k++) old_b = rect_union(old_b, layer_tile_bounds(d->layers[idx[k]]));
	Layer *top = doc_layer_mut(d, keep);
	ShapeData *ns = layer_shape_mut(top);
	Rect pb = op_path_bounds(acc); /* padded by 2 px */
	ns->kind = SHAPE_CUSTOM;
	ns->x = (float)(pb.x0 + 2); ns->y = (float)(pb.y0 + 2);
	ns->w = (float)(rect_w(pb) - 4); ns->h = (float)(rect_h(pb) - 4);
	path_release(ns->custom_path);
	ns->custom_path = acc;
	ns->rot = 0.0f;
	shape_list_free(ns->more, ns->nmore);
	ns->nmore = 0;
	if (op < 4) top->visible = true; /* PhotoCraft: the four operations show their result */
	layer_shape_rebuild(d, top);
	for (int k = n - 2; k >= 0; k--) doc_remove_layer(d, idx[k]); /* all below keep: its index drops */
	d->active = keep - (n - 1);
	layer_select(s, d->active);
	session_invalidate(s, rect_isect(rect_union(old_b, layer_tile_bounds(d->layers[d->active])), doc_bounds(d)));
	session_refresh_layer_fx(s, doc_layer_mut(d, d->active));
	history_push(s, COMBINE_LABELS[op]);
	snprintf(s->status, sizeof s->status, "%s: %d subpaths", COMBINE_LABELS[op], acc->nsub);
	return true;
}

/* ---------------------------------------------------------------- locks */

bool m3_lock_layers(Session *s, const Locks *lock) {
	if (!s || !s->doc || !lock) return false;
	Document *d = s->doc;
	int n = 0;
	for (int i = 0; i < d->nlayers; i++) {
		if (!layer_is_selected(d, i) || !doc_layer_can(d, i, LOCK_ACT_STYLE, false)) continue;
		Layer *l = doc_layer_mut(d, i);
		l->locks = *lock;
		n++;
	}
	if (n == 0) return false;
	snprintf(s->status, sizeof s->status, "%d layer%s locked", n, n == 1 ? "" : "s");
	history_push(s, "Lock Layers");
	return true;
}

/* ---------------------------------------------------------------- matting */

typedef struct { Rect dom; int rad; } DefringeOp;

static void defringe_op(Surface *dst, const Surface *src, Rect r, const void *vp) {
	const DefringeOp *o = vp;
	Rect g = rect_isect(rect_make(r.x0 - o->rad, r.y0 - o->rad, r.x1 + o->rad, r.y1 + o->rad), o->dom);
	int w = rect_w(g), rad = o->rad, rw = rect_w(r);
	float *in = xmalloc((size_t)w * rect_h(g) * 4 * sizeof(float)), *px = xmalloc((size_t)rw * rect_h(r) * 4 * sizeof(float));
	surface_read_rgba_region(src, g, in);
	surface_read_rgba_region(src, r, px);
	for (int y = r.y0; y < r.y1; y++) {
		for (int x = r.x0; x < r.x1; x++) {
			float *q = px + ((size_t)(y - r.y0) * rw + (x - r.x0)) * 4, a = q[3];
			if (a <= 0.01f || a >= 0.99f) continue;
			float sr = 0, sg = 0, sb = 0, sw = 0;
			for (int yy = imax(y - rad, g.y0); yy <= imin(y + rad, g.y1 - 1); yy++) {
				for (int xx = imax(x - rad, g.x0); xx <= imin(x + rad, g.x1 - 1); xx++) {
					const float *s = in + ((size_t)(yy - g.y0) * w + (xx - g.x0)) * 4;
					if (s[3] < 0.99f) continue;
					float wg = 1.0f / (1.0f + (float)((xx - x) * (xx - x) + (yy - y) * (yy - y)));
					sr += s[0] * wg; sg += s[1] * wg; sb += s[2] * wg; sw += wg;
				}
			}
			if (sw <= 0.0f) continue;
			float t = 1.0f - a;
			q[0] = q[0] * (1.0f - t) + (sr / sw) * t;
			q[1] = q[1] * (1.0f - t) + (sg / sw) * t;
			q[2] = q[2] * (1.0f - t) + (sb / sw) * t;
		}
	}
	surface_write_rgba_region(dst, r, px);
	xfree(in); xfree(px);
}

static void matte_op(Surface *dst, const Surface *src, Rect r, const void *vp) {
	(void)src;
	float base = *(const float *)vp;
	size_t n = (size_t)rect_w(r) * rect_h(r);
	float *px = xmalloc(n * 4 * sizeof(float));
	surface_read_rgba_region(dst, r, px);
	for (size_t i = 0; i < n; i++) {
		float a = px[i * 4 + 3];
		if (a <= 0.004f || a >= 0.996f) continue;
		for (int c = 0; c < 3; c++) px[i * 4 + c] = fclamp((px[i * 4 + c] - (1.0f - a) * base) / a, 0.0f, 1.0f);
	}
	surface_write_rgba_region(dst, r, px);
	xfree(px);
}

/* The active layer's pixels through op, computed when something needs them. */
static bool matting(Session *s, const DeferOp *op, Rect r, const char *label) {
	Layer *l = doc_layer_mut(s->doc, s->doc->active);
	surface_defer_op(&l->pixels, r, op);
	defer_fill(&l->pixels);
	session_invalidate_layer(s, l);
	history_push(s, label);
	return true;
}

static bool matting_target(Session *s, Rect *b) {
	Document *d = s ? s->doc : NULL;
	if (!d || d->active < 0 || d->active >= d->nlayers || !doc_layer_can(d, d->active, LOCK_ACT_PAINT, false)) return false;
	Layer *l = doc_layer_mut(d, d->active);
	engine_bake_offset(d, l);
	*b = surface_tile_bounds(&l->pixels); /* where there are no pixels neither does anything */
	return !rect_is_empty(*b);
}

/* Defringe: every partly transparent pixel takes the colour of the opaque pixels near it,
 * within `width` px, before it is blended over the canvas. */
bool m3_defringe(Session *s, float width) {
	Rect b;
	if (!matting_target(s, &b)) return false;
	DefringeOp o = { doc_bounds(s->doc), iclamp((int)ceilf(width), 1, 32) };
	Rect r = rect_isect(b, o.dom);
	return !rect_is_empty(r) && matting(s, &(DeferOp){ .fn = defringe_op, .params = &o, .psize = sizeof o }, r, "Defringe");
}

/* Remove a black or white matte: the stored colour is a blend with the matte; divide it out. */
bool m3_remove_matte(Session *s, bool black) {
	Rect b;
	if (!matting_target(s, &b)) return false;
	float base = black ? 0.0f : 1.0f;
	return matting(s, &(DeferOp){ .fn = matte_op, .params = &base, .psize = sizeof base, .pointwise = true, .cheap = true, .sampled = true }, b,
		black ? "Remove Black Matte" : "Remove White Matte");
}

/* ---------------------------------------------------------------- document */

/* Image > Duplicate. cphoto holds one document per window, so the copy is written to
 * %TEMP%\cphoto-dup\<id>\<name> copy.pcc for a second window to open untitled (main.c
 * --untitled); the document in this window is not touched. Merged composes every visible layer
 * into one before the layers are dropped. */
bool m3_duplicate_doc_write(Session *s, bool merged, wchar_t *out, size_t cap) {
	if (!s || !s->doc || !out) return false;
	cache_async_wait(&s->cache);
	if (merged) session_fx_settle_visible(s);
	Document *d = doc_clone(s->doc);
	if (!d) return false;
	doc_detach_lazy(d);
	d->id = next_id(); /* a clone copies the id; the copy is its own document */
	d->path[0] = 0;
	if (merged) {
		Layer l;
		layer_init(&l, d, "Merged");
		const int band = 128;
		float *buf = xmalloc((size_t)imax(d->w, 1) * band * 4 * sizeof(float));
		for (int y = 0; y < d->h; y += band) {
			Rect r = rect_make(0, y, d->w, imin(d->h, y + band));
			compose_region(d, r, buf);
			surface_write_rgba_region(&l.pixels, r, buf);
		}
		xfree(buf);
		surface_prune(&l.pixels);
		for (int i = d->nlayers - 1; i >= 0; i--) doc_remove_layer(d, i);
		doc_insert_layer(d, 0, &l);
		d->active = 0;
	}
	char base[200], err[256];
	snprintf(base, sizeof base, "%.150s", s->doc->name[0] ? s->doc->name : "Untitled");
	char *dot = strrchr(base, '.');
	if (dot) *dot = 0;
	snprintf(d->name, sizeof d->name, "%s copy", base);
	wchar_t dir[520], wname[220], wsub[64];
	_snwprintf(wsub, 64, L"cphoto-dup\\%llu", (unsigned long long)d->id);
	bool ok = plat_temp_dir(L"cphoto-dup", dir, 520) && plat_temp_dir(wsub, dir, 520);
	plat_utf8_to_utf16(d->name, wname, 220);
	for (wchar_t *c = wname; *c; c++)
		if (wcschr(L"\\/:*?\"<>|", *c)) *c = L'_';
	if (ok) ok = _snwprintf(out, cap, L"%s\\%s.pcc", dir, wname) > 0;
	if (ok) { engine_bake_all_offsets(d); ok = io_save(d, out, s->jpeg_quality, err, sizeof err); }
	doc_free(d);
	snprintf(s->status, sizeof s->status, ok ? "Duplicated as a new window" : "Could not write the duplicate");
	return ok;
}

/* ---------------------------------------------------------------- export */

/* A layer alone over the canvas, cropped to its content, as 8-bit RGBA. NULL: out of memory. */
static uint8_t *layer_export_rgba(const Document *d, int idx, Rect *out_r) {
	Rect b = rect_isect(rect_union(surface_content_bounds(&d->layers[idx]->pixels), layer_fx_bounds(d->layers[idx])), doc_bounds(d));
	if (rect_is_empty(b)) b = rect_isect(rect_make(0, 0, 32, 32), doc_bounds(d));
	int w = imax(rect_w(b), 1), h = imax(rect_h(b), 1);
	float *buf = xmalloc_try((size_t)w * h * 4 * sizeof(float));
	uint8_t *rgba = xmalloc_try((size_t)w * h * 4);
	if (!buf || !rgba) { xfree(buf); xfree(rgba); return NULL; }
	Document *tmp = doc_clone(d);
	for (int i = 0; i < tmp->nlayers; i++) doc_layer_mut(tmp, i)->visible = (i == idx);
	compose_region(tmp, b, buf);
	doc_free(tmp);
	for (size_t i = 0; i < (size_t)w * h * 4; i++)
		rgba[i] = (uint8_t)iclamp((int)lroundf(fclamp(buf[i], 0.0f, 1.0f) * 255.0f), 0, 255);
	xfree(buf);
	*out_r = b;
	return rgba;
}

bool m3_export_layer_as(Session *s, const wchar_t *path) {
	if (!s || !s->doc || !path || !path[0]) return false;
	int ai = s->doc->active;
	if (ai >= 0 && ai < s->doc->nlayers && s->doc->layers[ai]->kind == LAYER_GROUP)
		session_fx_settle_range(s, doc_group_span(s->doc, ai), ai);
	else session_fx_settle_layers(s, &ai, 1);
	Rect b;
	uint8_t *rgba = layer_export_rgba(s->doc, s->doc->active, &b);
	if (!rgba) {
		snprintf(s->status, sizeof s->status, "Export: not enough free memory for this layer");
		return false;
	}
	const wchar_t *dot = wcsrchr(path, L'.');
	bool jpeg = dot && (_wcsicmp(dot, L".jpg") == 0 || _wcsicmp(dot, L".jpeg") == 0);
	bool ok = plat_image_encode(path, rect_w(b), rect_h(b), rgba, jpeg, s->jpeg_quality > 0 ? s->jpeg_quality : 90);
	xfree(rgba);
	snprintf(s->status, sizeof s->status, ok ? "Exported %dx%d px" : "Could not write the file", rect_w(b), rect_h(b));
	return ok;
}

static void safe_stem(const char *name, char *out, size_t cap) {
	size_t k = 0;
	for (const char *c = name; *c && k + 1 < cap && k < 60; c++)
		out[k++] = (*c == '/' || *c == '\\' || *c == ':' || *c == '*' || *c == '?' || *c == '"' ||
			*c == '<' || *c == '>' || *c == '|') ? '_' : *c;
	out[k] = 0;
}

int m3_export_layers_to_dir(Session *s, const wchar_t *dir, bool jpeg, int quality, bool selected_only) {
	if (!s || !s->doc || !dir || !dir[0]) return 0;
	Document *d = s->doc;
	if (selected_only) {
		int *idx = xmalloc(sizeof(int) * (size_t)imax(1, d->nlayers)), ns = 0;
		for (int i = 0; i < d->nlayers; i++) if (d->layers[i]->kind != LAYER_GROUP && layer_is_selected(d, i)) idx[ns++] = i;
		if (ns > 0) session_fx_settle_layers(s, idx, ns);
		xfree(idx);
	} else {
		session_fx_settle_visible(s);
	}
	int done = 0;
	for (int i = 0; i < d->nlayers; i++) {
		if (d->layers[i]->kind == LAYER_GROUP) continue;
		if (selected_only) { if (!layer_is_selected(d, i)) continue; }
		else if (!d->layers[i]->visible || !doc_layer_ancestors_visible(d, i)) continue;
		Rect b;
		uint8_t *rgba = layer_export_rgba(d, i, &b);
		if (!rgba) continue;
		char stem[96];
		safe_stem(d->layers[i]->name, stem, sizeof stem);
		wchar_t wstem[96];
		plat_utf8_to_utf16(stem, wstem, 96);
		wchar_t path[520];
		_snwprintf(path, 520, L"%s\\%s.%s", dir, wstem, jpeg ? L"jpg" : L"png");
		if (plat_image_encode(path, rect_w(b), rect_h(b), rgba, jpeg, quality)) done++;
		xfree(rgba);
	}
	snprintf(s->status, sizeof s->status, "Exported %d layer%s", done, done == 1 ? "" : "s");
	return done;
}

/* ---------------------------------------------------------------- place / linked */

/* Place Linked keeps the file in SmartData.link (.pcc 20); its pixels are read again whenever the
 * file's time changes (m3_refresh_linked, polled by app_smart_poll). */
bool m3_is_linked(const Layer *l) {
	return l && l->kind == LAYER_SMART && l->smart && l->smart->link[0];
}

static void set_link(SmartData *sd, const wchar_t *path) {
	if (path) wcsncpy(sd->link, path, 259);
	else sd->link[0] = 0;
	sd->link[259] = 0;
	sd->link_mtime = path ? plat_file_mtime(path) : 0;
}

bool m3_place(Session *s, const wchar_t *path, bool linked) {
	if (!s || !s->doc || !path || !path[0]) return false;
	Document *d = s->doc;
	SmartData *sd = NULL;
	if (!smart_load_contents(path, d, &sd)) {
		snprintf(s->status, sizeof s->status, "Could not read the file to place");
		return false;
	}
	/* fit inside the canvas with a small margin, centred */
	double cw = d->w * 0.8, ch = d->h * 0.8;
	double sc = fmin(1.0, fmin(cw / imax(sd->src_w, 1), ch / imax(sd->src_h, 1)));
	double w = sd->src_w * sc, h = sd->src_h * sc;
	double x0 = (d->w - w) * 0.5, y0 = (d->h - h) * 0.5;
	double q[4][2] = { { x0, y0 }, { x0 + w, y0 }, { x0 + w, y0 + h }, { x0, y0 + h } };
	memcpy(sd->quad, q, sizeof q);
	if (linked) set_link(sd, path);
	char name[96] = "Placed";
	const wchar_t *sl = wcsrchr(path, L'\\');
	plat_utf16_to_utf8(sl ? sl + 1 : path, name, sizeof name);
	char unique[96];
	doc_unique_layer_name(d, name, unique, sizeof unique);
	Layer l;
	layer_init(&l, d, unique);
	l.kind = LAYER_SMART;
	l.smart = sd;
	smart_rebuild_layer(d, &l);
	d->active = doc_insert_above_active(d, &l);
	layer_select(s, d->active);
	Layer *nl = doc_layer_mut(d, d->active);
	session_invalidate_layer(s, nl);
	history_push(s, linked ? "Place Linked" : "Place Embedded");
	snprintf(s->status, sizeof s->status, "Placed %s%s%s", unique, linked ? " (linked)" : "", sd->raw ? "" : " (original not kept: over 1 GB or unreadable)");
	return true;
}

#define LINK_RETRY_MAX 64
typedef struct {
	uint64_t layer_id, fail_mtime;
	double next_try_ms;
	int fails;
	bool gave_up;
} LinkRetry;
static LinkRetry g_link_retry[LINK_RETRY_MAX];

static LinkRetry *link_retry_slot(uint64_t lid, bool create) {
	int free_i = -1;
	for (int i = 0; i < LINK_RETRY_MAX; i++) {
		if (g_link_retry[i].layer_id == lid) return &g_link_retry[i];
		if (free_i < 0 && g_link_retry[i].layer_id == 0) free_i = i;
	}
	if (!create) return NULL;
	int idx = free_i >= 0 ? free_i : 0;
	memset(&g_link_retry[idx], 0, sizeof g_link_retry[idx]);
	g_link_retry[idx].layer_id = lid;
	return &g_link_retry[idx];
}

static void link_retry_clear(uint64_t lid) {
	LinkRetry *r = link_retry_slot(lid, false);
	if (r) memset(r, 0, sizeof *r);
}

/* Linked Smart Objects whose file changed get their pixels from the file again (one history step
 * each). On failure, wait 1/2/4/8s between retries, then stop with a message until the file changes. */
int m3_refresh_linked(Session *s) {
	static const double backoff_ms[4] = { 1000.0, 2000.0, 4000.0, 8000.0 };
	if (!s || !s->doc) return 0;
	double tnow = now_ms();
	int n = 0;
	for (int i = 0; i < s->doc->nlayers; i++) {
		const Layer *l = s->doc->layers[i];
		if (!m3_is_linked(l) || !plat_file_exists(l->smart->link)) continue;
		uint64_t mt = plat_file_mtime(l->smart->link);
		if (mt == 0 || mt == l->smart->link_mtime) continue;
		uint64_t lid = l->id;
		LinkRetry *r = link_retry_slot(lid, false);
		if (r && r->fail_mtime == mt) {
			if (r->gave_up || tnow < r->next_try_ms) continue;
		} else if (r) {
			r->fail_mtime = mt; r->fails = 0; r->next_try_ms = 0; r->gave_up = false;
		}
		wchar_t path[260];
		swprintf(path, sizeof path / sizeof path[0], L"%s", l->smart->link);
		if (layer_smart_replace_contents(s, i, path)) {
			SmartData *nsd = (SmartData *)s->doc->layers[i]->smart;
			if (nsd) nsd->link_mtime = mt;
			link_retry_clear(lid);
			n++;
		} else {
			r = link_retry_slot(lid, true);
			r->fail_mtime = mt;
			if (r->fails < 4) r->next_try_ms = tnow + backoff_ms[r->fails++];
			else if (!r->gave_up) {
				r->gave_up = true;
				snprintf(s->status, sizeof s->status, "Could not update linked Smart Object \"%s\"; waiting for file changes", s->doc->layers[i]->name);
			}
		}
	}
	return n;
}

/* Relink to File: new contents from `path`, and the link follows it. */
bool m3_relink(Session *s, const wchar_t *path) {
	if (!s || !s->doc || !path) return false;
	int idx = s->doc->active;
	if (idx < 0 || idx >= s->doc->nlayers || s->doc->layers[idx]->kind != LAYER_SMART) return false;
	SmartData *sd = layer_smart_mut(doc_layer_mut(s->doc, idx));
	wchar_t was[260];
	memcpy(was, sd->link, sizeof was);
	set_link(sd, path);
	if (layer_smart_replace_contents(s, idx, path)) return true;
	memcpy(sd->link, was, sizeof was);
	return false;
}

/* Convert to Embedded (one layer) / Embed All Linked: the pixels stay, the link goes. */
int m3_embed_linked(Session *s, bool all) {
	if (!s || !s->doc) return 0;
	int n = 0;
	for (int i = 0; i < s->doc->nlayers; i++) {
		if (!all && i != s->doc->active) continue;
		if (!m3_is_linked(s->doc->layers[i])) continue;
		set_link(layer_smart_mut(doc_layer_mut(s->doc, i)), NULL);
		n++;
	}
	if (n) history_push(s, all ? "Embed All Linked" : "Convert to Embedded");
	return n;
}

/* Convert to Linked: the contents are written to `path` and the layer links to it. */
bool m3_convert_to_linked(Session *s, const wchar_t *path) {
	if (!s || !s->doc || !path) return false;
	int idx = s->doc->active;
	if (idx < 0 || idx >= s->doc->nlayers || s->doc->layers[idx]->kind != LAYER_SMART) return false;
	const SmartData *sd = s->doc->layers[idx]->smart;
	if (!sd || !sd->raw || sd->raw_len == 0) return false;
	FILE *f = _wfopen(path, L"wb");
	bool ok = f && fwrite(sd->raw, 1, sd->raw_len, f) == sd->raw_len;
	if (f) ok = fclose(f) == 0 && ok;
	if (!ok) { snprintf(s->status, sizeof s->status, "Could not write the linked file"); return false; }
	set_link(layer_smart_mut(doc_layer_mut(s->doc, idx)), path);
	history_push(s, "Convert to Linked");
	return true;
}
