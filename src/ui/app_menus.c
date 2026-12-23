/* Top menu bar layout and shared menu/shortcut helpers for all lanes (M1-M4). */
#define PC_MEM_TAG MEM_UI
#include "app.h"

#define MENU_MAX_ITEMS 48
typedef struct { const char *label, *cmd; bool sep; } MenuItem;
typedef struct { const char *title; MenuItem items[MENU_MAX_ITEMS]; } Menu;

static const Menu MENUS[] = {
	{ "File", { { "New...", "file.new" }, { "Open...", "file.open" }, { "Open as Smart Object...", "file.openAsSmartObject" }, { "Close", "file.close", true },
		{ "Save", "file.save", true }, { "Save As...", "file.saveAs" }, { "Export As PNG/JPEG...", "file.export" }, { "Exit", "file.exit", true } } },
	{ "Edit", { { "Undo", "edit.undo" }, { "Redo", "edit.redo" }, { "Cut", "edit.cut", true }, { "Copy", "edit.copy" },
		{ "Copy Merged", "edit.copyMerged" }, { "Paste", "edit.paste" }, { "Paste in Place", "edit.pasteInPlace" },
		{ "Fill with Foreground", "edit.fillForeground", true },
		{ "Fill with Background", "edit.fillBackground" }, { "Clear", "edit.clear" },
		{ "Free Transform", "edit.freeTransform", true },
		{ "Transform: Scale", "edit.transform.scale" },
		{ "Transform: Rotate", "edit.transform.rotate" },
		{ "Transform: Skew", "edit.transform.skew" },
		{ "Transform: Distort", "edit.transform.distort" },
		{ "Transform: Perspective", "edit.transform.perspective" },
		{ "Transform: Warp", "edit.transform.warp" },
		{ "Puppet Warp", "edit.puppetWarp" },
		{ "Transform: Rotate 180\xC2\xB0", "edit.transform.rot180", true },
		{ "Transform: Rotate 90\xC2\xB0 CW", "edit.transform.rot90cw" },
		{ "Transform: Rotate 90\xC2\xB0 CCW", "edit.transform.rot90ccw" },
		{ "Transform: Flip Horizontal", "edit.transform.flipH" },
		{ "Transform: Flip Vertical", "edit.transform.flipV" } } },
	{ "Image", {
		{ "Mode: RGB Color", "image.mode.rgb" },
		{ "Mode: Grayscale", "image.mode.grayscale" },
		{ "Mode: 8 Bits/Channel", "image.mode.bits8", true },
		{ "Mode: 16 Bits/Channel", "image.mode.bits16" },
		{ "Mode: 32 Bits/Channel", "image.mode.bits32" },
		{ "Invert", "image.adjustments.invert", true },
		{ "Desaturate", "image.adjustments.desaturate" },
		{ "Copy Color Grade / Palette", "image.copyColorGrade", true },
		{ "Paste Color Grade", "image.pasteColorGrade" },
		{ "Match Color / Palette...", "image.adjustments.matchColor" },
		{ "Image Size...", "image.imageSize", true },
		{ "Canvas Size...", "image.canvasSize" },
		{ "Rotate 180\xC2\xB0", "image.rotation.180", true },
		{ "Rotate 90\xC2\xB0 Clockwise", "image.rotation.90cw" },
		{ "Rotate 90\xC2\xB0 Counter Clockwise", "image.rotation.90ccw" },
		{ "Rotate Canvas Arbitrary...", "image.rotation.arbitrary" },
		{ "Flip Canvas Horizontal", "image.flipCanvasHorizontal" },
		{ "Flip Canvas Vertical", "image.flipCanvasVertical" },
		{ "Crop", "image.crop", true },
		{ "Trim...", "image.trim" },
		{ "Reveal All", "image.revealAll" },
	} },
	{ "Layer", { { "New Layer", "layer.new" }, { "Duplicate Layer", "layer.duplicate" }, { "Delete Layer", "layer.delete" },
		{ "Layer from Background", "layer.fromBackground", true }, { "Create/Release Clipping Mask", "layer.clippingMask" },
		{ "Bring Forward", "layer.bringForward", true }, { "Send Backward", "layer.sendBackward" },
		{ "Merge Down", "layer.mergeDown", true }, { "Flatten Image", "layer.flatten" },
		{ "New Brightness/Contrast Adjustment Layer", "layer.adjustment.brightnessContrast", true },
		{ "New Photo Look (Lightcraft) Adjustment Layer", "layer.adjustment.photoLook" },
		{ "New Levels Adjustment Layer", "layer.adjustment.levels" },
		{ "New Curves Adjustment Layer", "layer.adjustment.curves" },
		{ "New Exposure Adjustment Layer", "layer.adjustment.exposure" },
		{ "New Vibrance Adjustment Layer", "layer.adjustment.vibrance" },
		{ "New Hue/Saturation Adjustment Layer", "layer.adjustment.hueSaturation" },
		{ "New Color Balance Adjustment Layer", "layer.adjustment.colorBalance" },
		{ "New Black & White Adjustment Layer", "layer.adjustment.blackWhite" },
		{ "New Photo Filter Adjustment Layer", "layer.adjustment.photoFilter" },
		{ "New Channel Mixer Adjustment Layer", "layer.adjustment.channelMixer" },
		{ "New Selective Color Adjustment Layer", "layer.adjustment.selectiveColor" },
		{ "New Gradient Map Adjustment Layer", "layer.adjustment.gradientMap" },
		{ "New Invert Adjustment Layer", "layer.adjustment.invert" },
		{ "New Posterize Adjustment Layer", "layer.adjustment.posterize" },
		{ "New Threshold Adjustment Layer", "layer.adjustment.threshold" },
		{ "New Desaturate Adjustment Layer", "layer.adjustment.desaturate" },
		{ "Reveal All", "layer.mask.revealAll", true }, { "Hide All", "layer.mask.hideAll" },
		{ "Apply Layer Mask", "layer.mask.apply" }, { "Delete Layer Mask", "layer.mask.delete" },
		{ "Disable/Enable Layer Mask", "layer.mask.toggle" },
		{ "Layer Style (Blending Options)...", "layer.style.blending", true },
		{ "Clear Layer Style", "layer.style.clear" },
		{ "Convert to Smart Object", "layer.smartObjects.convertToSmartObject", true },
		{ "New Smart Object via Copy", "layer.smartObjects.newSmartObjectViaCopy" },
		{ "Replace Contents...", "layer.smartObjects.replaceContents" },
		{ "Export Contents...", "layer.smartObjects.exportContents" },
		{ "Rasterize Smart Object", "layer.smartObjects.rasterize" } } },
	{ "Select", { { "All", "select.all" }, { "Deselect", "select.deselect" }, { "Inverse", "select.inverse" } } },
	{ "Filter", { { "Gaussian Blur...", "filter.gaussianBlur" }, { "Box Blur...", "filter.boxBlur", true },
		{ "Unsharp Mask...", "filter.unsharpMask", true }, { "Add Noise...", "filter.addNoise", true } } },
	{ "View", { { "Zoom In", "view.zoomIn" }, { "Zoom Out", "view.zoomOut" }, { "Fit on Screen", "view.fit", true }, { "100%", "view.actual" } } },
	{ "Window", { { "Color", "window.color" }, { "History", "window.history" }, { "Layers", "window.layers" }, { "Properties", "window.properties" },
		{ "Photo", "window.theme.photo", true }, { "Pro (Dark)", "window.theme.pro", true }, { "Pro (Medium Gray)", "window.theme.proMedium" } } },
	{ "Help", { { "About cphoto", "help.about" } } },
};

int app_menu_count(void) { return (int)(sizeof MENUS / sizeof MENUS[0]); }
const char *app_menu_title(int m) { return (m >= 0 && m < app_menu_count()) ? MENUS[m].title : ""; }

const char *app_menu_item(int m, int i, const char **cmd, bool *sep) {
	if (m < 0 || m >= app_menu_count() || i < 0 || i >= MENU_MAX_ITEMS) return NULL;
	const MenuItem *it = &MENUS[m].items[i];
	if (!it->label) return NULL;
	if (cmd) *cmd = it->cmd;
	if (sep) *sep = it->sep;
	return it->label;
}

const char *app_extra_shortcut(const char *id) {
	if (!strcmp(id, "image.imageSize")) return "Ctrl+Alt+I";
	if (!strcmp(id, "image.canvasSize")) return "Ctrl+Alt+C";
	if (!strcmp(id, "edit.freeTransform")) return "Ctrl+T";
	return NULL;
}

bool app_extra_menu_enabled(App *a, const char *id) {
	if (!strcmp(id, "image.imageSize") || !strcmp(id, "image.canvasSize") ||
	    !strcmp(id, "image.rotation.arbitrary") || !strcmp(id, "image.trim"))
		return a->s.doc != NULL;
	if (!strcmp(id, "edit.freeTransform") || !strncmp(id, "edit.transform.", 15) || !strcmp(id, "edit.puppetWarp"))
		return engine_transform_can_start(&a->s, NULL, 0);
	return true;
}

bool app_extra_menu_checked(App *a, const char *id) {
	if (app_guides_checked(a, id)) return true;
	const Document *d = a->s.doc;
	if (!d) return false;
	if (!strncmp(id, "layer.smartObjects.stackMode.", 29)) return app_m3_stack_checked(a, id + 29);
	if (!strcmp(id, "image.mode.rgb")) return d->mode == MODE_RGB;
	if (!strcmp(id, "image.mode.grayscale")) return d->mode == MODE_GRAYSCALE;
	if (!strcmp(id, "image.mode.bits8")) return d->depth == SAMPLE_U8;
	if (!strcmp(id, "image.mode.bits16")) return d->depth == SAMPLE_U16;
	if (!strcmp(id, "image.mode.bits32")) return d->depth == SAMPLE_F32;
	return false;
}
