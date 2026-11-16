/* Does the parallel map_pixels (D2) paint the same pixels as the serial one? Run once with
 * CPHOTO_PAR_FILL=0 and once without; compare the printed hashes. */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "plat.h"
#include "trace/trace.h"
#include <stdio.h>

static uint64_t hash_layer(const Layer *l, int w, int h, long *nonzero) {
	float *row = xmalloc((size_t)w * 4 * sizeof(float));
	uint64_t hsh = 1469598103934665603ull;
	*nonzero = 0;
	for (int y = 0; y < h; y++) {
		surface_read_rgba_region(&l->pixels, rect_make(0, y, w, y + 1), row);
		for (int i = 0; i < w * 4; i++) {
			uint32_t v = (uint32_t)(row[i] * 65535.0f + 0.5f);
			if (i % 4 == 3 && v) (*nonzero)++;
			hsh = (hsh ^ v) * 1099511628211ull;
		}
	}
	xfree(row);
	return hsh;
}

static void run(const char *what, double x0, double y0, double x1, double y1, bool sel, int preset) {
	static Session s;
	session_init(&s, (Services){ 0 });
	session_new_document(&s, 1500, 1100, 2, "fill");
	s.grad.non_destructive = false;
	s.grad.dither = true;
	s.grad.preset = preset;
	s.fg[0] = 0.8f; s.fg[1] = 0.3f; s.fg[2] = 0.1f; s.fg[3] = 1;
	cmd_run(&s, "layer.new");
	if (sel) {
		session_set_tool(&s, TOOL_RECT_MARQUEE);
		tool_down(&s, 130, 170, 1, 0); tool_move(&s, 1210, 990, 1, 0); tool_up(&s, 1210, 990, 0);
	}
	session_set_tool(&s, TOOL_GRADIENT);
	tool_down(&s, x0, y0, 1, 0);
	tool_up(&s, x1, y1, 0);
	long nz;
	uint64_t h = hash_layer(doc_active(s.doc), 1500, 1100, &nz);
	printf("%-28s hash %016llx  pixels with alpha %ld  tiles %d\n", what, (unsigned long long)h, nz, doc_active(s.doc)->pixels.count);
	cmd_run(&s, "edit.fillForeground");
	h = hash_layer(doc_active(s.doc), 1500, 1100, &nz);
	printf("%-28s hash %016llx  pixels with alpha %ld\n", "  then Fill", (unsigned long long)h, nz);
	session_close_document(&s);
}

int main(void) {
	par_init(); trace_init();
	printf("CPHOTO_PAR_FILL=%s\n", cphoto_env_on("CPHOTO_PAR_FILL") ? "on" : "off");
	run("gradient, whole layer", 100, 100, 1400, 900, false, 0);
	run("gradient in a selection", 100, 100, 1400, 900, true, 0);
	run("FG->transparent in sel", 300, 200, 900, 800, true, 1);
	return 0;
}
