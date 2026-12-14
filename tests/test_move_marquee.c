/* Gate: Move tool marquee drag on empty space multi-selects visible unlocked layers (like PS). */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "trace/trace.h"
#include <stdio.h>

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

static int add_layer(Session *s, const char *name) {
	Layer l;
	layer_init(&l, s->doc, name);
	s->doc->active = doc_insert_above_active(s->doc, &l);
	return s->doc->active;
}

int main(void) {
	trace_init();
	Session s;
	session_init(&s, (Services){ 0 });
	session_set_document(&s, doc_new(256, 256, MODE_RGB, SAMPLE_U8, NULL, "mq"), "mq");
	s.tool = TOOL_MOVE;
	s.move_auto_select = true;

	/* Layer 0: Background (locked). */
	Layer *bg = doc_layer_mut(s.doc, 0);
	bg->is_background = true;
	bg->locks.all = true;
	fill_box(bg, 0, 0, 256, 256, 1, 1, 1);

	/* Layer 1: visible, unlocked at (20..60, 20..60). */
	int idx_a = add_layer(&s, "A");
	fill_box(doc_layer_mut(s.doc, idx_a), 20, 20, 60, 60, 1, 0, 0);

	/* Layer 2: visible, unlocked at (80..120, 20..60). */
	int idx_b = add_layer(&s, "B");
	fill_box(doc_layer_mut(s.doc, idx_b), 80, 20, 120, 60, 0, 1, 0);

	/* Layer 3: locked position at (40..100, 30..70) — must NOT be selected. */
	int idx_locked = add_layer(&s, "Locked");
	fill_box(doc_layer_mut(s.doc, idx_locked), 40, 30, 100, 70, 0, 0, 1);
	doc_layer_mut(s.doc, idx_locked)->locks.position = true;

	/* Layer 4: hidden at (40..100, 30..70) — must NOT be selected. */
	int idx_hidden = add_layer(&s, "Hidden");
	fill_box(doc_layer_mut(s.doc, idx_hidden), 40, 30, 100, 70, 1, 1, 0);
	doc_layer_mut(s.doc, idx_hidden)->visible = false;

	/* Layer 5: visible, unlocked far away at (180..220, 180..220) — outside box. */
	int idx_far = add_layer(&s, "Far");
	fill_box(doc_layer_mut(s.doc, idx_far), 180, 180, 220, 220, 1, 0, 1);

	/* Start on empty space (5, 5) — only locked background is there — drag over (5..140, 5..90). */
	tool_down(&s, 5.0, 5.0, 1.0f, 0);
	if (!s.dragging || !s.move_marquee) return fail("expected move_marquee to start on empty/locked space");
	tool_move(&s, 140.0, 90.0, 1.0f, 0);
	tool_up(&s, 140.0, 90.0, 0);

	if (s.move_marquee) return fail("move_marquee not cleared on release");
	if (layer_selected_count(s.doc) != 2) return fail("expected exactly 2 visible unlocked layers selected");
	if (!layer_is_selected(s.doc, idx_a) || !layer_is_selected(s.doc, idx_b))
		return fail("layers A and B should both be selected");
	if (layer_is_selected(s.doc, 0) || layer_is_selected(s.doc, idx_locked) ||
		layer_is_selected(s.doc, idx_hidden) || layer_is_selected(s.doc, idx_far))
		return fail("locked, hidden, or out-of-box layer was wrongly selected");

	/* Shift+marquee over Far adds it to the existing selection (3 total). */
	tool_down(&s, 170.0, 170.0, 1.0f, KMOD_SHIFT);
	tool_move(&s, 230.0, 230.0, 1.0f, KMOD_SHIFT);
	tool_up(&s, 230.0, 230.0, KMOD_SHIFT);
	if (layer_selected_count(s.doc) != 3 || !layer_is_selected(s.doc, idx_far))
		return fail("Shift+marquee did not add Far to selection");

	/* Alt+drag: only layers fully inside. (5..100, 5..90) holds A, cuts B (80..120): A alone. */
	tool_down(&s, 5.0, 5.0, 1.0f, KMOD_ALT);
	if (!s.move_marquee || !s.move_marquee_whole) return fail("Alt+drag did not start the fully-inside marquee");
	tool_move(&s, 100.0, 90.0, 1.0f, KMOD_ALT);
	tool_up(&s, 100.0, 90.0, KMOD_ALT);
	if (layer_selected_count(s.doc) != 1 || !layer_is_selected(s.doc, idx_a))
		return fail("Alt+marquee must take A, fully inside, and leave B, cut by it");

	/* It starts on a layer too (over B), instead of moving it; edges touching count as inside. */
	int hist = s.nhist;
	tool_down(&s, 120.0, 60.0, 1.0f, KMOD_ALT);
	tool_move(&s, 20.0, 20.0, 1.0f, KMOD_ALT);
	tool_up(&s, 20.0, 20.0, KMOD_ALT);
	if (layer_selected_count(s.doc) != 2 || !layer_is_selected(s.doc, idx_a) || !layer_is_selected(s.doc, idx_b))
		return fail("Alt+marquee from over a layer, flush with both, must take A and B");
	if (s.nhist != hist || s.doc->layers[idx_b]->ox || s.doc->layers[idx_b]->oy) return fail("Alt+marquee moved a layer");

	/* Nothing fully inside: the selection stays. Shift+Alt adds. */
	tool_down(&s, 190.0, 190.0, 1.0f, KMOD_ALT);
	tool_up(&s, 210.0, 210.0, KMOD_ALT);
	if (layer_selected_count(s.doc) != 2) return fail("an Alt+marquee holding nothing must keep the selection");
	tool_down(&s, 170.0, 170.0, 1.0f, KMOD_ALT | KMOD_SHIFT);
	tool_up(&s, 230.0, 230.0, KMOD_ALT | KMOD_SHIFT);
	if (layer_selected_count(s.doc) != 3) return fail("Shift+Alt+marquee must add Far");

	/* Auto-Select: Group takes a group only when all of it is inside. */
	layer_select(&s, idx_a);
	layer_select_toggle(&s, idx_b);
	int gi = layer_group_selected(&s);
	if (gi < 0) return fail("grouping A and B");
	uint64_t gid = s.doc->layers[gi]->id;
	layer_select(&s, doc_find_layer_by_id(s.doc, s.doc->layers[s.doc->nlayers - 1]->id));
	s.move_auto_select_group = true;
	tool_down(&s, 5.0, 5.0, 1.0f, KMOD_ALT);
	tool_up(&s, 100.0, 90.0, KMOD_ALT);
	if (layer_is_selected(s.doc, doc_find_layer_by_id(s.doc, gid))) return fail("a group cut by the Alt+marquee was taken");
	tool_down(&s, 5.0, 5.0, 1.0f, KMOD_ALT);
	tool_up(&s, 140.0, 90.0, KMOD_ALT);
	if (!layer_is_selected(s.doc, doc_find_layer_by_id(s.doc, gid))) return fail("a group fully inside the Alt+marquee was not taken");

	/* Esc during a marquee drag (the reported crash). After a normal move, move_pre has been
	 * freed: the cancel must not hand that surface back to the layer. It used to empty the layer,
	 * and the layer then held a freed surface, so the next free hit it a second time. */
	layer_select(&s, idx_a);
	tool_down(&s, 40.0, 40.0, 1.0f, KMOD_CTRL); /* Ctrl inverts Auto-Select: move A itself */
	tool_move(&s, 45.0, 45.0, 1.0f, KMOD_CTRL);
	tool_up(&s, 45.0, 45.0, KMOD_CTRL);
	if (rect_is_empty(surface_content_bounds(&s.doc->layers[idx_a]->pixels)))
		return fail("the normal move lost the layer's pixels");
	int sel_before = layer_selected_count(s.doc);
	tool_down(&s, 5.0, 5.0, 1.0f, 0); /* empty space: a marquee drag, no pixels captured */
	if (!s.move_marquee || s.move_pre_ok) return fail("a marquee drag captured move pixels");
	tool_move(&s, 100.0, 100.0, 1.0f, 0);
	tool_cancel(&s); /* Esc */
	if (s.dragging) return fail("cancel left the marquee drag on");
	if (rect_is_empty(surface_content_bounds(&s.doc->layers[idx_a]->pixels)))
		return fail("Esc during a marquee drag emptied the layer");
	if (layer_selected_count(s.doc) != sel_before) return fail("Esc during a marquee drag changed the selection");

	session_close_document(&s);
	printf("PASS: test_move_marquee (visible unlocked layers, skips locked/hidden, Shift adds, Alt takes only those fully inside, Esc cancels)\n");
	return 0;
}
