/* M3: Place/Linked Smart Objects, stack modes, Combine Shapes, layer locks, matting
 * (Defringe, Remove Black/White Matte), Duplicate and Export As. The dialogs live in the
 * shell; every function here changes the document in one history step. */
#define PC_MEM_TAG MEM_DOC
#include "engine.h"
#include "io.h"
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

/* The plain composite of the stored contents goes back into the Smart Object's source. */
static bool smart_recompose(Session *s, int idx) {
	if (idx < 0 || idx >= s->doc->nlayers || !s->doc->layers[idx]->smart) return false;
	Document *nd = smart_contents_doc(s, idx);
	if (!nd) return false;
	Layer *l = doc_layer_mut(s->doc, idx);
	int w = l->smart->src_w, h = l->smart->src_h;
	const int band = 128;
	float *buf = xmalloc((size_t)imax(w, 1) * band * 4 * sizeof(float));
	for (int y = 0; y < h; y += band) {
		Rect r = rect_make(0, y, w, imin(h, y + band));
		Rect nr = rect_isect(rect_make(0, y, nd->w, imin(nd->h, y + band)), rect_make(0, 0, nd->w, nd->h));
		if (!rect_is_empty(nr)) compose_region(nd, nr, buf);
		surface_write_rgba_region(&l->smart->source, r, buf);
	}
	xfree(buf);
	doc_free(nd);
	return true;
}

static const char *const STACK_NAMES[] = { "None", "Entropy", "Kurtosis", "Maximum", "Mean", "Median",
	"Minimum", "Range", "Skewness", "Standard Deviation", "Summation", "Variance" };

bool m3_stack_mode(Session *s, int kind /* 0 = None, 1..11 = the menu order */) {
	if (!s || !s->doc) return false;
	int idx = s->doc->active;
	if (idx < 0 || idx >= s->doc->nlayers) return false;
	const Layer *cl = s->doc->layers[idx];
	if (cl->kind != LAYER_SMART || !cl->smart) {
		snprintf(s->status, sizeof s->status, "Stack Mode needs a Smart Object");
		return false;
	}
	Rect ob = layer_tile_bounds(cl);
	if (kind <= 0) {
		if (!smart_recompose(s, idx)) return false;
	} else {
		Document *nd = smart_contents_doc(s, idx);
		if (!nd) {
			snprintf(s->status, sizeof s->status, "Stack Mode: this Smart Object holds one image, not layers");
			return false;
		}
		int n = 0;
		for (int i = 0; i < nd->nlayers; i++)
			if (nd->layers[i]->kind != LAYER_GROUP && nd->layers[i]->visible) n++;
		if (n < 2) {
			snprintf(s->status, sizeof s->status, "Stack Mode: the Smart Object needs two or more layers");
			doc_free(nd);
			return false;
		}
		int w = cl->smart->src_w, h = cl->smart->src_h;
		size_t np = (size_t)imax(w, 1) * imax(h, 1);
		float *out = xcalloc(np * 4, sizeof(float));
		float **in = xcalloc((size_t)n, sizeof(float *));
		int k = 0;
		for (int i = 0; i < nd->nlayers && k < n; i++) {
			if (nd->layers[i]->kind == LAYER_GROUP || !nd->layers[i]->visible) continue;
			in[k] = xcalloc(np * 4, sizeof(float));
			surface_read_rgba_region(&nd->layers[i]->pixels,
				rect_isect(rect_make(0, 0, w, h), doc_bounds(nd)), in[k]);
			k++;
		}
		/* the menu order is alphabetical, the enum order is not */
		static const StackModeKind KINDS[] = { STACK_ENTROPY, STACK_KURTOSIS, STACK_MAX, STACK_MEAN,
			STACK_MEDIAN, STACK_MIN, STACK_RANGE, STACK_SKEWNESS, STACK_STDDEV, STACK_SUM, STACK_VARIANCE };
		ops_stack_mode_rgba((const float *const *)in, n, np, KINDS[(kind - 1) % 11], out);
		for (int i = 0; i < n; i++) xfree(in[i]);
		xfree(in);
		Layer *lm = doc_layer_mut(s->doc, idx);
		surface_write_rgba_region(&lm->smart->source, rect_make(0, 0, w, h), out);
		xfree(out);
		doc_free(nd);
	}
	Layer *l = doc_layer_mut(s->doc, idx);
	smart_rebuild_layer(s->doc, l);
	session_refresh_layer_fx(s, l);
	session_invalidate(s, rect_union(ob, layer_tile_bounds(l)));
	char label[96];
	snprintf(label, sizeof label, "Stack Mode: %s", kind >= 0 && kind <= 11 ? STACK_NAMES[kind] : "?");
	history_push(s, label);
	return true;
}

/* ---------------------------------------------------------------- Combine Shapes */

/* The boolean mask of the selected shape layers over r, from their own alpha. */
static void shape_mask(Session *s, const int *idx, int n, int op, Rect r, uint8_t *mask) {
	int w = rect_w(r), h = rect_h(r);
	float *buf = xmalloc((size_t)w * h * 4 * sizeof(float));
	for (int k = 0; k < n; k++) {
		const Layer *l = s->doc->layers[idx[k]];
		surface_read_rgba_region(&l->pixels, r, buf);
		for (size_t i = 0; i < (size_t)w * h; i++) {
			bool in = buf[i * 4 + 3] > 0.5f;
			if (k == 0) mask[i] = in;
			else if (op == 0) mask[i] = mask[i] || in;
			else if (op == 1) mask[i] = mask[i] && !in;
			else if (op == 2) mask[i] = mask[i] && in;
			else mask[i] = mask[i] != in;
		}
	}
	xfree(buf);
}

static const char *const COMBINE_LABELS[] = { "Unite Shapes", "Subtract Front Shape",
	"Intersect Shape Areas", "Exclude Overlapping Shapes", "Merge Shape Components" };

/* Unite and Merge are exact paths: the shapes' subpaths in one path. Subtract, Intersect and
 * Exclude need real geometry, so their result is the exact boolean raster, kept as a layer. */
static bool combine_as_raster(Session *s, const int *idx, int n, int op, Rect r) {
	Document *d = s->doc;
	const ShapeData *front = d->layers[idx[n - 1]]->shape;
	uint8_t *mask = xcalloc((size_t)rect_w(r) * rect_h(r), 1);
	shape_mask(s, idx, n, op, r, mask);
	float *buf = xmalloc((size_t)rect_w(r) * rect_h(r) * 4 * sizeof(float));
	int on = 0;
	for (size_t i = 0; i < (size_t)rect_w(r) * rect_h(r); i++) {
		buf[i * 4] = front->fill_rgb[0];
		buf[i * 4 + 1] = front->fill_rgb[1];
		buf[i * 4 + 2] = front->fill_rgb[2];
		buf[i * 4 + 3] = mask[i] ? front->fill_rgb[3] : 0.0f;
		on += mask[i] != 0;
	}
	xfree(mask);
	if (on == 0) { xfree(buf); return false; }
	char name[96];
	doc_unique_layer_name(d, "Combined Shape", name, sizeof name);
	Layer nl;
	layer_init(&nl, d, name);
	int rw = rect_w(r), rh = rect_h(r);
	for (int y = 0; y < rh; y++) { /* write only the rows that have pixels: the rest stays empty */
		int x0 = 0, x1 = rw;
		while (x0 < rw && buf[((size_t)y * rw + x0) * 4 + 3] <= 0.0f) x0++;
		if (x0 >= rw) continue;
		while (x1 > x0 && buf[((size_t)y * rw + x1 - 1) * 4 + 3] <= 0.0f) x1--;
		surface_write_rgba_region(&nl.pixels, rect_make(r.x0 + x0, r.y0 + y, r.x0 + x1, r.y0 + y + 1),
			buf + ((size_t)y * rw + x0) * 4);
	}
	surface_prune(&nl.pixels);
	xfree(buf);
	int at = idx[n - 1];
	d->active = at;
	doc_insert_layer(d, at + 1, &nl);
	d->active = at + 1;
	for (int k = n - 1; k >= 0; k--) doc_remove_layer(d, idx[k]);
	d->active = imin(imax(at + 1 - n, 0), d->nlayers - 1);
	session_invalidate_layer(s, d->layers[d->active]);
	history_push(s, COMBINE_LABELS[op]);
	snprintf(s->status, sizeof s->status, "Combined: %d px (pixels, not a path)", on);
	return true;
}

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
	Rect r = rect_make(0, 0, 0, 0);
	for (int k = 0; k < n; k++) r = rect_union(r, layer_tile_bounds(d->layers[idx[k]]));
	r = rect_isect(r, doc_bounds(d));
	if (rect_is_empty(r)) return false;
	if (op != 0 && op != 4) return combine_as_raster(s, idx, n, op, r);
	ShapeData sd = *d->layers[idx[n - 1]]->shape; /* the front layer's fill and stroke */
	PathData *pd = xcalloc(1, sizeof *pd);
	int taken = 0;
	for (int k = 0; k < n; k++) {
		const PathData *src = d->layers[idx[k]]->shape->custom_path;
		if (!src) continue;
		for (int j = 0; j < src->nsub && pd->nsub < PATH_MAX_SUBPATHS; j++) {
			pd->subs[pd->nsub++] = src->subs[j];
			taken++;
		}
	}
	if (taken == 0) { xfree(pd); return false; }
	pd->refs = 1;
	snprintf(pd->name, sizeof pd->name, "Combined");
	sd.kind = SHAPE_CUSTOM;
	sd.custom_path = pd;
	sd.x = (float)r.x0; sd.y = (float)r.y0;
	sd.w = (float)rect_w(r); sd.h = (float)rect_h(r);
	sd.refs = 0;
	Layer nl;
	char name[96];
	doc_unique_layer_name(d, op == 4 ? "Merged Shapes" : "Combined Shape", name, sizeof name);
	layer_init(&nl, d, name);
	nl.kind = LAYER_SHAPE;
	ShapeData *ns = layer_shape_mut(&nl);
	*ns = sd;
	ns->refs = 1;
	ns->custom_path = path_retain(pd);
	layer_shape_rebuild(d, &nl);
	int at = idx[n - 1];
	d->active = at;
	doc_insert_layer(d, at + 1, &nl);
	d->active = at + 1;
	for (int k = n - 1; k >= 0; k--) doc_remove_layer(d, idx[k]);
	d->active = imin(imax(at + 1 - n, 0), d->nlayers - 1);
	session_invalidate_layer(s, d->layers[d->active]);
	history_push(s, COMBINE_LABELS[op]);
	snprintf(s->status, sizeof s->status, "Combined into %d subpath%s", pd->nsub, pd->nsub == 1 ? "" : "s");
	path_release(pd);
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

/* Defringe: every partly transparent pixel takes the colour of the opaque pixels near it,
 * within `width` px, before it is blended over the canvas. */
bool m3_defringe(Session *s, float width) {
	if (!s || !s->doc) return false;
	Document *d = s->doc;
	int idx = d->active;
	if (idx < 0 || idx >= d->nlayers || !doc_layer_can(d, idx, LOCK_ACT_PAINT, false)) return false;
	Layer *l = doc_layer_mut(d, idx);
	Rect b = surface_content_bounds(&l->pixels);
	if (rect_is_empty(b)) return false;
	Rect r = rect_isect(rect_make(b.x0 - 1, b.y0 - 1, b.x1 + 1, b.y1 + 1), doc_bounds(d));
	int w = rect_w(r), h = rect_h(r), rad = iclamp((int)ceilf(width), 1, 32);
	float *px = xmalloc((size_t)w * h * 4 * sizeof(float));
	surface_read_rgba_region(&l->pixels, r, px);
	float *src = xmalloc((size_t)w * h * 4 * sizeof(float));
	memcpy(src, px, (size_t)w * h * 4 * sizeof(float));
	for (int y = 0; y < h; y++) {
		for (int x = 0; x < w; x++) {
			size_t i = (size_t)y * w + x;
			float a = src[i * 4 + 3];
			if (a <= 0.01f || a >= 0.99f) continue;
			float sr = 0, sg = 0, sb = 0, sw = 0;
			for (int dy = -rad; dy <= rad; dy++) {
				int yy = y + dy;
				if ((unsigned)yy >= (unsigned)h) continue;
				for (int dx = -rad; dx <= rad; dx++) {
					int xx = x + dx;
					if ((unsigned)xx >= (unsigned)w) continue;
					size_t j = (size_t)yy * w + xx;
					if (src[j * 4 + 3] < 0.99f) continue;
					float wg = 1.0f / (1.0f + (float)(dx * dx + dy * dy));
					sr += src[j * 4] * wg; sg += src[j * 4 + 1] * wg; sb += src[j * 4 + 2] * wg; sw += wg;
				}
			}
			if (sw <= 0.0f) continue;
			float t = 1.0f - a;
			px[i * 4] = src[i * 4] * (1.0f - t) + (sr / sw) * t;
			px[i * 4 + 1] = src[i * 4 + 1] * (1.0f - t) + (sg / sw) * t;
			px[i * 4 + 2] = src[i * 4 + 2] * (1.0f - t) + (sb / sw) * t;
		}
	}
	surface_write_rgba_region(&l->pixels, r, px);
	xfree(src); xfree(px);
	session_invalidate_layer(s, l);
	history_push(s, "Defringe");
	return true;
}

/* Remove a black or white matte: the stored colour is a blend with the matte; divide it out. */
bool m3_remove_matte(Session *s, bool black) {
	if (!s || !s->doc) return false;
	Document *d = s->doc;
	int idx = d->active;
	if (idx < 0 || idx >= d->nlayers || !doc_layer_can(d, idx, LOCK_ACT_PAINT, false)) return false;
	Layer *l = doc_layer_mut(d, idx);
	Rect b = surface_content_bounds(&l->pixels);
	if (rect_is_empty(b)) return false;
	int w = rect_w(b), h = rect_h(b);
	float *px = xmalloc((size_t)w * h * 4 * sizeof(float));
	surface_read_rgba_region(&l->pixels, b, px);
	float base = black ? 0.0f : 1.0f;
	int touched = 0;
	for (size_t i = 0; i < (size_t)w * h; i++) {
		float a = px[i * 4 + 3];
		if (a <= 0.004f || a >= 0.996f) continue;
		for (int c = 0; c < 3; c++) {
			float v = (px[i * 4 + c] - (1.0f - a) * base) / a;
			px[i * 4 + c] = fclamp(v, 0.0f, 1.0f);
		}
		touched++;
	}
	surface_write_rgba_region(&l->pixels, b, px);
	xfree(px);
	session_invalidate_layer(s, l);
	history_push(s, black ? "Remove Black Matte" : "Remove White Matte");
	snprintf(s->status, sizeof s->status, "%d edge pixel%s cleaned", touched, touched == 1 ? "" : "s");
	return true;
}

/* ---------------------------------------------------------------- document */

bool m3_duplicate_doc(Session *s, bool merged) {
	if (!s || !s->doc) return false;
	Document *d = doc_clone(s->doc);
	if (!d) return false;
	d->id = next_id(); /* a clone copies the id; the copy is its own document */
	if (merged) {
		const int band = 128;
		float *buf = xmalloc((size_t)imax(d->w, 1) * band * 4 * sizeof(float));
		for (int i = d->nlayers - 1; i >= 0; i--) doc_remove_layer(d, i);
		Layer l;
		layer_init(&l, d, "Merged");
		for (int y = 0; y < d->h; y += band) {
			Rect r = rect_make(0, y, d->w, imin(d->h, y + band));
			compose_region(d, r, buf);
			surface_write_rgba_region(&l.pixels, r, buf);
		}
		doc_insert_layer(d, 0, &l);
		d->active = 0;
		xfree(buf);
	}
	char name[300];
	snprintf(name, sizeof name, "%.250s copy", d->name[0] ? d->name : "Untitled");
	snprintf(d->name, sizeof d->name, "%s", name);
	session_set_document(s, d, merged ? "Duplicate (merged)" : "Duplicate");
	return true;
}

/* ---------------------------------------------------------------- export */

/* A layer alone over the canvas, cropped to its content, as 8-bit RGBA. */
static uint8_t *layer_export_rgba(const Document *d, int idx, Rect *out_r) {
	Rect b = rect_isect(rect_union(surface_content_bounds(&d->layers[idx]->pixels), layer_fx_bounds(d->layers[idx])), doc_bounds(d));
	if (rect_is_empty(b)) b = rect_isect(rect_make(0, 0, 32, 32), doc_bounds(d));
	int w = imax(rect_w(b), 1), h = imax(rect_h(b), 1);
	float *buf = xmalloc((size_t)w * h * 4 * sizeof(float));
	Document *tmp = doc_clone(d);
	for (int i = 0; i < tmp->nlayers; i++) doc_layer_mut(tmp, i)->visible = (i == idx);
	compose_region(tmp, b, buf);
	doc_free(tmp);
	uint8_t *rgba = xmalloc((size_t)w * h * 4);
	for (size_t i = 0; i < (size_t)w * h * 4; i++)
		rgba[i] = (uint8_t)iclamp((int)lroundf(fclamp(buf[i], 0.0f, 1.0f) * 255.0f), 0, 255);
	xfree(buf);
	*out_r = b;
	return rgba;
}

bool m3_export_layer_as(Session *s, const wchar_t *path) {
	if (!s || !s->doc || !path || !path[0]) return false;
	Rect b;
	uint8_t *rgba = layer_export_rgba(s->doc, s->doc->active, &b);
	if (!rgba) return false;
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
	int done = 0;
	for (int i = 0; i < d->nlayers; i++) {
		if (d->layers[i]->kind == LAYER_GROUP) continue;
		if (selected_only) { if (!layer_is_selected(d, i)) continue; }
		else if (!d->layers[i]->visible) continue;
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

#define LINK_MAX 24
static struct { uint64_t layer_id; wchar_t path[520]; } g_links[LINK_MAX];
static int g_nlinks;
static struct { uint64_t layer_id, mtime; } g_seen[LINK_MAX];
static int g_nseen;

static uint64_t seen_mtime(uint64_t id) {
	for (int i = 0; i < g_nseen; i++) if (g_seen[i].layer_id == id) return g_seen[i].mtime;
	return 0;
}

static void note_mtime(uint64_t id, uint64_t mt) {
	for (int i = 0; i < g_nseen; i++) if (g_seen[i].layer_id == id) { g_seen[i].mtime = mt; return; }
	if (g_nseen < LINK_MAX) { g_seen[g_nseen].layer_id = id; g_seen[g_nseen].mtime = mt; g_nseen++; }
}

static void link_set(uint64_t id, const wchar_t *path) {
	for (int i = 0; i < g_nlinks; i++)
		if (g_links[i].layer_id == id) {
			wcsncpy(g_links[i].path, path, 520 - 1);
			g_links[i].path[520 - 1] = 0;
			return;
		}
	if (g_nlinks < LINK_MAX) {
		g_links[g_nlinks].layer_id = id;
		wcsncpy(g_links[g_nlinks].path, path, 520 - 1);
		g_links[g_nlinks].path[520 - 1] = 0;
		g_nlinks++;
	}
}

bool m3_is_linked(uint64_t layer_id) {
	for (int i = 0; i < g_nlinks; i++) if (g_links[i].layer_id == layer_id) return true;
	return false;
}

const wchar_t *m3_linked_path(uint64_t layer_id) {
	for (int i = 0; i < g_nlinks; i++) if (g_links[i].layer_id == layer_id) return g_links[i].path;
	return NULL;
}

static void link_drop(uint64_t layer_id) {
	for (int i = 0; i < g_nlinks; i++)
		if (g_links[i].layer_id == layer_id) { g_links[i] = g_links[--g_nlinks]; return; }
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
	Layer *nl = doc_layer_mut(d, d->active);
	if (linked) link_set(nl->id, path);
	session_invalidate_layer(s, nl);
	history_push(s, linked ? "Place Linked" : "Place Embedded");
	snprintf(s->status, sizeof s->status, "Placed %s%s", unique, linked ? " (linked)" : "");
	return true;
}

/* Linked Smart Objects whose file changed get their pixels from the file again. */
int m3_refresh_linked(Session *s) {
	if (!s || !s->doc) return 0;
	int n = 0;
	for (int i = 0; i < s->doc->nlayers; i++) {
		uint64_t id = s->doc->layers[i]->id;
		const wchar_t *path = m3_linked_path(id);
		if (!path || s->doc->layers[i]->kind != LAYER_SMART) continue;
		if (!plat_file_exists(path)) continue;
		uint64_t mt = plat_file_mtime(path);
		if (mt == 0 || mt == seen_mtime(id)) continue;
		if (layer_smart_replace_contents(s, i, path)) { note_mtime(id, mt); n++; }
	}
	return n;
}

bool m3_relink(Session *s, const wchar_t *path) {
	if (!s || !s->doc || !path) return false;
	int idx = s->doc->active;
	if (idx < 0 || idx >= s->doc->nlayers) return false;
	if (!layer_smart_replace_contents(s, idx, path)) return false;
	link_set(s->doc->layers[idx]->id, path);
	return true;
}

int m3_embed_all_linked(Session *s) {
	if (!s || !s->doc) return 0;
	int n = 0;
	for (int i = 0; i < s->doc->nlayers; i++) {
		if (s->doc->layers[i]->kind != LAYER_SMART) continue;
		if (m3_is_linked(s->doc->layers[i]->id)) { link_drop(s->doc->layers[i]->id); n++; }
	}
	if (n) history_push(s, "Embed All Linked");
	return n;
}
