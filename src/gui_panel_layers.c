/* The Layers panel body: blend mode, opacity, locks and fill, the list (top layer first) with its
 * thumbnails, effects sub-rows and drag-to-reorder, and the footer's buttons. */
#define PC_MEM_TAG MEM_UI
#include "app.h"
#include "trace/trace.h"
#include <stdio.h>

static void draw_thumb(App *a, Rect r, const Layer *l) {
	PC_ZONE_BEGIN("ui.thumbnail", CAT_UI);
	Ui *u = &a->ui;
	Document *d = a->s.doc;
	if (l->kind != LAYER_RASTER) { /* an adjustment layer has no pixels to show, only its kind */
		fill_rect(&u->fb, r, u->t.field);
		stroke_rrect(&u->fb, rect_make(r.x0 - 1, r.y0 - 1, r.x1 + 1, r.y1 + 1), 0, 1, u->t.field_border);
		ui_icon(u, "adjustment-layer", (r.x0 + r.x1) / 2, (r.y0 + r.y1) / 2, imin(rect_w(r), rect_h(r)) * 2 / 3, u->t.text_dim);
		PC_ZONE_END();
		return;
	}
	double sc = fmin((double)rect_w(r) / d->w, (double)rect_h(r) / d->h);
	int tw = imax(1, (int)(d->w * sc)), th = imax(1, (int)(d->h * sc));
	Rect t = rect_xywh(r.x0 + (rect_w(r) - tw) / 2, r.y0 + (rect_h(r) - th) / 2, tw, th);
	GdiFlush();
	Rect c = rect_isect(t, u->fb.clip);
	for (int y = c.y0; y < c.y1; y++)
		for (int x = c.x0; x < c.x1; x++) {
			int dx = (int)((x - t.x0 + 0.5) / sc), dy = (int)((y - t.y0 + 0.5) / sc);
			float px[4];
			surface_read_rgba(&l->pixels, imin(dx, d->w - 1), imin(dy, d->h - 1), px);
			int chk = (((x - t.x0) / 4 + (y - t.y0) / 4) & 1) ? 204 : 255;
			int out[3];
			for (int k = 0; k < 3; k++) out[k] = (int)((fclamp(px[k], 0, 1) * px[3] + (1 - px[3]) * chk / 255.0f) * 255 + 0.5f);
			u->fb.px[(size_t)y * u->fb.w + x] = rgb(out[0], out[1], out[2]);
		}
	stroke_rrect(&u->fb, rect_make(t.x0 - 1, t.y0 - 1, t.x1 + 1, t.y1 + 1), 0, 1, u->t.field_border);
	PC_COUNT(C_THUMB_PIXELS, (int64_t)rect_w(c) * rect_h(c));
	PC_ZONE_END();
}

static void draw_mask_thumb(App *a, Rect r, const Layer *l) {
	Ui *u = &a->ui;
	Document *d = a->s.doc;
	PC_ZONE_BEGIN("ui.mask_thumbnail", CAT_UI);
	fill_rect(&u->fb, r, u->t.field);
	Rect c = rect_isect(r, u->fb.clip);
	for (int y = c.y0; y < c.y1; y++) {
		int dy = (int)((y - r.y0) * (double)d->h / rect_h(r));
		for (int x = c.x0; x < c.x1; x++) {
			int dx = (int)((x - r.x0) * (double)d->w / rect_w(r));
			float v = surface_sample0(&l->mask, imin(dx, d->w - 1), imin(dy, d->h - 1));
			if (!l->mask_enabled) v = v * 0.45f + 0.3f;
			int g = (int)(fclamp(v, 0, 1) * 255 + 0.5f);
			u->fb.px[(size_t)y * u->fb.w + x] = rgb(g, g, g);
		}
	}
	bool editing = a->s.mask_edit && d->nlayers && &d->layers[d->active] == l;
	stroke_rrect(&u->fb, rect_make(r.x0 - 1, r.y0 - 1, r.x1 + 1, r.y1 + 1), 0, fmax2(1, u->sc),
		editing ? u->t.accent : u->t.field_border);
	if (!l->mask_enabled) ui_icon(u, "ban", (r.x0 + r.x1) / 2, (r.y0 + r.y1) / 2, imin(rect_w(r), rect_h(r)) * 2 / 3, u->t.text_dim);
	PC_COUNT(C_THUMB_PIXELS, (int64_t)rect_w(c) * rect_h(c));
	PC_ZONE_END();
}

/* One row of the layer list: visibility, thumbnail, mask thumbnail, name and locks. */
static void draw_layer_row(App *a, Rect list, Rect row, int i, int rh) {
	Ui *u = &a->ui;
	Session *s = &a->s;
	Document *d = s->doc;
	Layer *l = &d->layers[i];
	bool hov = ui_hover(u, row) && rect_contains(list, u->mx, u->my);
	if (i == d->active) fill_rect(&u->fb, row, u->t.row_selected);
	else if (hov) fill_rect(&u->fb, row, u->t.hover);
	Rect eye = rect_xywh(row.x0 + S(u, 6), row.y0 + (rh - S(u, 24)) / 2, S(u, 24), S(u, 24));
	if (ui_icon_button(u, uid("lp.eye", (int)l->id), eye, l->visible ? "eye" : "eye-off", false, true)) layer_set_visible(s, i, !l->visible);
	int indent = l->clipped ? S(u, 14) : 0;
	if (l->clipped) ui_icon(u, "clip-below", eye.x1 + S(u, 10), (row.y0 + row.y1) / 2, S(u, 12), u->t.text_dim);
	Rect th = rect_xywh(eye.x1 + S(u, 8) + indent, row.y0 + S(u, 4), rh - S(u, 8), rh - S(u, 8));
	draw_thumb(a, th, l);
	Rect mth = th;
	if (l->has_mask) { /* the mask sits next to the pixels; a click switches what the brush paints */
		mth = rect_xywh(th.x1 + S(u, 4), th.y0, rect_w(th), rect_h(th));
		draw_mask_thumb(a, mth, l);
	}
	int right_x = row.x1 - S(u, 6);
	if (l->locks.all || l->locks.pixels || l->locks.position || l->locks.transparent || l->is_background) {
		ui_icon(u, "lock", row.x1 - S(u, 16), (row.y0 + row.y1) / 2, S(u, 13), u->t.text_dim);
		right_x = row.x1 - S(u, 26);
	}
	app_draw_layer_fx_badge(a, row, i, l, &right_x);
	Rect nr = rect_make(mth.x1 + S(u, 10), row.y0, right_x, row.y1);
	if (a->rename_index == i && u->focus == uid("lp.rename", 0)) {
		bool done;
		Rect er = rect_make(nr.x0, row.y0 + S(u, 8), nr.x1, row.y1 - S(u, 8));
		ui_text_field(u, uid("lp.rename", 0), er, a->rename_buf, sizeof a->rename_buf, &done);
		if (done) layer_rename(s, i, a->rename_buf);
	} else {
		draw_text(&u->fb, nr, l->name, FONT_BODY, u->t.text, ALIGN_LEFT);
	}
	app_layer_row_clicks(a, i, l, th, mth, nr);
	if (u->pressed && !u->press_consumed && hov && !ui_hover(u, eye)) {
		layer_select(s, i);
		a->drag_layer = i;
		a->layer_dragging = false;
		u->active = uid("lp.row", 0);
	}
}

/* Dragging a row reorders the layer: the insertion line follows the pointer. */
static void layers_drag(App *a, Rect list, int rh) {
	Ui *u = &a->ui;
	Session *s = &a->s;
	Document *d = s->doc;
	if (u->active == uid("lp.row", 0) && u->down) {
		if (abs(u->my - u->press_y) > S(u, 6)) a->layer_dragging = true;
		if (a->layer_dragging) {
			int k = iclamp((u->my - list.y0 + a->layer_scroll + rh / 2) / rh, 0, d->nlayers);
			int yline = list.y0 + k * rh - a->layer_scroll;
			fill_rect(&u->fb, rect_make(list.x0, yline - S(u, 1), list.x1, yline + S(u, 1)), u->t.accent);
			a->drag_target = d->nlayers - k; /* insertion index counted from the bottom */
		}
	}
	if (u->released && u->active == uid("lp.row", 0) && a->layer_dragging) {
		int from = a->drag_layer, to = a->drag_target;
		if (to > from) to--;
		layer_reorder(s, from, to);
		a->layer_dragging = false;
	}
}

/* Blend mode, opacity, locks and fill, above the list. */
static void layers_header(App *a, Rect body, int pad, int fh) {
	Ui *u = &a->ui;
	Session *s = &a->s;
	Document *d = s->doc;
	Layer *al = doc_active(d);
	int y = body.y0 + pad;
	Rect bm = rect_xywh(body.x0 + pad, y, S(u, 140), fh);
	gui_blend_dropdown(a, uid("lp.blend", 0), bm, &al->blend);
	int ox = bm.x1 + S(u, 12);
	draw_text(&u->fb, rect_make(ox, y, ox + S(u, 60), y + fh), "Opacity:", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	Rect of = rect_make(body.x1 - pad - S(u, 64), y, body.x1 - pad, y + fh);
	float op = al->opacity * 100;
	int res = ui_number(u, uid("lp.op", 0), of, &op, 0, 100, 0.5f, "%", 0);
	if (res) layer_set_opacity(s, d->active, op / 100, res == 2 || !u->down);
	y += fh + S(u, 6);
	draw_text(&u->fb, rect_make(body.x0 + pad, y, body.x0 + pad + S(u, 40), y + fh), "Lock:", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	const char *lock_icons[4] = { "grid-2x2", "brush", "move", "lock" };
	bool lock_state[4] = { al->locks.transparent, al->locks.pixels, al->locks.position, al->locks.all };
	int lx = body.x0 + pad + S(u, 40);
	for (int i = 0; i < 4; i++) {
		Rect lr = rect_xywh(lx, y, fh, fh);
		if (ui_icon_button(u, uid("lp.lock", i), lr, lock_icons[i], lock_state[i], !al->is_background)) layer_toggle_lock(s, d->active, i);
		lx += fh + S(u, 2);
	}
	draw_text(&u->fb, rect_make(of.x0 - S(u, 40), y, of.x0 - S(u, 4), y + fh), "Fill:", FONT_BODY, u->t.text_dim, ALIGN_RIGHT);
	Rect ff = rect_make(of.x0, y, of.x1, y + fh);
	float fl = al->fill_opacity * 100;
	res = ui_number(u, uid("lp.fill", 0), ff, &fl, 0, 100, 0.5f, "%", 0);
	if (res) layer_set_fill(s, d->active, fl / 100, res == 2 || !u->down);
	y += fh + S(u, 8);
	fill_rect(&u->fb, rect_make(body.x0, y - 1, body.x1, y), u->t.separator);
}

/* The footer: fx, Add a mask, the adjustment menu, and clip / duplicate / new / delete. */
static void layers_footer(App *a, Rect ft, int footer_h) {
	Ui *u = &a->ui;
	Session *s = &a->s;
	fill_rect(&u->fb, rect_make(ft.x0, ft.y0, ft.x1, ft.y0 + 1), u->t.separator);
	struct { const char *icon, *cmd; } btns[] = {
		{ "clip-below", "layer.clippingMask" }, { "copy", "layer.duplicate" }, { "square-plus", "layer.new" }, { "trash", "layer.delete" },
	};
	int bx = ft.x1 - S(u, 8);
	for (int i = (int)(sizeof btns / sizeof btns[0]) - 1; i >= 0; i--) {
		Rect br = rect_xywh(bx - S(u, 26), ft.y0 + (footer_h - S(u, 26)) / 2, S(u, 26), S(u, 26));
		if (ui_icon_button(u, uid("lp.foot", i), br, btns[i].icon, false, cmd_enabled(s, btns[i].cmd))) app_command(a, btns[i].cmd);
		bx -= S(u, 30);
	}
	int by = ft.y0 + (footer_h - S(u, 26)) / 2;
	app_adjustment_menu_button(a, rect_xywh(bx - S(u, 26), by, S(u, 26), S(u, 26)));
	bx -= S(u, 30);
	if (ui_icon_button(u, uid("lp.mask", 0), rect_xywh(bx - S(u, 26), by, S(u, 26), S(u, 26)), "layer-mask", false, cmd_enabled(s, "layer.mask.revealAll")))
		app_command(a, "layer.mask.revealAll");
	bx -= S(u, 30);
	app_fx_menu_button(a, rect_xywh(bx - S(u, 26), by, S(u, 26), S(u, 26)));
}

void gui_panel_layers(App *a, Rect body) {
	Ui *u = &a->ui;
	Session *s = &a->s;
	Document *d = s->doc;
	if (!d) return;
	int pad = S(u, 8), fh = S(u, 24);
	layers_header(a, body, pad, fh);
	int y = body.y0 + pad + 2 * (fh + S(u, 6)) + S(u, 2);
	int footer_h = S(u, 32);
	Rect list = rect_make(body.x0, y, body.x1, body.y1 - footer_h);
	int rh = S(u, 40), srh = S(u, 24);
	int total = d->nlayers * rh;
	for (int i = 0; i < d->nlayers; i++) total += app_layer_fx_subrows(&d->layers[i]) * srh;
	if (ui_hover(u, list) && u->wheel != 0) { a->layer_scroll -= (int)(u->wheel * rh); u->wheel = 0; }
	a->layer_scroll = iclamp(a->layer_scroll, 0, imax(0, total - rect_h(list)));
	fb_set_clip(&u->fb, list);
	int ry = list.y0 - a->layer_scroll;
	for (int k = 0; k < d->nlayers; k++) {
		int i = d->nlayers - 1 - k;
		Rect row = rect_xywh(list.x0, ry, rect_w(list), rh);
		ry += rh;
		if (row.y1 >= list.y0 && row.y0 <= list.y1) draw_layer_row(a, list, row, i, rh);
		ry += app_draw_layer_fx_rows(a, list, list.x0, ry, rect_w(list), i, &d->layers[i]);
	}
	layers_drag(a, list, rh);
	fb_reset_clip(&u->fb);
	layers_footer(a, rect_make(body.x0, body.y1 - footer_h, body.x1, body.y1), footer_h);
}
