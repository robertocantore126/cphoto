/* Every filter's parameter rows (filters_params.h). Labels, ranges and steps are the dialog's
 * (they were moved here from gui_dlg_filter_ex.c and gui_dlg_m45.c unchanged). */
#define PC_MEM_TAG MEM_MISC
#include "filters_params.h"
#include <stddef.h>
#include <string.h>

#define F(field) ((uint16_t)offsetof(FilterExParams, field))
#define NUMF(k, l, u, field, lo_, hi_, st, suf, d, ...) \
	{ .key = k, .label = l, .uid = u, .widget = FPW_NUMBER, .store = FPS_F32, .off = F(field), \
	  .lo = lo_, .hi = hi_, .step = st, .suffix = suf, .dec = d, __VA_ARGS__ }
#define NUMI(k, l, u, field, lo_, hi_, st, suf, ...) \
	{ .key = k, .label = l, .uid = u, .widget = FPW_NUMBER, .store = FPS_I32, .off = F(field), \
	  .lo = lo_, .hi = hi_, .step = st, .suffix = suf, .dec = 0, __VA_ARGS__ }
#define ENUMI(k, l, u, field, nm, ...) \
	{ .key = k, .label = l, .uid = u, .widget = FPW_ENUM, .store = FPS_I32, .off = F(field), \
	  .lo = 0, .hi = (float)(sizeof nm / sizeof nm[0] - 1), .step = 1, .names = nm, \
	  .nnames = (int)(sizeof nm / sizeof nm[0]), __VA_ARGS__ }
#define CHECK(k, l, u, field, st, ...) \
	{ .key = k, .label = l, .uid = u, .widget = FPW_CHECK, .store = st, .off = F(field), \
	  .lo = 0, .hi = 1, .step = 1, __VA_ARGS__ }
#define SEED(k, l, u, ...) \
	{ .key = k, .label = l, .uid = u, .widget = FPW_SEED, .store = FPS_I32, .off = F(base.seed), \
	  .lo = 0, .hi = 1000000, .step = 1, __VA_ARGS__ }
#define COND(field, mask) .cond = (uint16_t)(F(field) + 1), .cond_mask = (mask)
#define LINK(field, m) .link = (uint16_t)(F(field) + 1), .link_mul = (m)
#define ROWS(a) a, (int)(sizeof a / sizeof a[0])

static const char *const E_EDGE[] = { "Wrap Around", "Repeat Edge Pixels", "Transparent" };
static const char *const E_QUALITY[] = { "Draft", "Good", "Best" };
static const char *const E_LMH[] = { "Low", "Medium", "High" };
static const char *const E_DIST[] = { "Uniform", "Gaussian" };
static const char *const E_RADIAL[] = { "Spin", "Zoom" };
static const char *const E_SHAPES[] = { "Circle", "Square", "Hexagon", "Star", "Heart", "Cross" };
static const char *const E_SMART[] = { "Normal", "Edge Only", "Overlay Edge" };
static const char *const E_MEZZO[] = { "Fine Dots", "Medium Dots", "Grainy Dots", "Coarse Dots", "Short Lines",
	"Medium Lines", "Long Lines", "Short Strokes", "Medium Strokes", "Long Strokes" };
static const char *const E_POLAR[] = { "Rectangular to Polar", "Polar to Rectangular" };
static const char *const E_RIPPLE[] = { "Small", "Medium", "Large" };
static const char *const E_SPHERE[] = { "Normal", "Horizontal Only", "Vertical Only" };
static const char *const E_WAVE[] = { "Sine", "Triangle", "Square" };
static const char *const E_ZIGZAG[] = { "Around Center", "Out From Center", "Pond Ripples" };
static const char *const E_LENS[] = { "50-300mm Zoom", "35mm Prime", "105mm Prime", "Movie Prime" };
static const char *const E_PRESERVE[] = { "Squareness", "Roundness" };
static const char *const E_FIELDS[] = { "Odd Fields", "Even Fields" };
static const char *const E_NEWFIELDS[] = { "Duplication", "Interpolation" };
static const char *const E_TINT[] = { "Mint", "Ice Blue" };
static const char *const E_WIND[] = { "From the Right", "From the Left" };
static const char *const E_HSB[] = { "HSL", "HSB" };
static const char *const E_DIFFUSE[] = { "Normal", "Darken Only", "Lighten Only", "Anisotropic" };
static const char *const E_EXTRUDE[] = { "Blocks", "Pyramids" };
static const char *const E_DEPTH[] = { "Random", "Level-based" };
static const char *const E_TILES[] = { "Background Color", "Foreground Color", "Inverse Image", "Unaltered Image" };
static const char *const E_TRACE[] = { "Lower", "Upper" };
static const char *const E_LIGHT[] = { "Spot", "Point", "Infinite" };
static const char *const E_TEX[] = { "None", "Red", "Green", "Blue", "Alpha", "Luminance" };

static const FilterParamDesc R_GAUSS[] = { NUMF("radius", "Radius:", "fe.r", base.radius, 0.1f, 1000, 0.1f, "px", 1) };
static const FilterParamDesc R_BOX[] = { NUMF("radius", "Radius:", "fe.r", base.radius, 1, 2000, 0.1f, "px", 1) };
static const FilterParamDesc R_HIPASS[] = { NUMF("radius", "Radius:", "fe.r", base.radius, 1, 1000, 0.1f, "px", 1) };
static const FilterParamDesc R_MEDIAN[] = { NUMF("radius", "Radius:", "fe.r", base.radius, 1, 12, 0.1f, "px", 1) };
static const FilterParamDesc R_USM[] = {
	NUMF("amount", "Amount:", "fe.a", base.amount, 1, 500, 1, "%", 0),
	NUMF("radius", "Radius:", "fe.r", base.radius, 0.1f, 1000, 0.1f, "px", 1),
	NUMF("threshold", "Threshold:", "fe.t", base.threshold, 0, 255, 0.5f, "", 0),
};
static const FilterParamDesc R_NOISE[] = {
	NUMF("amount", "Amount:", "fe.a", base.amount, 0.1f, 400, 0.5f, "%", 1),
	ENUMI("distribution", "Distribution:", "fe.d", base.gaussian, E_DIST, .store = FPS_BOOL),
	CHECK("monochromatic", "Monochromatic", "fe.m", base.mono, FPS_BOOL),
	SEED("seed", "Seed", "fe.seed", .llm_only = true),
};
static const FilterParamDesc R_MOTION[] = {
	NUMF("angle", "Angle:", "fe.ang", angle, -180, 180, 1, "deg", 0),
	NUMF("distance", "Distance:", "fe.dst", distance, 1, 500, 1, "px", 0),
};
static const FilterParamDesc R_RADIAL[] = {
	NUMF("amount", "Amount:", "fe.ra", base.amount, 1, 100, 1, "", 0),
	ENUMI("blur_method", "Blur Method:", "fe.rm", mode, E_RADIAL),
	ENUMI("quality", "Quality:", "fe.rq", quality, E_QUALITY),
};
static const FilterParamDesc R_SURFACE[] = {
	NUMF("radius", "Radius:", "fe.sr", base.radius, 1, 24, 0.5f, "px", 0),
	NUMF("threshold", "Threshold:", "fe.st", base.threshold, 1, 255, 0.5f, "lv", 0),
};
static const FilterParamDesc R_DUST[] = {
	NUMF("radius", "Radius:", "fe.sr", base.radius, 1, 12, 0.5f, "px", 0),
	NUMF("threshold", "Threshold:", "fe.st", base.threshold, 0, 255, 0.5f, "lv", 0),
};
static const FilterParamDesc R_SHAPE[] = {
	NUMF("radius", "Radius:", "fe.shr", base.radius, 1, 20, 0.5f, "px", 0),
	ENUMI("shape", "Shape:", "fe.shs", mode, E_SHAPES),
};
static const FilterParamDesc R_SMARTB[] = {
	NUMF("radius", "Radius:", "fe.sbr", base.radius, 0.5f, 24, 0.2f, "px", 1),
	NUMF("threshold", "Threshold:", "fe.sbt", base.threshold, 1, 100, 0.5f, "", 1),
	ENUMI("quality", "Quality:", "fe.sbq", quality, E_LMH),
	ENUMI("mode", "Mode:", "fe.sbm", mode, E_SMART),
};
static const FilterParamDesc R_LENSB[] = {
	NUMF("radius", "Radius:", "fe.lbr", base.radius, 0, 20, 0.5f, "px", 0),
	NUMI("blades", "Blades:", "fe.lbl", blades, 3, 8, 0.2f, ""),
	NUMF("curvature", "Curvature:", "fe.lbc", curvature, 0, 100, 1, "%", 0),
	NUMF("rotation", "Rotation:", "fe.lbro", angle, 0, 360, 1, "deg", 0),
	NUMF("noise", "Noise:", "fe.lbn", noise, 0, 100, 1, "%", 0),
};
static const FilterParamDesc R_SMARTS[] = {
	NUMF("amount", "Amount:", "fe.ssa", base.amount, 1, 500, 1, "%", 0),
	NUMF("radius", "Radius:", "fe.ssr", base.radius, 0.1f, 64, 0.1f, "px", 1),
	NUMF("reduce_noise", "Reduce Noise:", "fe.ssn", noise, 0, 100, 1, "%", 0),
};
static const FilterParamDesc R_RNOISE[] = {
	NUMF("strength", "Strength:", "fe.rns", base.amount, 0, 10, 0.2f, "", 1),
	NUMI("preserve_details", "Preserve:", "fe.rnp", preserve, 0, 100, 1, "%"),
	NUMF("reduce_color_noise", "Color Noise:", "fe.rnc", color_denoise, 0, 100, 1, "%", 0),
	NUMF("sharpen_details", "Sharpen:", "fe.rnsh", sharpen, 0, 100, 1, "%", 0),
};
static const FilterParamDesc R_CELL[] = { NUMF("cell_size", "Cell Size:", "fe.cell", cell, 2, 200, 0.5f, "px", 0) };
static const FilterParamDesc R_HALFTONE[] = {
	NUMF("max_radius", "Max Radius:", "fe.hr", cell, 4, 127, 0.5f, "px", 0),
	NUMF("angle", "Angle:", "fe.ha", angle, 0, 360, 1, "deg", 0),
};
static const FilterParamDesc R_MEZZO[] = { ENUMI("type", "Type:", "fe.mz", mezzo, E_MEZZO) };
static const FilterParamDesc R_PINCH[] = { NUMF("amount", "Amount:", "fe.pa", base.amount, -100, 100, 1, "%", 0) };
static const FilterParamDesc R_POLAR[] = { ENUMI("conversion", "Conversion:", "fe.pl", mode, E_POLAR) };
static const FilterParamDesc R_RIPPLE[] = {
	NUMF("amount", "Amount:", "fe.rpa", base.amount, -999, 999, 1, "%", 0),
	ENUMI("size", "Size:", "fe.rps", quality, E_RIPPLE),
};
static const FilterParamDesc R_SPHERE[] = {
	NUMF("amount", "Amount:", "fe.spa", base.amount, -100, 100, 1, "%", 0),
	ENUMI("mode", "Mode:", "fe.spm", mode, E_SPHERE),
};
static const FilterParamDesc R_TWIRL[] = { NUMF("angle", "Angle:", "fe.tw", angle, -999, 999, 1, "deg", 0) };
static const FilterParamDesc R_SHEAR[] = {
	NUMF("mid_shift", "Mid Shift:", "fe.shw", shear_y[2], -100, 100, 1, "%", 0, .mul = 100),
	ENUMI("undefined_areas", "Undefined:", "fe.she", edge, E_EDGE),
};
static const FilterParamDesc R_WAVE[] = {
	NUMI("generators", "Generators:", "fe.wg", waves, 1, 16, 0.2f, ""),
	NUMF("wavelength", "Wavelength:", "fe.ww", wl_max, 5, 500, 1, "", 0, LINK(wl_min, 0.25f)),
	NUMF("amplitude", "Amplitude:", "fe.wa", amp_max, 1, 200, 1, "", 0, LINK(amp_min, 0.25f)),
	ENUMI("type", "Type:", "fe.wt", mode, E_WAVE),
	ENUMI("undefined_areas", "Undefined:", "fe.we", edge, E_EDGE),
};
static const FilterParamDesc R_ZIGZAG[] = {
	NUMF("amount", "Amount:", "fe.za", base.amount, -100, 100, 1, "%", 0),
	NUMI("ridges", "Ridges:", "fe.zr", waves, 1, 20, 0.2f, ""),
	ENUMI("style", "Style:", "fe.zs", mode, E_ZIGZAG),
};
static const FilterParamDesc R_DISPLACE[] = {
	NUMF("horizontal_scale", "Horiz Scale:", "fe.dx", dx, -100, 100, 1, "%", 0),
	NUMF("vertical_scale", "Vert Scale:", "fe.dy", dy, -100, 100, 1, "%", 0),
	CHECK("stretch_to_fit", "Stretch To Fit", "fe.dst", stretch, FPS_BOOL),
	{ .key = "map_path", .label = "Choose Displacement Map...", .uid = "fe.dmap", .widget = FPW_MAP },
};
static const FilterParamDesc R_FIBERS[] = {
	NUMF("variance", "Variance:", "fe.fv", wl_min, 1, 64, 1, "", 0),
	NUMF("strength", "Strength:", "fe.fs", base.amount, 1, 64, 1, "", 0),
	SEED("seed", "Randomize", "fe.frnd"),
};
static const FilterParamDesc R_CLOUDS[] = { SEED("seed", "Seed", "fe.seed", .llm_only = true) };
static const FilterParamDesc R_FLARE[] = {
	NUMF("brightness", "Brightness:", "fe.lfb", base.amount, 10, 300, 1, "%", 0),
	ENUMI("lens_type", "Lens Type:", "fe.lfl", lens, E_LENS),
	NUMF("center_x", "Center X:", "fe.lfx", cx, 0, 100, 0.5f, "%", 0, .mul = 100),
	NUMF("center_y", "Center Y:", "fe.lfy", cy, 0, 100, 0.5f, "%", 0, .mul = 100),
};
static const FilterParamDesc R_EMBOSS[] = {
	NUMF("angle", "Angle:", "fe.ema", angle, -180, 180, 1, "deg", 0),
	NUMF("height", "Height:", "fe.emh", distance, 1, 32, 0.5f, "px", 0),
	NUMF("amount", "Amount:", "fe.emm", base.amount, 1, 500, 1, "%", 0),
};
static const FilterParamDesc R_MINMAX[] = {
	NUMF("radius", "Radius:", "fe.mmr", base.radius, 1, 20, 0.5f, "px", 0),
	ENUMI("preserve", "Preserve:", "fe.mmp", preserve, E_PRESERVE),
};
static const FilterParamDesc R_OFFSET[] = {
	NUMF("horizontal", "Horizontal:", "fe.ofx", dx, -2000, 2000, 1, "px", 0),
	NUMF("vertical", "Vertical:", "fe.ofy", dy, -2000, 2000, 1, "px", 0),
	ENUMI("undefined_areas", "Undefined:", "fe.ofe", edge, E_EDGE),
};
static const FilterParamDesc R_DEINT[] = {
	ENUMI("eliminate", "Eliminate:", "fe.dif", mode, E_FIELDS),
	ENUMI("create_new_fields_by", "New Fields:", "fe.dib", quality, E_NEWFIELDS),
};
static const FilterParamDesc R_VKEI[] = {
	ENUMI("skin_tint", "Skin Tint:", "fe.vkt", mode, E_TINT),
	NUMF("strength", "Strength:", "fe.vks", base.amount, 0, 100, 1, "%", 0),
	NUMF("pale_skin", "Pale Skin:", "fe.vkp", wl_min, 0, 200, 1, "%", 0),
	NUMF("reds", "Reds:", "fe.vkr", wl_max, 0, 200, 1, "%", 0),
	NUMF("contrast", "Contrast:", "fe.vkc", amp_min, 0, 150, 1, "%", 0),
	NUMF("glow", "Glow:", "fe.vkg", amp_max, 0, 200, 1, "%", 0),
	NUMF("glow_size", "Glow Size:", "fe.vkz", base.radius, 1, 100, 0.5f, "px", 0),
	NUMF("grain", "Grain:", "fe.vkn", noise, 0, 200, 1, "%", 0),
};
static const FilterParamDesc R_VKACID[] = {
	NUMF("strength", "Strength:", "fe.vas", base.amount, 0, 100, 1, "%", 0),
	NUMF("colour_burst", "Colour Burst:", "fe.vac", wl_min, 0, 200, 1, "%", 0),
	NUMF("negative", "Negative:", "fe.van", wl_max, 0, 100, 1, "%", 0),
	NUMF("contrast", "Contrast:", "fe.vak", amp_min, 0, 300, 1, "%", 0),
	NUMF("glow_size", "Glow Size:", "fe.vag", amp_max, 0.1f, 8, 0.1f, "%", 1),
	NUMF("relief", "Relief:", "fe.var", dx, 0, 4, 0.02f, "%", 2),
	NUMF("smoke", "Smoke:", "fe.vam", noise, 0, 100, 1, "%", 0),
	NUMF("smoke_seed", "Smoke Seed:", "fe.vae", cell, 0, 999, 1, "", 0),
};
static const FilterParamDesc R_CAMRAW[] = {
	NUMF("temperature", "Temperature:", "fe.crt", dx, -100, 100, 1, "", 0),
	NUMF("tint", "Tint:", "fe.cri", dy, -100, 100, 1, "", 0),
	NUMF("exposure", "Exposure:", "fe.cre", base.amount, -5, 5, 0.05f, "st", 2),
	NUMF("contrast", "Contrast:", "fe.crc", base.threshold, -100, 100, 1, "", 0),
	NUMF("highlights", "Highlights:", "fe.crh", wl_min, -100, 100, 1, "", 0),
	NUMF("shadows", "Shadows:", "fe.crs", wl_max, -100, 100, 1, "", 0),
	NUMF("whites", "Whites:", "fe.crw", amp_min, -100, 100, 1, "", 0),
	NUMF("blacks", "Blacks:", "fe.crb", amp_max, -100, 100, 1, "", 0),
	NUMF("vibrance", "Vibrance:", "fe.crv", noise, -100, 100, 1, "", 0),
	NUMF("saturation", "Saturation:", "fe.cra", sharpen, -100, 100, 1, "", 0),
};
static const FilterParamDesc R_LENSCOR[] = {
	NUMF("remove_distortion", "Remove Distortion:", "fe.lcd", base.amount, -100, 100, 1, "", 0),
	NUMF("vignette", "Vignette:", "fe.lcv", base.threshold, -100, 100, 1, "", 0),
};
static const FilterParamDesc R_WIND[] = {
	NUMF("strength", "Strength:", "fe.wis", base.amount, 1, 100, 1, "", 0),
	ENUMI("direction", "Direction:", "fe.wid", mode, E_WIND),
};
static const FilterParamDesc R_HSB[] = { ENUMI("output", "Output:", "fe.hsm", mode, E_HSB) };
static const FilterParamDesc R_CUSTOM[] = {
	{ .key = "kernel", .label = "Kernel", .uid = "fe.ck", .widget = FPW_KERNEL, .store = FPS_F32,
	  .off = F(kernel), .lo = -99, .hi = 99, .step = 0.25f },
	NUMF("scale", "Scale:", "fe.cs", scale, -999, 999, 0.25f, "", 0),
	NUMF("offset", "Offset:", "fe.co", offset, -999, 999, 1, "", 0),
};
static const FilterParamDesc R_OIL[] = {
	NUMF("stylization", "Stylization:", "m45.ops", base.amount, 0.1f, 10, 0.1f, "", 1),
	NUMF("cleanliness", "Cleanliness:", "m45.opc", base.threshold, 0, 10, 0.1f, "", 1),
	NUMF("scale", "Scale:", "m45.opl", cell, 0.1f, 10, 0.1f, "", 1),
	NUMF("bristle_detail", "Bristle Detail:", "m45.opb", m45[1], 0, 10, 0.1f, "", 1),
	CHECK("lighting", "Lighting", "m45.oplit", i45[1], FPS_I32),
	NUMF("angle", "Angle:", "m45.opa", angle, -180, 180, 1, "deg", 0),
	NUMF("shine", "Shine:", "m45.opsh", m45[0], 0, 10, 0.1f, "", 1),
};
static const FilterParamDesc R_DIFFUSE[] = { ENUMI("mode", "Mode:", "m45.dfm", i45[0], E_DIFFUSE) };
static const FilterParamDesc R_EXTRUDE[] = {
	ENUMI("type", "Type:", "m45.ext", i45[0], E_EXTRUDE),
	NUMF("size", "Size:", "m45.exs", cell, 2, 255, 1, "px", 0),
	NUMI("depth", "Depth:", "m45.exd", i45[1], 1, 255, 1, ""),
	ENUMI("depth_from", "Depth From:", "m45.exlb", m45[0], E_DEPTH, .store = FPS_F32),
	CHECK("solid_front_faces", "Solid Front Faces", "m45.exsol", i45[2], FPS_I32),
	CHECK("mask_incomplete_blocks", "Mask Incomplete Blocks", "m45.exm", i45[3], FPS_I32),
};
static const FilterParamDesc R_TILES[] = {
	NUMF("number_of_tiles", "Number of Tiles:", "m45.tin", cell, 1, 99, 1, "", 0),
	NUMI("maximum_offset", "Maximum Offset:", "m45.tio", i45[0], 1, 99, 1, "%"),
	ENUMI("fill_empty_area_with", "Fill Empty Area With:", "m45.tif", i45[1], E_TILES),
};
static const FilterParamDesc R_TRACE[] = {
	NUMI("level", "Level:", "m45.tcl", i45[0], 1, 255, 1, ""),
	ENUMI("edge", "Edge:", "m45.tce", i45[1], E_TRACE),
};
static const FilterParamDesc R_FIELD[] = {
	NUMF("blur", "Blur:", "m45.bgfb", kernel[2], 0, 500, 1, "px", 0, .pin_stride = 3),
	NUMF("pin_x", "Pin X", "m45.bgfx", kernel[0], 0, 1, 0.01f, "", 2, .pin_stride = 3, .llm_only = true),
	NUMF("pin_y", "Pin Y", "m45.bgfy", kernel[1], 0, 1, 0.01f, "", 2, .pin_stride = 3, .llm_only = true),
};
static const FilterParamDesc R_SPIN[] = {
	NUMF("blur_angle", "Blur Angle:", "m45.bgsa", kernel[5], 0, 360, 1, "deg", 0, .pin_stride = 6),
	NUMF("radius_x", "Radius X:", "m45.bgsx", kernel[2], 0.01f, 2, 0.01f, "", 2, .pin_stride = 6),
	NUMF("radius_y", "Radius Y:", "m45.bgsy", kernel[3], 0.01f, 2, 0.01f, "", 2, .pin_stride = 6),
	NUMF("angle", "Angle:", "m45.bgsr", kernel[4], -180, 180, 1, "deg", 0, .pin_stride = 6),
	NUMF("pin_x", "Pin X", "m45.bgspx", kernel[0], 0, 1, 0.01f, "", 2, .pin_stride = 6, .llm_only = true),
	NUMF("pin_y", "Pin Y", "m45.bgspy", kernel[1], 0, 1, 0.01f, "", 2, .pin_stride = 6, .llm_only = true),
};
static const FilterParamDesc R_PATH[] = {
	NUMF("speed", "Speed:", "m45.bgps", m45[0], 0, 500, 1, "px", 0),
	NUMF("taper", "Taper:", "m45.bgpt", m45[1], 0, 100, 1, "%", 0),
};
static const FilterParamDesc R_IRIS[] = {
	NUMF("blur", "Blur:", "m45.bga", m45[0], 0, 500, 1, "px", 0),
	NUMF("radius_x", "Radius X:", "m45.bgw", m45[3], 0.01f, 2, 0.01f, "", 2),
	NUMF("radius_y", "Radius Y:", "m45.bgh", m45[4], 0.01f, 2, 0.01f, "", 2),
	NUMF("angle", "Angle:", "m45.bgang", m45[5], -180, 180, 1, "deg", 0),
	NUMF("feather", "Feather:", "m45.bgf", m45[6], 0, 0.99f, 0.01f, "", 2),
	NUMF("roundness", "Roundness:", "m45.bgro", m45[7], 0, 100, 1, "%", 0),
	NUMF("center_x", "Center X", "m45.bgcx", m45[1], 0, 1, 0.01f, "", 2, .llm_only = true),
	NUMF("center_y", "Center Y", "m45.bgcy", m45[2], 0, 1, 0.01f, "", 2, .llm_only = true),
};
static const FilterParamDesc R_TILT[] = {
	NUMF("blur", "Blur:", "m45.bga", m45[0], 0, 500, 1, "px", 0),
	NUMF("focus", "Focus:", "m45.bgw", m45[3], 0, 2, 0.01f, "", 2),
	NUMF("transition", "Transition:", "m45.bgh", m45[4], 0.001f, 2, 0.01f, "", 2),
	NUMF("angle", "Angle:", "m45.bgang", m45[5], -180, 180, 1, "deg", 0),
	NUMF("center_x", "Center X", "m45.bgcx", m45[1], 0, 1, 0.01f, "", 2, .llm_only = true),
	NUMF("center_y", "Center Y", "m45.bgcy", m45[2], 0, 1, 0.01f, "", 2, .llm_only = true),
};
#define SPOT (1 << LIGHT_SPOT)
#define POINT (1 << LIGHT_POINT)
#define INFINITE_L (1 << LIGHT_INFINITE)
static const FilterParamDesc R_LIGHT[] = {
	ENUMI("light_type", "Light Type:", "m45.lek", i45[0], E_LIGHT),
	NUMF("intensity", "Intensity:", "m45.lei", kernel[7], -100, 100, 1, "", 0),
	NUMF("angle", "Angle:", "m45.lea", kernel[5], -180, 180, 1, "deg", 0, COND(i45[0], INFINITE_L)),
	NUMF("elevation", "Elevation:", "m45.lee", kernel[6], 0, 90, 1, "deg", 0, COND(i45[0], INFINITE_L)),
	NUMF("light_x", "Light X:", "m45.lex", kernel[0], 0, 1, 0.01f, "", 2, COND(i45[0], SPOT | POINT)),
	NUMF("light_y", "Light Y:", "m45.ley", kernel[1], 0, 1, 0.01f, "", 2, COND(i45[0], SPOT | POINT)),
	NUMF("light_height", "Light Height:", "m45.lez", kernel[2], 0, 2, 0.01f, "", 2, COND(i45[0], SPOT | POINT)),
	NUMF("target_x", "Target X:", "m45.letx", kernel[3], 0, 1, 0.01f, "", 2, COND(i45[0], SPOT)),
	NUMF("target_y", "Target Y:", "m45.lety", kernel[4], 0, 1, 0.01f, "", 2, COND(i45[0], SPOT)),
	NUMF("cone", "Cone:", "m45.lec", kernel[8], 1, 89, 1, "deg", 0, COND(i45[0], SPOT)),
	NUMF("hotspot", "Hotspot:", "m45.leh", kernel[9], 0, 100, 1, "%", 0, COND(i45[0], SPOT)),
	NUMF("radius", "Radius:", "m45.ler2", kernel[10], 0.05f, 4, 0.01f, "", 2, COND(i45[0], POINT)),
	NUMF("color_r", "Colour R:", "m45.ler", kernel[11], 0, 1, 0.01f, "", 2),
	NUMF("color_g", "Colour G:", "m45.leg", kernel[12], 0, 1, 0.01f, "", 2),
	NUMF("color_b", "Colour B:", "m45.leb", kernel[13], 0, 1, 0.01f, "", 2),
	NUMF("gloss", "Gloss:", "m45.leg2", m45[0], -100, 100, 1, "", 0),
	NUMF("metallic", "Metallic:", "m45.lem", m45[1], -100, 100, 1, "", 0),
	NUMF("exposure", "Exposure:", "m45.lex2", m45[2], -100, 100, 1, "", 0),
	NUMF("ambience", "Ambience:", "m45.lea2", m45[3], -100, 100, 1, "", 0),
	ENUMI("texture", "Texture:", "m45.let", i45[1], E_TEX),
	NUMF("texture_height", "Height:", "m45.leht", m45[4], 0, 100, 1, "", 0, COND(i45[1], 0x3E)),
	CHECK("white_is_high", "White is High", "m45.lewh", i45[2], FPS_I32, COND(i45[1], 0x3E)),
};

#define NONE NULL, 0
static const FilterSpec SPECS[] = {
	{ FILTER_GAUSSIAN_BLUR, "filter.gaussianBlur", ROWS(R_GAUSS), 0 },
	{ FILTER_BOX_BLUR, "filter.boxBlur", ROWS(R_BOX), 0 },
	{ FILTER_UNSHARP_MASK, "filter.unsharpMask", ROWS(R_USM), 0 },
	{ FILTER_ADD_NOISE, "filter.addNoise", ROWS(R_NOISE), 0 },
	{ FILTER_AVERAGE, "filter.blur.average", NONE, 0 },
	{ FILTER_BLUR, "filter.blur.blur", NONE, 0 },
	{ FILTER_BLUR_MORE, "filter.blur.blurMore", NONE, 0 },
	{ FILTER_MOTION_BLUR, "filter.blur.motionBlur", ROWS(R_MOTION), 0 },
	{ FILTER_RADIAL_BLUR, "filter.blur.radialBlur", ROWS(R_RADIAL), 0 },
	{ FILTER_SURFACE_BLUR, "filter.blur.surfaceBlur", ROWS(R_SURFACE), 0 },
	{ FILTER_LENS_BLUR, "filter.blur.lensBlur", ROWS(R_LENSB), 0 },
	{ FILTER_SHAPE_BLUR, "filter.blur.shapeBlur", ROWS(R_SHAPE), 0 },
	{ FILTER_SMART_BLUR, "filter.blur.smartBlur", ROWS(R_SMARTB), 0 },
	{ FILTER_SHARPEN, "filter.sharpen.sharpen", NONE, 0 },
	{ FILTER_SHARPEN_MORE, "filter.sharpen.sharpenMore", NONE, 0 },
	{ FILTER_SHARPEN_EDGES, "filter.sharpen.sharpenEdges", NONE, 0 },
	{ FILTER_SMART_SHARPEN, "filter.sharpen.smartSharpen", ROWS(R_SMARTS), 0 },
	{ FILTER_DESPECKLE, "filter.noise.despeckle", NONE, 0 },
	{ FILTER_MEDIAN, "filter.noise.median", ROWS(R_MEDIAN), 0 },
	{ FILTER_DUST_SCRATCHES, "filter.noise.dustAndScratches", ROWS(R_DUST), 0 },
	{ FILTER_REDUCE_NOISE, "filter.noise.reduceNoise", ROWS(R_RNOISE), 0 },
	{ FILTER_MOSAIC, "filter.pixelate.mosaic", ROWS(R_CELL), 0 },
	{ FILTER_CRYSTALLIZE, "filter.pixelate.crystallize", ROWS(R_CELL), 0 },
	{ FILTER_POINTILLIZE, "filter.pixelate.pointillize", ROWS(R_CELL), 0 },
	{ FILTER_COLOR_HALFTONE, "filter.pixelate.colorHalftone", ROWS(R_HALFTONE), 0 },
	{ FILTER_MEZZOTINT, "filter.pixelate.mezzotint", ROWS(R_MEZZO), 0 },
	{ FILTER_FACET, "filter.pixelate.facet", NONE, 0 },
	{ FILTER_FRAGMENT, "filter.pixelate.fragment", NONE, 0 },
	{ FILTER_DISPLACE, "filter.distort.displace", ROWS(R_DISPLACE), 0 },
	{ FILTER_PINCH, "filter.distort.pinch", ROWS(R_PINCH), 0 },
	{ FILTER_POLAR, "filter.distort.polarCoordinates", ROWS(R_POLAR), 0 },
	{ FILTER_RIPPLE, "filter.distort.ripple", ROWS(R_RIPPLE), 0 },
	{ FILTER_SHEAR, "filter.distort.shear", ROWS(R_SHEAR), 0 },
	{ FILTER_SPHERIZE, "filter.distort.spherize", ROWS(R_SPHERE), 0 },
	{ FILTER_TWIRL, "filter.distort.twirl", ROWS(R_TWIRL), 0 },
	{ FILTER_WAVE, "filter.distort.wave", ROWS(R_WAVE), 0 },
	{ FILTER_ZIGZAG, "filter.distort.zigZag", ROWS(R_ZIGZAG), 0 },
	{ FILTER_CLOUDS, "filter.render.clouds", ROWS(R_CLOUDS), 0 },
	{ FILTER_DIFF_CLOUDS, "filter.render.differenceClouds", ROWS(R_CLOUDS), 0 },
	{ FILTER_FIBERS, "filter.render.fibers", ROWS(R_FIBERS), 0 },
	{ FILTER_LENS_FLARE, "filter.render.lensFlare", ROWS(R_FLARE), 0 },
	{ FILTER_EMBOSS, "filter.stylize.emboss", ROWS(R_EMBOSS), 0 },
	{ FILTER_FIND_EDGES, "filter.stylize.findEdges", NONE, 0 },
	{ FILTER_SOLARIZE, "filter.stylize.solarize", NONE, 0 },
	{ FILTER_HIGH_PASS, "filter.other.highPass", ROWS(R_HIPASS), 0 },
	{ FILTER_MINIMUM, "filter.other.minimum", ROWS(R_MINMAX), 0 },
	{ FILTER_MAXIMUM, "filter.other.maximum", ROWS(R_MINMAX), 0 },
	{ FILTER_OFFSET, "filter.other.offset", ROWS(R_OFFSET), 0 },
	{ FILTER_CUSTOM, "filter.other.custom", ROWS(R_CUSTOM), 0 },
	{ FILTER_CAMERA_RAW, "filter.cameraRaw", ROWS(R_CAMRAW), 0 },
	{ FILTER_LENS_CORRECTION, "filter.lensCorrection", ROWS(R_LENSCOR), 0 },
	{ FILTER_FIELD_BLUR, "filter.blurGallery.fieldBlur", ROWS(R_FIELD), BLUR_FIELD_MAX_PINS },
	{ FILTER_IRIS_BLUR, "filter.blurGallery.irisBlur", ROWS(R_IRIS), 0 },
	{ FILTER_TILT_SHIFT, "filter.blurGallery.tiltShift", ROWS(R_TILT), 0 },
	{ FILTER_PATH_BLUR, "filter.blurGallery.pathBlur", ROWS(R_PATH), 0 },
	{ FILTER_SPIN_BLUR, "filter.blurGallery.spinBlur", ROWS(R_SPIN), BLUR_SPIN_MAX_PINS },
	{ FILTER_OIL_PAINT, "filter.stylize.oilPaint", ROWS(R_OIL), 0 },
	{ FILTER_DIFFUSE, "filter.stylize.diffuse", ROWS(R_DIFFUSE), 0 },
	{ FILTER_EXTRUDE, "filter.stylize.extrude", ROWS(R_EXTRUDE), 0 },
	{ FILTER_TILES, "filter.stylize.tiles", ROWS(R_TILES), 0 },
	{ FILTER_TRACE_CONTOUR, "filter.stylize.traceContour", ROWS(R_TRACE), 0 },
	{ FILTER_WIND, "filter.stylize.wind", ROWS(R_WIND), 0 },
	{ FILTER_LIGHTING_EFFECTS, "filter.render.lightingEffects", ROWS(R_LIGHT), 0 },
	{ FILTER_HSB_HSL, "filter.other.hsbHsl", ROWS(R_HSB), 0 },
	{ FILTER_DEINTERLACE, "filter.video.deInterlace", ROWS(R_DEINT), 0 },
	{ FILTER_NTSC, "filter.video.ntscColors", NONE, 0 },
	{ FILTER_VKEI, "filter.stylize.visualKeiPoster", ROWS(R_VKEI), 0 },
	{ FILTER_VKEI_ACID, "filter.stylize.visualKeiAcid", ROWS(R_VKACID), 0 },
};

const FilterSpec *filter_spec(FilterKind k) {
	for (size_t i = 0; i < sizeof SPECS / sizeof SPECS[0]; i++)
		if (SPECS[i].kind == k) return &SPECS[i];
	return NULL;
}

const FilterSpec *filter_spec_by_id(const char *id) {
	if (!id) return NULL;
	for (size_t i = 0; i < sizeof SPECS / sizeof SPECS[0]; i++)
		if (!strcmp(SPECS[i].id, id)) return &SPECS[i];
	return NULL;
}

static void *field(const FilterExParams *p, uint16_t off, const FilterParamDesc *d, int pin) {
	size_t extra = d && d->pin_stride ? (size_t)pin * d->pin_stride * sizeof(float) : 0;
	return (char *)p + off + extra;
}

bool filter_param_active(const FilterExParams *p, const FilterParamDesc *d) {
	if (!d->cond) return true;
	int v = *(const int *)field(p, (uint16_t)(d->cond - 1), NULL, 0);
	return v >= 0 && v < 16 && ((1 << v) & d->cond_mask) != 0;
}

float filter_param_get(const FilterExParams *p, const FilterParamDesc *d, int pin) {
	if (d->widget == FPW_MAP || d->widget == FPW_KERNEL) return 0.0f;
	const void *f = field(p, d->off, d, pin);
	float mul = d->mul != 0.0f ? d->mul : 1.0f;
	switch (d->store) {
	case FPS_I32: return (float)*(const int *)f * mul;
	case FPS_BOOL: return *(const bool *)f ? 1.0f : 0.0f;
	default: return *(const float *)f * mul;
	}
}

void filter_param_set(FilterExParams *p, const FilterParamDesc *d, int pin, float shown) {
	if (d->widget == FPW_MAP || d->widget == FPW_KERNEL) return;
	void *f = field(p, d->off, d, pin);
	float mul = d->mul != 0.0f ? d->mul : 1.0f;
	switch (d->store) {
	case FPS_I32: *(int *)f = (int)lroundf(shown / mul); break;
	case FPS_BOOL: *(bool *)f = shown != 0.0f; break;
	default: *(float *)f = shown / mul; break;
	}
	if (d->link) *(float *)field(p, (uint16_t)(d->link - 1), NULL, 0) = shown * d->link_mul;
}
