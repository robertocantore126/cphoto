/* The one rule that decides if a control is live: a command with its id exists (PhotoCraft's
 * `is_live`). An unknown id is off, never on; catalogue ids cphoto spells differently are mapped
 * through CMD_ALIASES so --bench scripts and old ids keep working. */
#define PC_MEM_TAG MEM_UI
#include "gui_live.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Ids handled by app_command itself rather than by a Command in the registry. */
static const char *const APP_COMMANDS[] = {
	"view.zoomIn", "view.zoomOut", "view.fit", "view.actual",
	"window.theme.photo", "window.theme.pro", "window.theme.proMedium",
	"window.color", "window.swatches", "window.gradients", "window.patterns",
	"window.properties", "window.adjustments", "window.character", "window.paragraph",
	"window.navigator", "window.histogram", "window.info", "window.history", "window.actions",
	"window.layerComps", "window.layers", "window.channels", "window.paths", "window.brushes",
	"help.about", "file.exit", "layer.style.blending", "layer.new.group",
	"layer.layerStyle.bevelEmboss", "layer.layerStyle.stroke", "layer.layerStyle.innerShadow",
	"layer.layerStyle.innerGlow", "layer.layerStyle.satin", "layer.layerStyle.colorOverlay",
	"layer.layerStyle.gradientOverlay", "layer.layerStyle.patternOverlay",
	"layer.layerStyle.outerGlow", "layer.layerStyle.dropShadow",
	"layer.layerStyle.globalLight", "layer.layerStyle.scaleEffects",
	"image.imageSize", "image.canvasSize", "image.rotation.arbitrary", "image.trim",
	"layer.newFillLayer.solidColor", "layer.newFillLayer.gradient", "layer.newFillLayer.pattern",
	"image.adjustments.shadowsHighlights", "image.adjustments.hdrToning",
	"image.adjustments.matchColor", "image.adjustments.replaceColor",
	"edit.freeTransform", "edit.transform.scale", "edit.transform.rotate", "edit.transform.skew", "edit.transform.distort", "edit.transform.perspective",
	"filter.gaussianBlur", "filter.boxBlur", "filter.unsharpMask", "filter.addNoise",
	"filter.lastFilter", "filter.liquify", "filter.filterGallery",
	"filter.cameraRaw", "filter.lensCorrection", "filter.stylize.wind", "filter.other.hsbHsl",
	"filter.video.deInterlace", "filter.video.ntscColors",
	"filter.blur.average", "filter.blur.blur", "filter.blur.blurMore", "filter.blur.motionBlur", "filter.blur.radialBlur", "filter.blur.surfaceBlur", "filter.blur.lensBlur", "filter.blur.shapeBlur", "filter.blur.smartBlur",
	"filter.sharpen.sharpen", "filter.sharpen.sharpenMore", "filter.sharpen.sharpenEdges", "filter.sharpen.smartSharpen",
	"filter.noise.despeckle", "filter.noise.median", "filter.noise.dustAndScratches", "filter.noise.reduceNoise",
	"filter.pixelate.mosaic", "filter.pixelate.crystallize", "filter.pixelate.pointillize", "filter.pixelate.colorHalftone", "filter.pixelate.mezzotint", "filter.pixelate.facet", "filter.pixelate.fragment",
	"filter.distort.displace", "filter.distort.pinch", "filter.distort.polarCoordinates", "filter.distort.ripple", "filter.distort.shear", "filter.distort.spherize", "filter.distort.twirl", "filter.distort.wave", "filter.distort.zigZag",
	"filter.render.clouds", "filter.render.differenceClouds", "filter.render.fibers", "filter.render.lensFlare",
	"filter.stylize.emboss", "filter.stylize.findEdges", "filter.stylize.solarize", "filter.stylize.visualKeiPoster", "filter.stylize.visualKeiAcid",
	"filter.other.highPass", "filter.other.minimum", "filter.other.maximum", "filter.other.offset", "filter.other.custom",
	"file.openAsSmartObject", "layer.smartObjects.replaceContents", "layer.smartObjects.exportContents",
	"layer.smartObjects.editContents", "layer.smartObjects.updateModifiedContent",
	"layer.smartObjects.updateAllModifiedContent",
	"window.panel.options", "window.panel.tools",
	"layer.smartFilter.blendingOptions",
	"edit.preferences.general", "edit.preferences.interface", "edit.preferences.performance",
	"edit.preferences.unitsAndRulers", "edit.preferences.guidesGridAndSlices",
	"edit.keyboardShortcuts",
	"select.selectAndMask",
	"view.rulers", "view.show.guides", "view.show.grid", "view.snap",
	"view.snapTo.guides", "view.snapTo.grid", "view.snapTo.documentBounds", "view.snapTo.all", "view.clearGuides",
	"view.twoHundredPercent", "view.fitLayersOnScreen", "view.show.pixelGrid", "view.show.selectionEdges",
	"view.extras", "view.screenMode.standard", "view.screenMode.fullScreenWithMenuBar", "view.screenMode.fullScreen",
	"layer.renameLayer",
	"type.warpText", "type.pasteLoremIpsum", "edit.findAndReplaceText",
	"file.placeEmbedded", "file.placeLinked", "image.duplicate", "layer.exportAs",
	"layer.smartObjects.stackMode.none", "layer.smartObjects.stackMode.entropy", "layer.smartObjects.stackMode.kurtosis",
	"layer.smartObjects.relinkToFile", "layer.smartObjects.convertToEmbedded",
	"layer.smartObjects.embedAllLinked", "layer.smartObjects.convertToLinked",
	"layer.smartObjects.stackMode.maximum", "layer.smartObjects.stackMode.mean",
	"layer.smartObjects.stackMode.median", "layer.smartObjects.stackMode.minimum",
	"layer.smartObjects.stackMode.range", "layer.smartObjects.stackMode.skewness",
	"layer.smartObjects.stackMode.standardDeviation", "layer.smartObjects.stackMode.summation",
	"layer.smartObjects.stackMode.variance",
	"layer.combineShapes.unite", "layer.combineShapes.subtractFrontShape",
	"layer.combineShapes.intersectShapeAreas", "layer.combineShapes.excludeOverlappingShapes",
	"layer.combineShapes.mergeShapeComponents", "layer.combineShapes.vectorLayer",
	"layer.lockLayers", "layer.matting.defringe",
	"layer.matting.removeBlackMatte", "layer.matting.removeWhiteMatte",
	"filter.stylize.oilPaint", "filter.stylize.diffuse", "filter.stylize.extrude",
	"filter.stylize.tiles", "filter.stylize.traceContour",
	"filter.blurGallery.fieldBlur", "filter.blurGallery.irisBlur", "filter.blurGallery.tiltShift",
	"filter.blurGallery.pathBlur", "filter.blurGallery.spinBlur",
	"filter.render.lightingEffects", "edit.contentAwareFill",
};

/* Catalogue id -> cphoto id, where the two spell the same command differently. */
static const struct { const char *from, *to; } CMD_ALIASES[] = {
	{ "file.export.exportAs", "file.export" },
	{ "file.export.quickExportAsPng", "file.export" },
	{ "view.fitOnScreen", "view.fit" },
	{ "view.actualPixels", "view.actual" },
	{ "filter.blur.gaussianBlur", "filter.gaussianBlur" },
	{ "filter.blur.boxBlur", "filter.boxBlur" },
	{ "filter.sharpen.unsharpMask", "filter.unsharpMask" },
	{ "filter.noise.addNoise", "filter.addNoise" },
	{ "layer.new.layer", "layer.new" },
	{ "layer.new.layerViaCopy", "layer.duplicate" },
	{ "layer.new.layerFromBackground", "layer.fromBackground" },
	{ "layer.layerStyle.blendingOptions", "layer.style.blending" },
	{ "layer.layerStyle.clear", "layer.style.clear" },
	{ "layer.mergeLayers", "layer.mergeDown" },
	{ "layer.createClippingMask", "layer.clippingMask" },
	{ "layer.releaseClippingMask", "layer.clippingMask" },
	{ "window.panel.color", "window.color" },
	{ "window.panel.swatches", "window.swatches" },
	{ "window.panel.gradients", "window.gradients" },
	{ "window.panel.patterns", "window.patterns" },
	{ "window.panel.properties", "window.properties" },
	{ "window.panel.adjustments", "window.adjustments" },
	{ "window.panel.character", "window.character" },
	{ "window.panel.paragraph", "window.paragraph" },
	{ "window.panel.navigator", "window.navigator" },
	{ "window.panel.histogram", "window.histogram" },
	{ "window.panel.info", "window.info" },
	{ "window.panel.history", "window.history" },
	{ "window.panel.actions", "window.actions" },
	{ "window.panel.layerComps", "window.layerComps" },
	{ "window.panel.layers", "window.layers" },
	{ "window.panel.channels", "window.channels" },
	{ "window.panel.paths", "window.paths" },
	{ "window.panel.brushes", "window.brushes" },
	/* Type > Panels shows the same panels the Window menu opens */
	{ "type.panels.character", "window.character" },
	{ "type.panels.paragraph", "window.paragraph" },
};

const char *gui_alias(const char *id) {
	size_t n = sizeof CMD_ALIASES / sizeof CMD_ALIASES[0];
	for (size_t i = 0; i < n; i++)
		if (strcmp(CMD_ALIASES[i].from, id) == 0) return CMD_ALIASES[i].to;
	/* the New Adjustment Layer submenu carries the same names under another prefix */
	if (!strncmp(id, "layer.newAdjustmentLayer.", 25)) {
		static char buf[96];
		snprintf(buf, sizeof buf, "layer.adjustment.%s", id + 25);
		return buf;
	}
	return id;
}

static bool is_app_command(const char *id) {
	for (size_t i = 0; i < sizeof APP_COMMANDS / sizeof APP_COMMANDS[0]; i++)
		if (strcmp(APP_COMMANDS[i], id) == 0) return true;
	return false;
}

bool cmd_live(const char *id) {
	if (!id || strcmp(id, "---") == 0) return false;
	const char *real = gui_alias(id);
	return cmd_find(real) != NULL || is_app_command(real);
}

bool gui_preview(void) {
	static int cached = -1;
	if (cached < 0) {
		const char *v = getenv("CPHOTO_GUI_PREVIEW");
		cached = v && v[0] && strcmp(v, "0") != 0;
	}
	return cached != 0;
}
