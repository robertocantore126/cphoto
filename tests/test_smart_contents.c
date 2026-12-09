/* Gate: Smart Object contents, as Photoshop has them.
 * 1. Convert to Smart Object on a group keeps its layers inside (a layered .pcc) and draws the same.
 * 2. Convert to Layers gives them back, with fresh ids, and draws the same.
 * 3. Edit Contents: the contents file, edited and saved, updates the Smart Object in place.
 * 4. Replace Contents keeps the transform (a 30 degree turn and the scale) for a source of another size.
 * 5. A pixel tool rasterizes a Smart Object first, as a step of its own (no prompt, and no
 *    empty new layer above); a cancelled drag gives the rasterize back: no stroke, no rasterize. */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "compose_ref.h"
#include "io.h"
#include "plat.h"
#include "trace/trace.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fail, g_checks;

static void check(bool ok, const char *what) {
	g_checks++;
	printf("  %-72s %s\n", what, ok ? "ok" : "FAIL");
	if (!ok) g_fail++;
}

/* The document's picture by the reference compositor, 8-bit. */
static uint8_t *picture(const Document *d) {
	size_t n = (size_t)d->w * d->h;
	float *buf = xmalloc(n * 4 * sizeof(float));
	uint8_t *px = xmalloc(n * 4);
	compose_ref_region(d, doc_bounds(d), 0, buf);
	compose_store_premul_rgba8(px, d->w, 0, 0, d->w, d->h, buf);
	xfree(buf);
	return px;
}

static int max_diff(const uint8_t *a, const uint8_t *b, size_t n) {
	int m = 0;
	for (size_t i = 0; i < n * 4; i++) m = imax(m, abs((int)a[i] - (int)b[i]));
	return m;
}

static void fill(Session *s, Rect r, float red, float green, float blue) {
	Layer *l = doc_layer_mut(s->doc, s->doc->active);
	float c[4] = { red, green, blue, 1.0f };
	surface_fill_rect(&l->pixels, r, c);
	session_invalidate_layer(s, l);
	history_push(s, "Fill");
}

static int find_kind(const Document *d, LayerKind k) {
	for (int i = d->nlayers - 1; i >= 0; i--) if (d->layers[i]->kind == k) return i;
	return -1;
}

static double edge_angle(const SmartData *sd) { return atan2(sd->quad[1][1] - sd->quad[0][1], sd->quad[1][0] - sd->quad[0][0]); }
static double edge_len(const SmartData *sd) { return hypot(sd->quad[1][0] - sd->quad[0][0], sd->quad[1][1] - sd->quad[0][1]); }

int main(void) {
	par_init(); trace_init();
	printf("test_smart_contents: layered Smart Objects, Edit / Replace Contents, eraser\n");
	Session s;
	session_init(&s, (Services){ 0 });
	session_new_document(&s, 320, 220, 2, "smart-contents");
	Layer *bg = doc_layer_mut(s.doc, 0);
	float white[4] = { 1, 1, 1, 1 };
	surface_fill_rect(&bg->pixels, doc_bounds(s.doc), white);

	/* a group: two layers (one Multiply, one masked), the group at 70% */
	cmd_run(&s, "layer.new");
	int a = s.doc->active;
	fill(&s, rect_make(-30, 30, 150, 140), 0.9f, 0.3f, 0.1f); /* runs off the left edge */
	cmd_run(&s, "layer.new");
	fill(&s, rect_make(90, 60, 230, 190), 0.2f, 0.4f, 0.9f);
	doc_layer_mut(s.doc, s.doc->active)->blend = BLEND_MULTIPLY;
	layer_select(&s, a);
	layer_select_range(&s, s.doc->nlayers - 1);
	int g = layer_group_selected(&s);
	doc_layer_mut(s.doc, g)->opacity = 0.7f;
	doc_layer_mut(s.doc, g)->blend = BLEND_NORMAL;
	session_invalidate_layer(&s, s.doc->layers[g]);
	int n0 = s.doc->nlayers;
	uint8_t *before = picture(s.doc);
	size_t np = (size_t)s.doc->w * s.doc->h;

	/* 1 */
	layer_select(&s, g);
	check(layer_convert_selection_to_smart(&s), "Convert to Smart Object on a group");
	int si = find_kind(s.doc, LAYER_SMART);
	const Layer *sl = si >= 0 ? s.doc->layers[si] : NULL;
	check(sl && s.doc->nlayers == n0 - 2, "the group and its two layers became one Smart Object");
	check(sl && sl->smart->raw_len > 0 && !strcmp(sl->smart->ext, "pcc"), "it keeps them as a layered document");
	check(sl && sl->smart->quad[0][0] == -30.0, "its source reaches the off-canvas part (x from -30)");
	uint8_t *after = picture(s.doc);
	int md = max_diff(before, after, np);
	printf("    max difference after converting: %d/255\n", md);
	check(md <= 1, "it draws as the group did");
	xfree(after);

	/* 2 */
	check(layer_smart_convert_to_layers(&s, si), "Convert to Layers");
	int gi = find_kind(s.doc, LAYER_GROUP);
	int kids = 0;
	for (int i = 0; i < s.doc->nlayers; i++) if (gi >= 0 && s.doc->layers[i]->parent_id == s.doc->layers[gi]->id) kids++;
	check(gi >= 0 && kids == 2 && s.doc->nlayers == n0, "the layers come back in a group");
	bool unique = true;
	for (int i = 0; i < s.doc->nlayers; i++)
		for (int k = i + 1; k < s.doc->nlayers; k++) unique &= s.doc->layers[i]->id != s.doc->layers[k]->id;
	check(unique, "with ids of their own");
	after = picture(s.doc);
	md = max_diff(before, after, np);
	printf("    max difference after converting back: %d/255\n", md);
	check(md <= 1, "and draw as before");
	xfree(after);
	cmd_run(&s, "edit.undo");
	si = find_kind(s.doc, LAYER_SMART);
	check(si >= 0, "undo gives the Smart Object back");

	/* 3 */
	wchar_t path[400];
	check(si >= 0 && layer_smart_write_edit_file(&s, si, path, 400), "Edit Contents writes the contents");
	char err[256];
	Document *nd = io_open(path, err, sizeof err);
	check(nd && nd->nlayers >= 3, "the contents open as layers (group + 2)");
	if (nd) {
		int top = nd->nlayers - 1; /* the group: paint on a layer inside */
		int li = top - 1;
		Layer *el = doc_layer_mut(nd, li);
		float green[4] = { 0.1f, 0.8f, 0.2f, 1.0f };
		surface_fill_rect(&el->pixels, rect_make(0, 0, 40, 40), green);
		check(io_save(nd, path, 90, err, sizeof err), "the edited contents are saved");
		doc_free(nd);
	}
	double q0[4][2];
	memcpy(q0, s.doc->layers[si]->smart->quad, sizeof q0);
	uint8_t *pre = picture(s.doc);
	check(layer_smart_update_from_file(&s, s.doc->layers[si]->id, path), "the Smart Object updates from the saved file");
	sl = s.doc->layers[si];
	check(!memcmp(q0, sl->smart->quad, sizeof q0), "in place (same transform)");
	after = picture(s.doc);
	const uint8_t *p = after + ((size_t)45 * s.doc->w + 5) * 4; /* (5,45): inside the edit, at (35,15) in the contents (origin -30,30) */
	check(max_diff(pre, after, np) > 50 && p[1] > p[0], "and shows the edit");
	xfree(after); xfree(pre);
	plat_file_delete(path);

	/* 4 */
	Rect b = engine_transform_bounds(s.doc, sl);
	double cx = (b.x0 + b.x1) * 0.5, cy = (b.y0 + b.y1) * 0.5, an = 30.0 * 3.14159265358979 / 180.0;
	double sr[4] = { b.x0, b.y0, b.x1, b.y1 }, q[4][2];
	double cs[4][2] = { { b.x0, b.y0 }, { b.x1, b.y0 }, { b.x1, b.y1 }, { b.x0, b.y1 } };
	for (int i = 0; i < 4; i++) {
		double dx = (cs[i][0] - cx) * 0.5, dy = (cs[i][1] - cy) * 0.5; /* half size, turned */
		q[i][0] = cx + cos(an) * dx - sin(an) * dy;
		q[i][1] = cy + sin(an) * dx + cos(an) * dy;
	}
	layer_select(&s, si);
	check(engine_transform_apply_quad(&s, sr, q, INTERP_BICUBIC, "Turn"), "the Smart Object is scaled to 50% and turned 30 degrees");
	sl = s.doc->layers[si];
	double ang0 = edge_angle(sl->smart), scale0 = edge_len(sl->smart) / sl->smart->src_w;
	float clear[4] = { 0, 0, 0, 0 };
	Document *rd = doc_new(100, 60, MODE_RGB, SAMPLE_U8, clear, "replacement");
	Layer *rl = doc_layer_mut(rd, 0);
	float pink[4] = { 0.9f, 0.2f, 0.6f, 1.0f };
	surface_fill_rect(&rl->pixels, rect_make(0, 0, 100, 60), pink);
	wchar_t rpath[400];
	plat_temp_dir(L"cphoto-smart", rpath, 360);
	wcscat(rpath, L"\\gate-replacement.pcc");
	check(io_save(rd, rpath, 90, err, sizeof err), "a 100x60 replacement is saved");
	doc_free(rd);
	check(layer_smart_replace_contents(&s, si, rpath), "Replace Contents");
	sl = s.doc->layers[si];
	double ang1 = edge_angle(sl->smart), scale1 = edge_len(sl->smart) / sl->smart->src_w;
	printf("    angle %.3f -> %.3f deg, scale %.4f -> %.4f\n", ang0 * 57.2958, ang1 * 57.2958, scale0, scale1);
	check(sl->smart->src_w == 100 && fabs(ang1 - ang0) < 1e-6, "keeps the 30 degree turn");
	check(fabs(scale1 - scale0) < 1e-6, "and the 50% scale");
	plat_file_delete(rpath);

	/* 5 */
	int nl = s.doc->nlayers;
	layer_select(&s, si);
	int hpos = s.hist_pos;
	session_set_tool(&s, TOOL_ERASER);
	tool_down(&s, 160, 110, 1.0f, 0);
	tool_move(&s, 170, 115, 1.0f, 0);
	tool_cancel(&s);
	check(s.doc->layers[si]->kind == LAYER_SMART && s.hist_pos == hpos,
		"a cancelled eraser drag leaves the Smart Object, with no step");
	tool_down(&s, 160, 110, 1.0f, 0);
	tool_move(&s, 170, 115, 1.0f, 0);
	tool_up(&s, 170, 115, 0);
	check(s.doc->layers[si]->kind == LAYER_RASTER && s.doc->nlayers == nl,
		"the eraser rasterizes it and erases, without adding a layer");
	check(s.hist_pos == hpos + 2 && !strcmp(s.hist[hpos + 1].label, "Rasterize Smart Object"),
		"as two steps: Rasterize Smart Object, then the eraser");
	check(layer_convert_to_smart(&s, si), "convert it back to a Smart Object");
	int h2 = s.hist_pos;
	session_set_tool(&s, TOOL_BRUSH);
	tool_down(&s, 160, 110, 1.0f, 0);
	tool_move(&s, 170, 115, 1.0f, 0);
	tool_up(&s, 170, 115, 0);
	check(s.doc->layers[si]->kind == LAYER_RASTER && s.doc->nlayers == nl,
		"the brush rasterizes it and paints on it, no layer above");
	check(s.hist_pos == h2 + 2, "as two steps of its own");

	xfree(before);
	session_close_document(&s);
	printf("test_smart_contents: %s (%d checks, %d failed)\n", g_fail ? "FAILED" : "OK", g_checks, g_fail);
	return g_fail ? 1 : 0;
}
