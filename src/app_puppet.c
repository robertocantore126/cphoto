/* Interactive PhotoCraft ARAP Puppet Warp (edit.puppetWarp) & 4x4 Bezier Mesh Warp (edit.transform.warp). */
#define PC_MEM_TAG MEM_UI
#include "app.h"
#include "trace/trace.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

#define PW_MAX_PINS 64
#define PW_PREV_MAX 360

typedef enum { WARP_UI_NONE = 0, WARP_UI_PUPPET, WARP_UI_MESH } WarpUiKind;

static struct {
	WarpUiKind kind;
	uint64_t doc_id;
	int layer_idx;
	Tool tool_at_open;
	Rect src_rect;
	int ox, oy;
	float *src_px, *dst_px;
	int pw, ph;
	float scale;
	bool prev_dirty;
	/* ARAP Puppet Warp state */
	PuppetSession *ps;
	PuppetPin pins[PW_MAX_PINS];
	int npins, sel_pin;
	PuppetMode mode;
	PuppetDensity density;
	float expansion;
	bool show_mesh;
	bool rotating_pin;
	double rot_ang0, rot_start;
	/* Mesh Warp state */
	float cp[16][2];
	int sel_cp, preset;
	float bend;
	/* Drag state */
	bool dragging;
	double drag_x0, drag_y0;
} g_pw = { .mode = PUPPET_NORMAL, .density = PUPPET_DENSITY_NORMAL, .expansion = 2.0f,
	.show_mesh = true, .sel_pin = -1, .sel_cp = -1, .bend = 0.5f };

bool app_puppet_active(const App *a) {
	return g_pw.kind != WARP_UI_NONE && a && a->s.doc && a->s.doc->id == g_pw.doc_id;
}

static void pw_free_bufs(void) {
	xfree(g_pw.src_px); g_pw.src_px = NULL;
	xfree(g_pw.dst_px); g_pw.dst_px = NULL;
	op_puppet_session_free(g_pw.ps); g_pw.ps = NULL;
	g_pw.pw = g_pw.ph = 0;
}

void app_puppet_cancel(App *a) {
	if (g_pw.kind == WARP_UI_NONE) return;
	pw_free_bufs();
	g_pw.kind = WARP_UI_NONE;
	g_pw.npins = 0;
	g_pw.sel_pin = -1;
	g_pw.sel_cp = -1;
	g_pw.dragging = false;
	g_pw.rotating_pin = false;
	if (a) a->dirty_chrome = true;
}

static void pw_rebuild_mesh(const Document *d) {
	if (!d || g_pw.layer_idx < 0 || g_pw.layer_idx >= d->nlayers) return;
	const Layer *l = d->layers[g_pw.layer_idx];
	op_puppet_session_free(g_pw.ps);
	Rect sb = surface_content_bounds(&l->pixels);
	if (rect_is_empty(sb)) sb = doc_bounds(d);
	g_pw.ps = op_puppet_session_new(&l->pixels, sb, g_pw.density, (double)g_pw.expansion);
	g_pw.prev_dirty = true;
}

static void pw_capture_source(const Document *d, const Layer *l) {
	pw_free_bufs();
	g_pw.ox = l->ox; g_pw.oy = l->oy;
	Rect b = surface_content_bounds(&l->pixels);
	if (rect_is_empty(b)) b = doc_bounds(d);
	else b = rect_make(b.x0 + l->ox, b.y0 + l->oy, b.x1 + l->ox, b.y1 + l->oy);
	b = rect_isect(b, doc_bounds(d));
	if (rect_is_empty(b)) b = doc_bounds(d);
	g_pw.src_rect = b;
	int sw = imax(rect_w(b), 1), sh = imax(rect_h(b), 1);
	int m = imax(sw, sh);
	g_pw.scale = m > PW_PREV_MAX ? (float)m / (float)PW_PREV_MAX : 1.0f;
	g_pw.pw = imax(1, (int)ceilf((float)sw / g_pw.scale));
	g_pw.ph = imax(1, (int)ceilf((float)sh / g_pw.scale));
	size_t n = (size_t)g_pw.pw * g_pw.ph * 4;
	g_pw.src_px = xmalloc(n * sizeof(float));
	g_pw.dst_px = xmalloc(n * sizeof(float));
	for (int y = 0; y < g_pw.ph; y++) {
		int dy = iclamp(b.y0 + (int)((y + 0.5f) * g_pw.scale), b.y0, b.y1 - 1);
		for (int x = 0; x < g_pw.pw; x++) {
			int dx = iclamp(b.x0 + (int)((x + 0.5f) * g_pw.scale), b.x0, b.x1 - 1);
			surface_read_rgba(&l->pixels, dx - l->ox, dy - l->oy, g_pw.src_px + ((size_t)y * g_pw.pw + x) * 4);
		}
	}
	memcpy(g_pw.dst_px, g_pw.src_px, n * sizeof(float));
	if (g_pw.kind == WARP_UI_PUPPET) pw_rebuild_mesh(d);
	g_pw.prev_dirty = true;
}

static bool pw_start_common(App *a, WarpUiKind kind) {
	if (!a || !a->s.doc) return false;
	Document *d = a->s.doc;
	if (d->active < 0 || d->active >= d->nlayers) return false;
	const Layer *l = d->layers[d->active];
	if (l->kind != LAYER_RASTER && l->kind != LAYER_SMART && l->kind != LAYER_SHAPE) {
		snprintf(a->s.status, sizeof a->s.status, "Warp requires a raster, shape, or smart layer");
		return false;
	}
	if (!doc_layer_can(d, d->active, LOCK_ACT_PAINT, false)) {
		snprintf(a->s.status, sizeof a->s.status, "Layer is locked");
		return false;
	}
	app_transform_cancel(a);
	app_puppet_cancel(a);
	g_pw.kind = kind;
	g_pw.doc_id = d->id;
	g_pw.layer_idx = d->active;
	g_pw.tool_at_open = a->s.tool;
	g_pw.npins = 0; g_pw.sel_pin = -1; g_pw.sel_cp = -1;
	g_pw.dragging = false; g_pw.rotating_pin = false;
	pw_capture_source(d, l);
	a->dirty_chrome = true;
	return true;
}

void app_puppet_start(App *a) {
	if (!pw_start_common(a, WARP_UI_PUPPET)) return;
	snprintf(a->s.status, sizeof a->s.status,
		"Puppet Warp (ARAP): click to place pins, drag to deform, Alt+drag to rotate, Del removes pin, Enter commits");
}

void app_mesh_warp_start(App *a) {
	if (!pw_start_common(a, WARP_UI_MESH)) return;
	g_pw.preset = 0; g_pw.bend = 0.5f;
	op_mesh_warp_preset_grid(WARP_NONE, 0.0f, 0.0f, 0.0f, g_pw.src_rect, g_pw.cp);
	snprintf(a->s.status, sizeof a->s.status, "Mesh Warp: drag handles or pick a preset, Enter commits, Esc cancels");
}

void app_puppet_sync(App *a) {
	if (g_pw.kind == WARP_UI_NONE) return;
	/* like Free Transform (app_transform_sync): another layer drops the warp, another tool applies it */
	if (!a || !a->s.doc || a->s.doc->id != g_pw.doc_id || a->s.doc->active != g_pw.layer_idx) app_puppet_cancel(a);
	else if (a->s.tool != g_pw.tool_at_open) app_puppet_commit(a);
}

bool app_puppet_commit(App *a) {
	if (!app_puppet_active(a)) return false;
	if (a->s.doc->active != g_pw.layer_idx) { app_puppet_cancel(a); return false; } /* the pins belong to the other layer */
	bool ok = false;
	if (g_pw.kind == WARP_UI_PUPPET) {
		if (g_pw.npins > 0) {
			PuppetWarpParams wp = { g_pw.pins, g_pw.npins, g_pw.mode, g_pw.density, (double)g_pw.expansion };
			ok = session_puppet_warp(&a->s, &wp);
		} else {
			snprintf(a->s.status, sizeof a->s.status, "Puppet Warp: no pins placed");
		}
	} else if (g_pw.kind == WARP_UI_MESH) {
		ok = session_mesh_warp(&a->s, g_pw.cp);
	}
	app_puppet_cancel(a);
	return ok;
}

static void pw_rebuild_preview(void) {
	if (!g_pw.prev_dirty || !g_pw.src_px || !g_pw.dst_px) return;
	g_pw.prev_dirty = false;
	if (g_pw.kind == WARP_UI_PUPPET && g_pw.ps) {
		PuppetPin lp[PW_MAX_PINS];
		for (int i = 0; i < g_pw.npins; i++) {
			lp[i] = g_pw.pins[i];
			lp[i].src_x -= g_pw.ox; lp[i].src_y -= g_pw.oy;
			lp[i].dst_x -= g_pw.ox; lp[i].dst_y -= g_pw.oy;
		}
		op_puppet_session_solve(g_pw.ps, lp, g_pw.npins, g_pw.mode, g_pw.dragging ? 12 : 28);
		if (g_pw.npins <= 0)
			memcpy(g_pw.dst_px, g_pw.src_px, (size_t)g_pw.pw * g_pw.ph * 4 * sizeof(float));
		else
			op_puppet_session_preview(g_pw.ps, g_pw.src_px, g_pw.pw, g_pw.ph,
				(double)(g_pw.src_rect.x0 - g_pw.ox), (double)(g_pw.src_rect.y0 - g_pw.oy),
				g_pw.dst_px, g_pw.pw, g_pw.ph,
				(double)(g_pw.src_rect.x0 - g_pw.ox), (double)(g_pw.src_rect.y0 - g_pw.oy),
				(double)g_pw.scale);
	} else if (g_pw.kind == WARP_UI_MESH) {
		op_mesh_warp_buf(g_pw.src_px, g_pw.pw, g_pw.ph, (float)g_pw.src_rect.x0, (float)g_pw.src_rect.y0,
			g_pw.dst_px, g_pw.pw, g_pw.ph, (float)g_pw.src_rect.x0, (float)g_pw.src_rect.y0,
			g_pw.scale, g_pw.cp);
	}
}

static void pw_draw_preview(App *a) {
	pw_rebuild_preview();
	if (!g_pw.dst_px) return;
	Fb *fb = &a->ui.fb;
	double x0, y0, x1, y1;
	app_doc_to_scr(a, g_pw.src_rect.x0, g_pw.src_rect.y0, &x0, &y0);
	app_doc_to_scr(a, g_pw.src_rect.x1, g_pw.src_rect.y1, &x1, &y1);
	Rect cr = rect_isect(a->canvas_r, rect_make((int)floor(fmin(x0, x1)), (int)floor(fmin(y0, y1)),
		(int)ceil(fmax(x0, x1)), (int)ceil(fmax(y0, y1))));
	cr = rect_isect(cr, fb->clip);
	if (rect_is_empty(cr)) return;
	for (int sy = cr.y0; sy < cr.y1; sy++) {
		for (int sx = cr.x0; sx < cr.x1; sx++) {
			double dx, dy;
			app_scr_to_doc(a, sx + 0.5, sy + 0.5, &dx, &dy);
			int px = (int)((dx - g_pw.src_rect.x0) / g_pw.scale);
			int py = (int)((dy - g_pw.src_rect.y0) / g_pw.scale);
			if (px < 0 || py < 0 || px >= g_pw.pw || py >= g_pw.ph) continue;
			const float *p = g_pw.dst_px + ((size_t)py * g_pw.pw + px) * 4;
			int al = (int)(fclamp(p[3], 0.0f, 1.0f) * 255.0f + 0.5f);
			if (al <= 0) continue;
			Color col = rgb((int)(fclamp(p[0], 0, 1) * 255 + 0.5f),
				(int)(fclamp(p[1], 0, 1) * 255 + 0.5f), (int)(fclamp(p[2], 0, 1) * 255 + 0.5f));
			blend_px(fb, sx, sy, col, al);
		}
	}
}

static void pw_draw_puppet_overlay(App *a) {
	Ui *u = &a->ui;
	Fb *fb = &u->fb;
	if (g_pw.show_mesh && g_pw.ps) {
		const PuppetMesh *m = op_puppet_session_mesh(g_pw.ps);
		const double (*dv)[2] = op_puppet_session_deformed(g_pw.ps);
		if (m && dv && m->ntris > 0) {
			Color mc = rgba(110, 195, 255, 115);
			int step = m->ntris > 2500 ? (m->ntris / 2500) : 1;
			for (int t = 0; t < m->ntris; t += step) {
				double sx[3], sy[3];
				for (int k = 0; k < 3; k++) {
					int vi = m->tris[t][k];
					app_doc_to_scr(a, dv[vi][0] + g_pw.ox, dv[vi][1] + g_pw.oy, &sx[k], &sy[k]);
				}
				draw_line(fb, (float)sx[0], (float)sy[0], (float)sx[1], (float)sy[1], 1.0f, mc);
				draw_line(fb, (float)sx[1], (float)sy[1], (float)sx[2], (float)sy[2], 1.0f, mc);
				draw_line(fb, (float)sx[2], (float)sy[2], (float)sx[0], (float)sy[0], 1.0f, mc);
			}
		}
	}
	float r = (float)S(u, 7);
	for (int i = 0; i < g_pw.npins; i++) {
		double sx, sy;
		app_doc_to_scr(a, g_pw.pins[i].dst_x, g_pw.pins[i].dst_y, &sx, &sy);
		bool sel = (i == g_pw.sel_pin);
		if (sel) stroke_circle(fb, (float)sx, (float)sy, r + (float)S(u, 4), 1.5f, u->t.accent);
		fill_circle(fb, (float)sx, (float)sy, r, sel ? u->t.accent : rgb(255, 220, 70));
		stroke_circle(fb, (float)sx, (float)sy, r, 1.5f, rgb(20, 20, 24));
		fill_circle(fb, (float)sx, (float)sy, (float)S(u, 2), rgb(20, 20, 24));
		if (g_pw.pins[i].has_rotate) {
			float rad = (float)(g_pw.pins[i].rotate_deg * (3.14159265358979323846 / 180.0));
			draw_line(fb, (float)sx, (float)sy,
				(float)sx + cosf(rad) * (r + (float)S(u, 10)),
				(float)sy + sinf(rad) * (r + (float)S(u, 10)), 1.5f, u->t.accent);
		}
	}
}

static void pw_draw_mesh_overlay(App *a) {
	Ui *u = &a->ui;
	Fb *fb = &u->fb;
	Color lc = rgba(90, 180, 255, 200);
	const int SEG = 16;
	for (int j = 0; j < 4; j++) {
		float v = (float)j / 3.0f;
		for (int s = 0; s < SEG; s++) {
			float x0, y0, x1, y1; double sx0, sy0, sx1, sy1;
			op_mesh_warp_eval(g_pw.cp, (float)s / SEG, v, &x0, &y0);
			op_mesh_warp_eval(g_pw.cp, (float)(s + 1) / SEG, v, &x1, &y1);
			app_doc_to_scr(a, x0, y0, &sx0, &sy0); app_doc_to_scr(a, x1, y1, &sx1, &sy1);
			draw_line(fb, (float)sx0, (float)sy0, (float)sx1, (float)sy1, (j == 0 || j == 3) ? 1.5f : 1.0f, lc);
		}
	}
	for (int i = 0; i < 4; i++) {
		float u0 = (float)i / 3.0f;
		for (int s = 0; s < SEG; s++) {
			float x0, y0, x1, y1; double sx0, sy0, sx1, sy1;
			op_mesh_warp_eval(g_pw.cp, u0, (float)s / SEG, &x0, &y0);
			op_mesh_warp_eval(g_pw.cp, u0, (float)(s + 1) / SEG, &x1, &y1);
			app_doc_to_scr(a, x0, y0, &sx0, &sy0); app_doc_to_scr(a, x1, y1, &sx1, &sy1);
			draw_line(fb, (float)sx0, (float)sy0, (float)sx1, (float)sy1, (i == 0 || i == 3) ? 1.5f : 1.0f, lc);
		}
	}
	for (int k = 0; k < 16; k++) {
		double sx, sy; app_doc_to_scr(a, g_pw.cp[k][0], g_pw.cp[k][1], &sx, &sy);
		bool corner = (k == 0 || k == 3 || k == 12 || k == 15), sel = (k == g_pw.sel_cp);
		float r = (float)S(u, corner ? 6 : 5);
		fill_circle(fb, (float)sx, (float)sy, r, sel ? u->t.accent : (corner ? rgb(255, 255, 255) : rgb(180, 225, 255)));
		stroke_circle(fb, (float)sx, (float)sy, r, 1.5f, rgb(20, 24, 32));
	}
}

void app_puppet_draw(App *a) {
	if (!app_puppet_active(a)) return;
	PC_ZONE_BEGIN("ui.puppet_overlay", CAT_UI);
	fb_set_clip(&a->ui.fb, a->canvas_r);
	pw_draw_preview(a);
	if (g_pw.kind == WARP_UI_PUPPET) pw_draw_puppet_overlay(a);
	else pw_draw_mesh_overlay(a);
	fb_reset_clip(&a->ui.fb);
	PC_ZONE_END();
}

static void find_source_pos(double dx, double dy, double *sx, double *sy) {
	*sx = dx; *sy = dy;
	if (!g_pw.ps) return;
	const PuppetMesh *m = op_puppet_session_mesh(g_pw.ps);
	const double (*dv)[2] = op_puppet_session_deformed(g_pw.ps);
	if (!m || !dv) return;
	double lx = dx - g_pw.ox, ly = dy - g_pw.oy;
	for (int t = 0; t < m->ntris; t++) {
		const double *p0 = dv[m->tris[t][0]], *p1 = dv[m->tris[t][1]], *p2 = dv[m->tris[t][2]];
		double det = (p1[0] - p0[0]) * (p2[1] - p0[1]) - (p2[0] - p0[0]) * (p1[1] - p0[1]);
		if (fabs(det) < 1e-12) continue;
		double l1 = ((lx - p0[0]) * (p2[1] - p0[1]) - (p2[0] - p0[0]) * (ly - p0[1])) / det;
		double l2 = ((p1[0] - p0[0]) * (ly - p0[1]) - (lx - p0[0]) * (p1[1] - p0[1])) / det;
		double l0 = 1.0 - l1 - l2;
		if (l0 >= -1e-6 && l1 >= -1e-6 && l2 >= -1e-6) {
			const double *s0 = m->verts[m->tris[t][0]], *s1 = m->verts[m->tris[t][1]], *s2 = m->verts[m->tris[t][2]];
			*sx = l0 * s0[0] + l1 * s1[0] + l2 * s2[0] + g_pw.ox;
			*sy = l0 * s0[1] + l1 * s1[1] + l2 * s2[1] + g_pw.oy;
			return;
		}
	}
}

bool app_puppet_press(App *a, int sx, int sy, int button, int mods) {
	if (!app_puppet_active(a)) return false;
	double dx, dy;
	app_scr_to_doc(a, sx + 0.5, sy + 0.5, &dx, &dy);
	double tol = S(&a->ui, 12) / fmax(a->zoom, 0.05);
	if (g_pw.kind == WARP_UI_PUPPET) {
		int hit = -1; double best = tol;
		for (int i = 0; i < g_pw.npins; i++) {
			double d = hypot(dx - g_pw.pins[i].dst_x, dy - g_pw.pins[i].dst_y);
			if (d <= best) { best = d; hit = i; }
		}
		if (button == 2 && hit >= 0) {
			memmove(&g_pw.pins[hit], &g_pw.pins[hit + 1], (size_t)(g_pw.npins - hit - 1) * sizeof(PuppetPin));
			g_pw.npins--; g_pw.sel_pin = g_pw.npins - 1; g_pw.prev_dirty = true;
			return true;
		}
		if (button != 0) return true;
		if (hit >= 0) {
			g_pw.sel_pin = hit; g_pw.dragging = true;
			g_pw.rotating_pin = (mods & KMOD_ALT) != 0;
			g_pw.rot_ang0 = g_pw.pins[hit].has_rotate ? g_pw.pins[hit].rotate_deg : 0.0;
			g_pw.rot_start = atan2(dy - g_pw.pins[hit].dst_y, dx - g_pw.pins[hit].dst_x) * (180.0 / 3.14159265358979323846);
			g_pw.drag_x0 = dx - g_pw.pins[hit].dst_x; g_pw.drag_y0 = dy - g_pw.pins[hit].dst_y;
		} else if (g_pw.npins < PW_MAX_PINS) {
			double srcx, srcy;
			find_source_pos(dx, dy, &srcx, &srcy);
			PuppetPin *p = &g_pw.pins[g_pw.npins];
			*p = (PuppetPin){ srcx, srcy, dx, dy, false, 0.0, 0 };
			g_pw.sel_pin = g_pw.npins++;
			g_pw.dragging = true; g_pw.rotating_pin = false;
			g_pw.drag_x0 = 0; g_pw.drag_y0 = 0;
			g_pw.prev_dirty = true;
		}
		return true;
	}
	if (button != 0) return true;
	int hit = -1; double best = tol;
	for (int k = 0; k < 16; k++) {
		double d = hypot(dx - g_pw.cp[k][0], dy - g_pw.cp[k][1]);
		if (d <= best) { best = d; hit = k; }
	}
	g_pw.sel_cp = hit; g_pw.dragging = hit >= 0;
	return true;
}

bool app_puppet_motion(App *a, double sx, double sy, int mods) {
	(void)mods;
	if (!app_puppet_active(a) || !g_pw.dragging) return false;
	double dx, dy;
	app_scr_to_doc(a, sx + 0.5, sy + 0.5, &dx, &dy);
	if (g_pw.kind == WARP_UI_PUPPET && g_pw.sel_pin >= 0 && g_pw.sel_pin < g_pw.npins) {
		PuppetPin *p = &g_pw.pins[g_pw.sel_pin];
		if (g_pw.rotating_pin) {
			double ang = atan2(dy - p->dst_y, dx - p->dst_x) * (180.0 / 3.14159265358979323846);
			p->has_rotate = true;
			p->rotate_deg = g_pw.rot_ang0 + (ang - g_pw.rot_start);
		} else {
			p->dst_x = dx - g_pw.drag_x0; p->dst_y = dy - g_pw.drag_y0;
		}
		g_pw.prev_dirty = true;
	} else if (g_pw.kind == WARP_UI_MESH && g_pw.sel_cp >= 0 && g_pw.sel_cp < 16) {
		g_pw.cp[g_pw.sel_cp][0] = (float)dx; g_pw.cp[g_pw.sel_cp][1] = (float)dy;
		g_pw.prev_dirty = true;
	}
	return true;
}

bool app_puppet_release(App *a, int sx, int sy, int mods) {
	(void)sx; (void)sy; (void)mods;
	if (!app_puppet_active(a)) return false;
	if (g_pw.dragging) g_pw.prev_dirty = true; /* refine solve on release */
	g_pw.dragging = false; g_pw.rotating_pin = false;
	return true;
}

bool app_puppet_key(App *a, int vk, int mods) {
	(void)mods;
	if (!app_puppet_active(a)) return false;
	if (vk == VK_RETURN) { app_puppet_commit(a); return true; }
	if (vk == VK_ESCAPE) { app_puppet_cancel(a); return true; }
	if ((vk == VK_DELETE || vk == VK_BACK) && g_pw.kind == WARP_UI_PUPPET &&
		g_pw.sel_pin >= 0 && g_pw.sel_pin < g_pw.npins) {
		memmove(&g_pw.pins[g_pw.sel_pin], &g_pw.pins[g_pw.sel_pin + 1],
			(size_t)(g_pw.npins - g_pw.sel_pin - 1) * sizeof(PuppetPin));
		g_pw.npins--; g_pw.sel_pin = g_pw.npins - 1; g_pw.prev_dirty = true;
		return true;
	}
	return false;
}

static int pw_puppet_opts(App *a, Rect bar, int x, int by, int bh) {
	Ui *u = &a->ui;
	x = gui_label_at(a, x, bar, "Mode:");
	static const char *modes[] = { "Rigid", "Normal", "Distort" };
	int m = (int)g_pw.mode;
	if (ui_dropdown(u, uid("pw.mode", 0), gui_field_at(a, &x, bar, S(u, 80)), modes, 3, &m, NULL)) {
		g_pw.mode = (PuppetMode)m; g_pw.prev_dirty = true;
	}
	x = gui_label_at(a, x, bar, "Density:");
	static const char *dens[] = { "Fewer", "Normal", "More" };
	int dn = (int)g_pw.density;
	if (ui_dropdown(u, uid("pw.dens", 0), gui_field_at(a, &x, bar, S(u, 76)), dens, 3, &dn, NULL)) {
		g_pw.density = (PuppetDensity)dn; pw_rebuild_mesh(a->s.doc);
	}
	x = gui_label_at(a, x, bar, "Exp:");
	if (ui_number(u, uid("pw.exp", 0), gui_field_at(a, &x, bar, S(u, 58)), &g_pw.expansion, -200, 200, 1, "px", 0))
		pw_rebuild_mesh(a->s.doc);
	ui_checkbox(u, uid("pw.mesh", 0), rect_xywh(x, bar.y0, S(u, 88), rect_h(bar)), "Show Mesh", &g_pw.show_mesh);
	x += S(u, 92);
	if (g_pw.sel_pin >= 0 && g_pw.sel_pin < g_pw.npins) {
		PuppetPin *sp = &g_pw.pins[g_pw.sel_pin];
		if (ui_text_button(u, uid("pw.dn", 0), rect_xywh(x, by, S(u, 26), bh), "D-", false, true)) { sp->depth--; g_pw.prev_dirty = true; }
		x += S(u, 28);
		if (ui_text_button(u, uid("pw.up", 0), rect_xywh(x, by, S(u, 26), bh), "D+", false, true)) { sp->depth++; g_pw.prev_dirty = true; }
		x += S(u, 32);
		float deg = (float)(sp->has_rotate ? sp->rotate_deg : 0.0);
		if (ui_number(u, uid("pw.rot", 0), gui_field_at(a, &x, bar, S(u, 60)), &deg, -180, 180, 1, "\xC2\xB0", 0)) {
			sp->has_rotate = true; sp->rotate_deg = deg; g_pw.prev_dirty = true;
		}
	}
	if (ui_text_button(u, uid("pw.rst", 0), rect_xywh(x, by, S(u, 54), bh), "Reset", false, g_pw.npins > 0)) {
		for (int i = 0; i < g_pw.npins; i++) {
			g_pw.pins[i].dst_x = g_pw.pins[i].src_x; g_pw.pins[i].dst_y = g_pw.pins[i].src_y;
			g_pw.pins[i].has_rotate = false; g_pw.pins[i].rotate_deg = 0.0; g_pw.pins[i].depth = 0;
		}
		g_pw.prev_dirty = true;
	}
	return x + S(u, 60);
}

bool app_puppet_options_bar(App *a, Rect bar, int x) {
	if (!app_puppet_active(a)) return false;
	Ui *u = &a->ui;
	int bh = S(u, 26), by = (bar.y0 + bar.y1 - bh) / 2;
	if (g_pw.kind == WARP_UI_PUPPET) {
		x = pw_puppet_opts(a, bar, x, by, bh);
	} else {
		x = gui_label_at(a, x, bar, "Mesh Warp  Style:");
		static const char *presets[] = { "Custom", "Arc", "Arc Lower", "Arc Upper", "Arch", "Bulge",
			"Shell Lower", "Shell Upper", "Flag", "Wave", "Fish", "Rise", "Fisheye", "Inflate", "Squeeze", "Twist" };
		int pr = g_pw.preset;
		if (ui_dropdown(u, uid("mw.pre", 0), gui_field_at(a, &x, bar, S(u, 112)), presets, 16, &pr, NULL)) {
			g_pw.preset = pr;
			op_mesh_warp_preset_grid((WarpKind)pr, g_pw.bend, 0.0f, 0.0f, g_pw.src_rect, g_pw.cp);
			g_pw.prev_dirty = true;
		}
		x = gui_label_at(a, x, bar, "Bend:");
		float bp = g_pw.bend * 100.0f;
		if (ui_number(u, uid("mw.bend", 0), gui_field_at(a, &x, bar, S(u, 68)), &bp, -100, 100, 2, "%", 0)) {
			g_pw.bend = bp * 0.01f;
			if (g_pw.preset > 0) {
				op_mesh_warp_preset_grid((WarpKind)g_pw.preset, g_pw.bend, 0.0f, 0.0f, g_pw.src_rect, g_pw.cp);
				g_pw.prev_dirty = true;
			}
		}
		if (ui_text_button(u, uid("mw.rst", 0), rect_xywh(x, by, S(u, 58), bh), "Reset", false, true)) {
			g_pw.preset = 0; op_mesh_warp_preset_grid(WARP_NONE, 0.0f, 0.0f, 0.0f, g_pw.src_rect, g_pw.cp);
			g_pw.prev_dirty = true;
		}
		x += S(u, 64);
	}
	if (ui_text_button(u, uid("pw.cancel", 0), rect_xywh(x, by, S(u, 60), bh), "Cancel", false, true))
		app_puppet_cancel(a);
	x += S(u, 66);
	if (ui_text_button(u, uid("pw.ok", 0), rect_xywh(x, by, S(u, 64), bh), "Commit", true, true))
		app_puppet_commit(a);
	return true;
}

LPCWSTR app_puppet_cursor(App *a) {
	if (!app_puppet_active(a)) return NULL;
	return g_pw.kind == WARP_UI_PUPPET ? IDC_CROSS : IDC_ARROW;
}
