/* Review probe: every engine command and most tools, run after a Move of the active layer, must
 * leave the same document whether the Move kept its offset (CPHOTO_LIVE_MOVE=1) or baked it (=0).
 * Prints one line per case: id, selection on/off, hash after the step, hash after its undo.
 * Run twice (CPHOTO_LIVE_MOVE=1 / 0) and diff the outputs. Clipboard, file and AI steps are skipped. */
#define PC_MEM_TAG MEM_MISC
#include "compose.h"
#include "doc.h"
#include "engine.h"
#include "ops.h"
#include "plat.h"
#include "trace/trace.h"
#include "io.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint64_t fnv(uint64_t h, const void *p, size_t n) {
	const uint8_t *b = p;
	for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 1099511628211ULL;
	return h;
}

static uint64_t q8(uint64_t h, const float *f, size_t n) {
	for (size_t i = 0; i < n; i++) { int v = (int)(f[i] * 255.0f + 0.5f); h = (h ^ (uint64_t)v) * 1099511628211ULL; }
	return h;
}

/* The document as a user sees it: size, composite, each layer's pixels and mask placed on the
 * canvas, the selection, the active layer and the FG colour. Offsets themselves are not hashed. */
static uint64_t doc_hash(Session *s) {
	Document *d = s->doc;
	if (!d) return 0;
	uint64_t h = 1469598103934665603ULL;
	h = fnv(h, &d->w, sizeof d->w); h = fnv(h, &d->h, sizeof d->h); h = fnv(h, &d->nlayers, sizeof d->nlayers);
	h = fnv(h, &d->active, sizeof d->active);
	size_t n = (size_t)d->w * d->h;
	float *buf = xmalloc(n * 4u * sizeof(float));
	compose_region(d, doc_bounds(d), buf);
	h = q8(h, buf, n * 4u);
	for (int i = 0; i < d->nlayers; i++) {
		const Layer *l = d->layers[i];
		h = fnv(h, &l->kind, sizeof l->kind); h = fnv(h, &l->visible, sizeof l->visible);
		if (l->kind == LAYER_RASTER || l->kind == LAYER_SMART) {
			Rect lr = rect_make(-l->ox, -l->oy, d->w - l->ox, d->h - l->oy);
			surface_read_rgba_region(&l->pixels, lr, buf);
			h = q8(h, buf, n * 4u);
		}
		if (l->has_mask) {
			Rect lr = rect_make(-l->ox, -l->oy, d->w - l->ox, d->h - l->oy);
			surface_read_mask_region(&l->mask, lr, buf);
			h = q8(h, buf, n);
		}
	}
	h = fnv(h, &d->has_selection, sizeof d->has_selection);
	if (d->has_selection) { surface_read_mask_region(&d->selection, doc_bounds(d), buf); h = q8(h, buf, n); }
	h = q8(h, s->fg, 4);
	xfree(buf);
	return h;
}

static void setup(Session *s, bool sel) {
	session_init(s, (Services){ 0 });
	session_set_document(s, doc_new(512, 384, MODE_RGB, SAMPLE_U8, NULL, "probe"), "probe");
	Layer l;
	layer_init(&l, s->doc, "A");
	int a = doc_insert_layer(s->doc, s->doc->nlayers, &l);
	Layer *la = doc_layer_mut(s->doc, a);
	float c1[4] = { 0.9f, 0.2f, 0.1f, 1 }, c2[4] = { 0.1f, 0.7f, 0.3f, 1 }, c3[4] = { 0.2f, 0.3f, 0.9f, 0.5f };
	surface_fill_rect(&la->pixels, rect_make(60, 50, 200, 160), c1);
	surface_fill_rect(&la->pixels, rect_make(80, 70, 120, 100), c2);
	surface_fill_rect(&la->pixels, rect_make(150, 120, 230, 190), c3);
	layer_init(&l, s->doc, "B");
	int b = doc_insert_layer(s->doc, s->doc->nlayers, &l);
	float c4[4] = { 0.8f, 0.8f, 0.1f, 1 };
	surface_fill_rect(&doc_layer_mut(s->doc, b)->pixels, rect_make(300, 200, 420, 300), c4);
	s->doc->active = a;
	layer_select(s, a);
	history_push(s, "base");
	session_set_tool(s, TOOL_MOVE);
	s->move_auto_select = false;
	tool_down(s, 100, 90, 1, 0); tool_move(s, 120, 95, 1, 0); tool_move(s, 137, 101, 1, 0); tool_up(s, 137, 101, 0);
	if (sel) sel_rect(s->doc, rect_make(100, 70, 260, 200), SEL_NEW);
	s->fg[0] = 0.2f; s->fg[1] = 0.6f; s->fg[2] = 1.0f; s->fg[3] = 1.0f;
}

static const char *SKIP[] = { "file.", "edit.copy", "edit.cut", "edit.paste", "edit.purge.clipboard", "select.subject",
	"layer.matting", "select.colorRange", "edit.undo", "edit.redo", "edit.toggleLastState", "edit.fade", NULL };

static bool skipped(const char *id) {
	for (int k = 0; SKIP[k]; k++) if (strncmp(id, SKIP[k], strlen(SKIP[k])) == 0) return true;
	return false;
}

static void run_case(const char *id, bool sel, int tool) {
	Session s;
	setup(&s, sel);
	if (tool >= 0) {
		session_set_tool(&s, (Tool)tool);
		tool_down(&s, 110, 90, 1, 0);
		for (int k = 1; k <= 6; k++) tool_move(&s, 110 + k * 15, 90 + k * 9, 1, 0);
		tool_up(&s, 200, 144, 0);
	} else {
		cmd_run(&s, id);
	}
	engine_xf_bake_wait(&s);
	uint64_t h1 = doc_hash(&s);
	history_undo(&s);
	uint64_t h2 = doc_hash(&s);
	printf("%-48s sel=%d %016llx %016llx\n", id, (int)sel, (unsigned long long)h1, (unsigned long long)h2);
	fflush(stdout);
	session_close_document(&s);
}

int main(int argc, char **argv) {
	par_init();
	trace_init();
	io_init();
	static const struct { int t; const char *name; } TOOLS[] = {
		{ TOOL_BRUSH, "tool.brush" }, { TOOL_PENCIL, "tool.pencil" }, { TOOL_ERASER, "tool.eraser" },
		{ TOOL_FEATHER_ERASER, "tool.featherEraser" }, { TOOL_BLEND_ERASER, "tool.blendEraser" },
		{ TOOL_GRADIENT, "tool.gradient" }, { TOOL_BUCKET, "tool.bucket" }, { TOOL_EYEDROPPER, "tool.eyedropper" },
		{ TOOL_WAND, "tool.wand" }, { TOOL_QUICK_SELECT, "tool.quickSelect" }, { TOOL_RECT_MARQUEE, "tool.marquee" },
		{ TOOL_SPOT_HEALING, "tool.spotHealing" }, { TOOL_BLUR, "tool.blur" }, { TOOL_SHARPEN, "tool.sharpen" },
		{ TOOL_SMUDGE, "tool.smudge" }, { TOOL_DODGE, "tool.dodge" }, { TOOL_BURN, "tool.burn" }, { TOOL_SPONGE, "tool.sponge" },
		{ TOOL_MOVE, "tool.moveAgain" }, { TOOL_SHAPE_RECT, "tool.shapeRect" }, { TOOL_CROP, "tool.crop" },
	};
	const char *only = argc > 1 ? argv[1] : NULL;
	for (size_t k = 0; k < sizeof TOOLS / sizeof TOOLS[0]; k++) {
		if (only && strcmp(only, TOOLS[k].name) != 0) continue;
		for (int sel = 0; sel < 2; sel++) run_case(TOOLS[k].name, sel != 0, TOOLS[k].t);
	}
	const Command *tabs[2] = { COMMANDS, EXTRA_COMMANDS };
	int counts[2] = { COMMAND_COUNT, EXTRA_COMMAND_COUNT };
	for (int t = 0; t < 2; t++)
		for (int k = 0; k < counts[t]; k++) {
			const char *id = tabs[t][k].id;
			if (!id || skipped(id) || (only && strcmp(only, id) != 0)) continue;
			for (int sel = 0; sel < 2; sel++) run_case(id, sel != 0, -1);
		}
	printf("done\n");
	return 0;
}
