/* App CPU compositor (compose_region) vs compose_ref_region on small stacks. */
#include "compose.h"
#include "../../tests/compose_ref.h"
#include "engine.h"
#include "trace/trace.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

#define W 512
#define H 512

static void diff(const char *name, Session *s) {
	static float a[W * H * 4], b[W * H * 4];
	compose_region(s->doc, rect_make(0, 0, W, H), a);
	compose_ref_region(s->doc, rect_make(0, 0, W, H), 0, b);
	float m = 0; for (int i = 0; i < W * H * 4; i++) { float d = fabsf(fclamp(a[i], 0, 1) - fclamp(b[i], 0, 1)); if (d > m) m = d; }
	printf("%-52s app vs ref max %5.1f/255\n", name, m * 255);
	session_close_document(s);
}

static BlendMode g_first_group = BLEND_NORMAL;
static void make(Session *s, BlendMode bm, float op, int fxkind, int groups) {
	session_init(s, (Services){ 0 });
	session_new_document(s, W, H, 0, "t");
	cmd_run(s, "layer.new");
	float c0[4] = { 0.3f, 0.6f, 0.4f, 1.0f };
	surface_fill_rect(&doc_layer_mut(s->doc, s->doc->active)->pixels, rect_make(0, 0, W, H), c0);
	cmd_run(s, "layer.new");
	float c1[4] = { 0.8f, 0.3f, 0.6f, 0.9f };
	surface_fill_rect(&doc_layer_mut(s->doc, s->doc->active)->pixels, rect_make(80, 80, 420, 420), c1);
	layer_set_blend(s, s->doc->active, bm);
	layer_set_opacity(s, s->doc->active, op, true);
	if (fxkind >= 0) { Fx fx; memset(&fx, 0, sizeof fx); fx_ensure_kind(&fx, (FxKind)fxkind); layer_fx_set(s, s->doc->active, &fx, true); }
	for (int g = 0; g < groups; g++) {
		cmd_run(s, "layer.groupLayers");
		for (int k = s->doc->nlayers - 1; k >= 0; k--) if (s->doc->layers[k]->kind == LAYER_GROUP) {
			layer_set_blend(s, k, g == 0 ? g_first_group : BLEND_MULTIPLY);
			layer_set_opacity(s, k, g == 0 ? 0.69f : 0.64f, true);
			break;
		}
	}
}

int main(void) {
	trace_init();
	Session s;
	make(&s, BLEND_OVERLAY, 0.49f, -1, 0); diff("Overlay 49%, no fx", &s);
	make(&s, BLEND_OVERLAY, 0.49f, FX_BEVEL, 0); diff("Overlay 49% + Bevel", &s);
	make(&s, BLEND_NORMAL, 0.49f, FX_BEVEL, 0); diff("Normal 49% + Bevel", &s);
	make(&s, BLEND_OVERLAY, 0.49f, FX_BEVEL, 1); diff("Overlay 49% + Bevel in a Normal group", &s);
	make(&s, BLEND_OVERLAY, 0.49f, FX_BEVEL, 2); diff("... in Normal group in Multiply group", &s);
	make(&s, BLEND_OVERLAY, 0.49f, -1, 2); diff("Overlay 49% no fx in the two groups", &s);
	make(&s, BLEND_MULTIPLY, 0.49f, FX_BEVEL, 0); diff("Multiply 49% + Bevel", &s);
	make(&s, BLEND_OVERLAY, 0.49f, FX_DROP_SHADOW, 0); diff("Overlay 49% + Drop Shadow", &s);
	make(&s, BLEND_OVERLAY, 0.49f, FX_INNER_SHADOW, 0); diff("Overlay 49% + Inner Shadow", &s);
	g_first_group = BLEND_PASS_THROUGH;
	make(&s, BLEND_NORMAL, 1.0f, -1, 1); diff("plain layer in a pass-through 69% group", &s);
	make(&s, BLEND_OVERLAY, 0.49f, -1, 1); diff("Overlay 49% in a pass-through 69% group", &s);
	make(&s, BLEND_NORMAL, 1.0f, FX_BEVEL, 1); diff("Normal + Bevel in a pass-through 69% group", &s);
	make(&s, BLEND_OVERLAY, 0.49f, FX_BEVEL, 1); diff("Overlay 49% + Bevel in a pass-through group", &s);
	make(&s, BLEND_NORMAL, 1.0f, FX_DROP_SHADOW, 1); diff("Normal + Drop Shadow in a pass-through group", &s);
	make(&s, BLEND_OVERLAY, 0.49f, FX_BEVEL, 2); diff("... pass-through group in Multiply group", &s);
	make(&s, BLEND_NORMAL, 1.0f, -1, 2); diff("plain layer, pass-through in Multiply", &s);
	make(&s, BLEND_OVERLAY, 0.49f, -1, 2); diff("Overlay 49%, pass-through in Multiply", &s);
	make(&s, BLEND_NORMAL, 1.0f, FX_BEVEL, 2); diff("Normal + Bevel, pass-through in Multiply", &s);
	make(&s, BLEND_NORMAL, 1.0f, FX_DROP_SHADOW, 2); diff("Normal + Drop Shadow, pass-through in Multiply", &s);
	make(&s, BLEND_NORMAL, 0.5f, -1, 2); diff("Normal 50%, pass-through in Multiply", &s);
	return 0;
}
