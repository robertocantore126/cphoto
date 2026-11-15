/* The generated menu tables, reached through one list. */
#include "menu_catalog.h"
#include <stddef.h>

int menu_catalog_parts(void) { return 3; }

const MenuEntry *menu_catalog_part(int part, int *count) {
	switch (part) {
	case 0: *count = MENU_CATALOG_1_N; return MENU_CATALOG_1;
	case 1: *count = MENU_CATALOG_2_N; return MENU_CATALOG_2;
	case 2: *count = MENU_CATALOG_3_N; return MENU_CATALOG_3;
	default: *count = 0; return NULL;
	}
}
