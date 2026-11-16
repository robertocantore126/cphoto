#define PC_MEM_TAG MEM_MISC
#include "gfx_text.c"
#include "plat.h"
#include <time.h>
static int empties(void) { int e = 0; for (int i = 0; i < TEXT_SLOTS; i++) if (g_ht[i] == -1) e++; return e; }
int main(void) {
	trace_init();
	gfx_set_scale(1.0f);
	char buf[64];
	clock_t t0 = clock();
	for (int i = 0; i < 400000; i++) {
		snprintf(buf, sizeof buf, "R %d G %d B %d", i % 256, (i / 256) % 256, i / 65536);
		text_width(FONT_SMALL, buf);
		if ((i + 1) % 20000 == 0) {
			printf("%6d strings: empty slots %4d, live %d, %.2fs\n", i + 1, empties(), g_ntext, (double)(clock() - t0) / CLOCKS_PER_SEC);
			fflush(stdout);
		}
	}
	int found = 0;
	for (int i = 400000 - 4000; i < 400000; i++) {
		snprintf(buf, sizeof buf, "R %d G %d B %d", i % 256, (i / 256) % 256, i / 65536);
		uint32_t h = text_hash(FONT_SMALL, buf);
		for (uint32_t k = h & (TEXT_SLOTS - 1); g_ht[k] != -1; k = (k + 1) & (TEXT_SLOTS - 1))
			if (!strcmp(g_entries[g_ht[k]].s, buf)) { found++; break; }
	}
	printf("of the last 4000 strings (all still cached), found by probing: %d\n", found);
	return 0;
}
