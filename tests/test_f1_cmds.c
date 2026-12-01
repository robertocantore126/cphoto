#include "engine.h"
#include "trace/trace.h"
#include <stdio.h>

static int g_fail = 0;
static void check(bool ok, const char *msg) {
	if (!ok) { printf("  FAIL: %s\n", msg); g_fail++; }
	else printf("  %-58s ok\n", msg);
}

int main(void) {
	trace_init();
	Session s = { 0 };
	session_init(&s, (Services){ 0 });
	session_new_document(&s, 256, 256, 0, "f1-cmds");
	cmd_run(&s, "layer.new");
	float red[4] = { 0.8f, 0.2f, 0.1f, 1.0f };
	surface_fill_rect(&doc_layer_mut(s.doc, 1)->pixels, rect_make(20, 30, 80, 90), red);

	check(cmd_run(&s, "layer.layerMask.revealAll") && doc_active(s.doc)->has_mask, "F1: layer.layerMask.revealAll adds mask");
	check(cmd_run(&s, "layer.layerMask.delete") && !doc_active(s.doc)->has_mask, "F1: layer.layerMask.delete removes mask");
	check(cmd_run(&s, "layer.layerMask.hideAll") && doc_active(s.doc)->has_mask, "F1: layer.layerMask.hideAll adds mask");
	check(cmd_run(&s, "layer.layerMask.apply") && !doc_active(s.doc)->has_mask, "F1: layer.layerMask.apply applies mask");

	/* Single undo step for mask from transparency */
	surface_fill_rect(&doc_layer_mut(s.doc, 1)->pixels, rect_make(20, 30, 80, 90), red);
	int h0 = s.nhist;
	check(cmd_run(&s, "layer.layerMask.fromTransparency") && doc_active(s.doc)->has_mask, "F1: fromTransparency adds mask");
	check(s.nhist == h0 + 1, "F1: fromTransparency pushes exactly 1 undo step");

	/* Align uses actual pixel bounds and moves mask together */
	check(cmd_run(&s, "layer.align.leftEdges"), "F1: layer.align.leftEdges");
	Rect b = surface_content_bounds(&doc_active(s.doc)->pixels);
	check(b.x0 == 0 && b.x1 == 60 && b.y0 == 30 && b.y1 == 90, "F1: layer aligned to exact pixel left edge (0..60)");
	float m_in = 0.0f, m_out = 1.0f;
	surface_read_mask_region(&doc_active(s.doc)->mask, rect_make(5, 35, 6, 36), &m_in);
	surface_read_mask_region(&doc_active(s.doc)->mask, rect_make(70, 35, 71, 36), &m_out);
	check(m_in > 0.9f && m_out < 0.1f, "F1: layer mask moved with layer on align");
	cmd_run(&s, "layer.layerMask.delete");

	/* Reverse produces exact reversed order */
	cmd_run(&s, "layer.new");
	cmd_run(&s, "layer.new");
	uint64_t id1 = s.doc->layers[1]->id, id2 = s.doc->layers[2]->id, id3 = s.doc->layers[3]->id;
	check(cmd_run(&s, "layer.arrange.reverse"), "F1: layer.arrange.reverse");
	check(s.doc->layers[1]->id == id3 && s.doc->layers[2]->id == id2 && s.doc->layers[3]->id == id1,
		"F1: layer.arrange.reverse produces exact reversed order");

	/* Distribute moves middle layer evenly between outer layers */
	surface_clear(&doc_layer_mut(s.doc, 1)->pixels);
	surface_clear(&doc_layer_mut(s.doc, 2)->pixels);
	surface_clear(&doc_layer_mut(s.doc, 3)->pixels);
	surface_fill_rect(&doc_layer_mut(s.doc, 1)->pixels, rect_make(0, 0, 20, 20), red);
	surface_fill_rect(&doc_layer_mut(s.doc, 2)->pixels, rect_make(30, 0, 50, 20), red);
	surface_fill_rect(&doc_layer_mut(s.doc, 3)->pixels, rect_make(200, 0, 220, 20), red);
	doc_layer_mut(s.doc, 1)->selected = true;
	doc_layer_mut(s.doc, 2)->selected = true;
	doc_layer_mut(s.doc, 3)->selected = true;
	check(cmd_run(&s, "layer.distribute.leftEdges"), "F1: layer.distribute.leftEdges");
	Rect db = surface_content_bounds(&s.doc->layers[2]->pixels);
	check(db.x0 == 100, "F1: middle layer distributed to x0 == 100");

	check(cmd_run(&s, "image.autoTone"), "F1: image.autoTone");
	check(cmd_run(&s, "image.autoContrast"), "F1: image.autoContrast");
	check(cmd_run(&s, "image.autoColor"), "F1: image.autoColor");
	check(cmd_run(&s, "layer.arrange.sendToBack"), "F1: layer.arrange.sendToBack");

	/* Multi-layer Ctrl+click selection + Group Layers puts all selected layers inside the group. */
	session_close_document(&s);
	session_new_document(&s, 128, 128, 0, "group-multi");
	cmd_run(&s, "layer.new"); /* idx 1 */
	cmd_run(&s, "layer.new"); /* idx 2 */
	cmd_run(&s, "layer.new"); /* idx 3 */
	uint64_t g1 = s.doc->layers[1]->id, g2 = s.doc->layers[2]->id, g3 = s.doc->layers[3]->id;
	layer_select(&s, 1);
	layer_select_toggle(&s, 3); /* non-contiguous Ctrl+click: 1 and 3 selected, 2 unselected */
	check(layer_selected_count(s.doc) == 2 && layer_is_selected(s.doc, 1) && layer_is_selected(s.doc, 3),
		"ctrl+click toggle selects non-contiguous layers 1 and 3");
	check(cmd_run(&s, "layer.groupLayers"), "layer.groupLayers groups selected layers");
	const Layer *grp = doc_active(s.doc);
	check(grp && grp->kind == LAYER_GROUP, "active layer after groupLayers is the new group");
	int i1 = doc_find_layer_by_id(s.doc, g1), i2 = doc_find_layer_by_id(s.doc, g2), i3 = doc_find_layer_by_id(s.doc, g3);
	check(i1 >= 0 && s.doc->layers[i1]->parent_id == grp->id &&
		i3 >= 0 && s.doc->layers[i3]->parent_id == grp->id &&
		i2 >= 0 && s.doc->layers[i2]->parent_id == 0,
		"new group contains both selected layers and leaves unselected layer outside");

	/* Ctrl+click including Background layer + non-bg layer groups the non-bg layer cleanly. */
	layer_select(&s, 0);
	layer_select_toggle(&s, i2);
	check(cmd_run(&s, "layer.groupLayers"), "layer.groupLayers enabled with bg + regular layer selected");
	const Layer *grp2 = doc_active(s.doc);
	int i2_new = doc_find_layer_by_id(s.doc, g2);
	check(grp2 && grp2->kind == LAYER_GROUP && i2_new >= 0 && s.doc->layers[i2_new]->parent_id == grp2->id &&
		s.doc->layers[0]->parent_id == 0,
		"bg stays ungrouped while selected regular layer moves into group");

	session_close_document(&s);
	printf("test_f1_cmds: %s\n", g_fail ? "FAILED" : "OK");
	return g_fail ? 1 : 0;
}
