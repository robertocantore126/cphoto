/* Filter Gallery: 47 artistic/brush/distort/sketch/stylize/texture filters and
 * multi-layer effect stack (port of PhotoCraft artistic.rs / artistic_fx.rs / cutout). */
#ifndef PC_FILTERS_GALLERY_H
#define PC_FILTERS_GALLERY_H

#include "filters.h"

typedef enum {
	FG_CAT_ARTISTIC = 0,
	FG_CAT_BRUSH_STROKES,
	FG_CAT_DISTORT,
	FG_CAT_SKETCH,
	FG_CAT_STYLIZE,
	FG_CAT_TEXTURE,
	FG_CAT_COUNT
} GalleryCategory;

typedef enum {
	/* Artistic (15) */
	FG_COLORED_PENCIL = 0,
	FG_CUTOUT,
	FG_DRY_BRUSH,
	FG_FILM_GRAIN,
	FG_FRESCO,
	FG_NEON_GLOW,
	FG_PAINT_DAUBS,
	FG_PALETTE_KNIFE,
	FG_PLASTIC_WRAP,
	FG_POSTER_EDGES,
	FG_ROUGH_PASTELS,
	FG_SMUDGE_STICK,
	FG_SPONGE,
	FG_UNDERPAINTING,
	FG_WATERCOLOR,
	/* Brush Strokes (8) */
	FG_ACCENTED_EDGES,
	FG_ANGLED_STROKES,
	FG_CROSSHATCH,
	FG_DARK_STROKES,
	FG_INK_OUTLINES,
	FG_SPATTER,
	FG_SPRAYED_STROKES,
	FG_SUMI_E,
	/* Distort (3) */
	FG_DIFFUSE_GLOW,
	FG_GLASS,
	FG_OCEAN_RIPPLE,
	/* Sketch (14) */
	FG_BAS_RELIEF,
	FG_CHALK_CHARCOAL,
	FG_CHARCOAL,
	FG_CHROME,
	FG_CONTE_CRAYON,
	FG_GRAPHIC_PEN,
	FG_HALFTONE_PATTERN,
	FG_NOTE_PAPER,
	FG_PHOTOCOPY,
	FG_PLASTER,
	FG_RETICULATION,
	FG_STAMP,
	FG_TORN_EDGES,
	FG_WATER_PAPER,
	/* Stylize (1) */
	FG_GLOWING_EDGES,
	/* Texture (6) */
	FG_CRAQUELURE,
	FG_GRAIN,
	FG_MOSAIC_TILES,
	FG_PATCHWORK,
	FG_STAINED_GLASS,
	FG_TEXTURIZER,
	FG_FILTER_COUNT
} GalleryFilterKind;

typedef enum {
	FGP_RANGE = 0,
	FGP_CHOICE,
	FGP_BOOL
} GalleryParamKind;

#define FG_MAX_PARAMS 7
#define FG_MAX_CHOICES 10
#define FG_MAX_EFFECTS 32

typedef struct {
	const char *key;
	const char *label;
	GalleryParamKind kind;
	float min, max, def;
	const char *choices[FG_MAX_CHOICES];
	int n_choices;
} GalleryParamDef;

typedef struct {
	GalleryFilterKind kind;
	const char *key;
	const char *name;
	GalleryCategory cat;
	GalleryParamDef params[FG_MAX_PARAMS];
	int n_params;
	bool uses_fg_bg;
	bool uses_glow_color;
} GalleryFilterDef;

typedef struct {
	GalleryFilterKind filter;
	bool visible;
	float vals[FG_MAX_PARAMS];
	float foreground[4];
	float background[4];
	float color[4]; /* Neon Glow colour (defaults to NEON_DEFAULT) */
} GalleryEffect;

typedef struct {
	GalleryEffect effects[FG_MAX_EFFECTS];
	int n_effects;
} GalleryStack;

#define FG_SMART_MAGIC 0x46474C31u /* "FGL1" */
#define FG_SMART_MAX_EFFECTS 9

typedef struct {
	uint8_t kind;
	uint8_t visible;
	uint8_t fg[3];
	uint8_t bg[3];
	uint8_t glow[3];
	uint8_t pad;
	float vals[FG_MAX_PARAMS];
} SmartGalleryEffect;

typedef struct {
	uint32_t magic;
	uint8_t n;
	uint8_t pad[3];
	SmartGalleryEffect fx[FG_SMART_MAX_EFFECTS];
} SmartGalleryBlob;

_Static_assert(sizeof(SmartGalleryBlob) <= 384, "SmartGalleryBlob must fit in SMART_PARAM_BYTES");

extern const float FG_NEON_DEFAULT[4];

const GalleryFilterDef *fg_filter_def(GalleryFilterKind k);
const GalleryFilterDef *fg_filter_by_key(const char *key);
const char *fg_category_name(GalleryCategory cat);

void fg_effect_default(GalleryEffect *e, GalleryFilterKind k);
void fg_effect_clamp(GalleryEffect *e);
void fg_effect_set(GalleryEffect *e, const char *key, float v);
float fg_effect_get(const GalleryEffect *e, const char *key);

int fg_effect_reach(const GalleryEffect *e);
bool fg_effect_is_global(const GalleryEffect *e);
int fg_stack_reach(const GalleryStack *st);
bool fg_stack_is_global(const GalleryStack *st);

bool fg_apply_effect(const GalleryEffect *e, const FilterPass *fp, int bx0, int by0, int bw, int bh);
bool fg_apply_stack(const GalleryStack *st, const FilterPass *fp, int bx0, int by0, int bw, int bh);

void fg_smart_pack(const GalleryStack *st, SmartGalleryBlob *out);
void fg_smart_unpack(const SmartGalleryBlob *in, GalleryStack *st);

#endif
