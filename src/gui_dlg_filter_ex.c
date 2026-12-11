/* Extended Filter dialogs, live canvas preview, and Last Filter replay (FX8, CPHOTO_FILTERS_EX). */
#define PC_MEM_TAG MEM_UI
#include "gui_dialog.h"
#include "gui_live.h"
#include "gui_blur_pins.h"
#include "plat.h"
#include <windows.h>
#include <commdlg.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static int filter_kind_from_id(const char *id) {
	static const struct { const char *id; FilterKind k; } M[] = {
		{ "filter.gaussianBlur", FILTER_GAUSSIAN_BLUR },
		{ "filter.boxBlur", FILTER_BOX_BLUR },
		{ "filter.unsharpMask", FILTER_UNSHARP_MASK },
		{ "filter.addNoise", FILTER_ADD_NOISE },
		{ "filter.blur.average", FILTER_AVERAGE },
		{ "filter.blur.blur", FILTER_BLUR },
		{ "filter.blur.blurMore", FILTER_BLUR_MORE },
		{ "filter.blur.motionBlur", FILTER_MOTION_BLUR },
		{ "filter.blur.radialBlur", FILTER_RADIAL_BLUR },
		{ "filter.blur.surfaceBlur", FILTER_SURFACE_BLUR },
		{ "filter.blur.lensBlur", FILTER_LENS_BLUR },
		{ "filter.blur.shapeBlur", FILTER_SHAPE_BLUR },
		{ "filter.blur.smartBlur", FILTER_SMART_BLUR },
		{ "filter.sharpen.sharpen", FILTER_SHARPEN },
		{ "filter.sharpen.sharpenMore", FILTER_SHARPEN_MORE },
		{ "filter.sharpen.sharpenEdges", FILTER_SHARPEN_EDGES },
		{ "filter.sharpen.smartSharpen", FILTER_SMART_SHARPEN },
		{ "filter.noise.despeckle", FILTER_DESPECKLE },
		{ "filter.noise.median", FILTER_MEDIAN },
		{ "filter.noise.dustAndScratches", FILTER_DUST_SCRATCHES },
		{ "filter.noise.reduceNoise", FILTER_REDUCE_NOISE },
		{ "filter.pixelate.mosaic", FILTER_MOSAIC },
		{ "filter.pixelate.crystallize", FILTER_CRYSTALLIZE },
		{ "filter.pixelate.pointillize", FILTER_POINTILLIZE },
		{ "filter.pixelate.colorHalftone", FILTER_COLOR_HALFTONE },
		{ "filter.pixelate.mezzotint", FILTER_MEZZOTINT },
		{ "filter.pixelate.facet", FILTER_FACET },
		{ "filter.pixelate.fragment", FILTER_FRAGMENT },
		{ "filter.distort.displace", FILTER_DISPLACE },
		{ "filter.distort.pinch", FILTER_PINCH },
		{ "filter.distort.polarCoordinates", FILTER_POLAR },
		{ "filter.distort.ripple", FILTER_RIPPLE },
		{ "filter.distort.shear", FILTER_SHEAR },
		{ "filter.distort.spherize", FILTER_SPHERIZE },
		{ "filter.distort.twirl", FILTER_TWIRL },
		{ "filter.distort.wave", FILTER_WAVE },
		{ "filter.distort.zigZag", FILTER_ZIGZAG },
		{ "filter.render.clouds", FILTER_CLOUDS },
		{ "filter.render.differenceClouds", FILTER_DIFF_CLOUDS },
		{ "filter.render.fibers", FILTER_FIBERS },
		{ "filter.render.lensFlare", FILTER_LENS_FLARE },
		{ "filter.stylize.emboss", FILTER_EMBOSS },
		{ "filter.stylize.findEdges", FILTER_FIND_EDGES },
		{ "filter.stylize.solarize", FILTER_SOLARIZE },
		{ "filter.other.highPass", FILTER_HIGH_PASS },
		{ "filter.other.minimum", FILTER_MINIMUM },
		{ "filter.other.maximum", FILTER_MAXIMUM },
		{ "filter.other.offset", FILTER_OFFSET },
		{ "filter.other.custom", FILTER_CUSTOM },
		{ "filter.video.deInterlace", FILTER_DEINTERLACE },
		{ "filter.video.ntscColors", FILTER_NTSC },
		{ "filter.stylize.visualKeiPoster", FILTER_VKEI },
		{ "filter.cameraRaw", FILTER_CAMERA_RAW },
		{ "filter.lensCorrection", FILTER_LENS_CORRECTION },
		{ "filter.stylize.wind", FILTER_WIND },
		{ "filter.other.hsbHsl", FILTER_HSB_HSL },
		{ "filter.stylize.oilPaint", FILTER_OIL_PAINT },
		{ "filter.stylize.diffuse", FILTER_DIFFUSE },
		{ "filter.stylize.extrude", FILTER_EXTRUDE },
		{ "filter.stylize.tiles", FILTER_TILES },
		{ "filter.stylize.traceContour", FILTER_TRACE_CONTOUR },
		{ "filter.blurGallery.fieldBlur", FILTER_FIELD_BLUR },
		{ "filter.blurGallery.irisBlur", FILTER_IRIS_BLUR },
		{ "filter.blurGallery.tiltShift", FILTER_TILT_SHIFT },
		{ "filter.blurGallery.pathBlur", FILTER_PATH_BLUR },
		{ "filter.blurGallery.spinBlur", FILTER_SPIN_BLUR },
		{ "filter.render.lightingEffects", FILTER_LIGHTING_EFFECTS },
	};
	const char *real = gui_alias(id);
	for (size_t i = 0; i < sizeof M / sizeof M[0]; i++)
		if (!strcmp(M[i].id, real) || !strcmp(M[i].id, id)) return (int)M[i].k;
	return -1;
}

static bool filter_target_rect(const App *a, FilterKind k, Rect *out_r, bool *out_masked) {
	return engine_filter_target_rect(&a->s, k, out_r, out_masked);
}

static void snap_free(App *a) {
	xfree(a->f_snap_buf);
	a->f_snap_buf = NULL;
	a->f_snap_active = false;
}

static void snap_capture(App *a, Rect r, bool masked) {
	snap_free(a);
	const Layer *l = doc_active(a->s.doc);
	if (!masked && l && l->kind == LAYER_SMART) return;
	Surface *sf = masked ? &l->mask : &l->pixels;
	size_t m = (size_t)rect_w(r) * (size_t)rect_h(r);
	a->f_snap_buf = xmalloc(m * 4 * sizeof(float));
	surface_read_rgba_region(sf, r, a->f_snap_buf);
	a->f_snap_x = r.x0; a->f_snap_y = r.y0; a->f_snap_w = rect_w(r); a->f_snap_h = rect_h(r);
	a->f_snap_mask = masked; a->f_snap_active = true;
}

static void snap_restore(App *a) {
	if (a->f_smart_prev_active && a->s.doc) {
		layer_smart_preview_cancel(&a->s, a->s.doc->active, a->f_smart_prev_idx, !a->f_smart_editing,
			&a->f_smart_saved, sizeof a->f_smart_saved);
		a->f_smart_prev_active = false;
		if (!a->f_smart_editing) a->f_smart_prev_idx = -1;
		return;
	}
	if (!a->f_snap_active || !a->f_snap_buf || !a->s.doc) return;
	const Layer *l = doc_active(a->s.doc);
	if (!l) return;
	Surface *sf = a->f_snap_mask ? &l->mask : &l->pixels;
	Rect r = rect_xywh(a->f_snap_x, a->f_snap_y, a->f_snap_w, a->f_snap_h);
	surface_write_rgba_region(sf, r, a->f_snap_buf);
	session_invalidate(&a->s, r);
	session_refresh_layer_fx(&a->s, l);
}

static const char NO_TARGET[] = "Could not apply the filter because the target is hidden, locked or empty.";

/* false when nothing was applied (no document, or no target: then it says why) */
static bool apply_ex_on_target(App *a, const FilterExParams *pin, bool push_hist, bool restore_snap) {
	if (!a->s.doc) return false;
	if (restore_snap) snap_restore(a);
	Rect r; bool masked;
	FilterKind k = pin->base.kind;
	if (!filter_target_rect(a, k, &r, &masked)) {
		if (a->s.sv.message) a->s.sv.message(a->s.sv.app, "cphoto", NO_TARGET);
		return false;
	}
	Document *d = a->s.doc;
	const Layer *l = doc_active(d);
	if (!masked && l->kind == LAYER_SMART) {
		FilterExParams sp = *pin;
		memcpy(sp.fg, a->s.fg, 16); memcpy(sp.bg, a->s.bg, 16);
		if (push_hist) {
			if (a->f_smart_editing)
				layer_smart_set_filter(&a->s, d->active, a->f_smart_edit_idx, &sp, sizeof sp);
			else
				layer_smart_add_filter(&a->s, d->active, (int)k, filter_ex_name(k), &sp, sizeof sp);
			a->f_smart_prev_active = false;
		} else {
			int fi = a->f_smart_editing ? a->f_smart_edit_idx : a->f_smart_prev_idx;
			if (layer_smart_preview_filter(&a->s, d->active, &fi, (int)k, filter_ex_name(k), &sp, sizeof sp)) {
				a->f_smart_prev_idx = fi;
				a->f_smart_prev_active = true;
			}
		}
		return true;
	}
	{
		FilterExParams p = *pin;
		p.map_rgba = a->f_displace_map; p.map_w = a->f_displace_w; p.map_h = a->f_displace_h;
		char err[256] = { 0 };
		bool ok = engine_filter_apply(&a->s, &p, push_hist, err, sizeof err);
		if (!ok && err[0] && a->s.sv.message) a->s.sv.message(a->s.sv.app, "cphoto", err);
		return ok;
	}
	Surface *sf = masked ? &l->mask : &l->pixels;
	FilterExParams p = *pin;
	memcpy(p.fg, a->s.fg, 16); memcpy(p.bg, a->s.bg, 16);
	p.map_rgba = a->f_displace_map; p.map_w = a->f_displace_w; p.map_h = a->f_displace_h;
	bool full = filter_ex_needs_full(k);
	int grow = filter_ex_halo(&p);
	Rect dom = doc_bounds(d);
	Rect g = full ? dom : rect_isect(rect_make(r.x0 - grow, r.y0 - grow, r.x1 + grow, r.y1 + grow), dom);
	size_t n = (size_t)rect_w(g) * (size_t)rect_h(g), m = (size_t)rect_w(r) * (size_t)rect_h(r);
	float *in = xmalloc_try(n * 4 * sizeof(float)), *out = xmalloc_try(n * 4 * sizeof(float));
	float *write_buf = xmalloc_try(m * 4 * sizeof(float));
	float *sel = d->has_selection ? xmalloc_try(m * sizeof(float)) : NULL;
	if (!in || !out || !write_buf || (d->has_selection && !sel)) {
		xfree(in); xfree(out); xfree(write_buf); xfree(sel);
		if (a->s.sv.message) a->s.sv.message(a->s.sv.app, "cphoto", "Not enough memory to apply the filter to an area this large.");
		return false;
	}
	surface_read_rgba_region(sf, g, in);
	if (sel) surface_read_mask_region(&d->selection, r, sel);
	FilterPass fp = { in, out, rect_w(g), rect_h(g), g.x0, g.y0, r.x0 - g.x0, r.y0 - g.y0, rect_w(r), rect_h(r) };
	filter_ex_apply(&p, &fp, rect_w(dom), rect_h(dom), dom.x0, dom.y0);
	size_t rw = (size_t)rect_w(r);
	for (int y = 0; y < rect_h(r); y++) {
		for (int x = 0; x < rect_w(r); x++) {
			size_t si = ((size_t)(fp.ry + y) * (size_t)fp.w + (size_t)(fp.rx + x)) * 4;
			size_t di = ((size_t)y * rw + (size_t)x) * 4;
			float cov = sel ? sel[(size_t)y * rw + (size_t)x] : 1.0f;
			for (int c = 0; c < 3; c++) write_buf[di + c] = in[si + c] + (out[si + c] - in[si + c]) * cov;
			write_buf[di + 3] = (k == FILTER_CLOUDS || k == FILTER_FIBERS) ? out[si + 3] : in[si + 3];
			if (sel) write_buf[di + 3] = in[si + 3] + (write_buf[di + 3] - in[si + 3]) * cov;
		}
	}
	surface_write_rgba_region(sf, r, write_buf);
	session_invalidate(&a->s, r);
	session_refresh_layer_fx(&a->s, l);
	if (push_hist) history_push(&a->s, filter_ex_name(k));
	xfree(in); xfree(out); xfree(write_buf); xfree(sel);
	return true;
}

static bool pick_displace_map(App *a) {
	wchar_t path[MAX_PATH] = { 0 };
	OPENFILENAMEW ofn = { sizeof ofn };
	ofn.hwndOwner = a->hwnd;
	ofn.lpstrFilter = L"Images (*.png;*.jpg;*.bmp)\0*.png;*.jpg;*.jpeg;*.bmp\0All Files\0*.*\0";
	ofn.lpstrFile = path; ofn.nMaxFile = MAX_PATH;
	ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
	if (!GetOpenFileNameW(&ofn)) return false;
	int w = 0, h = 0; uint8_t *raw = NULL;
	if (!plat_image_decode(path, &w, &h, &raw) || !raw) return false;
	xfree(a->f_displace_map);
	size_t n = (size_t)w * (size_t)h * 4;
	a->f_displace_map = xmalloc(n * sizeof(float));
	for (size_t i = 0; i < n; i++) a->f_displace_map[i] = (float)raw[i] / 255.0f;
	a->f_displace_w = w; a->f_displace_h = h;
	xfree(raw);
	return true;
}

static bool row_num(App *a, Rect c, int *y, const char *lbl, uint32_t id, float *v, float lo, float hi, float step, const char *suf, int dec);

/* The F4 photo filters: Camera Raw, Lens Correction, Wind, HSB/HSL. */
static bool is_photo_kind(FilterKind k) {
	return k == FILTER_CAMERA_RAW || k == FILTER_LENS_CORRECTION || k == FILTER_WIND || k == FILTER_HSB_HSL;
}

static bool draw_filter_controls_photo(App *a, Rect c, int *y, FilterExParams *p) {
	Ui *u = &a->ui;
	bool ch = false;
	FilterKind k = p->base.kind;
	if (k == FILTER_CAMERA_RAW) {
		/* the ten Camera Raw controls, in Photoshop's order and units */
		if (row_num(a, c, y, "Temperature:", uid("fe.crt", 0), &p->dx, -100.0f, 100.0f, 1.0f, "", 0)) ch = true;
		if (row_num(a, c, y, "Tint:", uid("fe.cri", 0), &p->dy, -100.0f, 100.0f, 1.0f, "", 0)) ch = true;
		if (row_num(a, c, y, "Exposure:", uid("fe.cre", 0), &p->base.amount, -5.0f, 5.0f, 0.05f, "st", 2)) ch = true;
		if (row_num(a, c, y, "Contrast:", uid("fe.crc", 0), &p->base.threshold, -100.0f, 100.0f, 1.0f, "", 0)) ch = true;
		if (row_num(a, c, y, "Highlights:", uid("fe.crh", 0), &p->wl_min, -100.0f, 100.0f, 1.0f, "", 0)) ch = true;
		if (row_num(a, c, y, "Shadows:", uid("fe.crs", 0), &p->wl_max, -100.0f, 100.0f, 1.0f, "", 0)) ch = true;
		if (row_num(a, c, y, "Whites:", uid("fe.crw", 0), &p->amp_min, -100.0f, 100.0f, 1.0f, "", 0)) ch = true;
		if (row_num(a, c, y, "Blacks:", uid("fe.crb", 0), &p->amp_max, -100.0f, 100.0f, 1.0f, "", 0)) ch = true;
		if (row_num(a, c, y, "Vibrance:", uid("fe.crv", 0), &p->noise, -100.0f, 100.0f, 1.0f, "", 0)) ch = true;
		if (row_num(a, c, y, "Saturation:", uid("fe.cra", 0), &p->sharpen, -100.0f, 100.0f, 1.0f, "", 0)) ch = true;
	} else if (k == FILTER_LENS_CORRECTION) {
		if (row_num(a, c, y, "Remove Distortion:", uid("fe.lcd", 0), &p->base.amount, -100.0f, 100.0f, 1.0f, "", 0)) ch = true;
		if (row_num(a, c, y, "Vignette:", uid("fe.lcv", 0), &p->base.threshold, -100.0f, 100.0f, 1.0f, "", 0)) ch = true;
	} else if (k == FILTER_WIND) {
		static const char *wd[2] = { "From the Right", "From the Left" };
		if (row_num(a, c, y, "Strength:", uid("fe.wis", 0), &p->base.amount, 1.0f, 100.0f, 1.0f, "", 0)) ch = true;
		if (ui_dropdown(u, uid("fe.wid", 0), gui_dialog_field(a, c, y, "Direction:", S(u, 150)), wd, 2, &p->mode, NULL)) ch = true;
	} else if (k == FILTER_HSB_HSL) {
		static const char *hm[2] = { "HSL", "HSB" };
		if (ui_dropdown(u, uid("fe.hsm", 0), gui_dialog_field(a, c, y, "Output:", S(u, 120)), hm, 2, &p->mode, NULL)) ch = true;
	}
	return ch;
}

static bool row_num(App *a, Rect c, int *y, const char *lbl, uint32_t id, float *v, float lo, float hi, float step, const char *suf, int dec) {
	Rect f = gui_dialog_field(a, c, y, lbl, S(&a->ui, 110));
	return ui_number(&a->ui, id, f, v, lo, hi, step, suf, dec) != 0;
}

static bool draw_filter_controls_a(App *a, Rect c, int *y, FilterExParams *p) {
	Ui *u = &a->ui;
	bool ch = false;
	FilterKind k = p->base.kind;
	static const char *q_names[3] = { "Draft", "Good", "Best" };
	static const char *q_lqh[3] = { "Low", "Medium", "High" };
	if (k == FILTER_GAUSSIAN_BLUR || k == FILTER_BOX_BLUR || k == FILTER_HIGH_PASS || k == FILTER_MEDIAN) {
		float maxr = (k == FILTER_MEDIAN) ? 12.0f : (k == FILTER_BOX_BLUR ? 2000.0f : 1000.0f);
		if (row_num(a, c, y, "Radius:", uid("fe.r", 0), &p->base.radius, k == FILTER_GAUSSIAN_BLUR ? 0.1f : 1.0f, maxr, 0.1f, "px", 1)) ch = true;
	} else if (k == FILTER_UNSHARP_MASK) {
		if (row_num(a, c, y, "Amount:", uid("fe.a", 0), &p->base.amount, 1.0f, 500.0f, 1.0f, "%", 0)) ch = true;
		if (row_num(a, c, y, "Radius:", uid("fe.r", 0), &p->base.radius, 0.1f, 1000.0f, 0.1f, "px", 1)) ch = true;
		if (row_num(a, c, y, "Threshold:", uid("fe.t", 0), &p->base.threshold, 0.0f, 255.0f, 0.5f, "", 0)) ch = true;
	} else if (k == FILTER_ADD_NOISE) {
		static const char *d_names[2] = { "Uniform", "Gaussian" };
		int dg = p->base.gaussian ? 1 : 0;
		if (row_num(a, c, y, "Amount:", uid("fe.a", 1), &p->base.amount, 0.1f, 400.0f, 0.5f, "%", 1)) ch = true;
		if (ui_dropdown(u, uid("fe.d", 0), gui_dialog_field(a, c, y, "Distribution:", S(u, 130)), d_names, 2, &dg, NULL)) { p->base.gaussian = dg != 0; ch = true; }
		if (ui_checkbox(u, uid("fe.m", 0), gui_dialog_row(a, c, y, S(u, 26)), "Monochromatic", &p->base.mono)) ch = true;
	} else if (k == FILTER_MOTION_BLUR) {
		if (row_num(a, c, y, "Angle:", uid("fe.ang", 0), &p->angle, -180.0f, 180.0f, 1.0f, "deg", 0)) ch = true;
		if (row_num(a, c, y, "Distance:", uid("fe.dst", 0), &p->distance, 1.0f, 500.0f, 1.0f, "px", 0)) ch = true;
	} else if (k == FILTER_RADIAL_BLUR) {
		static const char *m_names[2] = { "Spin", "Zoom" };
		if (row_num(a, c, y, "Amount:", uid("fe.ra", 0), &p->base.amount, 1.0f, 100.0f, 1.0f, "", 0)) ch = true;
		if (ui_dropdown(u, uid("fe.rm", 0), gui_dialog_field(a, c, y, "Blur Method:", S(u, 130)), m_names, 2, &p->mode, NULL)) ch = true;
		if (ui_dropdown(u, uid("fe.rq", 0), gui_dialog_field(a, c, y, "Quality:", S(u, 130)), q_names, 3, &p->quality, NULL)) ch = true;
	} else if (k == FILTER_SURFACE_BLUR || k == FILTER_DUST_SCRATCHES) {
		if (row_num(a, c, y, "Radius:", uid("fe.sr", 0), &p->base.radius, 1.0f, k == FILTER_DUST_SCRATCHES ? 12.0f : 24.0f, 0.5f, "px", 0)) ch = true;
		if (row_num(a, c, y, "Threshold:", uid("fe.st", 0), &p->base.threshold, k == FILTER_DUST_SCRATCHES ? 0.0f : 1.0f, 255.0f, 0.5f, "lv", 0)) ch = true;
	} else if (k == FILTER_SHAPE_BLUR) {
		static const char *shapes[6] = { "Circle", "Square", "Hexagon", "Star", "Heart", "Cross" };
		if (row_num(a, c, y, "Radius:", uid("fe.shr", 0), &p->base.radius, 1.0f, 20.0f, 0.5f, "px", 0)) ch = true;
		if (ui_dropdown(u, uid("fe.shs", 0), gui_dialog_field(a, c, y, "Shape:", S(u, 130)), shapes, 6, &p->mode, NULL)) ch = true;
	} else if (k == FILTER_SMART_BLUR) {
		static const char *modes[3] = { "Normal", "Edge Only", "Overlay Edge" };
		if (row_num(a, c, y, "Radius:", uid("fe.sbr", 0), &p->base.radius, 0.5f, 24.0f, 0.2f, "px", 1)) ch = true;
		if (row_num(a, c, y, "Threshold:", uid("fe.sbt", 0), &p->base.threshold, 1.0f, 100.0f, 0.5f, "", 1)) ch = true;
		if (ui_dropdown(u, uid("fe.sbq", 0), gui_dialog_field(a, c, y, "Quality:", S(u, 120)), q_lqh, 3, &p->quality, NULL)) ch = true;
		if (ui_dropdown(u, uid("fe.sbm", 0), gui_dialog_field(a, c, y, "Mode:", S(u, 120)), modes, 3, &p->mode, NULL)) ch = true;
	} else if (k == FILTER_LENS_BLUR) {
		float bl = (float)p->blades;
		if (row_num(a, c, y, "Radius:", uid("fe.lbr", 0), &p->base.radius, 0.0f, 20.0f, 0.5f, "px", 0)) ch = true;
		if (row_num(a, c, y, "Blades:", uid("fe.lbl", 0), &bl, 3.0f, 8.0f, 0.2f, "", 0)) { p->blades = (int)lroundf(bl); ch = true; }
		if (row_num(a, c, y, "Curvature:", uid("fe.lbc", 0), &p->curvature, 0.0f, 100.0f, 1.0f, "%", 0)) ch = true;
		if (row_num(a, c, y, "Rotation:", uid("fe.lbro", 0), &p->angle, 0.0f, 360.0f, 1.0f, "deg", 0)) ch = true;
		if (row_num(a, c, y, "Noise:", uid("fe.lbn", 0), &p->noise, 0.0f, 100.0f, 1.0f, "%", 0)) ch = true;
	} else if (k == FILTER_SMART_SHARPEN) {
		if (row_num(a, c, y, "Amount:", uid("fe.ssa", 0), &p->base.amount, 1.0f, 500.0f, 1.0f, "%", 0)) ch = true;
		if (row_num(a, c, y, "Radius:", uid("fe.ssr", 0), &p->base.radius, 0.1f, 64.0f, 0.1f, "px", 1)) ch = true;
		if (row_num(a, c, y, "Reduce Noise:", uid("fe.ssn", 0), &p->noise, 0.0f, 100.0f, 1.0f, "%", 0)) ch = true;
	} else if (k == FILTER_REDUCE_NOISE) {
		float pr = (float)p->preserve;
		if (row_num(a, c, y, "Strength:", uid("fe.rns", 0), &p->base.amount, 0.0f, 10.0f, 0.2f, "", 1)) ch = true;
		if (row_num(a, c, y, "Preserve:", uid("fe.rnp", 0), &pr, 0.0f, 100.0f, 1.0f, "%", 0)) { p->preserve = (int)lroundf(pr); ch = true; }
		if (row_num(a, c, y, "Color Noise:", uid("fe.rnc", 0), &p->color_denoise, 0.0f, 100.0f, 1.0f, "%", 0)) ch = true;
		if (row_num(a, c, y, "Sharpen:", uid("fe.rnsh", 0), &p->sharpen, 0.0f, 100.0f, 1.0f, "%", 0)) ch = true;
	}
	return ch;
}

static bool draw_filter_controls(App *a, Rect c, int *y, FilterExParams *p) {
	Ui *u = &a->ui;
	if (gui_m45_controls(a, c, y, p)) return true;
	if (draw_filter_controls_a(a, c, y, p)) return true;
	bool ch = false;
	FilterKind k = p->base.kind;
	static const char *e_names[3] = { "Wrap Around", "Repeat Edge Pixels", "Transparent" };
	if (k == FILTER_MOSAIC || k == FILTER_CRYSTALLIZE || k == FILTER_POINTILLIZE) {
		if (row_num(a, c, y, "Cell Size:", uid("fe.cell", 0), &p->cell, 2.0f, 200.0f, 0.5f, "px", 0)) ch = true;
	} else if (k == FILTER_COLOR_HALFTONE) {
		if (row_num(a, c, y, "Max Radius:", uid("fe.hr", 0), &p->cell, 4.0f, 127.0f, 0.5f, "px", 0)) ch = true;
		if (row_num(a, c, y, "Angle:", uid("fe.ha", 0), &p->angle, 0.0f, 360.0f, 1.0f, "deg", 0)) ch = true;
	} else if (k == FILTER_MEZZOTINT) {
		static const char *mz[10] = { "Fine Dots", "Medium Dots", "Grainy Dots", "Coarse Dots", "Short Lines", "Medium Lines", "Long Lines", "Short Strokes", "Medium Strokes", "Long Strokes" };
		if (ui_dropdown(u, uid("fe.mz", 0), gui_dialog_field(a, c, y, "Type:", S(u, 150)), mz, 10, &p->mezzo, NULL)) ch = true;
	} else if (k == FILTER_PINCH) {
		if (row_num(a, c, y, "Amount:", uid("fe.pa", 0), &p->base.amount, -100.0f, 100.0f, 1.0f, "%", 0)) ch = true;
	} else if (k == FILTER_POLAR) {
		static const char *pm[2] = { "Rectangular to Polar", "Polar to Rectangular" };
		if (ui_dropdown(u, uid("fe.pl", 0), gui_dialog_field(a, c, y, "Conversion:", S(u, 180)), pm, 2, &p->mode, NULL)) ch = true;
	} else if (k == FILTER_RIPPLE) {
		static const char *rs[3] = { "Small", "Medium", "Large" };
		if (row_num(a, c, y, "Amount:", uid("fe.rpa", 0), &p->base.amount, -999.0f, 999.0f, 1.0f, "%", 0)) ch = true;
		if (ui_dropdown(u, uid("fe.rps", 0), gui_dialog_field(a, c, y, "Size:", S(u, 120)), rs, 3, &p->quality, NULL)) ch = true;
	} else if (k == FILTER_SPHERIZE) {
		static const char *sm[3] = { "Normal", "Horizontal Only", "Vertical Only" };
		if (row_num(a, c, y, "Amount:", uid("fe.spa", 0), &p->base.amount, -100.0f, 100.0f, 1.0f, "%", 0)) ch = true;
		if (ui_dropdown(u, uid("fe.spm", 0), gui_dialog_field(a, c, y, "Mode:", S(u, 150)), sm, 3, &p->mode, NULL)) ch = true;
	} else if (k == FILTER_TWIRL) {
		if (row_num(a, c, y, "Angle:", uid("fe.tw", 0), &p->angle, -999.0f, 999.0f, 1.0f, "deg", 0)) ch = true;
	} else if (k == FILTER_SHEAR) {
		float bend = p->shear_y[2] * 100.0f;
		if (row_num(a, c, y, "Mid Shift:", uid("fe.shw", 0), &bend, -100.0f, 100.0f, 1.0f, "%", 0)) { p->shear_y[2] = bend * 0.01f; ch = true; }
		if (ui_dropdown(u, uid("fe.she", 0), gui_dialog_field(a, c, y, "Undefined:", S(u, 150)), e_names, 3, &p->edge, NULL)) ch = true;
	} else if (k == FILTER_WAVE) {
		static const char *wt[3] = { "Sine", "Triangle", "Square" };
		float wg = (float)p->waves;
		if (row_num(a, c, y, "Generators:", uid("fe.wg", 0), &wg, 1.0f, 16.0f, 0.2f, "", 0)) { p->waves = (int)lroundf(wg); ch = true; }
		if (row_num(a, c, y, "Wavelength:", uid("fe.ww", 0), &p->wl_max, 5.0f, 500.0f, 1.0f, "", 0)) { p->wl_min = p->wl_max * 0.25f; ch = true; }
		if (row_num(a, c, y, "Amplitude:", uid("fe.wa", 0), &p->amp_max, 1.0f, 200.0f, 1.0f, "", 0)) { p->amp_min = p->amp_max * 0.25f; ch = true; }
		if (ui_dropdown(u, uid("fe.wt", 0), gui_dialog_field(a, c, y, "Type:", S(u, 120)), wt, 3, &p->mode, NULL)) ch = true;
		if (ui_dropdown(u, uid("fe.we", 0), gui_dialog_field(a, c, y, "Undefined:", S(u, 150)), e_names, 3, &p->edge, NULL)) ch = true;
	} else if (k == FILTER_ZIGZAG) {
		static const char *zm[3] = { "Around Center", "Out From Center", "Pond Ripples" };
		float zr = (float)p->waves;
		if (row_num(a, c, y, "Amount:", uid("fe.za", 0), &p->base.amount, -100.0f, 100.0f, 1.0f, "%", 0)) ch = true;
		if (row_num(a, c, y, "Ridges:", uid("fe.zr", 0), &zr, 1.0f, 20.0f, 0.2f, "", 0)) { p->waves = (int)lroundf(zr); ch = true; }
		if (ui_dropdown(u, uid("fe.zs", 0), gui_dialog_field(a, c, y, "Style:", S(u, 150)), zm, 3, &p->mode, NULL)) ch = true;
	} else if (k == FILTER_DISPLACE) {
		if (row_num(a, c, y, "Horiz Scale:", uid("fe.dx", 0), &p->dx, -100.0f, 100.0f, 1.0f, "%", 0)) ch = true;
		if (row_num(a, c, y, "Vert Scale:", uid("fe.dy", 0), &p->dy, -100.0f, 100.0f, 1.0f, "%", 0)) ch = true;
		if (ui_checkbox(u, uid("fe.dst", 0), gui_dialog_row(a, c, y, S(u, 26)), "Stretch To Fit", &p->stretch)) ch = true;
		if (ui_text_button(u, uid("fe.dmap", 0), gui_dialog_row(a, c, y, S(u, 28)), "Choose Displacement Map...", false, true)) { if (pick_displace_map(a)) ch = true; }
	} else if (k == FILTER_FIBERS) {
		if (row_num(a, c, y, "Variance:", uid("fe.fv", 0), &p->wl_min, 1.0f, 64.0f, 1.0f, "", 0)) ch = true;
		if (row_num(a, c, y, "Strength:", uid("fe.fs", 0), &p->base.amount, 1.0f, 64.0f, 1.0f, "", 0)) ch = true;
		if (ui_text_button(u, uid("fe.frnd", 0), gui_dialog_row(a, c, y, S(u, 28)), "Randomize", false, true)) { p->base.seed += 137u; ch = true; }
	} else if (k == FILTER_LENS_FLARE) {
		static const char *lt[4] = { "50-300mm Zoom", "35mm Prime", "105mm Prime", "Movie Prime" };
		float cxp = p->cx * 100.0f, cyp = p->cy * 100.0f;
		if (row_num(a, c, y, "Brightness:", uid("fe.lfb", 0), &p->base.amount, 10.0f, 300.0f, 1.0f, "%", 0)) ch = true;
		if (ui_dropdown(u, uid("fe.lfl", 0), gui_dialog_field(a, c, y, "Lens Type:", S(u, 150)), lt, 4, &p->lens, NULL)) ch = true;
		if (row_num(a, c, y, "Center X:", uid("fe.lfx", 0), &cxp, 0.0f, 100.0f, 0.5f, "%", 0)) { p->cx = cxp * 0.01f; ch = true; }
		if (row_num(a, c, y, "Center Y:", uid("fe.lfy", 0), &cyp, 0.0f, 100.0f, 0.5f, "%", 0)) { p->cy = cyp * 0.01f; ch = true; }
	} else if (k == FILTER_EMBOSS) {
		if (row_num(a, c, y, "Angle:", uid("fe.ema", 0), &p->angle, -180.0f, 180.0f, 1.0f, "deg", 0)) ch = true;
		if (row_num(a, c, y, "Height:", uid("fe.emh", 0), &p->distance, 1.0f, 32.0f, 0.5f, "px", 0)) ch = true;
		if (row_num(a, c, y, "Amount:", uid("fe.emm", 0), &p->base.amount, 1.0f, 500.0f, 1.0f, "%", 0)) ch = true;
	} else if (k == FILTER_MINIMUM || k == FILTER_MAXIMUM) {
		static const char *pr[2] = { "Squareness", "Roundness" };
		if (row_num(a, c, y, "Radius:", uid("fe.mmr", 0), &p->base.radius, 1.0f, 20.0f, 0.5f, "px", 0)) ch = true;
		if (ui_dropdown(u, uid("fe.mmp", 0), gui_dialog_field(a, c, y, "Preserve:", S(u, 140)), pr, 2, &p->preserve, NULL)) ch = true;
	} else if (k == FILTER_OFFSET) {
		if (row_num(a, c, y, "Horizontal:", uid("fe.ofx", 0), &p->dx, -2000.0f, 2000.0f, 1.0f, "px", 0)) ch = true;
		if (row_num(a, c, y, "Vertical:", uid("fe.ofy", 0), &p->dy, -2000.0f, 2000.0f, 1.0f, "px", 0)) ch = true;
		if (ui_dropdown(u, uid("fe.ofe", 0), gui_dialog_field(a, c, y, "Undefined:", S(u, 160)), e_names, 3, &p->edge, NULL)) ch = true;
	} else if (k == FILTER_DEINTERLACE) {
		static const char *fields[2] = { "Odd Fields", "Even Fields" }, *by[2] = { "Duplication", "Interpolation" };
		if (ui_dropdown(u, uid("fe.dif", 0), gui_dialog_field(a, c, y, "Eliminate:", S(u, 140)), fields, 2, &p->mode, NULL)) ch = true;
		if (ui_dropdown(u, uid("fe.dib", 0), gui_dialog_field(a, c, y, "New Fields:", S(u, 140)), by, 2, &p->quality, NULL)) ch = true;
	} else if (k == FILTER_VKEI) {
		static const char *tints[2] = { "Mint", "Ice Blue" };
		if (ui_dropdown(u, uid("fe.vkt", 0), gui_dialog_field(a, c, y, "Skin Tint:", S(u, 120)), tints, 2, &p->mode, NULL)) ch = true;
		if (row_num(a, c, y, "Strength:", uid("fe.vks", 0), &p->base.amount, 0.0f, 100.0f, 1.0f, "%", 0)) ch = true;
		if (row_num(a, c, y, "Pale Skin:", uid("fe.vkp", 0), &p->wl_min, 0.0f, 200.0f, 1.0f, "%", 0)) ch = true;
		if (row_num(a, c, y, "Reds:", uid("fe.vkr", 0), &p->wl_max, 0.0f, 200.0f, 1.0f, "%", 0)) ch = true;
		if (row_num(a, c, y, "Contrast:", uid("fe.vkc", 0), &p->amp_min, 0.0f, 150.0f, 1.0f, "%", 0)) ch = true;
		if (row_num(a, c, y, "Glow:", uid("fe.vkg", 0), &p->amp_max, 0.0f, 200.0f, 1.0f, "%", 0)) ch = true;
		if (row_num(a, c, y, "Glow Size:", uid("fe.vkz", 0), &p->base.radius, 1.0f, 100.0f, 0.5f, "px", 0)) ch = true;
		if (row_num(a, c, y, "Grain:", uid("fe.vkn", 0), &p->noise, 0.0f, 200.0f, 1.0f, "%", 0)) ch = true;
	} else if (is_photo_kind(k)) {
		if (draw_filter_controls_photo(a, c, y, p)) ch = true;
	} else if (k == FILTER_CUSTOM) {
		for (int kr = 0; kr < 5; kr++) {
			Rect row = gui_dialog_row(a, c, y, S(u, 24));
			int cw = (rect_w(row) - S(u, 12)) / 5;
			for (int kc = 0; kc < 5; kc++) {
				Rect cell = rect_xywh(row.x0 + kc * (cw + S(u, 3)), row.y0, cw, S(u, 22));
				if (ui_number(u, uid("fe.ck", kr * 5 + kc), cell, &p->kernel[kr * 5 + kc], -99.0f, 99.0f, 0.25f, "", 0)) ch = true;
			}
		}
		if (row_num(a, c, y, "Scale:", uid("fe.cs", 0), &p->scale, -999.0f, 999.0f, 0.25f, "", 0)) ch = true;
		if (row_num(a, c, y, "Offset:", uid("fe.co", 0), &p->offset, -999.0f, 999.0f, 1.0f, "", 0)) ch = true;
	}
	return ch;
}

bool gui_filter_handle_command(App *a, const char *id) {
	const char *real = gui_alias(id);
	if (!strcmp(real, "filter.lastFilter")) {
		if (!a->has_last_filter || !a->s.doc) return true;
		if (a->last_filter_is_gallery) {
			gui_gallery_replay_last(a);
			return true;
		}
		FilterExParams p = a->last_filter_params;
		if (p.base.kind == FILTER_CLOUDS || p.base.kind == FILTER_DIFF_CLOUDS || p.base.kind == FILTER_FIBERS) p.base.seed += 17u;
		apply_ex_on_target(a, &p, true, false);
		return true;
	}
	if (!strcmp(real, "filter.filterGallery")) {
		gui_open_filter_gallery(a);
		return true;
	}
	if (!strcmp(real, "filter.liquify")) {
		gui_open_liquify_dialog(a);
		return true;
	}
	int ki = filter_kind_from_id(real);
	if (ki < 0) return false;
	FilterKind k = (FilterKind)ki;
	if (!filter_ex_has_dialog(k)) {
		FilterExParams p;
		filter_ex_defaults(k, &p);
		if (k == FILTER_CLOUDS || k == FILTER_DIFF_CLOUDS) p.base.seed = a->f_mem[k].base.seed + 1u;
		a->f_mem[k] = p;
		a->last_filter_kind = (int)k; a->last_filter_params = p; a->has_last_filter = true; a->last_filter_is_gallery = false;
		apply_ex_on_target(a, &p, true, false);
		return true;
	}
	if (k >= 0 && k < FILTER_KIND_COUNT && !a->f_seen_ex[k]) {
		a->f_seen_ex[k] = true;
		filter_ex_defaults(k, &a->f_mem[k]);
	}
	a->filter = (int)k;
	a->f_cur = a->f_mem[k];
	a->f_smart_editing = false;
	a->f_smart_prev_active = false;
	a->f_smart_prev_idx = -1;
	a->f_preview = true;
	Rect r; bool masked;
	if (!filter_target_rect(a, k, &r, &masked)) {
		/* say so now, not after the user set the dialog up for nothing */
		if (a->s.sv.message) a->s.sv.message(a->s.sv.app, "cphoto", NO_TARGET);
		return true;
	}
	snap_capture(a, r, masked);
	apply_ex_on_target(a, &a->f_cur, false, false);
	a->dialog = DLG_FILTER; a->dlg_readonly = false; a->ui.focus = 0;
	gui_blur_pins_reset();
	return true;
}

void gui_dlg_filter_ex(App *a) {
	Ui *u = &a->ui;
	FilterKind k = (FilterKind)a->filter;
	int rows = (k == FILTER_CAMERA_RAW) ? 11 : (k == FILTER_CUSTOM) ? 8 : (k == FILTER_LENS_BLUR || k == FILTER_WAVE) ? 6 : 4;
	if (k == FILTER_OIL_PAINT) rows = 6;
	else if (k == FILTER_DIFFUSE) rows = 3;
	else if (k == FILTER_EXTRUDE) rows = 5;
	else if (k == FILTER_TILES) rows = 4;
	else if (k == FILTER_TRACE_CONTOUR) rows = 3;
	else if (k == FILTER_IRIS_BLUR) rows = 8;
	else if (k == FILTER_TILT_SHIFT) rows = 6;
	else if (k == FILTER_FIELD_BLUR) rows = 2;
	else if (k == FILTER_PATH_BLUR) rows = 3;
	else if (k == FILTER_SPIN_BLUR) rows = 5;
	else if (k == FILTER_LIGHTING_EFFECTS)   /* lighting_controls: by light type and texture */
		rows = 10 + (a->f_cur.i45[0] == LIGHT_SPOT ? 7 : a->f_cur.i45[0] == LIGHT_POINT ? 4 : 2) + (a->f_cur.i45[1] ? 2 : 0);
	const char *note = gui_m45_note(k);
	if (note) rows += 2;
	char title[96];
	snprintf(title, sizeof title, "%s%s", filter_ex_name(k), note ? " (approximation)" : "");
	int w = S(u, k == FILTER_CUSTOM ? 460.0f : 420.0f), h = S(u, 118) + rows * S(u, 32), y = 0;
	/* Blur Gallery: the pins are edited on the image, so it stays undimmed under them */
	bool pins = gui_blur_pins_kind(k);
	Rect target = rect_make(0, 0, 0, 0);
	bool masked = false;
	if (pins && filter_target_rect(a, k, &target, &masked)) gui_blur_pins_draw(a, k, &a->f_cur, target);
	Rect c = pins ? gui_dialog_begin_nodim(a, title, w, h, &y) : gui_dialog_begin(a, title, w, h, &y);
	ui_disabled_push(u, a->dlg_readonly);
	bool ch = draw_filter_controls(a, c, &y, &a->f_cur);
	if (pins && !rect_is_empty(target) && gui_blur_pins_input(a, k, &a->f_cur, target, c) == BLUR_PINS_DONE) ch = true;
	if (note) {
		Rect nr = gui_dialog_row(a, c, &y, S(u, 20));
		draw_text(&u->fb, nr, note, FONT_SMALL, u->t.text_dim, ALIGN_LEFT);
	}
	bool prev_ch = ui_checkbox(u, uid("fe.prev", 0), gui_dialog_row(a, c, &y, S(u, 26)), "Preview", &a->f_preview);
	ui_disabled_pop(u);
	if ((ch && a->f_preview) || prev_ch) {
		if (a->f_preview) apply_ex_on_target(a, &a->f_cur, false, true);
		else snap_restore(a);
	}
	int res = gui_dialog_buttons(a, c, uid("fe.btn", 0));
	if (res == 2) {
		filter_ex_defaults(k, &a->f_cur);
		if (a->f_preview) apply_ex_on_target(a, &a->f_cur, false, true);
	} else if (res > 0) {
		const Layer *al = a->s.doc ? doc_active(a->s.doc) : NULL;
		if (al && al->kind == LAYER_SMART && !a->s.mask_edit) {
			if (a->f_smart_prev_active) {
				if (a->f_smart_editing)
					layer_smart_set_filter(&a->s, a->s.doc->active, a->f_smart_edit_idx, &a->f_cur, sizeof a->f_cur);
				else
					history_push(&a->s, filter_ex_name(k));
			} else {
				apply_ex_on_target(a, &a->f_cur, true, false);
			}
			a->f_smart_editing = false;
			a->f_smart_prev_active = false;
			a->f_smart_prev_idx = -1;
		} else {
			bool applied = (a->f_preview && a->f_snap_active) || apply_ex_on_target(a, &a->f_cur, false, false);
			if (applied) history_push(&a->s, filter_ex_name(k));
		}
		if (note) snprintf(a->s.status, sizeof a->s.status, "%s applied (approximation)", filter_ex_name(k));
		a->f_mem[k] = a->f_cur;
		a->last_filter_kind = (int)k; a->last_filter_params = a->f_cur; a->has_last_filter = true; a->last_filter_is_gallery = false;
		snap_free(a);
		a->dialog = DLG_NONE;
	} else if (res < 0) {
		snap_restore(a);
		a->f_smart_editing = false;
		a->f_smart_prev_active = false;
		a->f_smart_prev_idx = -1;
		snap_free(a);
		a->dialog = DLG_NONE;
	}
}
