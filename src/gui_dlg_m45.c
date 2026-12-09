/* M4.2-M4.4 filter controls: Stylize (Oil Paint, Diffuse, Extrude, Tiles, Trace Contour), the
 * five Blur Gallery modes and Lighting Effects. One row per real parameter, as the other filter
 * dialogs do; gui_dlg_filter_ex.c calls this before its own switch. */
#define PC_MEM_TAG MEM_UI
#include "gui_dialog.h"
#include "gui_live.h"
#include <math.h>
#include <string.h>

static bool m45_row(App *a, Rect c, int *y, const char *lbl, const char *key, float *v,
	float lo, float hi, float step, const char *suf, int dec) {
	Rect f = gui_dialog_field(a, c, y, lbl, S(&a->ui, 110));
	return ui_number(&a->ui, uid(key, 0), f, v, lo, hi, step, suf, dec) != 0;
}

static bool m45_drop(App *a, Rect c, int *y, const char *lbl, const char *key,
	const char **names, int n, int *v) {
	return ui_dropdown(&a->ui, uid(key, 0), gui_dialog_field(a, c, y, lbl, S(&a->ui, 160)), names, n, v, NULL);
}

static bool m45_check(App *a, Rect c, int *y, const char *lbl, const char *key, bool *v) {
	return ui_checkbox(&a->ui, uid(key, 0), gui_dialog_row(a, c, y, S(&a->ui, 26)), lbl, v);
}

/* True when the kind belongs here; draws its rows and returns whether a value changed. */
bool gui_m45_controls(App *a, Rect c, int *y, FilterExParams *p) {
	FilterKind k = p->base.kind;
	bool ch = false;
	if (k == FILTER_OIL_PAINT) {
		static const char *none_choices = NULL;
		(void)none_choices;
		if (m45_row(a, c, y, "Stylization:", "m45.ops", &p->base.amount, 0.1f, 10.0f, 0.1f, "", 1)) ch = true;
		if (m45_row(a, c, y, "Cleanliness:", "m45.opc", &p->base.threshold, 0.0f, 100.0f, 1.0f, "", 0)) ch = true;
		if (m45_row(a, c, y, "Scale:", "m45.opl", &p->cell, 0.1f, 10.0f, 0.1f, "", 1)) ch = true;
		{ float br = (float)p->i45[0];
		if (m45_row(a, c, y, "Bristle Detail:", "m45.opb", &br, 0.0f, 10.0f, 0.1f, "", 1)) { p->i45[0] = (int)lroundf(br); ch = true; } }
		if (m45_row(a, c, y, "Lighting Angle:", "m45.opa", &p->angle, 0.0f, 360.0f, 1.0f, "deg", 0)) ch = true;
		if (m45_row(a, c, y, "Shine:", "m45.opsh", &p->m45[0], 0.0f, 100.0f, 1.0f, "", 0)) ch = true;
	} else if (k == FILTER_DIFFUSE) {
		static const char *modes[4] = { "Normal", "Darken Only", "Lighten Only", "Anisotropic" };
		if (m45_drop(a, c, y, "Mode:", "m45.dfm", modes, 4, &p->i45[0])) ch = true;
		if (m45_row(a, c, y, "Radius:", "m45.dfr", &p->base.radius, 0.0f, 64.0f, 0.5f, "px", 1)) ch = true;
		if (m45_row(a, c, y, "Direction:", "m45.dfa", &p->angle, 0.0f, 360.0f, 1.0f, "deg", 0)) ch = true;
	} else if (k == FILTER_EXTRUDE) {
		static const char *types[2] = { "Pyramid", "Blocks" };
		if (m45_row(a, c, y, "Size:", "m45.exs", &p->cell, 2.0f, 200.0f, 1.0f, "px", 0)) ch = true;
		if (m45_drop(a, c, y, "Type:", "m45.ext", types, 2, &p->i45[0])) ch = true;
		{ float d = (float)p->i45[1];
		if (m45_row(a, c, y, "Depth:", "m45.exd", &d, 1.0f, 100.0f, 1.0f, "", 0)) { p->i45[1] = (int)lroundf(d); ch = true; } }
		{ bool solid = p->i45[2] != 0;
		if (m45_check(a, c, y, "Solid Front Faces", "m45.exsol", &solid)) { p->i45[2] = solid; ch = true; } }
		{ bool mask = p->i45[3] != 0;
		if (m45_check(a, c, y, "Mask Incomplete Blocks", "m45.exm", &mask)) { p->i45[3] = mask; ch = true; } }
	} else if (k == FILTER_TILES) {
		if (m45_row(a, c, y, "Number of Tiles:", "m45.tin", &p->cell, 2.0f, 200.0f, 1.0f, "", 0)) ch = true;
		{ float mo = (float)p->i45[0];
		if (m45_row(a, c, y, "Maximum Offset:", "m45.tio", &mo, 0.0f, 500.0f, 1.0f, "%", 0)) { p->i45[0] = (int)lroundf(mo); ch = true; } }
		static const char *fills[4] = { "Background", "Foreground", "Wrap Around", "Inverse Image" };
		if (m45_drop(a, c, y, "Fill Empty Area With:", "m45.tif", fills, 4, &p->i45[1])) ch = true;
		{ bool blank = p->i45[2] != 0;
		if (m45_check(a, c, y, "Fill Blank Areas", "m45.tib", &blank)) { p->i45[2] = blank; ch = true; } }
	} else if (k == FILTER_TRACE_CONTOUR) {
		{ float lv = (float)p->i45[0];
		if (m45_row(a, c, y, "Level:", "m45.tcl", &lv, 1.0f, 255.0f, 1.0f, "", 0)) { p->i45[0] = (int)lroundf(lv); ch = true; } }
		{ float lo = (float)p->i45[1];
		if (m45_row(a, c, y, "Lower Edge:", "m45.tclo", &lo, 0.0f, 255.0f, 1.0f, "", 0)) { p->i45[1] = (int)lroundf(lo); ch = true; } }
		{ float hi = (float)p->i45[2];
		if (m45_row(a, c, y, "Upper Edge:", "m45.tchi", &hi, 0.0f, 255.0f, 1.0f, "", 0)) { p->i45[2] = (int)lroundf(hi); ch = true; } }
	} else if (k == FILTER_FIELD_BLUR || k == FILTER_PATH_BLUR || k == FILTER_SPIN_BLUR) {
		if (m45_row(a, c, y, "Blur:", "m45.bga", &p->m45[0], 0.0f, 200.0f, 1.0f, "px", 0)) ch = true;
		if (m45_row(a, c, y, "Focus X:", "m45.bgx", &p->m45[1], 0.0f, 1.0f, 0.01f, "", 2)) ch = true;
		if (m45_row(a, c, y, "Focus Y:", "m45.bgy", &p->m45[2], 0.0f, 1.0f, 0.01f, "", 2)) ch = true;
		if (m45_row(a, c, y, "Focus Size:", "m45.bgr", &p->m45[3], 0.02f, 2.0f, 0.01f, "", 2)) ch = true;
		if (m45_row(a, c, y, "Feather:", "m45.bgf", &p->m45[6], 0.0f, 1.0f, 0.01f, "", 2)) ch = true;
	} else if (k == FILTER_IRIS_BLUR || k == FILTER_TILT_SHIFT) {
		if (m45_row(a, c, y, "Blur:", "m45.bga", &p->m45[0], 0.0f, 200.0f, 1.0f, "px", 0)) ch = true;
		if (m45_row(a, c, y, "Center X:", "m45.bgx", &p->m45[1], 0.0f, 1.0f, 0.01f, "", 2)) ch = true;
		if (m45_row(a, c, y, "Center Y:", "m45.bgy", &p->m45[2], 0.0f, 1.0f, 0.01f, "", 2)) ch = true;
		if (m45_row(a, c, y, "Focus Width:", "m45.bgw", &p->m45[3], 0.02f, 2.0f, 0.01f, "", 2)) ch = true;
		if (m45_row(a, c, y, "Focus Height:", "m45.bgh", &p->m45[4], 0.02f, 2.0f, 0.01f, "", 2)) ch = true;
		if (m45_row(a, c, y, "Angle:", "m45.bgang", &p->m45[5], -180.0f, 180.0f, 1.0f, "deg", 0)) ch = true;
		if (m45_row(a, c, y, "Feather:", "m45.bgf", &p->m45[6], 0.0f, 1.0f, 0.01f, "", 2)) ch = true;
	} else if (k == FILTER_LIGHTING_EFFECTS) {
		static const char *kinds[3] = { "Spot", "Point", "Infinite" };
		if (m45_drop(a, c, y, "Light Type:", "m45.lek", kinds, 3, &p->i45[0])) ch = true;
		{ float rv = p->fg[0];
		if (m45_row(a, c, y, "Colour R:", "m45.ler", &rv, 0.0f, 1.0f, 0.01f, "", 2)) { p->fg[0] = rv; ch = true; } }
		{ float gv = p->fg[1];
		if (m45_row(a, c, y, "Colour G:", "m45.leg", &gv, 0.0f, 1.0f, 0.01f, "", 2)) { p->fg[1] = gv; ch = true; } }
		{ float bv = p->fg[2];
		if (m45_row(a, c, y, "Colour B:", "m45.leb", &bv, 0.0f, 1.0f, 0.01f, "", 2)) { p->fg[2] = bv; ch = true; } }
		if (m45_row(a, c, y, "Intensity:", "m45.lei", &p->m45[3], 0.0f, 200.0f, 1.0f, "%", 0)) ch = true;
		if (m45_row(a, c, y, "Light X:", "m45.lex", &p->m45[4], 0.0f, 1.0f, 0.01f, "", 2)) ch = true;
		if (m45_row(a, c, y, "Light Y:", "m45.ley", &p->m45[5], 0.0f, 1.0f, 0.01f, "", 2)) ch = true;
		if (m45_row(a, c, y, "Radius:", "m45.ler2", &p->m45[6], 0.05f, 2.0f, 0.01f, "", 2)) ch = true;
		if (m45_row(a, c, y, "Ambient:", "m45.lea", &p->m45[7], 0.0f, 100.0f, 1.0f, "%", 0)) ch = true;
	} else {
		return false;
	}
	return ch;
}

/* What the dialog must say when the operation is an approximation, or NULL. */
const char *gui_m45_note(FilterKind k) {
	switch (k) {
	case FILTER_OIL_PAINT: return "Approximation: colour clusters and a light band, not a brush model.";
	case FILTER_DIFFUSE: return "Approximation: one displaced sample per pixel, not a full dither pass.";
	case FILTER_EXTRUDE: return "Approximation: flat blocks with a pushed face, no true 3D sides.";
	case FILTER_TILES: return "Approximation: one displaced source per tile, edges not blended.";
	case FILTER_TRACE_CONTOUR: return "Approximation: a one-pixel contour on white, no anti-aliasing.";
	case FILTER_FIELD_BLUR: case FILTER_IRIS_BLUR: case FILTER_TILT_SHIFT:
	case FILTER_PATH_BLUR: case FILTER_SPIN_BLUR:
		return "Approximation: a disc/sweep average, so highlights do not form bokeh polygons.";
	case FILTER_LIGHTING_EFFECTS: return "Approximation: a shaded colour light, no surface texture channel.";
	default: return NULL;
	}
}
