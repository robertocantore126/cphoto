/* The generated menu tables, reached through one list. */
#define PC_MEM_TAG MEM_MISC
#include "menu_catalog.h"
#include <stddef.h>
#include <string.h>

int menu_catalog_parts(void) { return 3; }

const MenuEntry *menu_catalog_part(int part, int *count) {
	switch (part) {
	case 0: *count = MENU_CATALOG_1_N; return MENU_CATALOG_1;
	case 1: *count = MENU_CATALOG_2_N; return MENU_CATALOG_2;
	case 2: *count = MENU_CATALOG_3_N; return MENU_CATALOG_3;
	default: *count = 0; return NULL;
	}
}

const LlmMenuItem *menu_catalog_llm_items(int *count) {
	static LlmMenuItem *items;
	static int n;
	if (!items) {
		int total = 0;
		for (int p = 0; p < menu_catalog_parts(); p++) { int c = 0; menu_catalog_part(p, &c); total += c; }
		items = xcalloc((size_t)total + 1, sizeof *items);
		for (int p = 0; p < menu_catalog_parts(); p++) {
			int c = 0;
			const MenuEntry *e = menu_catalog_part(p, &c);
			for (int i = 0; i < c; i++)
				if (e[i].id && e[i].id[0] && strcmp(e[i].id, "---")) { items[n].id = e[i].id; items[n].label = e[i].label; n++; }
		}
	}
	*count = n;
	return items;
}
