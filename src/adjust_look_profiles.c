/* Persistent user Custom Profiles for ADJ_PHOTO_LOOK (L0). */
#define PC_MEM_TAG MEM_MISC
#include "adjust_look_profiles.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct {
	char name[64];
	Adjust adj;
} CustomProfile;

static CustomProfile g_profiles[LOOK_CUSTOM_MAX];
static int g_nprofiles;
static bool g_loaded;
static char g_custom_path[512];

static void get_store_path(char *out, size_t cap) {
	if (g_custom_path[0]) { snprintf(out, cap, "%s", g_custom_path); return; }
	const char *app = getenv("APPDATA");
	if (app && app[0]) snprintf(out, cap, "%s\\cphoto_look_profiles.dat", app);
	else snprintf(out, cap, "cphoto_look_profiles.dat");
}

static void save_disk(void) {
	char path[512];
	get_store_path(path, sizeof path);
	FILE *f = fopen(path, "wb");
	if (!f) return;
	uint32_t hdr[3] = { 0x4B4C5043u, 1u, (uint32_t)sizeof(Adjust) };
	fwrite(hdr, sizeof hdr, 1, f);
	fwrite(&g_nprofiles, sizeof g_nprofiles, 1, f);
	if (g_nprofiles > 0) fwrite(g_profiles, sizeof(CustomProfile), (size_t)g_nprofiles, f);
	fclose(f);
}

static void ensure_loaded(void) {
	if (g_loaded) return;
	g_loaded = true;
	g_nprofiles = 0;
	char path[512];
	get_store_path(path, sizeof path);
	FILE *f = fopen(path, "rb");
	if (!f) return;
	uint32_t hdr[3] = { 0 };
	int cnt = 0;
	if (fread(hdr, sizeof hdr, 1, f) == 1 && hdr[0] == 0x4B4C5043u && hdr[1] == 1u &&
		hdr[2] == (uint32_t)sizeof(Adjust) && fread(&cnt, sizeof cnt, 1, f) == 1 &&
		cnt >= 0 && cnt <= LOOK_CUSTOM_MAX) {
		if (cnt > 0 && fread(g_profiles, sizeof(CustomProfile), (size_t)cnt, f) == (size_t)cnt)
			g_nprofiles = cnt;
	}
	fclose(f);
}

void adj_look_custom_set_path(const char *path) {
	snprintf(g_custom_path, sizeof g_custom_path, "%s", path ? path : "");
	g_loaded = false;
	g_nprofiles = 0;
}

int adj_look_custom_count(void) {
	ensure_loaded();
	return g_nprofiles;
}

const char *adj_look_custom_name(int idx) {
	ensure_loaded();
	if (idx < 0 || idx >= g_nprofiles) return "";
	return g_profiles[idx].name;
}

int adj_look_custom_id(int idx) {
	ensure_loaded();
	return idx >= 0 && idx < g_nprofiles ? g_profiles[idx].adj.look_preset : 0;
}

int adj_look_custom_find(int look_preset) {
	ensure_loaded();
	if (look_preset < ADJ_LOOK_PRESET_COUNT) return -1;
	for (int i = 0; i < g_nprofiles; i++) if (g_profiles[i].adj.look_preset == look_preset) return i;
	return -1;
}

/* Seconds since 2023, moved past every id already given out: not used again after a delete, and not
 * the same as one given on another machine, whose documents may be opened here. */
static int new_id(void) {
	static int last;
	int id = ADJ_LOOK_PRESET_COUNT + LOOK_CUSTOM_MAX + (int)(time(NULL) - (time_t)1672531200);
	if (id <= last) id = last + 1;
	while (adj_look_custom_find(id) >= 0) id++;
	return last = id;
}

static void trim_name(const char *in, char out[64]) {
	while (in && (*in == ' ' || *in == '\t')) in++;
	snprintf(out, 64, "%s", (in && in[0]) ? in : "Custom Profile");
	size_t n = strlen(out);
	while (n > 0 && (out[n - 1] == ' ' || out[n - 1] == '\t')) out[--n] = 0;
	if (n == 0) snprintf(out, 64, "Custom Profile");
}

int adj_look_custom_save(const char *name, const Adjust *a) {
	if (!a) return -1;
	ensure_loaded();
	char clean[64];
	trim_name(name, clean);
	int idx = -1;
	for (int i = 0; i < g_nprofiles; i++) {
		if (strcmp(g_profiles[i].name, clean) == 0) { idx = i; break; }
	}
	if (idx < 0) {
		if (g_nprofiles >= LOOK_CUSTOM_MAX) return -1;
		int id = new_id();
		idx = g_nprofiles++;
		g_profiles[idx].adj.look_preset = id;
	}
	int id = g_profiles[idx].adj.look_preset;
	snprintf(g_profiles[idx].name, sizeof g_profiles[idx].name, "%s", clean);
	g_profiles[idx].adj = *a;
	g_profiles[idx].adj.kind = ADJ_PHOTO_LOOK;
	g_profiles[idx].adj.look_preset = id;
	save_disk();
	return idx;
}

bool adj_look_custom_rename(int idx, const char *new_name) {
	ensure_loaded();
	if (idx < 0 || idx >= g_nprofiles) return false;
	char clean[64];
	trim_name(new_name, clean);
	snprintf(g_profiles[idx].name, sizeof g_profiles[idx].name, "%s", clean);
	save_disk();
	return true;
}

bool adj_look_custom_delete(int idx) {
	ensure_loaded();
	if (idx < 0 || idx >= g_nprofiles) return false;
	for (int i = idx; i + 1 < g_nprofiles; i++) g_profiles[i] = g_profiles[i + 1];
	g_nprofiles--;
	save_disk();
	return true;
}

bool adj_look_custom_apply(Adjust *dst, int idx) {
	ensure_loaded();
	if (!dst || idx < 0 || idx >= g_nprofiles) return false;
	float keep_int = dst->look_intensity > 0.0f ? dst->look_intensity : 100.0f;
	*dst = g_profiles[idx].adj;
	dst->kind = ADJ_PHOTO_LOOK;
	dst->look_intensity = keep_int;
	return true;
}
