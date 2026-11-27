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

	check(cmd_run(&s, "layer.align.leftEdges"), "F1: layer.align.leftEdges");
	Rect b = surface_tile_bounds(&doc_active(s.doc)->pixels);
	check(b.x0 == 0, "F1: layer aligned to left edge (x0 == 0)");

	check(cmd_run(&s, "image.autoTone"), "F1: image.autoTone");
	check(cmd_run(&s, "image.autoContrast"), "F1: image.autoContrast");
	check(cmd_run(&s, "image.autoColor"), "F1: image.autoColor");
	check(cmd_run(&s, "layer.arrange.sendToBack"), "F1: layer.arrange.sendToBack");

	session_close_document(&s);
	printf("test_f1_cmds: %s\n", g_fail ? "FAILED" : "OK");
	return g_fail ? 1 : 0;
}
