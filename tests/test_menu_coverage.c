#include "gui_live.h"
#include "llm.h"
#include "menu_catalog.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
	char name[64];
	int live;
	int dead;
	int llm;
	int llm_miss;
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
	stats[*nstats].llm = 0;
	stats[*nstats].llm_miss = 0;
	return (*nstats)++;
}

static int read_baseline(const char *path) {
	FILE *f = fopen(path, "rb");
	if (!f) {
		fprintf(stderr, "FAIL: missing %s\n", path);
		return -1;
	}
	int v = -1;
	if (fscanf(f, "%d", &v) != 1 || v < 0) {
		fclose(f);
		fprintf(stderr, "FAIL: invalid %s\n", path);
		return -1;
	}
	fclose(f);
	return v;
}

int main(void) {
	MenuStat stats[32];
	int nstats = 0;
	int total_live = 0, total_dead = 0, total_llm = 0, total_llm_miss = 0;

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
			if (llm_menu_reachable(e->id)) {
				stats[idx].llm++;
				total_llm++;
			} else {
				stats[idx].llm_miss++;
				total_llm_miss++;
			}
		}
	}

	printf("\nMenu coverage summary:\n");
	for (int i = 0; i < nstats; i++) {
		printf("  %-12s live=%3d dead=%3d llm=%3d llm_miss=%3d\n",
			stats[i].name, stats[i].live, stats[i].dead, stats[i].llm, stats[i].llm_miss);
	}
	printf("  %-12s live=%3d dead=%3d llm=%3d llm_miss=%3d\n",
		"TOTAL", total_live, total_dead, total_llm, total_llm_miss);

	int dead_base = read_baseline("tools/menu-dead-baseline.txt");
	if (dead_base < 0) return 1;
	if (total_dead > dead_base) {
		fprintf(stderr, "FAIL: dead menu count %d > baseline %d\n", total_dead, dead_base);
		return 1;
	}

	int llm_base = read_baseline("tools/menu-llm-baseline.txt");
	if (llm_base < 0) return 1;
	if (total_llm_miss > llm_base) {
		fprintf(stderr, "FAIL: non-LLM-reachable menu count %d > baseline %d\n", total_llm_miss, llm_base);
		return 1;
	}
	printf("OK: dead=%d <= baseline=%d, llm_miss=%d <= baseline=%d (llm_reachable=%d)\n",
		total_dead, dead_base, total_llm_miss, llm_base, total_llm);
	return 0;
}
