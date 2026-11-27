#include "gui_live.h"
#include "menu_catalog.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
	char name[64];
	int live;
	int dead;
} MenuStat;

static int find_menu(MenuStat *stats, int *nstats, const char *path) {
	char top[64];
	const char *sep = strstr(path, " > ");
	size_t len = sep ? (size_t)(sep - path) : strlen(path);
	if (len >= sizeof top) len = sizeof top - 1;
	memcpy(top, path, len);
	top[len] = 0;
	for (int i = 0; i < *nstats; i++) {
		if (strcmp(stats[i].name, top) == 0) return i;
	}
	if (*nstats >= 32) return 0;
	snprintf(stats[*nstats].name, sizeof stats[*nstats].name, "%s", top);
	stats[*nstats].live = 0;
	stats[*nstats].dead = 0;
	return (*nstats)++;
}

int main(void) {
	MenuStat stats[32];
	int nstats = 0;
	int total_live = 0, total_dead = 0;

	for (int p = 0; p < menu_catalog_parts(); p++) {
		int n = 0;
		const MenuEntry *entries = menu_catalog_part(p, &n);
		for (int i = 0; i < n; i++) {
			const MenuEntry *e = &entries[i];
			if (!e->id || !e->id[0] || strcmp(e->id, "---") == 0) continue;
			int idx = find_menu(stats, &nstats, e->path ? e->path : "Other");
			if (cmd_live(e->id)) {
				stats[idx].live++;
				total_live++;
			} else {
				stats[idx].dead++;
				total_dead++;
				printf("DEAD: %s (%s)\n", e->id, e->path ? e->path : "");
			}
		}
	}

	printf("\nMenu coverage summary:\n");
	for (int i = 0; i < nstats; i++) {
		printf("  %-12s live=%3d dead=%3d\n", stats[i].name, stats[i].live, stats[i].dead);
	}
	printf("  %-12s live=%3d dead=%3d\n", "TOTAL", total_live, total_dead);

	FILE *f = fopen("tools/menu-dead-baseline.txt", "rb");
	if (!f) {
		fprintf(stderr, "FAIL: missing tools/menu-dead-baseline.txt\n");
		return 1;
	}
	int baseline = -1;
	if (fscanf(f, "%d", &baseline) != 1 || baseline < 0) {
		fclose(f);
		fprintf(stderr, "FAIL: invalid tools/menu-dead-baseline.txt\n");
		return 1;
	}
	fclose(f);

	if (total_dead > baseline) {
		fprintf(stderr, "FAIL: dead menu count %d > baseline %d\n", total_dead, baseline);
		return 1;
	}
	printf("OK: dead=%d <= baseline=%d\n", total_dead, baseline);
	return 0;
}
