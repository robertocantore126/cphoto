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

	session_close_document(&s);
	printf("test_f1_cmds: %s\n", g_fail ? "FAILED" : "OK");
	return g_fail ? 1 : 0;
}
