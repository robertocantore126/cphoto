/* The Photoshop menu tree, one row per entry (see tools/gen_menu_catalog.py).
 * The path names the menus above the entry; "---" is a separator. */
#ifndef PC_MENU_CATALOG_H
#define PC_MENU_CATALOG_H

typedef struct {
	const char *path, *label, *shortcut, *id;
} MenuEntry;

extern const MenuEntry MENU_CATALOG_1[];
extern const int MENU_CATALOG_1_N;
extern const MenuEntry MENU_CATALOG_2[];
extern const int MENU_CATALOG_2_N;
extern const MenuEntry MENU_CATALOG_3[];
extern const int MENU_CATALOG_3_N;

/* The table for part `part` (0-based), with its entry count. */
const MenuEntry *menu_catalog_part(int part, int *count);
int menu_catalog_parts(void);
/* Every entry with an id, as the LLM contract gate takes the menu (llm.h); built once. */
#include "llm.h"
const LlmMenuItem *menu_catalog_llm_items(int *count);

#endif
