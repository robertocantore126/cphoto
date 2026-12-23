#define PC_MEM_TAG MEM_DOC
#include "engine.h"
#include "engine_smart.h"
#include "engine_fx_later.h"
#include "engine_move_commit.h"
#include "engine_defer.h"
#include "raster_defer.h"
#include "doc_recipe.h"
#include "ops_vector.h"
#include "io.h"
#include <stdio.h>
#include <wchar.h>
#include "plat.h"
#include "trace/trace.h"

static inline void status(Session *s, const char *fmt, const char *arg) { session_status(s, fmt, arg); }
#define edit_begin session_edit_begin
#define edit_end session_edit_end
#define can_edit_pixels session_can_edit_pixels
static inline bool can_edit_pixels_ex(Session *s, const char *tool, bool new_ok) {
	return new_ok ? session_can_edit_pixels(s, tool) : session_can_edit_existing_pixels(s, tool);
}
static void drop_auto_layer(Session *s);

static void lasso_snap(const Session *s, double x, double y, double *ox, double *oy) {
	*ox = x; *oy = y;
	if (!s || !s->doc) return;
	op_mag_lasso_snap(s->doc, doc_active((Document *)s->doc), x, y,
		s->mag_width > 0 ? s->mag_width : 12.0f, s->mag_contrast > 0 ? s->mag_contrast : 10.0f, ox, oy);
}

bool session_lasso_pop_point(Session *s) {
	if (!s || !s->poly_active || s->nlasso <= 2) return false;
	s->nlasso--;
	s->nmag_preview = 0;
	s->sel_changed = true;
	return true;
}

static void lasso_add(Session *s, double x, double y) {
	if (s->nlasso + 1 > s->caplasso) {
		s->caplasso = s->caplasso ? s->caplasso * 2 : 256;
		s->lasso = xrealloc(s->lasso, sizeof(float) * 2 * s->caplasso);
	}
	s->lasso[2 * s->nlasso] = (float)x;
	s->lasso[2 * s->nlasso + 1] = (float)y;
	s->nlasso++;
}

static void sample_color(Session *s, double x, double y, bool to_bg) {
	render_thread_wait_deadline(50.0);
	float c[4];
	op_sample(s->doc, doc_active(s->doc), (int)floor(x), (int)floor(y), s->sample_all || s->tool != TOOL_EYEDROPPER, c);
	if (c[3] <= 0) return; /* transparent: Photoshop leaves the colour */
	float *dst = to_bg ? s->bg : s->fg;
	dst[0] = c[0]; dst[1] = c[1]; dst[2] = c[2]; dst[3] = 1;
}

static Rect marquee_rect(Session *s) {
	double x0 = fmin(s->ax, s->px), y0 = fmin(s->ay, s->py), x1 = fmax(s->ax, s->px), y1 = fmax(s->ay, s->py);
	return rect_make((int)lround(x0), (int)lround(y0), (int)lround(x1), (int)lround(y1));
}

static void move_down(Session *s, Document *d, Layer *l, double x, double y, int mods) {
	/* Photoshop: Ctrl inverts Auto-Select for this drag. With Auto-Select on (cphoto's default),
	 * Ctrl+drag moves the selected layer even where another layer covers it or it has no pixel. */
	bool pick = s->move_auto_select != ((mods & KMOD_CTRL) != 0);
	s->move_pre_ok = false; /* nothing to restore until the pixels are cloned below */
	s->move_marquee = s->move_marquee_whole = (mods & KMOD_ALT) != 0; /* Alt+drag, from anywhere */
	if (s->move_marquee) {
		s->move_marquee_add = (mods & KMOD_SHIFT) != 0;
		s->dragging = true;
		s->drag_tool = TOOL_MOVE;
		return;
	}
	if (pick) { /* auto-select the topmost layer showing a pixel here; empty canvas starts a marquee */
		int i = layer_pick_at(d, (int)floor(x), (int)floor(y)); /* locked and hidden ones are clicked through */
		if (i < 0) {
			s->move_marquee = true;
			s->move_marquee_add = (mods & KMOD_SHIFT) != 0;
			s->dragging = true;
			s->drag_tool = TOOL_MOVE;
			return;
		}
		if (s->move_auto_select_group) {
			for (int guard = 0; guard < 32 && d->layers[i]->parent_id != 0; guard++) {
				int g = doc_find_layer_by_id(d, d->layers[i]->parent_id);
				if (g < 0) break;
				i = g;
			}
		}
		if (mods & KMOD_SHIFT) {
			if (!layer_is_selected(d, i)) layer_select_toggle(s, i);
		} else if (!layer_is_selected(d, i)) {
			layer_select(s, i); /* one of several selected keeps them */
		}
		l = doc_active_mut(d);
	}
	if (!doc_layer_can(d, d->active, LOCK_ACT_MOVE, false)) {
		session_lock_warn(s, "The layer is locked: it cannot move");
		return;
	}
	/* several selected layers, or a group, move as a set (PhotoCraft, Photoshop), never through a selection */
	s->move_group = layer_selected_count(d) > 1 || (l->kind == LAYER_GROUP);
	int lo = d->active, hi = d->active;
	if (s->move_group) {
		xfree(s->move_idx);
		xfree(s->move_base);
		s->move_idx = xmalloc(sizeof(int) * (size_t)d->nlayers);
		s->move_base = xmalloc(sizeof(int) * 2 * (size_t)d->nlayers);
		s->move_n = 0;
		for (int k = 0; k < d->nlayers; k++) {
			if (!layer_in_move_set(d, k)) continue;
			const Layer *m = d->layers[k];
			if (!doc_layer_can(d, k, LOCK_ACT_MOVE, false)) {
				session_lock_warn(s, "A selected layer is locked: they cannot move");
				return;
			}
			lo = imin(lo, k);
			hi = imax(hi, k);
			if (m->kind != LAYER_GROUP || m->has_mask || m->fx_stack != NULL || (m->fx && m->fx->on && m->fx->n > 0))
				s->move_idx[s->move_n++] = k;
		}
		if (s->move_n == 0) return; /* an empty group: nothing to move */
		for (int k = 0; k < s->move_n; k++) {
			const Layer *m = d->layers[s->move_idx[k]];
			s->move_base[2 * k] = m->ox; s->move_base[2 * k + 1] = m->oy;
		}
	}
	s->move_has_sel = !s->move_group && d->has_selection && !(l->kind == LAYER_SMART) &&
		!(l->kind == LAYER_TEXT) &&
		!(l->kind == LAYER_SHAPE);
	/* op_move reads the selection in document coordinates: a retained Move offset is put into
	 * the pixels first (the picture does not change, so nothing to invalidate) */
	if (s->move_has_sel && (l->ox || l->oy)) engine_bake_offset(d, l);
	if (!s->move_group) { s->move_old_ox = l->ox; s->move_old_oy = l->oy; }
	surface_clone(&s->move_pre, &l->pixels);
	s->move_pre_ok = true;
	if (s->move_has_sel) surface_clone(&s->move_sel_pre, &d->selection);
	s->move_dx = s->move_dy = 0;
	s->move_last = rect_make(0, 0, 0, 0);
	s->move_src = s->move_group ? move_set_bounds(d, s->move_idx, s->move_n) : layer_tile_bounds(l);
	if (l->kind == LAYER_ADJUSTMENT || l->kind == LAYER_FILL ||
		l->pixels.def[pf_channels(l->pixels.fmt) - 1] > 0)
		s->move_src = doc_bounds(d);
	else if (s->move_group) {
		for (int k = 0; k < s->move_n; k++) {
			const Layer *ml = d->layers[s->move_idx[k]];
			if (ml->kind == LAYER_ADJUSTMENT || ml->kind == LAYER_FILL ||
				ml->pixels.def[pf_channels(ml->pixels.fmt) - 1] > 0) {
				s->move_src = doc_bounds(d);
				break;
			}
		}
	}
	if (!s->move_has_sel) s->move_last = s->move_src; /* the first step leaves it */
	s->dragging = true;
	s->drag_tool = TOOL_MOVE;
	/* only these layers change until release: keep what lies below them (compose.c backdrop) */
	if (!compose_gpu_view_active()) cache_backdrop_begin_range(&s->cache, d, lo, hi);
}

static FxGradient grad_drag_make(Session *s, double x, double y) {
	if (!s->grad.has_custom || s->grad.custom.nc <= 0)
		op_gradient_init_preset(&s->grad.custom, s->grad.preset, s->fg, s->bg);
	FxGradient g = s->grad.custom;
	g.style = (int)s->grad.type;
	g.reverse = s->grad.reverse;
	g.dither = s->grad.dither;
	g.has_vec = true;
	g.x0 = (float)s->ax; g.y0 = (float)s->ay;
	g.x1 = (float)x; g.y1 = (float)y;
	return g;
}

static void grad_preview_update(Session *s, double x, double y) {
	Document *d = s->doc;
	if (!d || !s->grad.non_destructive) return;
	if (fabs(x - s->ax) + fabs(y - s->ay) < 1.0) return;
	FxGradient g = grad_drag_make(s, x, y);
	if (s->grad_prev_id == 0) {
		char name[96];
		doc_unique_layer_name(d, "Gradient Fill", name, sizeof name);
		Layer l;
		layer_init(&l, d, name);
		l.kind = LAYER_FILL;
		l.fill_kind = FILL_GRADIENT;
		l.fill_grad = g;
		memcpy(l.fill_rgb, s->fg, 3 * sizeof(float)); l.fill_rgb[3] = 1.0f;
		memcpy(l.fill_pat_fg, s->fg, sizeof l.fill_pat_fg);
		memcpy(l.fill_pat_bg, s->bg, sizeof l.fill_pat_bg);
		if (d->has_selection) {
			l.has_mask = true; l.mask_enabled = true;
			surface_assign(&l.mask, &d->selection);
		}
		int idx = doc_insert_above_active(d, &l);
		s->grad_prev_id = d->layers[idx]->id;
		session_invalidate(s, doc_bounds(d));
		return;
	}
	int idx = doc_find_layer_by_id(d, s->grad_prev_id);
	if (idx >= 0) {
		Layer next = *d->layers[idx];
		next.fill_grad = g;
		layer_fill_set(s, idx, &next, false);
	}
}

static void grad_preview_revert(Session *s) {
	Document *d = s->doc;
	if (!d || s->grad_prev_id == 0) { s->grad_prev_id = 0; s->grad_prev_new = false; return; }
	int idx = doc_find_layer_by_id(d, s->grad_prev_id);
	if (idx >= 0) {
		if (s->grad_prev_new) {
			doc_remove_layer(d, idx);
			if (d->nlayers > 0) d->active = iclamp(s->grad_prev_active, 0, d->nlayers - 1);
		} else {
			doc_layer_mut(d, idx)->fill_grad = s->grad_prev_saved;
		}
		session_invalidate(s, doc_bounds(d));
	}
	s->grad_prev_id = 0;
	s->grad_prev_new = false;
}

static void grad_preview_begin(Session *s) {
	Document *d = s->doc;
	s->dragging = true;
	s->drag_tool = TOOL_GRADIENT;
	s->grad_prev_id = 0;
	s->grad_prev_new = true;
	s->grad_prev_active = d->active;
	if (!s->grad.non_destructive) return;
	const Layer *cur = doc_active(d);
	if (cur && cur->kind == LAYER_FILL && cur->fill_kind == FILL_GRADIENT) {
		s->grad_prev_id = cur->id;
		s->grad_prev_new = false;
		s->grad_prev_saved = cur->fill_grad;
	}
}

/* Paint Bucket: one shot, applied where the press lands. A press outside the canvas fills nothing. */
static void bucket_down(Session *s, Document *d, double x, double y) {
	if (!can_edit_pixels(s, "paint bucket")) return;
	Layer stand, *t = edit_begin(s, &stand);
	Rect r = op_bucket(d, t, (int)floor(x), (int)floor(y), s->fg, &s->bucket);
	edit_end(s, t);
	if (!rect_is_empty(r)) {
		session_invalidate(s, r);
		session_refresh_layer_fx(s, doc_active_mut(d));
		history_push(s, "Paint Bucket");
	} else {
		/* The layer can_edit_pixels made for it goes again: it was never in history, so it stayed
		 * as a layer no Undo step could reach. */
		drop_auto_layer(s);
		s->auto_layer_id = 0;
	}
}

static void tool_down_impl(Session *s, double x, double y, float pressure, int mods) {
	if (!s->doc || s->dragging) return;
	doc_hot_settle(s->doc); /* a selection of thousands may be new: each question about a layer would read all of them again */
	Document *d = s->doc;
	const Layer *l = doc_active(d);
	s->ax = s->px = x;
	s->ay = s->py = y;
	if (engine_retouch_down(s, x, y, pressure, mods)) return;
	switch (s->tool) {
	case TOOL_BRUSH: case TOOL_PENCIL: case TOOL_ERASER:
	case TOOL_FEATHER_ERASER: case TOOL_BLEND_ERASER: case TOOL_MEDIA: {
		if ((mods & KMOD_ALT) && !tool_is_eraser(s->tool)) { /* Alt: eyedropper while painting */
			sample_color(s, x, y, false);
			s->dragging = true;
			s->drag_tool = TOOL_EYEDROPPER;
			return;
		}
		/* the eraser removes what is there: on a layer without paintable pixels it refuses rather
		 * than erase an empty new layer */
		if (!can_edit_pixels_ex(s, tool_is_eraser(s->tool) ? "eraser" : s->tool == TOOL_PENCIL ? "pencil" : "brush",
			!tool_is_eraser(s->tool))) return;
		BrushSettings b = *session_brush(s);
		memcpy(b.color, s->fg, sizeof b.color);
		Layer *ml = doc_active_mut(d);
		engine_bake_offset(d, ml); /* the stroke is in document coordinates */
		bool mask = session_paints_mask(s, ml);
		if (mask) {
			stroke_begin_mask(&s->stroke, &b, &ml->mask, d->has_selection ? &d->selection : NULL, doc_bounds(d));
		} else {
			bool alpha_lock = doc_layer_alpha_locked(d, d->active);
			stroke_begin(&s->stroke, &b, &ml->pixels, d->has_selection ? &d->selection : NULL, doc_bounds(d), alpha_lock);
			if (b.erase && (ml->is_background || alpha_lock)) {
				s->stroke.erase_to_color = true;
				memcpy(s->stroke.erase_color, s->bg, sizeof s->bg);
				s->stroke.erase_color[3] = 1;
			}
		}
		if (s->symmetry.mode != SYM_NONE) {
			SymmetryConfig sym = s->symmetry;
			if (sym.cx == 0.0 && sym.cy == 0.0) { sym.cx = d->w * 0.5; sym.cy = d->h * 0.5; }
			stroke_set_symmetry(&s->stroke, sym);
		}
		s->dragging = true;
		s->drag_tool = s->tool;
		/* only the active layer changes until release: over a deep stack, keep what lies below it
		 * composed once (the Move tool's backdrop), so a dab composes the layer and those above, not
		 * all of them; tool_up / tool_cancel end it */
		if (d->active >= 16 && !compose_gpu_view_active()) cache_backdrop_begin(&s->cache, d, d->active);
		if ((mods & KMOD_SHIFT) && s->has_last_paint) { /* Shift-click: straight line from the last stroke */
			StrokePoint a = { s->last_paint_x, s->last_paint_y, pressure, 0, s->pen_tilt_x, s->pen_tilt_y, s->pen_rotation };
			engine_brush_add(s, a);
		}
		StrokePoint p = { x, y, pressure, 0, s->pen_tilt_x, s->pen_tilt_y, s->pen_rotation };
		engine_brush_add(s, p);
		return;
	}
	case TOOL_MOVE:
		move_down(s, d, doc_active_mut(d), x, y, mods);
		return;
	case TOOL_RECT_MARQUEE: case TOOL_ELLIPSE_MARQUEE: case TOOL_LASSO: case TOOL_OBJECT_SELECT: case TOOL_QUICK_SELECT:
		s->dragging = true;
		s->drag_tool = s->tool;
		s->drag_op = sel_op_for_mods(s, mods);
		if (s->tool == TOOL_LASSO) { s->nlasso = 0; lasso_add(s, x, y); }
		if (s->tool == TOOL_QUICK_SELECT) {
			s->quick_npts = 0;
			if (s->quick_cap < 64) {
				s->quick_cap = 64;
				s->quick_pts = xrealloc(s->quick_pts, (size_t)s->quick_cap * 2 * sizeof(float));
			}
			s->quick_pts[0] = (float)x;
			s->quick_pts[1] = (float)y;
			s->quick_npts = 1;
		}
		return;
	case TOOL_POLY_LASSO: case TOOL_MAG_LASSO:
		if (s->tool == TOOL_MAG_LASSO) lasso_snap(s, x, y, &x, &y);
		if (!s->poly_active) {
			s->poly_active = true;
			s->drag_tool = s->tool;
			s->nlasso = 0;
			s->drag_op = sel_op_for_mods(s, mods);
			lasso_add(s, x, y);
		} else if (s->nlasso >= 3) {
			/* clicking near the first point closes the polygon */
			double fx = s->lasso[0] - x, fy = s->lasso[1] - y;
			if (fx * fx + fy * fy <= 16.0) { tool_double_click(s, x, y); return; }
		}
		lasso_add(s, x, y); /* the rubber-band point follows the pointer */
		return;
	case TOOL_WAND: {
		op_magic_wand(d, doc_active(d), (int)floor(x), (int)floor(y), &s->wand, sel_op_for_mods(s, mods));
		sel_push_if_changed(s, "Magic Wand");
		return;
	}
	case TOOL_GRADIENT:
		if (!can_edit_pixels(s, "gradient tool")) return;
		grad_preview_begin(s);
		return;
	case TOOL_BUCKET:
		bucket_down(s, d, x, y);
		return;
	case TOOL_EYEDROPPER:
		sample_color(s, x, y, (mods & KMOD_ALT) != 0);
		s->dragging = true;
		s->drag_tool = TOOL_EYEDROPPER;
		return;
	default:
		return;
	}
}

static void tool_move_impl(Session *s, double x, double y, float pressure, int mods) {
	if (!s->doc) return;
	if (s->poly_active && s->nlasso > 0) { /* rubber band */
		if (s->tool == TOOL_MAG_LASSO && s->nlasso >= 2) {
			double sx, sy;
			lasso_snap(s, x, y, &sx, &sy);
			double ax = s->lasso[2 * (s->nlasso - 2)], ay = s->lasso[2 * (s->nlasso - 2) + 1];
			double dist = hypot(sx - ax, sy - ay);
			double step_d = fmax(6.0, 48.0 - 0.42 * fclamp(s->mag_frequency, 1.0f, 100.0f));
			if (!s->mag_preview) s->mag_preview = xmalloc(sizeof(float) * 2 * 64);
			s->nmag_preview = op_mag_lasso_trace(s->doc, doc_active(s->doc), ax, ay, sx, sy,
				s->mag_width, s->mag_contrast, s->mag_preview, 48);
			if (dist >= step_d && s->nmag_preview > 0) {
				s->nlasso--;
				for (int k = 0; k < s->nmag_preview; k++)
					lasso_add(s, s->mag_preview[k * 2], s->mag_preview[k * 2 + 1]);
				lasso_add(s, sx, sy);
				s->nmag_preview = 0;
			} else {
				s->lasso[2 * (s->nlasso - 1)] = (float)sx;
				s->lasso[2 * (s->nlasso - 1) + 1] = (float)sy;
			}
		} else {
			s->lasso[2 * (s->nlasso - 1)] = (float)x;
			s->lasso[2 * (s->nlasso - 1) + 1] = (float)y;
		}
		s->sel_changed = true;
	}
	if (!s->dragging) return;
	Document *d = s->doc;
	const Layer *l = doc_active(d);
	switch (s->drag_tool) {
	case TOOL_BRUSH: case TOOL_PENCIL: case TOOL_ERASER:
	case TOOL_FEATHER_ERASER: case TOOL_BLEND_ERASER: {
		StrokePoint p = { x, y, pressure, 0, s->pen_tilt_x, s->pen_tilt_y, s->pen_rotation };
		engine_brush_add(s, p);
		break;
	}
	case TOOL_MOVE: {
		if (s->move_marquee) break;
		double dxf = x - s->ax, dyf = y - s->ay;
		if (mods & KMOD_SHIFT) { if (fabs(dxf) > fabs(dyf)) dyf = 0; else dxf = 0; }
		int dx = (int)lround(dxf), dy = (int)lround(dyf);
		if (dx == s->move_dx && dy == s->move_dy) break;
		s->move_dx = dx;
		s->move_dy = dy;
		Rect r;
		if (s->move_has_sel) {
			Layer *ml = doc_active_mut(d);
			r = op_move(&ml->pixels, &s->move_pre, &s->move_sel_pre, dx, dy, doc_bounds(d));
		} else if (s->move_group) { /* a set: every layer in it shown shifted until release */
			Rect db = doc_bounds(d);
			bool per_layer = s->move_n <= 64 && memcmp(&s->move_src, &db, sizeof db) != 0;
			for (int k = 0; k < s->move_n; k++) {
				Layer *ml = doc_layer_mut(d, s->move_idx[k]);
				if (per_layer) session_invalidate_layer(s, ml);
				ml->ox = s->move_base[2 * k] + dx; ml->oy = s->move_base[2 * k + 1] + dy;
				if (per_layer) session_invalidate_layer(s, ml);
			}
			r = move_shown_rect(s, dx, dy);
			if (per_layer) { s->move_last = r; break; }
		} else { /* whole layer: shown shifted, no pixel touched until release (layer_commit_offset) */
			Layer *ml = doc_active_mut(d);
			ml->ox = s->move_old_ox + dx;
			ml->oy = s->move_old_oy + dy;
			r = move_shown_rect(s, dx, dy);
		}
		session_invalidate(s, rect_union(r, s->move_last));
		s->move_last = r;
		if (s->move_has_sel) {
			Surface moved;
			surface_translated(&moved, &s->move_sel_pre, dx, dy);
			surface_free(&d->selection);
			d->selection = moved;
			s->sel_changed = true;
		}
		break;
	}
	case TOOL_LASSO:
		lasso_add(s, x, y);
		s->sel_changed = true;
		break;
	case TOOL_QUICK_SELECT:
		if (s->quick_npts > 0) {
			float lx = s->quick_pts[(s->quick_npts - 1) * 2];
			float ly = s->quick_pts[(s->quick_npts - 1) * 2 + 1];
			float min_step = fmax2(2.0f, s->quick_size * 0.25f);
			if ((x - lx) * (x - lx) + (y - ly) * (y - ly) >= min_step * min_step) {
				if (s->quick_npts >= s->quick_cap) {
					s->quick_cap *= 2;
					s->quick_pts = xrealloc(s->quick_pts, (size_t)s->quick_cap * 2 * sizeof(float));
				}
				s->quick_pts[s->quick_npts * 2] = (float)x;
				s->quick_pts[s->quick_npts * 2 + 1] = (float)y;
				s->quick_npts++;
			}
		}
		s->sel_changed = true;
		break;
	case TOOL_RECT_MARQUEE: case TOOL_ELLIPSE_MARQUEE: case TOOL_OBJECT_SELECT:
		s->sel_changed = true;
		break;
	case TOOL_GRADIENT:
		grad_preview_update(s, x, y);
		s->sel_changed = true;
		break;
	case TOOL_EYEDROPPER:
		sample_color(s, x, y, (mods & KMOD_ALT) != 0 && s->tool == TOOL_EYEDROPPER);
		break;
	default:
		if (engine_is_retouch_tool(s->drag_tool)) engine_retouch_move(s, x, y, pressure, mods);
		break;
	}
	s->px = x;
	s->py = y;
}

static void quick_select_finish(Session *s) {
	Document *d = s->doc;
	if (s->quick_npts > 0) {
		SelOp qop = (s->drag_op == SEL_NEW && d->has_selection) ? SEL_ADD : s->drag_op;
		render_thread_wait_deadline(50.0);
		op_quick_select(d, doc_active(d), s->quick_pts, s->quick_npts, s->quick_size, s->quick_sample_all, qop);
		sel_push_if_changed(s, "Quick Selection");
	}
	s->quick_npts = 0;
}

void session_tile_mem_note(const Session *s, char *out, size_t cap) {
	SpillStats st; spill_stats(&st);
	int64_t doc_t = 0;
	if (s && s->doc) {
		for (int i = 0; i < s->doc->nlayers; i++)
			doc_t += s->doc->layers[i]->pixels.count + s->doc->layers[i]->mask.count;
	}
	int64_t hist_t = st.live > doc_t ? st.live - doc_t : 0;
	snprintf(out, cap, "tiles doc=%lld other=%lld res=%lldMB pack=%lldMB",
		(long long)doc_t, (long long)hist_t, (long long)(st.resident >> 20), (long long)(st.packed_bytes >> 20));
}

static void tool_up_move(Session *s) {
	if (s->move_marquee) {
		s->move_marquee = false;
		Rect box = marquee_rect(s);
		if (rect_w(box) >= 2 || rect_h(box) >= 2)
			if (layer_select_in_rect(s, box, s->move_marquee_add, s->move_auto_select_group, s->move_marquee_whole) == 0 && s->move_marquee_whole)
				snprintf(s->status, sizeof s->status, "No layer is fully inside the rectangle");
		return;
	}
	Document *d = s->doc;
	const Layer *l = doc_active(d);
	PC_ZONE_BEGIN("tool.up.move_commit", CAT_CPU);
	if (s->move_group) { /* every layer of the set was shown shifted: translate each once */
		PC_ZONE_BEGIN_ID(mo, "move.commit_offset", CAT_CPU);
		int kept = layers_commit_move(s, s->move_idx, s->move_n);
		PC_ZONE_NOTE_ID(mo, "%d layers retained=%d", s->move_n, kept);
		PC_ZONE_END_ID(mo);
		if (s->move_dx || s->move_dy) {
			int ngrp = 0;
			PC_ZONE_BEGIN_ID(mg, "move.group_fx", CAT_CPU);
			uint64_t done_pid = 0;
			for (int k = 0; k < s->move_n; k++) {
				uint64_t pid = d->layers[s->move_idx[k]]->parent_id;
				if (!pid || pid == done_pid) continue;
				int pg = doc_find_layer_by_id(d, pid);
				if (pg >= 0 && !layer_in_move_set(d, pg)) {
					session_refresh_ancestor_group_fx_later(s, pid);
					done_pid = pid;
					ngrp++;
				}
			}
			PC_ZONE_NOTE_ID(mg, "%d groups", ngrp);
			PC_ZONE_END_ID(mg);
		}
	} else if (l->ox || l->oy) { /* translate once; the composite already shows this, so nothing to invalidate */
		uint64_t pid = l->parent_id;
		bool retain = move_retain_offset(l);
		PC_ZONE_BEGIN_ID(mo, "move.commit_offset", CAT_CPU);
		PC_ZONE_NOTE_ID(mo, "1 layer retained=%d", (int)retain);
		if (!retain) layer_commit_offset(s, doc_active_mut(d));
		PC_ZONE_END_ID(mo);
		PC_ZONE_BEGIN_ID(mg, "move.group_fx", CAT_CPU);
		PC_ZONE_NOTE_ID(mg, "%d groups", pid ? 1 : 0);
		session_refresh_ancestor_group_fx_later(s, pid);
		PC_ZONE_END_ID(mg);
	} else if (s->move_has_sel && (s->move_dx || s->move_dy)) {
		session_refresh_layer_fx(s, doc_active_mut(d));
	}
	surface_free(&s->move_pre);
	s->move_pre_ok = false;
	if (s->move_has_sel) surface_free(&s->move_sel_pre);
	if (s->move_dx || s->move_dy) {
		PC_ZONE_BEGIN_ID(hp, "tool.up.history", CAT_CPU);
		history_push(s, "Move");
		PC_ZONE_END_ID(hp);
	}
	{ char mn[128]; session_tile_mem_note(s, mn, sizeof mn); PC_ZONE_NOTE("%s", mn); }
	PC_ZONE_END();
}

static void tool_up_impl(Session *s, double x, double y, int mods) {
	(void)mods; /* the release itself has no modifier behaviour yet */
	if (!s->doc || !s->dragging) return;
	Document *d = s->doc;
	s->px = x;
	s->py = y;
	s->dragging = false;
	if (s->cache.edit_active && !compose_gpu_view_active()) {
		PC_ZONE_BEGIN("tool.up.flush", CAT_CPU);
		Rect fl = cache_update(&s->cache, d);
		if (!rect_is_empty(fl)) s->cache.refined = rect_union(s->cache.refined, fl);
		PC_ZONE_END();
	}
	PC_ZONE_BEGIN_ID(bd, "tool.up.backdrop_end", CAT_CPU);
	cache_backdrop_end(&s->cache);
	PC_ZONE_END_ID(bd);
	switch (s->drag_tool) {
	case TOOL_BRUSH: case TOOL_PENCIL: case TOOL_ERASER:
	case TOOL_FEATHER_ERASER: case TOOL_BLEND_ERASER:
		engine_brush_up(s);
		break;
	case TOOL_MOVE:
		tool_up_move(s);
		break;
	case TOOL_RECT_MARQUEE: case TOOL_ELLIPSE_MARQUEE: {
		Rect r = marquee_rect(s);
		if (rect_w(r) < 1 || rect_h(r) < 1) { /* a click without a drag deselects */
			if (s->drag_op == SEL_NEW && d->has_selection) { sel_none(d); history_push(s, "Deselect"); }
		} else {
			if (s->drag_tool == TOOL_RECT_MARQUEE) sel_rect(d, r, s->drag_op);
			else sel_ellipse(d, r, s->drag_op, s->sel_aa);
			history_push(s, s->drag_tool == TOOL_RECT_MARQUEE ? "Rectangular Marquee" : "Elliptical Marquee");
		}
		s->sel_changed = true;
		break;
	}
	case TOOL_OBJECT_SELECT: {
		Rect r = marquee_rect(s);
		bool had_sel = d->has_selection;
		Rect res;
		render_thread_wait_deadline(50.0);
		if (rect_w(r) < 4 && rect_h(r) < 4)
			res = op_object_select_point_cached(d, &s->cache, s->ai_sample_all, (int)floor(x), (int)floor(y), s->drag_op, s->sel_aa);
		else
			res = op_object_select_box_cached(d, &s->cache, s->ai_sample_all, r, s->drag_op, s->sel_aa);
		if (!rect_is_empty(res) || (had_sel && !d->has_selection)) {
			s->sel_changed = true;
			history_push(s, "Object Selection");
		}
		break;
	}
	case TOOL_LASSO:
		if (s->nlasso >= 3) {
			sel_polygon(d, s->lasso, s->nlasso, s->drag_op, s->sel_aa);
			history_push(s, "Lasso");
		} else if (s->drag_op == SEL_NEW && d->has_selection) {
			sel_none(d);
			history_push(s, "Deselect");
		}
		s->nlasso = 0;
		s->sel_changed = true;
		break;
	case TOOL_QUICK_SELECT:
		quick_select_finish(s);
		break;
	case TOOL_GRADIENT: {
		if (fabs(x - s->ax) + fabs(y - s->ay) < 1.0) {
			grad_preview_revert(s);
			drop_auto_layer(s); /* a click draws nothing: the layer made for it goes too */
			break;
		}
		if (s->grad.non_destructive) {
			FxGradient g = grad_drag_make(s, x, y);
			if (s->grad_prev_id != 0) {
				int idx = doc_find_layer_by_id(d, s->grad_prev_id);
				if (idx >= 0) {
					Layer *ml = doc_layer_mut(d, idx);
					ml->fill_grad = g;
					session_invalidate(s, doc_bounds(d));
					session_refresh_layer_fx(s, ml);
					history_push(s, s->grad_prev_new ? "Gradient Fill" : "Modify Fill Layer");
				}
			} else {
				layer_new_fill(s, FILL_GRADIENT, NULL, &g, 0, 1.0f, 0.0f);
			}
			s->grad_prev_id = 0;
			s->grad_prev_new = false;
			break;
		}
		/* an unedited preset follows the current Foreground/Background colours */
		if (!s->grad.has_custom || s->grad.custom.nc <= 0) op_gradient_init_preset(&s->grad.custom, s->grad.preset, s->fg, s->bg);
		Layer stand, *t = edit_begin(s, &stand);
		Rect r = op_gradient(d, t, (float)s->ax, (float)s->ay, (float)x, (float)y, s->fg, s->bg, &s->grad);
		edit_end(s, t);
		session_invalidate(s, r);
		session_refresh_layer_fx(s, doc_active_mut(d));
		history_push(s, "Gradient");
		s->sel_changed = true;
		break;
	}
	default:
		if (engine_is_retouch_tool(s->drag_tool)) engine_retouch_up(s, x, y, mods);
		break;
	}
}

/* Tools that may read the finished picture. */
static bool tool_reads_picture(Tool t) {
	return t == TOOL_BUCKET || t == TOOL_EYEDROPPER || t == TOOL_WAND || t == TOOL_MAG_LASSO || t == TOOL_OBJECT_SELECT ||
		t == TOOL_QUICK_SELECT || engine_is_retouch_tool(t);
}

void tool_down(Session *s, double x, double y, float pressure, int mods) {
	engine_xf_bake_wait(s);
	if (tool_reads_picture(s->tool)) session_fx_settle_visible(s);
	cache_async_wait(&s->cache);
	PC_ZONE_BEGIN("tool.down", CAT_CPU);
	if (s->doc) PC_ZONE_NOTE("%s on layer %d of %d, view level %d, at %.0f,%.0f", tool_name(s->tool), s->doc->active,
		s->doc->nlayers, s->cache.preview_level, x, y);
	s->auto_layer_id = 0;
	tool_down_impl(s, x, y, pressure, mods);
	PC_COUNT(C_INPUT_EVENTS, 1);
	PC_ZONE_END();
}

void tool_move(Session *s, double x, double y, float pressure, int mods) {
	cache_async_wait(&s->cache);
	PC_ZONE_BEGIN("tool.move", CAT_CPU);
	tool_move_impl(s, x, y, pressure, mods);
	PC_COUNT(C_INPUT_EVENTS, 1);
	PC_ZONE_END();
}

void tool_up(Session *s, double x, double y, int mods) {
	cache_async_wait(&s->cache);
	PC_ZONE_BEGIN("tool.up", CAT_CPU);
	if (s->doc) PC_ZONE_NOTE("%s on layer %d of %d", tool_name(s->drag_tool), s->doc->active, s->doc->nlayers);
	tool_up_impl(s, x, y, mods);
	s->auto_layer_id = 0; /* the stroke's undo step owns the layer now */
	session_auto_raster_settle(s, false); /* a stroke that made no step takes the rasterize back */
	PC_COUNT(C_INPUT_EVENTS, 1);
	PC_ZONE_END();
}

void tool_double_click(Session *s, double x, double y) {
	(void)x; (void)y;
	if (!s->doc || !s->poly_active) return;
	/* drop the rubber-band point (and a duplicate from the double click) */
	if (s->nlasso > 0) s->nlasso--;
	if (s->nlasso >= 3) {
		sel_polygon(s->doc, s->lasso, s->nlasso, s->drag_op, s->sel_aa);
		history_push(s, s->tool == TOOL_MAG_LASSO ? "Magnetic Lasso" : "Polygonal Lasso");
	}
	s->poly_active = false;
	s->nlasso = 0;
	s->sel_changed = true;
}

/* The layer an auto-layer action made for a stroke or a one-shot op goes again when that action
 * changed nothing: it was never in history, so leaving it makes a layer Undo cannot reach. */
static void drop_auto_layer(Session *s) {
	Document *d = s ? s->doc : NULL;
	if (!d || !s->auto_layer_id || d->nlayers <= 1) return;
	if (!doc_active(d) || doc_active(d)->id != s->auto_layer_id) return;
	int i = d->active;
	session_invalidate_layer(s, d->layers[i]);
	doc_remove_layer(d, i);
	d->active = iclamp(i - 1, 0, d->nlayers - 1);
}

void tool_cancel(Session *s) {
	if (s->poly_active) { s->poly_active = false; s->nlasso = 0; s->sel_changed = true; }
	if (!s->dragging || !s->doc) { s->dragging = false; session_auto_raster_settle(s, true); return; }
	Document *d = s->doc;
	const Layer *l = doc_active(d);
	s->dragging = false;
	cache_backdrop_end(&s->cache);
	switch (s->drag_tool) {
	case TOOL_BRUSH: case TOOL_PENCIL: case TOOL_ERASER:
	case TOOL_FEATHER_ERASER: case TOOL_BLEND_ERASER: {
		Layer *ml = doc_active_mut(d);
		session_invalidate(s, s->stroke.bounds);
		Surface *target = s->stroke.mask_mode ? &ml->mask : &ml->pixels;
		surface_assign(target, &s->stroke.pre);
		stroke_end(&s->stroke);
		break;
	}
	case TOOL_MOVE:
		/* A marquee drag (Alt+drag, or a drag that started on empty canvas) changes no pixel, so
		 * there is nothing to put back. Restoring anyway handed the layer whatever the last move
		 * had left behind - an emptied surface, or one already freed - and the stale move_group /
		 * move_n zeroed the offsets of the previous move's layers. */
		if (!s->move_pre_ok) break;
		/* the original place too: move_last only holds the last step's area */
		session_invalidate(s, rect_union(s->move_last, s->move_has_sel ? s->move_last : s->move_src));
		for (int k = 0; s->move_group && k < s->move_n; k++) {
			Layer *ml = doc_layer_mut(d, s->move_idx[k]);
			ml->ox = s->move_base[2 * k]; ml->oy = s->move_base[2 * k + 1];
		}
		{
			Layer *ml = doc_active_mut(d);
			ml->ox = s->move_old_ox; ml->oy = s->move_old_oy;
			surface_free(&ml->pixels);
			ml->pixels = s->move_pre;
			memset(&s->move_pre, 0, sizeof s->move_pre); /* one owner: no aliasing to free twice */
		}
		if (s->move_has_sel) {
			surface_free(&d->selection);
			d->selection = s->move_sel_pre;
			memset(&s->move_sel_pre, 0, sizeof s->move_sel_pre);
		}
		s->move_pre_ok = false;
		break;
	case TOOL_GRADIENT:
		grad_preview_revert(s);
		break;
	default:
		if (engine_is_retouch_tool(s->drag_tool)) engine_retouch_cancel(s);
		break;
	}
	/* the layer the first dab made to paint on goes with the stroke (it was never in history) */
	drop_auto_layer(s);
	s->auto_layer_id = 0;
	s->nlasso = 0;
	s->sel_changed = true;
	session_auto_raster_settle(s, true); /* no stroke, no rasterize */
}

