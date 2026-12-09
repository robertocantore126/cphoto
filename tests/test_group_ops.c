/* Gate: Group operations — Ctrl+C/V/X on groups & multi-selection, Ctrl+J on multi-selection,
 * and Free Transform (bounds, can_start, apply_quad) on groups including nested subgroups & shapes. */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "ops_vector.h"
#include "trace/trace.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static int fail(const char *msg) {
	fprintf(stderr, "FAIL: %s\n", msg);
	return 1;
}

static void fill_box(Layer *l, int x0, int y0, int x1, int y1, float r, float g, float b) {
	float c[4] = { r, g, b, 1.0f };
	for (int y = y0; y < y1; y++)
		for (int x = x0; x < x1; x++)
			surface_write_pixel(&l->pixels, x, y, c);
}

static int add_layer(Session *s, const char *name, uint64_t pid) {
	Layer l;
	layer_init(&l, s->doc, name);
	l.parent_id = pid;
	s->doc->active = doc_insert_above_active(s->doc, &l);
	return s->doc->active;
}

int main(void) {
	trace_init();
	Session s;
	session_init(&s, (Services){ 0 });
	session_set_document(&s, doc_new(256, 256, MODE_RGB, SAMPLE_U8, NULL, "grp"), "grp");

	/* Build Group1 containing RasterA + SubGroup(RasterB). */
	int idx_a = add_layer(&s, "RasterA", 0);
	fill_box(doc_layer_mut(s.doc, idx_a), 20, 20, 60, 60, 1, 0, 0);
	int idx_b = add_layer(&s, "RasterB", 0);
	fill_box(doc_layer_mut(s.doc, idx_b), 80, 20, 120, 60, 0, 1, 0);

	/* Put RasterB into SubGroup, then group RasterA + SubGroup into Group1. */
	Layer sg;
	layer_init(&sg, s.doc, "SubGroup");
	sg.kind = LAYER_GROUP;
	sg.expanded = true;
	uint64_t sub_id = sg.id;
	doc_layer_mut(s.doc, idx_b)->parent_id = sub_id;
	int sub_i = doc_insert_layer(s.doc, idx_b + 1, &sg);
	if (sub_i < 0) return fail("failed to create SubGroup");
	layer_select(&s, idx_a);
	layer_select_toggle(&s, sub_i);
	int grp_i = layer_group_selected(&s);
	if (grp_i < 0 || s.doc->layers[grp_i]->kind != LAYER_GROUP) return fail("failed to create Group1");
	layer_rename(&s, grp_i, "Group1");
	int before_n = s.doc->nlayers; /* Base + RasterA + RasterB + SubGroup + Group1 = 5 */

	/* 1. Ctrl+C / Ctrl+V on Group1 duplicates the entire 4-layer group hierarchy. */
	layer_select(&s, grp_i);
	cmd_copy(&s);
	if (!cmd_can_paste(&s)) return fail("cmd_can_paste false after copying group");
	cmd_paste(&s);
	if (s.doc->nlayers != before_n + 4) return fail("Ctrl+C/V on group did not duplicate all 4 layers");
	const Layer *pasted_grp = doc_active(s.doc);
	if (!pasted_grp || pasted_grp->kind != LAYER_GROUP) return fail("pasted active layer is not a group");
	if (pasted_grp->id == s.doc->layers[grp_i]->id) return fail("pasted group reused original id");
	/* Verify nested subgroup and both raster children are descendants of pasted_grp. */
	int desc_count = 0;
	for (int k = 0; k < s.doc->nlayers; k++)
		if (doc_is_descendant(s.doc, k, pasted_grp->id)) desc_count++;
	if (desc_count != 3) return fail("pasted group missing remapped nested children");

	/* 2. Ctrl+X on pasted group cuts and removes all 4 layers; Ctrl+V restores them. */
	if (!cmd_can_cut(&s)) return fail("cmd_can_cut false on unlocked group");
	cmd_cut(&s);
	if (s.doc->nlayers != before_n) return fail("Ctrl+X on group did not delete all 4 layers");
	cmd_paste(&s);
	if (s.doc->nlayers != before_n + 4) return fail("Ctrl+V after Ctrl+X did not restore group");

	/* 3. Free Transform on Group1: bounds cover both RasterA (20..60) and RasterB (80..120). */
	layer_select(&s, grp_i);
	char err[128] = { 0 };
	if (!engine_transform_can_start(&s, err, sizeof err)) return fail("engine_transform_can_start failed on Group1");
	Rect gb = engine_transform_bounds(s.doc, s.doc->layers[grp_i]);
	if (gb.x0 != 20 || gb.y0 != 20 || gb.x1 != 120 || gb.y1 != 60)
		return fail("engine_transform_bounds wrong for nested group");
	/* Shift Group1 by (+20, +30) via quad transform. */
	double sr[4] = { 20, 20, 120, 60 };
	double q[4][2] = { { 40, 50 }, { 140, 50 }, { 140, 90 }, { 40, 90 } };
	if (!engine_transform_apply_quad(&s, sr, q, INTERP_BICUBIC, "Transform Group"))
		return fail("engine_transform_apply_quad failed on Group1");
	Rect gb2 = engine_transform_bounds(s.doc, s.doc->layers[grp_i]);
	if (gb2.x0 != 40 || gb2.y0 != 50 || gb2.x1 != 140 || gb2.y1 != 90)
		return fail("Group1 children did not transform to expected bounds");

	/* 4. Multi-selected layers Ctrl+J (layer_duplicate_selected) duplicates all selected layers. */
	int n_before_dup = s.doc->nlayers;
	layer_select(&s, grp_i);
	layer_select_toggle(&s, s.doc->nlayers - 1); /* both Group1 and pasted group */
	if (!layer_duplicate_selected(&s)) return fail("layer_duplicate_selected failed");
	if (s.doc->nlayers != n_before_dup + 8) return fail("layer_duplicate_selected did not duplicate both groups");

	session_close_document(&s);
	printf("PASS: test_group_ops (Ctrl+C/V/X on nested groups, Ctrl+J multi-dup, group Free Transform)\n");
	return 0;
}
