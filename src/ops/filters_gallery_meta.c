/* Filter Gallery catalog (47 filters), parameter clamping, reach, and Smart Filter packing. */
#include "filters_gallery_int.h"
#include <ctype.h>

const float FG_NEON_DEFAULT[4] = { 0.0f, 0.62f, 1.0f, 1.0f };

static const char *const CAT_NAMES[FG_CAT_COUNT] = {
	"Artistic", "Brush Strokes", "Distort", "Sketch", "Stylize", "Texture"
};

#define RNG(k, lbl, lo, hi, df) \
	{ k, lbl, FGP_RANGE, (float)(lo), (float)(hi), (float)(df), {0}, 0 }
#define CH1(k, lbl, n, ...) \
	{ k, lbl, FGP_CHOICE, 0.0f, (float)((n) - 1), 0.0f, {__VA_ARGS__}, (n) }
#define BL(k, lbl) \
	{ k, lbl, FGP_BOOL, 0.0f, 1.0f, 0.0f, {0}, 0 }

#define CH_TEX(k, lbl)   CH1(k, lbl, 4, "canvas", "brick", "burlap", "sandstone")
#define CH_GLASS(k, lbl) CH1(k, lbl, 4, "frosted", "blocks", "canvas", "tinyLens")
#define CH_BRUSH(k, lbl) CH1(k, lbl, 6, "simple", "lightRough", "darkRough", "wideSharp", "wideBlurry", "sparkle")
#define CH_DIR(k, lbl)   CH1(k, lbl, 4, "rightDiagonal", "horizontal", "leftDiagonal", "vertical")
#define CH_HALF(k, lbl)  CH1(k, lbl, 3, "dot", "circle", "line")
#define CH_LBOT(k, lbl)  CH1(k, lbl, 8, "bottom", "bottomLeft", "left", "topLeft", "top", "topRight", "right", "bottomRight")
#define CH_LTOP(k, lbl)  CH1(k, lbl, 8, "top", "topRight", "right", "bottomRight", "bottom", "bottomLeft", "left", "topLeft")
#define CH_GRAIN(k, lbl) CH1(k, lbl, 10, "regular", "soft", "sprinkles", "clumped", "contrasty", \
	                         "enlarged", "stippled", "horizontal", "vertical", "speckle")

static const GalleryFilterDef FG_DEFS[FG_FILTER_COUNT] = {
	/* ---- Artistic (15) ---- */
	{ FG_COLORED_PENCIL, "coloredPencil", "Colored Pencil", FG_CAT_ARTISTIC,
	  { RNG("pencilWidth", "Pencil Width", 1, 24, 4),
	    RNG("strokePressure", "Stroke Pressure", 0, 15, 8),
	    RNG("paperBrightness", "Paper Brightness", 0, 50, 25) }, 3, true, false },
	{ FG_CUTOUT, "cutout", "Cutout", FG_CAT_ARTISTIC,
	  { RNG("numberOfLevels", "Number of Levels", 2, 8, 4),
	    RNG("edgeSimplicity", "Edge Simplicity", 0, 10, 4),
	    RNG("edgeFidelity", "Edge Fidelity", 1, 3, 2) }, 3, false, false },
	{ FG_DRY_BRUSH, "dryBrush", "Dry Brush", FG_CAT_ARTISTIC,
	  { RNG("brushSize", "Brush Size", 0, 10, 2),
	    RNG("brushDetail", "Brush Detail", 0, 10, 8),
	    RNG("texture", "Texture", 1, 3, 1) }, 3, false, false },
	{ FG_FILM_GRAIN, "filmGrain", "Film Grain", FG_CAT_ARTISTIC,
	  { RNG("grain", "Grain", 0, 20, 4),
	    RNG("highlightArea", "Highlight Area", 0, 20, 0),
	    RNG("intensity", "Intensity", 0, 10, 10) }, 3, false, false },
	{ FG_FRESCO, "fresco", "Fresco", FG_CAT_ARTISTIC,
	  { RNG("brushSize", "Brush Size", 0, 10, 2),
	    RNG("brushDetail", "Brush Detail", 0, 10, 8),
	    RNG("texture", "Texture", 1, 3, 1) }, 3, false, false },
	{ FG_NEON_GLOW, "neonGlow", "Neon Glow", FG_CAT_ARTISTIC,
	  { RNG("glowSize", "Glow Size", -24, 24, 5),
	    RNG("glowBrightness", "Glow Brightness", 0, 50, 15) }, 2, true, true },
	{ FG_PAINT_DAUBS, "paintDaubs", "Paint Daubs", FG_CAT_ARTISTIC,
	  { RNG("brushSize", "Brush Size", 1, 50, 8),
	    RNG("sharpness", "Sharpness", 0, 40, 7),
	    CH_BRUSH("brushType", "Brush Type") }, 3, false, false },
	{ FG_PALETTE_KNIFE, "paletteKnife", "Palette Knife", FG_CAT_ARTISTIC,
	  { RNG("strokeSize", "Stroke Size", 1, 50, 25),
	    RNG("strokeDetail", "Stroke Detail", 1, 3, 3),
	    RNG("softness", "Softness", 0, 10, 0) }, 3, false, false },
	{ FG_PLASTIC_WRAP, "plasticWrap", "Plastic Wrap", FG_CAT_ARTISTIC,
	  { RNG("highlightStrength", "Highlight Strength", 0, 20, 15),
	    RNG("detail", "Detail", 1, 15, 9),
	    RNG("smoothness", "Smoothness", 1, 15, 7) }, 3, false, false },
	{ FG_POSTER_EDGES, "posterEdges", "Poster Edges", FG_CAT_ARTISTIC,
	  { RNG("edgeThickness", "Edge Thickness", 0, 10, 2),
	    RNG("edgeIntensity", "Edge Intensity", 0, 10, 1),
	    RNG("posterization", "Posterization", 0, 6, 2) }, 3, false, false },
	{ FG_ROUGH_PASTELS, "roughPastels", "Rough Pastels", FG_CAT_ARTISTIC,
	  { RNG("strokeLength", "Stroke Length", 0, 40, 6),
	    RNG("strokeDetail", "Stroke Detail", 1, 20, 4),
	    CH_TEX("texture", "Texture"),
	    RNG("scaling", "Scaling", 50, 200, 100),
	    RNG("relief", "Relief", 0, 50, 20),
	    CH_LBOT("light", "Light"),
	    BL("invert", "Invert") }, 7, false, false },
	{ FG_SMUDGE_STICK, "smudgeStick", "Smudge Stick", FG_CAT_ARTISTIC,
	  { RNG("strokeLength", "Stroke Length", 0, 10, 2),
	    RNG("highlightArea", "Highlight Area", 0, 20, 0),
	    RNG("intensity", "Intensity", 0, 10, 10) }, 3, false, false },
	{ FG_SPONGE, "sponge", "Sponge", FG_CAT_ARTISTIC,
	  { RNG("brushSize", "Brush Size", 0, 10, 2),
	    RNG("definition", "Definition", 0, 25, 12),
	    RNG("smoothness", "Smoothness", 1, 15, 5) }, 3, false, false },
	{ FG_UNDERPAINTING, "underpainting", "Underpainting", FG_CAT_ARTISTIC,
	  { RNG("brushSize", "Brush Size", 0, 40, 6),
	    RNG("textureCoverage", "Texture Coverage", 0, 40, 16),
	    CH_TEX("texture", "Texture"),
	    RNG("scaling", "Scaling", 50, 200, 100),
	    RNG("relief", "Relief", 0, 50, 4),
	    CH_LTOP("light", "Light"),
	    BL("invert", "Invert") }, 7, false, false },
	{ FG_WATERCOLOR, "watercolor", "Watercolor", FG_CAT_ARTISTIC,
	  { RNG("brushDetail", "Brush Detail", 1, 14, 9),
	    RNG("shadowIntensity", "Shadow Intensity", 0, 10, 1),
	    RNG("texture", "Texture", 1, 3, 1) }, 3, false, false },
	/* ---- Brush Strokes (8) ---- */
	{ FG_ACCENTED_EDGES, "accentedEdges", "Accented Edges", FG_CAT_BRUSH_STROKES,
	  { RNG("edgeWidth", "Edge Width", 1, 14, 2),
	    RNG("edgeBrightness", "Edge Brightness", 0, 50, 38),
	    RNG("smoothness", "Smoothness", 1, 15, 5) }, 3, false, false },
	{ FG_ANGLED_STROKES, "angledStrokes", "Angled Strokes", FG_CAT_BRUSH_STROKES,
	  { RNG("directionBalance", "Direction Balance", 0, 100, 50),
	    RNG("strokeLength", "Stroke Length", 3, 50, 15),
	    RNG("sharpness", "Sharpness", 0, 10, 3) }, 3, false, false },
	{ FG_CROSSHATCH, "crosshatch", "Crosshatch", FG_CAT_BRUSH_STROKES,
	  { RNG("strokeLength", "Stroke Length", 3, 50, 9),
	    RNG("sharpness", "Sharpness", 0, 20, 6),
	    RNG("strength", "Strength", 1, 3, 1) }, 3, false, false },
	{ FG_DARK_STROKES, "darkStrokes", "Dark Strokes", FG_CAT_BRUSH_STROKES,
	  { RNG("balance", "Balance", 0, 10, 5),
	    RNG("blackIntensity", "Black Intensity", 0, 10, 6),
	    RNG("whiteIntensity", "White Intensity", 0, 10, 2) }, 3, false, false },
	{ FG_INK_OUTLINES, "inkOutlines", "Ink Outlines", FG_CAT_BRUSH_STROKES,
	  { RNG("strokeLength", "Stroke Length", 1, 50, 4),
	    RNG("darkIntensity", "Dark Intensity", 0, 50, 20),
	    RNG("lightIntensity", "Light Intensity", 0, 50, 10) }, 3, false, false },
	{ FG_SPATTER, "spatter", "Spatter", FG_CAT_BRUSH_STROKES,
	  { RNG("sprayRadius", "Spray Radius", 0, 25, 10),
	    RNG("smoothness", "Smoothness", 1, 15, 5) }, 2, false, false },
	{ FG_SPRAYED_STROKES, "sprayedStrokes", "Sprayed Strokes", FG_CAT_BRUSH_STROKES,
	  { RNG("strokeLength", "Stroke Length", 0, 20, 12),
	    RNG("sprayRadius", "Spray Radius", 0, 25, 7),
	    CH_DIR("strokeDirection", "Stroke Direction") }, 3, false, false },
	{ FG_SUMI_E, "sumiE", "Sumi-e", FG_CAT_BRUSH_STROKES,
	  { RNG("strokeWidth", "Stroke Width", 3, 15, 10),
	    RNG("strokePressure", "Stroke Pressure", 0, 15, 2),
	    RNG("contrast", "Contrast", 0, 40, 16) }, 3, false, false },
	/* ---- Distort (3) ---- */
	{ FG_DIFFUSE_GLOW, "diffuseGlow", "Diffuse Glow", FG_CAT_DISTORT,
	  { RNG("graininess", "Graininess", 0, 10, 6),
	    RNG("glowAmount", "Glow Amount", 0, 20, 10),
	    RNG("clearAmount", "Clear Amount", 0, 20, 15) }, 3, true, false },
	{ FG_GLASS, "glass", "Glass", FG_CAT_DISTORT,
	  { RNG("distortion", "Distortion", 0, 20, 5),
	    RNG("smoothness", "Smoothness", 1, 15, 3),
	    CH_GLASS("texture", "Texture"),
	    RNG("scaling", "Scaling", 50, 200, 100),
	    BL("invert", "Invert") }, 5, false, false },
	{ FG_OCEAN_RIPPLE, "oceanRipple", "Ocean Ripple", FG_CAT_DISTORT,
	  { RNG("rippleSize", "Ripple Size", 1, 15, 9),
	    RNG("rippleMagnitude", "Ripple Magnitude", 0, 20, 9) }, 2, false, false },
	/* ---- Sketch (14) ---- */
	{ FG_BAS_RELIEF, "basRelief", "Bas Relief", FG_CAT_SKETCH,
	  { RNG("detail", "Detail", 1, 15, 13),
	    RNG("smoothness", "Smoothness", 1, 15, 3),
	    CH_LBOT("light", "Light") }, 3, true, false },
	{ FG_CHALK_CHARCOAL, "chalkCharcoal", "Chalk & Charcoal", FG_CAT_SKETCH,
	  { RNG("charcoalArea", "Charcoal Area", 0, 20, 6),
	    RNG("chalkArea", "Chalk Area", 0, 20, 6),
	    RNG("strokePressure", "Stroke Pressure", 0, 5, 1) }, 3, true, false },
	{ FG_CHARCOAL, "charcoal", "Charcoal", FG_CAT_SKETCH,
	  { RNG("charcoalThickness", "Charcoal Thickness", 1, 7, 1),
	    RNG("detail", "Detail", 0, 5, 5),
	    RNG("lightDarkBalance", "Light/Dark Balance", 0, 100, 50) }, 3, true, false },
	{ FG_CHROME, "chrome", "Chrome", FG_CAT_SKETCH,
	  { RNG("detail", "Detail", 0, 10, 4),
	    RNG("smoothness", "Smoothness", 0, 10, 7) }, 2, false, false },
	{ FG_CONTE_CRAYON, "conteCrayon", "Cont\xC3\xA9 Crayon", FG_CAT_SKETCH,
	  { RNG("foregroundLevel", "Foreground Level", 1, 15, 11),
	    RNG("backgroundLevel", "Background Level", 1, 15, 7),
	    CH_TEX("texture", "Texture"),
	    RNG("scaling", "Scaling", 50, 200, 100),
	    RNG("relief", "Relief", 0, 50, 4),
	    CH_LTOP("light", "Light"),
	    BL("invert", "Invert") }, 7, true, false },
	{ FG_GRAPHIC_PEN, "graphicPen", "Graphic Pen", FG_CAT_SKETCH,
	  { RNG("strokeLength", "Stroke Length", 1, 15, 15),
	    RNG("lightDarkBalance", "Light/Dark Balance", 0, 100, 50),
	    CH_DIR("strokeDirection", "Stroke Direction") }, 3, true, false },
	{ FG_HALFTONE_PATTERN, "halftonePattern", "Halftone Pattern", FG_CAT_SKETCH,
	  { RNG("size", "Size", 1, 12, 1),
	    RNG("contrast", "Contrast", 0, 50, 5),
	    CH_HALF("patternType", "Pattern Type") }, 3, true, false },
	{ FG_NOTE_PAPER, "notePaper", "Note Paper", FG_CAT_SKETCH,
	  { RNG("imageBalance", "Image Balance", 0, 50, 25),
	    RNG("graininess", "Graininess", 0, 20, 10),
	    RNG("relief", "Relief", 0, 25, 11) }, 3, true, false },
	{ FG_PHOTOCOPY, "photocopy", "Photocopy", FG_CAT_SKETCH,
	  { RNG("detail", "Detail", 1, 24, 7),
	    RNG("darkness", "Darkness", 1, 50, 8) }, 2, true, false },
	{ FG_PLASTER, "plaster", "Plaster", FG_CAT_SKETCH,
	  { RNG("imageBalance", "Image Balance", 0, 50, 20),
	    RNG("smoothness", "Smoothness", 1, 15, 2),
	    CH_LTOP("light", "Light") }, 3, true, false },
	{ FG_RETICULATION, "reticulation", "Reticulation", FG_CAT_SKETCH,
	  { RNG("density", "Density", 0, 50, 12),
	    RNG("foregroundLevel", "Foreground Level", 0, 50, 40),
	    RNG("backgroundLevel", "Background Level", 0, 50, 5) }, 3, true, false },
	{ FG_STAMP, "stamp", "Stamp", FG_CAT_SKETCH,
	  { RNG("lightDarkBalance", "Light/Dark Balance", 0, 50, 25),
	    RNG("smoothness", "Smoothness", 1, 50, 5) }, 2, true, false },
	{ FG_TORN_EDGES, "tornEdges", "Torn Edges", FG_CAT_SKETCH,
	  { RNG("imageBalance", "Image Balance", 0, 50, 25),
	    RNG("smoothness", "Smoothness", 1, 15, 11),
	    RNG("contrast", "Contrast", 1, 25, 17) }, 3, true, false },
	{ FG_WATER_PAPER, "waterPaper", "Water Paper", FG_CAT_SKETCH,
	  { RNG("fiberLength", "Fiber Length", 3, 50, 15),
	    RNG("brightness", "Brightness", 0, 100, 60),
	    RNG("contrast", "Contrast", 0, 100, 80) }, 3, false, false },
	/* ---- Stylize (1) ---- */
	{ FG_GLOWING_EDGES, "glowingEdges", "Glowing Edges", FG_CAT_STYLIZE,
	  { RNG("edgeWidth", "Edge Width", 1, 14, 2),
	    RNG("edgeBrightness", "Edge Brightness", 0, 20, 6),
	    RNG("smoothness", "Smoothness", 1, 15, 5) }, 3, false, false },
	/* ---- Texture (6) ---- */
	{ FG_CRAQUELURE, "craquelure", "Craquelure", FG_CAT_TEXTURE,
	  { RNG("crackSpacing", "Crack Spacing", 2, 100, 15),
	    RNG("crackDepth", "Crack Depth", 0, 10, 6),
	    RNG("crackBrightness", "Crack Brightness", 0, 10, 9) }, 3, false, false },
	{ FG_GRAIN, "grain", "Grain", FG_CAT_TEXTURE,
	  { RNG("intensity", "Intensity", 0, 100, 40),
	    RNG("contrast", "Contrast", 0, 100, 50),
	    CH_GRAIN("grainType", "Grain Type") }, 3, true, false },
	{ FG_MOSAIC_TILES, "mosaicTiles", "Mosaic Tiles", FG_CAT_TEXTURE,
	  { RNG("tileSize", "Tile Size", 2, 100, 12),
	    RNG("groutWidth", "Grout Width", 1, 15, 3),
	    RNG("lightenGrout", "Lighten Grout", 0, 10, 9) }, 3, false, false },
	{ FG_PATCHWORK, "patchwork", "Patchwork", FG_CAT_TEXTURE,
	  { RNG("squareSize", "Square Size", 0, 10, 4),
	    RNG("relief", "Relief", 0, 25, 8) }, 2, false, false },
	{ FG_STAINED_GLASS, "stainedGlass", "Stained Glass", FG_CAT_TEXTURE,
	  { RNG("cellSize", "Cell Size", 2, 50, 10),
	    RNG("borderThickness", "Border Thickness", 1, 20, 4),
	    RNG("lightIntensity", "Light Intensity", 0, 10, 3) }, 3, true, false },
	{ FG_TEXTURIZER, "texturizer", "Texturizer", FG_CAT_TEXTURE,
	  { CH_TEX("texture", "Texture"),
	    RNG("scaling", "Scaling", 50, 200, 100),
	    RNG("relief", "Relief", 0, 50, 4),
	    CH_LTOP("light", "Light"),
	    BL("invert", "Invert") }, 5, false, false }
};

const GalleryFilterDef *fg_filter_def(GalleryFilterKind k) {
	if ((int)k < 0 || (int)k >= FG_FILTER_COUNT) return &FG_DEFS[0];
	return &FG_DEFS[k];
}

static bool ascii_eq_ci(const char *a, const char *b) {
	while (*a && *b) {
		if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return false;
		a++; b++;
	}
	return *a == *b;
}

const GalleryFilterDef *fg_filter_by_key(const char *key) {
	if (!key) return NULL;
	if (!strncmp(key, "filter.gallery.", 15)) key += 15;
	for (int i = 0; i < FG_FILTER_COUNT; i++) {
		if (!strcmp(FG_DEFS[i].key, key) || ascii_eq_ci(FG_DEFS[i].name, key))
			return &FG_DEFS[i];
	}
	return NULL;
}

const char *fg_category_name(GalleryCategory cat) {
	if ((int)cat < 0 || (int)cat >= FG_CAT_COUNT) return "";
	return CAT_NAMES[cat];
}

void fg_effect_default(GalleryEffect *e, GalleryFilterKind k) {
	if (!e) return;
	memset(e, 0, sizeof *e);
	const GalleryFilterDef *def = fg_filter_def(k);
	e->filter = def->kind;
	e->visible = true;
	for (int i = 0; i < def->n_params; i++)
		e->vals[i] = def->params[i].def;
	e->foreground[0] = 0.0f; e->foreground[1] = 0.0f; e->foreground[2] = 0.0f; e->foreground[3] = 1.0f;
	e->background[0] = 1.0f; e->background[1] = 1.0f; e->background[2] = 1.0f; e->background[3] = 1.0f;
	memcpy(e->color, FG_NEON_DEFAULT, sizeof e->color);
}

void fg_effect_clamp(GalleryEffect *e) {
	if (!e) return;
	const GalleryFilterDef *def = fg_filter_def(e->filter);
	e->filter = def->kind;
	for (int i = 0; i < def->n_params; i++) {
		const GalleryParamDef *p = &def->params[i];
		float v = e->vals[i];
		if (!isfinite(v)) v = p->def;
		if (p->kind == FGP_RANGE) v = fg_clamp(v, p->min, p->max);
		else if (p->kind == FGP_CHOICE) v = fg_clamp(roundf(v), 0.0f, (float)(p->n_choices - 1));
		else v = v != 0.0f ? 1.0f : 0.0f;
		e->vals[i] = v;
	}
}

void fg_effect_set(GalleryEffect *e, const char *key, float v) {
	if (!e || !key) return;
	const GalleryFilterDef *def = fg_filter_def(e->filter);
	for (int i = 0; i < def->n_params; i++) {
		if (!strcmp(def->params[i].key, key)) {
			e->vals[i] = v;
			fg_effect_clamp(e);
			return;
		}
	}
}

float fg_effect_get(const GalleryEffect *e, const char *key) {
	if (!e || !key) return 0.0f;
	const GalleryFilterDef *def = fg_filter_def(e->filter);
	for (int i = 0; i < def->n_params; i++) {
		if (!strcmp(def->params[i].key, key)) {
			float v = e->vals[i];
			return isfinite(v) ? v : def->params[i].def;
		}
	}
	return 0.0f;
}

const char *fg_effect_choice(const GalleryEffect *e, const char *key) {
	const GalleryFilterDef *def = fg_filter_def(e->filter);
	for (int i = 0; i < def->n_params; i++) {
		if (!strcmp(def->params[i].key, key) && def->params[i].kind == FGP_CHOICE) {
			int idx = (int)fmaxf(e->vals[i], 0.0f);
			if (idx >= def->params[i].n_choices) idx = 0;
			return def->params[i].choices[idx];
		}
	}
	return "";
}

bool fg_effect_flag(const GalleryEffect *e, const char *key) {
	return fg_effect_get(e, key) != 0.0f;
}

int fg_effect_reach(const GalleryEffect *raw) {
	GalleryEffect ec = *raw;
	fg_effect_clamp(&ec);
	const GalleryEffect *e = &ec;
	float (*g)(const GalleryEffect *, const char *) = fg_effect_get;
	switch (e->filter) {
	case FG_COLORED_PENCIL: return 2;
	case FG_CUTOUT:
	case FG_FILM_GRAIN:
	case FG_DIFFUSE_GLOW:
	case FG_CHALK_CHARCOAL:
	case FG_CONTE_CRAYON:
	case FG_RETICULATION:
	case FG_CRAQUELURE:
	case FG_GRAIN:
	case FG_MOSAIC_TILES:
	case FG_TEXTURIZER: return 0;
	case FG_DRY_BRUSH:
	case FG_FRESCO:
		return fg_kuwahara_reach((size_t)(1.0f + g(e, "brushSize"))) + fg_gs(1.0f) + 2;
	case FG_ROUGH_PASTELS:
		return fg_gs(1.8f) + (int)((2.0f + g(e, "strokeLength")) * 0.5f) + 3;
	case FG_NEON_GLOW:
		return fg_gs(fabsf(g(e, "glowSize")) * 0.6f + 0.5f);
	case FG_PAINT_DAUBS: {
		const char *bt = fg_effect_choice(e, "brushType");
		bool wide = !strcmp(bt, "wideSharp") || !strcmp(bt, "wideBlurry");
		float r = g(e, "brushSize") * 0.5f * (wide ? 1.5f : 1.0f);
		return fg_kuwahara_reach((size_t)fmaxf(r, 1.0f)) + fg_gs(1.5f) + 1;
	}
	case FG_PALETTE_KNIFE: {
		float r = fmaxf(g(e, "strokeSize") / 3.0f, 1.0f);
		return fg_kuwahara_reach((size_t)r) + fg_gs(g(e, "softness") * 0.5f);
	}
	case FG_PLASTIC_WRAP: {
		float sig = 0.5f + g(e, "smoothness") * 0.5f + (15.0f - g(e, "detail")) * 0.2f;
		return fg_gs(sig) + 2;
	}
	case FG_POSTER_EDGES:
		return fg_gs(0.6f + g(e, "edgeThickness") * 0.6f) + 2;
	case FG_SMUDGE_STICK: return (int)(g(e, "strokeLength") * 1.5f) + 2;
	case FG_SPONGE: return fg_kuwahara_reach((size_t)(1.0f + g(e, "brushSize")));
	case FG_UNDERPAINTING: return fg_gs(0.5f + g(e, "brushSize") * 0.4f);
	case FG_WATERCOLOR: {
		size_t r = 1u + (size_t)((15.0f - g(e, "brushDetail")) / 2.5f);
		return fg_kuwahara_reach(r) + 2;
	}
	case FG_ACCENTED_EDGES:
		return fg_gs(0.4f + g(e, "smoothness") * 0.3f) + fg_gs(g(e, "edgeWidth") * 0.5f) + 2;
	case FG_ANGLED_STROKES:
		return fg_gs(0.8f) + (int)(fmaxf(g(e, "strokeLength"), 3.0f) * 0.5f) + fg_gs(1.0f) + 3;
	case FG_CROSSHATCH:
		return (int)(g(e, "strokeLength") / 3.0f) + fg_gs(1.0f) + 2;
	case FG_DARK_STROKES: return 9;
	case FG_INK_OUTLINES: return (int)(g(e, "strokeLength") * 0.5f) + 3;
	case FG_SPATTER: return (int)ceilf(g(e, "sprayRadius") * 1.5f) + 2;
	case FG_SPRAYED_STROKES:
		return (int)ceilf(g(e, "sprayRadius")) + (int)(g(e, "strokeLength") * 0.5f) + 3;
	case FG_SUMI_E: {
		float sw = g(e, "strokeWidth");
		return fg_gs(sw * 0.2f) + (int)(sw * 0.5f) + 2;
	}
	case FG_GLASS: return (int)ceilf(g(e, "distortion") * 2.0f) + 2;
	case FG_OCEAN_RIPPLE: return (int)ceilf(g(e, "rippleMagnitude") * 0.9f) + 2;
	case FG_BAS_RELIEF: {
		float sig = 0.3f + g(e, "smoothness") * 0.5f + (15.0f - g(e, "detail")) * 0.12f;
		return fg_gs(sig) + 2;
	}
	case FG_CHARCOAL: return fg_gs(1.0f) + 2;
	case FG_CHROME: return fg_gs(1.0f + g(e, "smoothness") * 0.4f) + 2;
	case FG_GRAPHIC_PEN: return (int)(g(e, "strokeLength") * 0.5f) + 2;
	case FG_HALFTONE_PATTERN: {
		float cell = 1.5f + 2.0f * fg_clamp(g(e, "size"), 1.0f, 12.0f);
		return fg_gs(cell * 0.15f);
	}
	case FG_NOTE_PAPER: return fg_gs(1.0f) + fg_gs(1.2f) + 2;
	case FG_PHOTOCOPY: return fg_gs(1.0f + g(e, "detail") * 0.5f);
	case FG_PLASTER: return fg_gs(0.5f + g(e, "smoothness") * 0.8f) + fg_gs(1.5f) + 2;
	case FG_STAMP: return fg_gs(0.3f + g(e, "smoothness") * 0.3f);
	case FG_TORN_EDGES: return fg_gs(1.0f);
	case FG_WATER_PAPER: {
		float fl = fg_clamp(g(e, "fiberLength"), 3.0f, 50.0f);
		return 2 * (int)(fl / 6.0f) + 2;
	}
	case FG_GLOWING_EDGES:
		return fg_gs(0.3f + g(e, "smoothness") * 0.25f) + fg_gs(g(e, "edgeWidth") * 0.4f) + 2;
	case FG_PATCHWORK: {
		float ps = 3.0f + g(e, "squareSize") * 1.5f;
		return (int)ceilf(ps) + 2;
	}
	case FG_STAINED_GLASS: {
		float gc = g(e, "cellSize") * 1.6f + 1.0f;
		return (int)ceilf(gc * 2.5f) + 2;
	}
	default: return 0;
	}
}

bool fg_effect_is_global(const GalleryEffect *e) {
	return e && e->visible && e->filter == FG_CUTOUT;
}

int fg_stack_reach(const GalleryStack *st) {
	if (!st) return 0;
	int sum = 0;
	for (int i = 0; i < st->n_effects; i++) {
		if (!st->effects[i].visible) continue;
		int r = fg_effect_reach(&st->effects[i]);
		if (sum > 4096 - r) { sum = 4096; break; }
		sum += r;
	}
	return sum;
}

bool fg_stack_is_global(const GalleryStack *st) {
	if (!st) return false;
	for (int i = 0; i < st->n_effects; i++)
		if (fg_effect_is_global(&st->effects[i])) return true;
	return false;
}

static uint8_t to_u8(float v) {
	int iv = (int)(fg_clamp01(v) * 255.0f + 0.5f);
	return (uint8_t)fg_iclamp(iv, 0, 255);
}

void fg_smart_pack(const GalleryStack *st, SmartGalleryBlob *out) {
	memset(out, 0, sizeof *out);
	out->magic = FG_SMART_MAGIC;
	if (!st) return;
	int n = st->n_effects;
	if (n > FG_SMART_MAX_EFFECTS) n = FG_SMART_MAX_EFFECTS;
	out->n = (uint8_t)fg_iclamp(n, 0, FG_SMART_MAX_EFFECTS);
	for (int i = 0; i < (int)out->n; i++) {
		const GalleryEffect *e = &st->effects[i];
		SmartGalleryEffect *d = &out->fx[i];
		d->kind = (uint8_t)e->filter;
		d->visible = e->visible ? 1u : 0u;
		for (int c = 0; c < 3; c++) {
			d->fg[c] = to_u8(e->foreground[c]);
			d->bg[c] = to_u8(e->background[c]);
			d->glow[c] = to_u8(e->color[c]);
		}
		for (int p = 0; p < FG_MAX_PARAMS; p++) d->vals[p] = e->vals[p];
	}
}

void fg_smart_unpack(const SmartGalleryBlob *in, GalleryStack *st) {
	memset(st, 0, sizeof *st);
	if (!in || in->magic != FG_SMART_MAGIC) {
		st->n_effects = 1;
		fg_effect_default(&st->effects[0], FG_COLORED_PENCIL);
		return;
	}
	int n = fg_iclamp((int)in->n, 0, FG_SMART_MAX_EFFECTS);
	st->n_effects = n;
	for (int i = 0; i < n; i++) {
		const SmartGalleryEffect *s = &in->fx[i];
		GalleryEffect *e = &st->effects[i];
		fg_effect_default(e, (GalleryFilterKind)s->kind);
		e->visible = s->visible != 0;
		for (int c = 0; c < 3; c++) {
			e->foreground[c] = (float)s->fg[c] / 255.0f;
			e->background[c] = (float)s->bg[c] / 255.0f;
			e->color[c] = (float)s->glow[c] / 255.0f;
		}
		e->foreground[3] = 1.0f;
		e->background[3] = 1.0f;
		e->color[3] = 1.0f;
		for (int p = 0; p < FG_MAX_PARAMS; p++) e->vals[p] = s->vals[p];
		fg_effect_clamp(e);
	}
}
