/* The Paint mode's brushes and their papers (engine_media.h). The papers are grey pictures in assets\brushes, from Krita's
 * CC-0 resources; assets\brushes\local holds those that may not be given away with cphoto. Black takes the paint, white
 * keeps it off. */
#define PC_MEM_TAG MEM_DOC
#include "engine_media.h"
#include "plat.h"
#include <stdio.h>
#include <string.h>
#include <wchar.h>

static const MediaBrush BRUSHES[MEDIA_COUNT] = {
	[MEDIA_PENCIL] = { "Pencil", "Pencil: right-click a closed shape to select it", NULL, "pencil-grain", 0, {
		.kind = SAI_BRUSH, .edge = 1, .size = 4, .min_size = 0.4f, .density = 0.62f, .min_density = 0.1f, .max_density_prs = 1,
		.texture_strength = 0.5f } },
	[MEDIA_SHADE] = { "Shading", "Shading pencil: builds up slowly", NULL, "pencil-grain", 0, {
		.kind = SAI_BRUSH, .edge = 1, .size = 30, .min_size = 0.5f, .density = 0.34f, .min_density = 0, .max_density_prs = 1,
		.texture_strength = 0.8f } },
	[MEDIA_WATER] = { "Watercolor", "Watercolor: mixes with what is under it", "water-edge", "water-grain", 0.45f, {
		.kind = SAI_WATER, .multiply = true, .edge = 2, .size = 90, .min_size = 0.35f, .density = 0.8f, .min_density = 0, .max_density_prs = 1,
		.hardness = 0.5f, .form_strength = 0.19f, .texture_strength = 0.4f, .blending = 0.25f, .dilution = 0.2f, .persistence = 0.5f,
		.keep_opacity = true, .smoothing = 0.1f, .pressure_size = true, .pressure_density = true } },
	[MEDIA_WASH] = { "Wash", "Wash: large soft passages", NULL, "water-grain", 0, {
		.kind = SAI_BRUSH, .edge = 0, .size = 160, .min_size = 0.5f, .density = 0.2f, .min_density = 0, .max_density_prs = 1,
		.texture_strength = 0.3f, .pressure_density = true } },
	[MEDIA_SUGI_LINE] = { "Sugi Line", "The rough line of the Sugimori guide", "Crust", "Bark2", 0, {
		.kind = SAI_BRUSH, .multiply = true, .edge = 0, .size = 10, .min_size = 0.3f, .density = 1, .min_density = 1, .max_density_prs = 1,
		.hardness = 0.08f, .form_strength = 0.76f, .texture_strength = 0.62f, .persistence = 0.16f, .pressure_size = true } },
	[MEDIA_SUGI_COLOR] = { "Sugi Color", "The watercolor of the Sugimori guide", "Acrylic", "Acuarelle", 0, {
		.kind = SAI_WATER, .multiply = true, .edge = 1, .size = 135, .min_size = 0, .density = 0.74f, .min_density = 0, .max_density_prs = 1,
		.hardness = 0.5f, .form_strength = 0.5f, .texture_strength = 0.95f, .blending = 0.53f, .dilution = 0.23f, .persistence = 0.61f,
		.keep_opacity = true, .smoothing = 0.13f, .pressure_size = true, .pressure_density = true } },
};

const MediaBrush *media_brush(int i) { return &BRUSHES[iclamp(i, 0, MEDIA_COUNT - 1)]; }

enum { PAPERS = 16, FOLDER = 260 };
static wchar_t g_folder[FOLDER];
static struct { char name[32]; SaiGray g; } g_paper[PAPERS];
static int g_npapers;

static bool decode(const char *name, SaiGray *out) {
	static const wchar_t *WHERE[] = { L"brushes\\%hs.png", L"brushes\\local\\%hs.bmp" };
	for (int i = 0; i < 2; i++) {
		wchar_t rel[96], path[FOLDER + 100];
		swprintf(rel, 96, WHERE[i], name);
		swprintf(path, FOLDER + 100, L"%ls\\%ls", g_folder, rel);
		int w = 0, h = 0;
		uint8_t *rgba = NULL;
		if (!plat_image_decode(path, &w, &h, &rgba) || w <= 0 || h <= 0) continue;
		*out = (SaiGray){ w, h, xmalloc((size_t)w * h * sizeof(float)) };
		for (size_t k = 0; k < (size_t)w * h; k++) {
			const uint8_t *q = rgba + k * 4;
			out->data[k] = (0.299f * q[0] + 0.587f * q[1] + 0.114f * q[2]) / 255.0f;
		}
		xfree(rgba);
		return true;
	}
	return false;
}

void media_set_folder(const wchar_t *assets) { swprintf(g_folder, FOLDER, L"%ls", assets); }

const SaiGray *media_paper(const char *name) {
	if (!name) return NULL;
	for (int i = 0; i < g_npapers; i++) if (!strcmp(g_paper[i].name, name)) return g_paper[i].g.data ? &g_paper[i].g : NULL;
	if (g_npapers >= PAPERS) return NULL;
	int i = g_npapers++;
	snprintf(g_paper[i].name, sizeof g_paper[i].name, "%s", name);
	return decode(name, &g_paper[i].g) ? &g_paper[i].g : NULL;
}

bool media_ready(int i) {
	const MediaBrush *m = media_brush(i);
	return (!m->form || media_paper(m->form)) && (!m->texture || media_paper(m->texture));
}
