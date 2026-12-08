/* Filter Gallery dialog state, proxy capture, 80x56 thumbnail cache, and commit/replay (L6). */
#define PC_MEM_TAG MEM_UI
#include "gui_dlg_gallery.h"
#include "trace/trace.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

GalleryDlgState g_gal;
static GalleryStack g_gal_last;
static bool g_gal_has_last = false;

static void build_thumb_sample(void) {
	if (g_gal.thumb_src_ready) return;
	for (int y = 0; y < FG_THUMB_H; y++) {
		for (int x = 0; x < FG_THUMB_W; x++) {
			int r1 = 12 + abs(x - 22) / 2, r2 = 19 + abs(x - 58) / 3;
			int ridge = r1 < r2 ? r1 : r2;
			float r, g, b;
			if (y >= 37) {
				float water = (float)(FG_THUMB_H - y) / (float)(FG_THUMB_H - 37);
				r = 0.06f + 0.14f * water; g = 0.24f + 0.25f * water; b = 0.32f + 0.26f * water;
			} else if (y >= ridge) {
				if (y < ridge + 5) { r = 0.84f; g = 0.89f; b = 0.94f; }
				else { r = 0.17f; g = 0.31f; b = 0.27f; }
			} else if ((x - 58) * (x - 58) + (y - 11) * (y - 11) <= 36) {
				r = 0.98f; g = 0.65f; b = 0.17f;
			} else {
				float sky = (float)y / 37.0f;
				r = 0.12f + 0.48f * sky; g = 0.32f + 0.37f * sky; b = 0.66f + 0.19f * sky;
			}
			size_t idx = ((size_t)y * FG_THUMB_W + (size_t)x) * 4u;
			g_gal.thumb_src[idx + 0] = r; g_gal.thumb_src[idx + 1] = g;
			g_gal.thumb_src[idx + 2] = b; g_gal.thumb_src[idx + 3] = 1.0f;
		}
	}
	g_gal.thumb_src_ready = true;
}

const uint32_t *gui_gallery_get_thumb(GalleryFilterKind k) {
	if ((int)k < 0 || (int)k >= FG_FILTER_COUNT) k = FG_COLORED_PENCIL;
	if (g_gal.thumb_ready[k]) {
		PC_COUNT(C_GALLERY_THUMB_HIT, 1);
		return g_gal.thumb_px[k];
	}
	PC_COUNT(C_GALLERY_THUMB_MISS, 1);
	build_thumb_sample();
	float out[FG_THUMB_W * FG_THUMB_H * 4];
	GalleryEffect e;
	fg_effect_default(&e, k);
	FilterPass fp = { g_gal.thumb_src, out, FG_THUMB_W, FG_THUMB_H, 0, 0, 0, 0, FG_THUMB_W, FG_THUMB_H };
	if (!fg_apply_effect(&e, &fp, 0, 0, FG_THUMB_W, FG_THUMB_H))
		memcpy(out, g_gal.thumb_src, sizeof out);
	for (int i = 0; i < FG_THUMB_W * FG_THUMB_H; i++) {
		int r = iclamp((int)(fclamp(out[i * 4 + 0], 0.0f, 1.0f) * 255.0f + 0.5f), 0, 255);
		int g = iclamp((int)(fclamp(out[i * 4 + 1], 0.0f, 1.0f) * 255.0f + 0.5f), 0, 255);
		int b = iclamp((int)(fclamp(out[i * 4 + 2], 0.0f, 1.0f) * 255.0f + 0.5f), 0, 255);
		g_gal.thumb_px[k][i] = 0xFF000000u | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
	}
	g_gal.thumb_ready[k] = true;
	return g_gal.thumb_px[k];
}

void gui_gallery_free(void) {
	xfree(g_gal.src_rgba); g_gal.src_rgba = NULL;
	xfree(g_gal.dst_rgba); g_gal.dst_rgba = NULL;
	g_gal.pw = g_gal.ph = 0;
	g_gal.active = false;
}

void gui_gallery_apply_colors(GalleryEffect *e) {
	if (!e) return;
	memcpy(e->foreground, g_gal.fg, 16);
	memcpy(e->background, g_gal.bg, 16);
}

void gui_gallery_reset_stack(void) {
	g_gal.stack = g_gal.orig_stack;
	if (g_gal.sel_idx >= g_gal.stack.n_effects) g_gal.sel_idx = imax(0, g_gal.stack.n_effects - 1);
	g_gal.dirty = true;
}

void gui_gallery_render_preview(void) {
	if (!g_gal.src_rgba || !g_gal.dst_rgba || g_gal.pw <= 0 || g_gal.ph <= 0) return;
	PC_ZONE_BEGIN("ui.gallery.preview", CAT_UI);
	FilterPass fp = { g_gal.src_rgba, g_gal.dst_rgba, g_gal.pw, g_gal.ph, 0, 0, 0, 0, g_gal.pw, g_gal.ph };
	if (!fg_apply_stack(&g_gal.stack, &fp, 0, 0, g_gal.pw, g_gal.ph))
		memcpy(g_gal.dst_rgba, g_gal.src_rgba, (size_t)g_gal.pw * (size_t)g_gal.ph * 4u * sizeof(float));
	g_gal.dirty = false;
	PC_ZONE_END();
}

static bool capture_proxy_surface(const Surface *sf, Rect r) {
	int rw = rect_w(r), rh = rect_h(r);
	if (rw <= 0 || rh <= 0) return false;
	g_gal.pw = rw >= rh ? imin(rw, FG_PROXY_MAX) : imax(1, (rw * FG_PROXY_MAX) / rh);
	g_gal.ph = rh > rw ? imin(rh, FG_PROXY_MAX) : imax(1, (rh * FG_PROXY_MAX) / rw);
	size_t full_n = (size_t)rw * (size_t)rh, prox_n = (size_t)g_gal.pw * (size_t)g_gal.ph;
	float *full = xmalloc_try(full_n * 4u * sizeof(float));
	g_gal.src_rgba = xmalloc_try(prox_n * 4u * sizeof(float));
	g_gal.dst_rgba = xmalloc_try(prox_n * 4u * sizeof(float));
	if (!g_gal.src_rgba || !g_gal.dst_rgba) { xfree(full); gui_gallery_free(); return false; }
	if (full) {
		surface_read_rgba_region(sf, r, full);
		for (int y = 0; y < g_gal.ph; y++) {
			int sy = iclamp((y * rh) / g_gal.ph, 0, rh - 1);
			for (int x = 0; x < g_gal.pw; x++) {
				int sx = iclamp((x * rw) / g_gal.pw, 0, rw - 1);
				memcpy(g_gal.src_rgba + ((size_t)y * (size_t)g_gal.pw + (size_t)x) * 4u,
				       full + ((size_t)sy * (size_t)rw + (size_t)sx) * 4u, 16);
			}
		}
		xfree(full);
	} else {
		Rect row_r = rect_make(r.x0, r.y0, r.x1, r.y0 + 1);
		float *row = xmalloc_try((size_t)rw * 4u * sizeof(float));
		if (!row) { gui_gallery_free(); return false; }
		for (int y = 0; y < g_gal.ph; y++) {
			int sy = iclamp((y * rh) / g_gal.ph, 0, rh - 1);
			row_r.y0 = r.y0 + sy; row_r.y1 = row_r.y0 + 1;
			surface_read_rgba_region(sf, row_r, row);
			for (int x = 0; x < g_gal.pw; x++) {
				int sx = iclamp((x * rw) / g_gal.pw, 0, rw - 1);
				memcpy(g_gal.src_rgba + ((size_t)y * (size_t)g_gal.pw + (size_t)x) * 4u,
				       row + (size_t)sx * 4u, 16);
			}
		}
		xfree(row);
	}
	memcpy(g_gal.dst_rgba, g_gal.src_rgba, prox_n * 4u * sizeof(float));
	return true;
}

static void init_dialog_session(App *a, const GalleryStack *initial, int smart_layer, int smart_idx, Rect r, bool masked) {
	Document *d = a->s.doc;
	g_gal.active = true;
	g_gal.dirty = true;
	g_gal.fit_mode = true;
	g_gal.zoom = 1.0f;
	g_gal.pan_x = g_gal.pan_y = 0.0f;
	g_gal.panning = false;
	g_gal.smart_layer = smart_layer;
	g_gal.smart_idx = smart_idx;
	g_gal.stack_scroll = 0.0f;
	g_gal.stack_shown_sel = -1;
	g_gal.masked = masked;
	g_gal.target_rect = r;
	g_gal.doc_rect = doc_bounds(d);
	g_gal.browser_scroll = 0.0f;
	memcpy(g_gal.fg, a->s.fg, 16);
	memcpy(g_gal.bg, a->s.bg, 16);
	if (initial && initial->n_effects > 0) {
		g_gal.stack = *initial;
	} else {
		g_gal.stack.n_effects = 1;
		fg_effect_default(&g_gal.stack.effects[0], FG_COLORED_PENCIL);
		gui_gallery_apply_colors(&g_gal.stack.effects[0]);
	}
	g_gal.orig_stack = g_gal.stack;
	g_gal.sel_idx = 0;
	memset(g_gal.cat_open, 0, sizeof g_gal.cat_open);
	g_gal.cat_open[fg_filter_def(g_gal.stack.effects[0].filter)->cat] = true;
	a->dialog = DLG_FILTER_GALLERY;
	a->dlg_readonly = false;
	a->ui.focus = 0;
}

void gui_open_filter_gallery(App *a) {
	if (!a || !a->s.doc) return;
	Rect r; bool masked = false;
	if (!engine_filter_target_rect(&a->s, FILTER_GALLERY, &r, &masked)) {
		if (a->s.sv.message)
			a->s.sv.message(a->s.sv.app, "cphoto", "Could not open Filter Gallery because the target is hidden, locked or empty.");
		return;
	}
	const Layer *l = doc_active(a->s.doc);
	const Surface *sf = masked ? &l->mask : &l->pixels;
	gui_gallery_free();
	if (!capture_proxy_surface(sf, r)) {
		if (a->s.sv.message) a->s.sv.message(a->s.sv.app, "cphoto", "Not enough memory to open Filter Gallery.");
		return;
	}
	GalleryStack st;
	if (g_gal_has_last) {
		st = g_gal_last;
		for (int i = 0; i < st.n_effects; i++) {
			memcpy(st.effects[i].foreground, a->s.fg, 16);
			memcpy(st.effects[i].background, a->s.bg, 16);
		}
	} else {
		memset(&st, 0, sizeof st);
	}
	init_dialog_session(a, &st, -1, -1, r, masked);
}

void gui_open_filter_gallery_smart(App *a, int layer_idx, int f_idx) {
	Document *d = a ? a->s.doc : NULL;
	if (!d || layer_idx < 0 || layer_idx >= d->nlayers) return;
	const Layer *l = d->layers[layer_idx];
	if (!l || l->kind != LAYER_SMART || !l->smart || f_idx < 0 || f_idx >= l->smart->n_filters) return;
	const SmartFilterEntry *fe = &l->smart->filters[f_idx];
	if (fe->kind != FILTER_GALLERY) return;
	layer_select(&a->s, layer_idx);
	Surface below;
	bool has_below = smart_render_below_filter(d, l, f_idx, &below);
	const Surface *src_sf = has_below ? &below : &l->pixels;
	Rect r = rect_isect(surface_tile_bounds(src_sf), doc_bounds(d));
	if (rect_is_empty(r)) r = doc_bounds(d);
	gui_gallery_free();
	bool cap_ok = capture_proxy_surface(src_sf, r);
	if (has_below) surface_free(&below);
	if (!cap_ok) {
		if (a->s.sv.message) a->s.sv.message(a->s.sv.app, "cphoto", "Not enough memory to open Filter Gallery.");
		return;
	}
	SmartGalleryBlob blob; GalleryStack st;
	memcpy(&blob, fe->params, sizeof blob);
	fg_smart_unpack(&blob, &st);
	init_dialog_session(a, &st, layer_idx, f_idx, r, false);
}

void gui_gallery_commit(App *a) {
	if (!a || !a->s.doc) { gui_gallery_free(); a->dialog = DLG_NONE; return; }
	bool any = false;
	for (int i = 0; i < g_gal.stack.n_effects; i++)
		if (g_gal.stack.effects[i].visible) { any = true; break; }
	if (any) {
		char err[256] = {0};
		bool ok = true;
		const Layer *al = doc_active(a->s.doc);
		bool smart = g_gal.smart_layer >= 0 || (!g_gal.masked && al && al->kind == LAYER_SMART);
		if (smart && g_gal.stack.n_effects > FG_SMART_MAX_EFFECTS && a->s.sv.message) /* fg_smart_pack keeps the first ones */
			a->s.sv.message(a->s.sv.app, "cphoto", "A Smart Filter keeps up to 9 Filter Gallery effects: the ones after the 9th were not kept.");
		if (g_gal.smart_layer >= 0 && g_gal.smart_idx >= 0) {
			SmartGalleryBlob blob;
			fg_smart_pack(&g_gal.stack, &blob);
			ok = layer_smart_set_filter(&a->s, g_gal.smart_layer, g_gal.smart_idx, &blob, sizeof blob);
		} else {
			ok = engine_filter_apply_gallery(&a->s, &g_gal.stack, true, err, sizeof err);
		}
		if (!ok && err[0] && a->s.sv.message) a->s.sv.message(a->s.sv.app, "cphoto", err);
		if (ok) {
			g_gal_last = g_gal.stack;
			g_gal_has_last = true;
			a->has_last_filter = true;
			a->last_filter_kind = (int)FILTER_GALLERY;
			a->last_filter_is_gallery = true;
		}
	}
	gui_gallery_free();
	a->dialog = DLG_NONE;
}

bool gui_gallery_replay_last(App *a) {
	if (!a || !a->s.doc || !g_gal_has_last) return false;
	GalleryStack st = g_gal_last;
	for (int i = 0; i < st.n_effects; i++) {
		memcpy(st.effects[i].foreground, a->s.fg, 16);
		memcpy(st.effects[i].background, a->s.bg, 16);
	}
	char err[256] = {0};
	if (!engine_filter_apply_gallery(&a->s, &st, true, err, sizeof err) && err[0] && a->s.sv.message)
		a->s.sv.message(a->s.sv.app, "cphoto", err);
	return true;
}
