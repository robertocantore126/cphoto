/* The adjustment layer's properties (Layer > New Adjustment Layer..., or a double click on the
 * layer row). The parameters live on the layer, so every change is applied live; history records
 * one step when the edit is committed (a released drag or a typed value), like Opacity does. */
#define PC_MEM_TAG MEM_UI
#include "app.h"
#include "trace/trace.h"
#include <stdio.h>

typedef struct {
	const char *label;
	float *v;
	float lo, hi, per; /* per: value change per pixel of scrub */
	const char *suffix;
	int decimals;
} Field;

static int add_fields(Adjust *next, int channel, Field *f) {
	LevelsChannel *lv = &next->levels[channel];
	int n = 0;
	switch (next->kind) {
	case ADJ_BRIGHTNESS_CONTRAST:
		f[n++] = (Field){ "Brightness", &next->brightness, -150, 150, 0.5f, "", 0 };
		f[n++] = (Field){ "Contrast", &next->contrast, -50, 100, 0.5f, "", 0 };
		break;
	case ADJ_LEVELS: /* the slider range of Photoshop's Levels dialog */
		f[n++] = (Field){ "Input black", &lv->in_black, 0, 0.99f, 0.005f, "", 2 };
		f[n++] = (Field){ "Input white", &lv->in_white, 0.01f, 1, 0.005f, "", 2 };
		f[n++] = (Field){ "Gamma", &lv->gamma, 0.1f, 9.99f, 0.01f, "", 2 };
		f[n++] = (Field){ "Output black", &lv->out_black, 0, 1, 0.005f, "", 2 };
		f[n++] = (Field){ "Output white", &lv->out_white, 0, 1, 0.005f, "", 2 };
		break;
	case ADJ_HUE_SATURATION:
		f[n++] = (Field){ "Hue", &next->hue, -180, 180, 0.5f, "\xC2\xB0", 0 };
		f[n++] = (Field){ "Saturation", &next->saturation, -100, 100, 0.5f, "", 0 };
		f[n++] = (Field){ "Lightness", &next->lightness, -100, 100, 0.5f, "", 0 };
		break;
	default: break;
	}
	return n;
}

void app_draw_adjust_dialog(App *a) {
	Ui *u = &a->ui;
	Session *s = &a->s;
	Document *d = s->doc;
	Layer *l = d ? doc_active(d) : NULL;
	if (!l || l->kind != LAYER_ADJUSTMENT || !adjust_has_params(l->adjust.kind)) {
		a->dialog = 0;
		return;
	}
	PC_ZONE_BEGIN("ui.adjust_dialog", CAT_UI);
	Adjust next = l->adjust;
	Field f[5];
	int nf = add_fields(&next, a->adj_channel, f);
	bool levels = next.kind == ADJ_LEVELS;
	Rect all = rect_make(0, 0, u->fb.w, u->fb.h);
	fill_rect(&u->fb, all, rgba(0, 0, 0, 110));
	int pad = S(u, 18), fh = S(u, 26), lw = S(u, 104), fw = S(u, 104);
	int rows = nf + (levels ? 1 : 0);
	int w = S(u, 350), h = pad * 2 + S(u, 30) + rows * (fh + S(u, 8)) + S(u, 38);
	Rect c = rect_xywh((all.x1 - w) / 2, (all.y1 - h) / 2, w, h);
	fill_rrect(&u->fb, rect_make(c.x0 + S(u, 3), c.y0 + S(u, 4), c.x1 + S(u, 3), c.y1 + S(u, 4)), u->t.radius * 2, rgba(0, 0, 0, 100));
	fill_rrect(&u->fb, c, u->t.radius * 2, u->t.card);
	stroke_rrect(&u->fb, c, u->t.radius * 2, fmax2(1, u->sc), u->t.field_border);
	int y = c.y0 + pad, lx = c.x0 + pad;
	draw_text(&u->fb, rect_make(lx, y, c.x1 - pad, y + S(u, 24)), adjust_name(next.kind), FONT_HEADING, u->t.text, ALIGN_LEFT);
	y += S(u, 30);
	bool changed = false, commit = false;
	if (levels) {
		static const char *chans[] = { "Composite", "Red", "Green", "Blue" };
		draw_text(&u->fb, rect_make(lx, y, lx + lw, y + fh), "Channel", FONT_BODY, u->t.text_dim, ALIGN_LEFT);
		ui_dropdown(u, uid("adj.channel", 0), rect_xywh(lx + lw, y, S(u, 150), fh), chans, 4, &a->adj_channel, NULL);
		y += fh + S(u, 8);
	}
	for (int i = 0; i < nf; i++) {
		draw_text(&u->fb, rect_make(lx, y, lx + lw, y + fh), f[i].label, FONT_BODY, u->t.text_dim, ALIGN_LEFT);
		int res = ui_number(u, uid("adj.field", i), rect_xywh(lx + lw, y, fw, fh), f[i].v, f[i].lo, f[i].hi, f[i].per, f[i].suffix, f[i].decimals);
		if (res) {
			changed = true;
			if (res == 2 || u->released || !u->down) commit = true;
		}
		y += fh + S(u, 8);
	}
	Rect done = rect_xywh(c.x1 - pad - S(u, 90), c.y1 - pad - S(u, 28), S(u, 90), S(u, 28));
	bool close = ui_text_button(u, uid("adj.done", 0), done, "Done", true, true) || (u->focus == 0 && ui_key(u, VK_ESCAPE));
	if (changed) layer_adjust_set(s, d->active, &next, commit);
	if (close) a->dialog = 0;
	PC_ZONE_END();
}
