/* Review probe: copy a .pcc with every spatial Photo Look hidden (args: src dst), to time the same
 * replay with and without the CPU-only look. The source file is only read. */
#define PC_MEM_TAG MEM_MISC
#include "compose.h"
#include "doc.h"
#include "io.h"
#include "plat.h"
#include "trace/trace.h"
#include <stdio.h>
#include <wchar.h>

int wmain(int argc, wchar_t **argv) {
	if (argc < 3) return 2;
	par_init();
	trace_init();
	io_init();
	char err[256] = { 0 };
	Document *d = io_open(argv[1], err, sizeof err);
	if (!d) { printf("open FAILED: %s\n", err); return 1; }
	for (int i = 0; i < d->nlayers; i++)
		if (compose_look_is_spatial(d->layers[i]) && d->layers[i]->visible) {
			doc_layer_mut(d, i)->visible = false;
			printf("hid layer %d\n", i);
		}
	bool ok = io_save(d, argv[2], 90, err, sizeof err);
	printf("save %s %s\n", ok ? "OK" : "FAILED", err);
	doc_free(d);
	return ok ? 0 : 1;
}
