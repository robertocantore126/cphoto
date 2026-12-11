/* M4.2-M4.4 filter controls: Stylize (Oil Paint, Diffuse, Extrude, Tiles, Trace Contour), the
 * five Blur Gallery modes and Lighting Effects. One row per real parameter, as the other filter
 * dialogs do; gui_dlg_filter_ex.c calls this before its own switch. */
#define PC_MEM_TAG MEM_UI
#include "gui_dialog.h"
#include "gui_live.h"
#include "gui_blur_pins.h"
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

static bool lighting_controls(App *a, Rect c, int *y, FilterExParams *p) {
	static const char *kinds[3] = { "Spot", "Point", "Infinite" };
	static const char *texs[6] = { "None", "Red", "Green", "Blue", "Alpha", "Luminance" };
	float *k = p->kernel;
	bool ch = m45_drop(a, c, y, "Light Type:", "m45.lek", kinds, 3, &p->i45[0]);
	ch |= m45_row(a, c, y, "Intensity:", "m45.lei", &k[7], -100.0f, 100.0f, 1.0f, "", 0);
	if (p->i45[0] == LIGHT_INFINITE) {
		ch |= m45_row(a, c, y, "Angle:", "m45.lea", &k[5], -180.0f, 180.0f, 1.0f, "deg", 0);
		ch |= m45_row(a, c, y, "Elevation:", "m45.lee", &k[6], 0.0f, 90.0f, 1.0f, "deg", 0);
	} else {
		ch |= m45_row(a, c, y, "Light X:", "m45.lex", &k[0], 0.0f, 1.0f, 0.01f, "", 2);
		ch |= m45_row(a, c, y, "Light Y:", "m45.ley", &k[1], 0.0f, 1.0f, 0.01f, "", 2);
		ch |= m45_row(a, c, y, "Light Height:", "m45.lez", &k[2], 0.0f, 2.0f, 0.01f, "", 2);
	}
	if (p->i45[0] == LIGHT_SPOT) {
		ch |= m45_row(a, c, y, "Target X:", "m45.letx", &k[3], 0.0f, 1.0f, 0.01f, "", 2);
		ch |= m45_row(a, c, y, "Target Y:", "m45.lety", &k[4], 0.0f, 1.0f, 0.01f, "", 2);
		ch |= m45_row(a, c, y, "Cone:", "m45.lec", &k[8], 1.0f, 89.0f, 1.0f, "deg", 0);
		ch |= m45_row(a, c, y, "Hotspot:", "m45.leh", &k[9], 0.0f, 100.0f, 1.0f, "%", 0);
	} else if (p->i45[0] == LIGHT_POINT) {
		ch |= m45_row(a, c, y, "Radius:", "m45.ler2", &k[10], 0.05f, 4.0f, 0.01f, "", 2);
	}
	ch |= m45_row(a, c, y, "Colour R:", "m45.ler", &k[11], 0.0f, 1.0f, 0.01f, "", 2);
	ch |= m45_row(a, c, y, "Colour G:", "m45.leg", &k[12], 0.0f, 1.0f, 0.01f, "", 2);
	ch |= m45_row(a, c, y, "Colour B:", "m45.leb", &k[13], 0.0f, 1.0f, 0.01f, "", 2);
	ch |= m45_row(a, c, y, "Gloss:", "m45.leg2", &p->m45[0], -100.0f, 100.0f, 1.0f, "", 0);
	ch |= m45_row(a, c, y, "Metallic:", "m45.lem", &p->m45[1], -100.0f, 100.0f, 1.0f, "", 0);
	ch |= m45_row(a, c, y, "Exposure:", "m45.lex2", &p->m45[2], -100.0f, 100.0f, 1.0f, "", 0);
	ch |= m45_row(a, c, y, "Ambience:", "m45.lea2", &p->m45[3], -100.0f, 100.0f, 1.0f, "", 0);
	ch |= m45_drop(a, c, y, "Texture:", "m45.let", texs, 6, &p->i45[1]);
	if (p->i45[1] != LIGHT_TEX_NONE) {
		ch |= m45_row(a, c, y, "Height:", "m45.leht", &p->m45[4], 0.0f, 100.0f, 1.0f, "", 0);
		bool wh = p->i45[2] != 0;
		if (m45_check(a, c, y, "White is High", "m45.lewh", &wh)) { p->i45[2] = wh; ch = true; }
	}
	return ch;
}

/* the Blur Gallery pin the canvas has selected, clamped to the pins there are */
static int fp_sel(const FilterExParams *p, int stride, int max) {
	int n = p->i45[0] < 1 ? 1 : p->i45[0] > max ? max : p->i45[0];
	int i = gui_blur_pin_selected();
	(void)stride;
	return i < 0 ? 0 : i >= n ? n - 1 : i;
}


/* True when the kind belongs here; draws its rows and returns whether a value changed. */
bool gui_m45_controls(App *a, Rect c, int *y, FilterExParams *p) {
	FilterKind k = p->base.kind;
	bool ch = false;
	if (k == FILTER_OIL_PAINT) {
		static const char *none_choices = NULL;
		(void)none_choices;
		if (m45_row(a, c, y, "Stylization:", "m45.ops", &p->base.amount, 0.1f, 10.0f, 0.1f, "", 1)) ch = true;
		if (m45_row(a, c, y, "Cleanliness:", "m45.opc", &p->base.threshold, 0.0f, 10.0f, 0.1f, "", 1)) ch = true;
		if (m45_row(a, c, y, "Scale:", "m45.opl", &p->cell, 0.1f, 10.0f, 0.1f, "", 1)) ch = true;
		if (m45_row(a, c, y, "Bristle Detail:", "m45.opb", &p->m45[1], 0.0f, 10.0f, 0.1f, "", 1)) ch = true;
		{ bool lit = p->i45[1] != 0;
		if (m45_check(a, c, y, "Lighting", "m45.oplit", &lit)) { p->i45[1] = lit; ch = true; } }
		if (m45_row(a, c, y, "Angle:", "m45.opa", &p->angle, -180.0f, 180.0f, 1.0f, "deg", 0)) ch = true;
		if (m45_row(a, c, y, "Shine:", "m45.opsh", &p->m45[0], 0.0f, 10.0f, 0.1f, "", 1)) ch = true;
	} else if (k == FILTER_DIFFUSE) {
		static const char *modes[4] = { "Normal", "Darken Only", "Lighten Only", "Anisotropic" };
		if (m45_drop(a, c, y, "Mode:", "m45.dfm", modes, 4, &p->i45[0])) ch = true;
	} else if (k == FILTER_EXTRUDE) {
		static const char *types[2] = { "Blocks", "Pyramids" };
		static const char *depths[2] = { "Random", "Level-based" };
		if (m45_drop(a, c, y, "Type:", "m45.ext", types, 2, &p->i45[0])) ch = true;
		if (m45_row(a, c, y, "Size:", "m45.exs", &p->cell, 2.0f, 255.0f, 1.0f, "px", 0)) ch = true;
		{ float d = (float)p->i45[1];
		if (m45_row(a, c, y, "Depth:", "m45.exd", &d, 1.0f, 255.0f, 1.0f, "", 0)) { p->i45[1] = (int)lroundf(d); ch = true; } }
		{ int lb = p->m45[0] != 0.0f;
		if (m45_drop(a, c, y, "Depth From:", "m45.exlb", depths, 2, &lb)) { p->m45[0] = (float)lb; ch = true; } }
		{ bool solid = p->i45[2] != 0;
		if (m45_check(a, c, y, "Solid Front Faces", "m45.exsol", &solid)) { p->i45[2] = solid; ch = true; } }
		{ bool mask = p->i45[3] != 0;
		if (m45_check(a, c, y, "Mask Incomplete Blocks", "m45.exm", &mask)) { p->i45[3] = mask; ch = true; } }
	} else if (k == FILTER_TILES) {
		if (m45_row(a, c, y, "Number of Tiles:", "m45.tin", &p->cell, 1.0f, 99.0f, 1.0f, "", 0)) ch = true;
		{ float mo = (float)p->i45[0];
		if (m45_row(a, c, y, "Maximum Offset:", "m45.tio", &mo, 1.0f, 99.0f, 1.0f, "%", 0)) { p->i45[0] = (int)lroundf(mo); ch = true; } }
		static const char *fills[4] = { "Background Color", "Foreground Color", "Inverse Image", "Unaltered Image" };
		if (m45_drop(a, c, y, "Fill Empty Area With:", "m45.tif", fills, 4, &p->i45[1])) ch = true;
	} else if (k == FILTER_TRACE_CONTOUR) {
		{ float lv = (float)p->i45[0];
		if (m45_row(a, c, y, "Level:", "m45.tcl", &lv, 1.0f, 255.0f, 1.0f, "", 0)) { p->i45[0] = (int)lroundf(lv); ch = true; } }
		static const char *edges[2] = { "Lower", "Upper" };
		if (m45_drop(a, c, y, "Edge:", "m45.tce", edges, 2, &p->i45[1])) ch = true;
	} else if (k == FILTER_FIELD_BLUR) {   /* pins on the canvas (gui_blur_pins.c); here the selected one's blur */
		int i = fp_sel(p, 3, BLUR_FIELD_MAX_PINS);
		if (m45_row(a, c, y, "Blur:", "m45.bgfb", &p->kernel[i * 3 + 2], 0.0f, 500.0f, 1.0f, "px", 0)) ch = true;
	} else if (k == FILTER_SPIN_BLUR) {
		int i = fp_sel(p, 6, BLUR_SPIN_MAX_PINS);
		float *q = p->kernel + i * 6;
		if (m45_row(a, c, y, "Blur Angle:", "m45.bgsa", &q[5], 0.0f, 360.0f, 1.0f, "deg", 0)) ch = true;
		if (m45_row(a, c, y, "Radius X:", "m45.bgsx", &q[2], 0.01f, 2.0f, 0.01f, "", 2)) ch = true;
		if (m45_row(a, c, y, "Radius Y:", "m45.bgsy", &q[3], 0.01f, 2.0f, 0.01f, "", 2)) ch = true;
		if (m45_row(a, c, y, "Angle:", "m45.bgsr", &q[4], -180.0f, 180.0f, 1.0f, "deg", 0)) ch = true;
	} else if (k == FILTER_PATH_BLUR) {
		if (m45_row(a, c, y, "Speed:", "m45.bgps", &p->m45[0], 0.0f, 500.0f, 1.0f, "px", 0)) ch = true;
		if (m45_row(a, c, y, "Taper:", "m45.bgpt", &p->m45[1], 0.0f, 100.0f, 1.0f, "%", 0)) ch = true;
	} else if (k == FILTER_IRIS_BLUR) {
		if (m45_row(a, c, y, "Blur:", "m45.bga", &p->m45[0], 0.0f, 500.0f, 1.0f, "px", 0)) ch = true;
		if (m45_row(a, c, y, "Radius X:", "m45.bgw", &p->m45[3], 0.01f, 2.0f, 0.01f, "", 2)) ch = true;
		if (m45_row(a, c, y, "Radius Y:", "m45.bgh", &p->m45[4], 0.01f, 2.0f, 0.01f, "", 2)) ch = true;
		if (m45_row(a, c, y, "Angle:", "m45.bgang", &p->m45[5], -180.0f, 180.0f, 1.0f, "deg", 0)) ch = true;
		if (m45_row(a, c, y, "Feather:", "m45.bgf", &p->m45[6], 0.0f, 0.99f, 0.01f, "", 2)) ch = true;
		if (m45_row(a, c, y, "Roundness:", "m45.bgro", &p->m45[7], 0.0f, 100.0f, 1.0f, "%", 0)) ch = true;
	} else if (k == FILTER_TILT_SHIFT) {
		if (m45_row(a, c, y, "Blur:", "m45.bga", &p->m45[0], 0.0f, 500.0f, 1.0f, "px", 0)) ch = true;
		if (m45_row(a, c, y, "Focus:", "m45.bgw", &p->m45[3], 0.0f, 2.0f, 0.01f, "", 2)) ch = true;
		if (m45_row(a, c, y, "Transition:", "m45.bgh", &p->m45[4], 0.001f, 2.0f, 0.01f, "", 2)) ch = true;
		if (m45_row(a, c, y, "Angle:", "m45.bgang", &p->m45[5], -180.0f, 180.0f, 1.0f, "deg", 0)) ch = true;
	} else if (k == FILTER_LIGHTING_EFFECTS) {
		ch = lighting_controls(a, c, y, p);
	} else {
		return false;
	}
	return ch;
}

/* What the dialog must say when the operation is an approximation, or NULL. */
const char *gui_m45_note(FilterKind k) {
	switch (k) {
	default: return NULL;
	}
}
