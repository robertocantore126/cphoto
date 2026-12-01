/* The filter dialog: one row per option of the filter, remembered between openings as Photoshop's
 * dialogs are, and the filter applied to the active layer (or its mask) on OK. */
#define PC_MEM_TAG MEM_UI
#include "gui_dialog.h"
#include "filters.h"
#include <stdio.h>

static FilterParams filter_params(const App *a) {
	FilterParams p;
	p.kind = (FilterKind)a->filter;
	p.radius = a->f_radius;
	p.amount = a->f_amount;
	p.threshold = a->f_threshold;
	p.gaussian = a->f_gauss != 0;
	p.mono = a->f_mono != 0;
	p.seed = (unsigned)a->f_seed;
	return p;
}

/* Applies the dialog's filter to the active layer, or to its mask when the mask is targeted: read
 * the selection's bounds grown by the kernel, filter, mix by the selection's coverage as the pixel
 * adjustments do, write back (engine.c adjust_layer is the model). */
void gui_dlg_filter_apply(App *a) {
	Session *s = &a->s;
	Document *d = s->doc;
	const Layer *l = d ? doc_active(d) : NULL;
	if (!l) return;
	bool masked = session_paints_mask(s, l);
	if (!l->visible || !doc_layer_ancestors_visible(d, d->active) ||
		!doc_layer_can(d, d->active, (!masked && l->kind == LAYER_SMART) ? LOCK_ACT_STYLE : LOCK_ACT_PAINT, masked)) {
		if (s->sv.message) s->sv.message(s->sv.app, "cphoto", "Could not apply the filter because the target layer is hidden or locked.");
		return;
	}
	Surface *sf = masked ? &l->mask : &l->pixels;
	if (!masked && l->kind == LAYER_SMART) {
		FilterExParams ep;
		filter_ex_defaults((FilterKind)a->filter, &ep);
		ep.base = filter_params(a);
		if (a->f_smart_editing)
			layer_smart_set_filter(s, d->active, a->f_smart_edit_idx, &ep, sizeof ep);
		else
			layer_smart_add_filter(s, d->active, (int)ep.base.kind, filter_name(ep.base.kind), &ep, sizeof ep);
		a->f_smart_editing = false;
		return;
	}
	if (!masked && l->kind != LAYER_RASTER) return; /* an adjustment layer has no pixels to filter */
	Rect extent = masked ? doc_bounds(d) : surface_tile_bounds(sf);
	Rect r = d->has_selection ? sel_bounds(d) : extent;
	r = rect_isect(r, rect_isect(extent, doc_bounds(d)));
	if (rect_is_empty(r)) return;
	FilterParams p = filter_params(a);
	int grow = filter_halo(&p);
	Rect g = rect_isect(rect_make(r.x0 - grow, r.y0 - grow, r.x1 + grow, r.y1 + grow), rect_isect(extent, doc_bounds(d)));
	size_t n = (size_t)rect_w(g) * rect_h(g), m = (size_t)rect_w(r) * rect_h(r);
	float *in = xmalloc(n * 4 * sizeof(float)), *out = xmalloc(n * 4 * sizeof(float));
	float *sel = d->has_selection ? xmalloc(m * sizeof(float)) : NULL;
	surface_read_rgba_region(sf, g, in);
	if (sel) surface_read_mask_region(&d->selection, r, sel);
	FilterPass f = { in, out, rect_w(g), rect_h(g), g.x0, g.y0, r.x0 - g.x0, r.y0 - g.y0, rect_w(r), rect_h(r) };
	filter_apply(&p, &f);
	size_t rw = (size_t)rect_w(r);
	for (int y = 0; y < rect_h(r); y++) {
		for (int x = 0; x < rect_w(r); x++) {
			size_t i = ((size_t)(f.ry + y) * (size_t)f.w + (size_t)(f.rx + x)) * 4;
			float cov = sel ? sel[(size_t)y * rw + (size_t)x] : 1.0f;
			for (int k = 0; k < 3; k++) out[i + k] = in[i + k] + (out[i + k] - in[i + k]) * cov;
			out[i + 3] = in[i + 3];
		}
	}
	surface_write_rgba_region(sf, r, out + ((size_t)f.ry * (size_t)f.w + (size_t)f.rx) * 4);
	session_invalidate(s, r);
	session_refresh_layer_fx(s, l);
	history_push(s, filter_name(p.kind));
	xfree(in);
	xfree(out);
	xfree(sel);
}

void gui_dlg_filter(App *a) {
	gui_dlg_filter_ex(a); return;
	Ui *u = &a->ui;
	bool noise = a->filter == FILTER_ADD_NOISE;
	int rows = (a->filter == FILTER_UNSHARP_MASK || noise) ? 3 : 2;
	int w = S(u, 400), h = S(u, 128) + rows * S(u, 34), y = 0;
	Rect c = gui_dialog_begin(a, filter_name((FilterKind)a->filter), w, h, &y);
	ui_disabled_push(u, a->dlg_readonly);
	Rect f;
	if (a->filter == FILTER_GAUSSIAN_BLUR || a->filter == FILTER_BOX_BLUR) {
		f = gui_dialog_field(a, c, &y, "Radius:", S(u, 110));
		ui_number(u, uid("fd.radius", 0), f, &a->f_radius, a->filter == FILTER_BOX_BLUR ? 1.0f : 0.1f,
			a->filter == FILTER_BOX_BLUR ? 2000.0f : 1000.0f, 0.1f, "px", 1);
	} else if (a->filter == FILTER_UNSHARP_MASK) {
		f = gui_dialog_field(a, c, &y, "Amount:", S(u, 110));
		ui_number(u, uid("fd.amount", 0), f, &a->f_amount, 1.0f, 500.0f, 0.5f, "%", 0);
		f = gui_dialog_field(a, c, &y, "Radius:", S(u, 110));
		ui_number(u, uid("fd.radius", 1), f, &a->f_radius, 0.1f, 1000.0f, 0.1f, "px", 1);
		f = gui_dialog_field(a, c, &y, "Threshold:", S(u, 110));
		ui_number(u, uid("fd.threshold", 0), f, &a->f_threshold, 0.0f, 255.0f, 0.25f, "", 0);
	} else {
		f = gui_dialog_field(a, c, &y, "Amount:", S(u, 110));
		ui_number(u, uid("fd.amount", 1), f, &a->f_amount, 0.1f, 400.0f, 0.25f, "%", 0);
		static const char *dists[] = { "Uniform", "Gaussian" };
		f = gui_dialog_field(a, c, &y, "Distribution:", S(u, 130));
		ui_dropdown(u, uid("fd.dist", 0), f, dists, 2, &a->f_gauss, NULL);
		bool mono = a->f_mono != 0;
		Rect row = gui_dialog_row(a, c, &y, S(u, 26));
		if (ui_checkbox(u, uid("fd.mono", 0), row, "Monochromatic", &mono)) a->f_mono = mono ? 1 : 0;
	}
	ui_disabled_pop(u);
	int res = gui_dialog_buttons(a, c, uid("fd.btn", 0));
	if (res > 0) {
		a->dialog = DLG_NONE;
		gui_dlg_filter_apply(a);
	} else if (res < 0) {
		a->dialog = DLG_NONE;
	}
}
