/* Interactive selection, painting, and PNG render tools for the LLM dispatcher (L5). */
#define PC_MEM_TAG MEM_MISC
#include "llm.h"
#include "plat.h"
#include "trace/trace.h"
#include <stdio.h>
#include <string.h>
#include <math.h>

static void fail_res(LlmResult *out, const char *msg) {
	out->ok = false;
	snprintf(out->error, sizeof out->error, "%s", msg ? msg : "error");
}

static void ok_sel_result(Session *s, LlmResult *out) {
	llm_settle(s);
	JsonBuf b; jbuf_init(&b);
	jbuf_cstr(&b, "{\"has_selection\":"); jbuf_bool(&b, s->doc->has_selection);
	if (s->doc->has_selection) {
		Rect sb = sel_bounds(s->doc);
		jbuf_cstr(&b, ",\"bounds\":{\"x\":"); jbuf_int(&b, sb.x0);
		jbuf_cstr(&b, ",\"y\":"); jbuf_int(&b, sb.y0);
		jbuf_cstr(&b, ",\"w\":"); jbuf_int(&b, rect_w(sb));
		jbuf_cstr(&b, ",\"h\":"); jbuf_int(&b, rect_h(sb));
		jbuf_cstr(&b, "}");
	}
	jbuf_cstr(&b, ",\"history_pos\":"); jbuf_int(&b, s->hist_pos);
	jbuf_cstr(&b, "}");
	out->ok = true;
	out->json = b.data;
}

void llm_tool_select_rect(Session *s, const JsonVal *args, LlmResult *out) {
	if (!s->doc) { fail_res(out, "no open document"); return; }
	int x = json_int(json_get(args, "x"), 0);
	int y = json_int(json_get(args, "y"), 0);
	int w = json_int(json_get(args, "w"), json_int(json_get(args, "width"), 0));
	int h = json_int(json_get(args, "h"), json_int(json_get(args, "height"), 0));
	if (w <= 0 || h <= 0) { fail_res(out, "select_rect requires positive w and h"); return; }
	SelOp op = llm_parse_sel_op(json_str(json_get(args, "op"), "new"));
	sel_rect(s->doc, rect_xywh(x, y, w, h), op);
	s->sel_changed = true;
	sel_push_if_changed(s, "Rectangular Marquee");
	ok_sel_result(s, out);
}

void llm_tool_select_ellipse(Session *s, const JsonVal *args, LlmResult *out) {
	if (!s->doc) { fail_res(out, "no open document"); return; }
	int x = json_int(json_get(args, "x"), 0);
	int y = json_int(json_get(args, "y"), 0);
	int w = json_int(json_get(args, "w"), json_int(json_get(args, "width"), 0));
	int h = json_int(json_get(args, "h"), json_int(json_get(args, "height"), 0));
	if (w <= 0 || h <= 0) { fail_res(out, "select_ellipse requires positive w and h"); return; }
	SelOp op = llm_parse_sel_op(json_str(json_get(args, "op"), "new"));
	bool aa = json_bool(json_get(args, "aa"), true);
	sel_ellipse(s->doc, rect_xywh(x, y, w, h), op, aa);
	s->sel_changed = true;
	sel_push_if_changed(s, "Elliptical Marquee");
	ok_sel_result(s, out);
}

void llm_tool_select_lasso(Session *s, const JsonVal *args, LlmResult *out) {
	if (!s->doc) { fail_res(out, "no open document"); return; }
	const JsonVal *pts = json_get(args, "points");
	if (!pts || pts->type != JSON_ARRAY || pts->count < 3) {
		fail_res(out, "select_lasso requires 'points' array with at least 3 [x, y] pairs");
		return;
	}
	int n = pts->count;
	float *xy = xmalloc((size_t)n * 2 * sizeof(float));
	for (int i = 0; i < n; i++) {
		const JsonVal *p = json_at(pts, i);
		if (p && p->type == JSON_ARRAY && p->count >= 2) {
			xy[i * 2] = (float)json_num(json_at(p, 0), 0.0);
			xy[i * 2 + 1] = (float)json_num(json_at(p, 1), 0.0);
		} else if (p && p->type == JSON_OBJECT) {
			xy[i * 2] = (float)json_num(json_get(p, "x"), 0.0);
			xy[i * 2 + 1] = (float)json_num(json_get(p, "y"), 0.0);
		} else {
			xfree(xy);
			fail_res(out, "invalid point in select_lasso");
			return;
		}
	}
	SelOp op = llm_parse_sel_op(json_str(json_get(args, "op"), "new"));
	bool aa = json_bool(json_get(args, "aa"), true);
	sel_polygon(s->doc, xy, n, op, aa);
	xfree(xy);
	s->sel_changed = true;
	sel_push_if_changed(s, "Lasso");
	ok_sel_result(s, out);
}

void llm_tool_select_subject(Session *s, const JsonVal *args, LlmResult *out) {
	if (!s->doc) { fail_res(out, "no open document"); return; }
	SelOp op = llm_parse_sel_op(json_str(json_get(args, "op"), "new"));
	bool aa = json_bool(json_get(args, "aa"), true);
	bool all = json_bool(json_get(args, "all_layers"), s->ai_sample_all);
	llm_settle(s);
	op_select_subject_cached(s->doc, &s->cache, all, op, aa);
	s->sel_changed = true;
	sel_push_if_changed(s, "Select Subject");
	ok_sel_result(s, out);
}

void llm_tool_select_object(Session *s, const JsonVal *args, LlmResult *out) {
	if (!s->doc) { fail_res(out, "no open document"); return; }
	SelOp op = llm_parse_sel_op(json_str(json_get(args, "op"), "new"));
	bool aa = json_bool(json_get(args, "aa"), true);
	bool all = json_bool(json_get(args, "all_layers"), s->ai_sample_all);
	llm_settle(s);
	const JsonVal *box = json_get(args, "box");
	const JsonVal *pt = json_get(args, "point");
	if (box && box->type == JSON_OBJECT) {
		int x = json_int(json_get(box, "x"), 0);
		int y = json_int(json_get(box, "y"), 0);
		int w = json_int(json_get(box, "w"), json_int(json_get(box, "width"), 0));
		int h = json_int(json_get(box, "h"), json_int(json_get(box, "height"), 0));
		if (w <= 0 || h <= 0) { fail_res(out, "select_object box requires positive w and h"); return; }
		op_object_select_box_cached(s->doc, &s->cache, all, rect_xywh(x, y, w, h), op, aa);
	} else if (pt && pt->type == JSON_OBJECT) {
		int x = json_int(json_get(pt, "x"), 0);
		int y = json_int(json_get(pt, "y"), 0);
		op_object_select_point_cached(s->doc, &s->cache, all, x, y, op, aa);
	} else if (json_has(args, "x") && json_has(args, "y")) {
		int x = json_int(json_get(args, "x"), 0);
		int y = json_int(json_get(args, "y"), 0);
		int w = json_int(json_get(args, "w"), 0);
		int h = json_int(json_get(args, "h"), 0);
		if (w > 0 && h > 0) op_object_select_box_cached(s->doc, &s->cache, all, rect_xywh(x, y, w, h), op, aa);
		else op_object_select_point_cached(s->doc, &s->cache, all, x, y, op, aa);
	} else {
		fail_res(out, "select_object requires 'box' {x,y,w,h} or 'point' {x,y}");
		return;
	}
	s->sel_changed = true;
	sel_push_if_changed(s, "Object Selection");
	ok_sel_result(s, out);
}

static Tool parse_paint_tool(const char *name) {
	if (!name || !name[0] || strcmp(name, "brush") == 0) return TOOL_BRUSH;
	if (strcmp(name, "pencil") == 0) return TOOL_PENCIL;
	if (strcmp(name, "eraser") == 0) return TOOL_ERASER;
	return TOOL_BRUSH;
}

static bool is_num(const JsonVal *v) { return v && v->type == JSON_NUM; }

static bool read_stroke_pt(const JsonVal *p, double *x, double *y, float *pr) {
	*pr = 1.0f;
	if (p && p->type == JSON_ARRAY && is_num(json_at(p, 0)) && is_num(json_at(p, 1))) {
		*x = json_num(json_at(p, 0), 0.0);
		*y = json_num(json_at(p, 1), 0.0);
		if (p->count >= 3) *pr = fclamp((float)json_num(json_at(p, 2), 1.0), 0.01f, 1.0f);
		return true;
	}
	if (p && p->type == JSON_OBJECT && is_num(json_get(p, "x")) && is_num(json_get(p, "y"))) {
		*x = json_num(json_get(p, "x"), 0.0);
		*y = json_num(json_get(p, "y"), 0.0);
		if (json_has(p, "pressure")) *pr = fclamp((float)json_num(json_get(p, "pressure"), 1.0), 0.01f, 1.0f);
		return true;
	}
	return false;
}

/* The stroke uses its own tool, brush and colour and puts the user's back afterwards: an LLM
 * painting in an attached GUI must not change the brush the person is holding. */
void llm_tool_paint_stroke(Session *s, const JsonVal *args, LlmResult *out) {
	if (!s->doc) { fail_res(out, "no open document"); return; }
	/* everything is checked before the tool, brush or colour change: a refusal leaves them alone */
	const JsonVal *pts = json_get(args, "points"), *cv = json_get(args, "color");
	double x = 0, y = 0;
	float pr = 1.0f, col[4];
	if (!pts || pts->type != JSON_ARRAY || pts->count < 1) { fail_res(out, "'points' needs at least one [x, y] point"); return; }
	for (int i = 0; i < pts->count; i++)
		if (!read_stroke_pt(json_at(pts, i), &x, &y, &pr)) { fail_res(out, "every point is [x, y], [x, y, pressure] or {x, y, pressure}"); return; }
	bool has_color = cv && cv->type != JSON_NULL;
	if (has_color && !llm_parse_color(cv, col)) { fail_res(out, "'color' is not a colour ('#rrggbb' or [r, g, b])"); return; }
	Tool prev_tool = s->tool;
	float prev_fg[4];
	memcpy(prev_fg, s->fg, sizeof prev_fg);
	Tool t = parse_paint_tool(json_str(json_get(args, "tool"), "brush"));
	session_set_tool(s, t);
	BrushSettings *b = session_brush(s);
	if (!b) { session_set_tool(s, prev_tool); fail_res(out, "no active brush settings"); return; }
	BrushSettings saved = *b;
	if (json_has(args, "size")) b->size = (float)json_num(json_get(args, "size"), b->size);
	if (json_has(args, "hardness")) b->hardness = (float)(json_num(json_get(args, "hardness"), 100.0) / 100.0);
	if (json_has(args, "opacity")) b->opacity = (float)(json_num(json_get(args, "opacity"), 100.0) / 100.0);
	if (json_has(args, "flow")) b->flow = (float)(json_num(json_get(args, "flow"), 100.0) / 100.0);
	if (json_has(args, "spacing")) b->spacing = (float)(json_num(json_get(args, "spacing"), 25.0) / 100.0);
	if (json_has(args, "blend")) b->mode = llm_parse_blend(json_str(json_get(args, "blend"), NULL), b->mode);
	if (has_color) {
		s->fg[0] = col[0]; s->fg[1] = col[1]; s->fg[2] = col[2]; s->fg[3] = 1.0f;
	}
	read_stroke_pt(json_at(pts, 0), &x, &y, &pr);
	tool_down(s, x, y, pr, 0);
	for (int i = 1; i < pts->count; i++) {
		read_stroke_pt(json_at(pts, i), &x, &y, &pr);
		tool_move(s, x, y, pr, 0);
	}
	tool_up(s, x, y, 0);
	llm_settle(s);
	*b = saved;
	memcpy(s->fg, prev_fg, sizeof prev_fg);
	session_set_tool(s, prev_tool);
	JsonBuf jb; jbuf_init(&jb);
	jbuf_cstr(&jb, "{\"points\":"); jbuf_int(&jb, pts->count);
	jbuf_cstr(&jb, ",\"tool\":"); jbuf_str(&jb, tool_name(t));
	jbuf_cstr(&jb, ",\"history_pos\":"); jbuf_int(&jb, s->hist_pos);
	jbuf_cstr(&jb, "}");
	out->ok = true;
	out->json = jb.data;
}

/* Banded box-filter downsampler: reads src_rect in 256px-tall horizontal bands so even
 * huge documents never need a full-resolution allocation. */
static bool render_downscaled_rgba(const Document *d, const Layer *layer, Rect sr,
	int dw, int dh, uint8_t *dst_rgba) {
	int sw = rect_w(sr), sh = rect_h(sr);
	double *acc = xcalloc((size_t)dw * dh * 4, sizeof(double));
	double *wgt = xcalloc((size_t)dw * dh, sizeof(double));
	int band_h = imin(256, sh);
	uint8_t *band = xmalloc_try((size_t)sw * (size_t)band_h * 4);
	if (!band) { xfree(acc); xfree(wgt); return false; }

	for (int by = 0; by < sh; by += band_h) {
		int bh = imin(band_h, sh - by);
		Rect br = rect_xywh(sr.x0, sr.y0 + by, sw, bh);
		op_read_source_region_u8(d, layer, br, layer == NULL, band);
		for (int ly = 0; ly < bh; ly++) {
			int sy = by + ly;
			int dy = (int)((int64_t)sy * dh / sh);
			if (dy >= dh) dy = dh - 1;
			const uint8_t *row = band + (size_t)ly * sw * 4;
			for (int sx = 0; sx < sw; sx++) {
				int dx = (int)((int64_t)sx * dw / sw);
				if (dx >= dw) dx = dw - 1;
				size_t di = (size_t)dy * dw + dx;
				acc[di * 4 + 0] += row[sx * 4 + 0];
				acc[di * 4 + 1] += row[sx * 4 + 1];
				acc[di * 4 + 2] += row[sx * 4 + 2];
				acc[di * 4 + 3] += row[sx * 4 + 3];
				wgt[di] += 1.0;
			}
		}
	}
	for (size_t i = 0; i < (size_t)dw * dh; i++) {
		double inv = wgt[i] > 0.0 ? 1.0 / wgt[i] : 0.0;
		for (int c = 0; c < 4; c++) {
			int v = (int)(acc[i * 4 + c] * inv + 0.5);
			dst_rgba[i * 4 + c] = (uint8_t)iclamp(v, 0, 255);
		}
	}
	xfree(band);
	xfree(acc);
	xfree(wgt);
	return true;
}

void llm_tool_render(Session *s, const JsonVal *args, LlmResult *out) {
	if (!s->doc) { fail_res(out, "no open document"); return; }
	PC_ZONE_BEGIN("llm.render", CAT_CPU);
	llm_settle(s);
	const Document *d = s->doc;
	const Layer *layer = NULL;
	if (json_has(args, "layer")) {
		int li = json_int(json_get(args, "layer"), -1);
		if (li < 0 || li >= d->nlayers) {
			PC_ZONE_END();
			fail_res(out, "render 'layer' index out of range");
			return;
		}
		layer = d->layers[li];
	}
	Rect sr = doc_bounds(d);
	const JsonVal *reg = json_get(args, "region");
	if (reg && reg->type == JSON_OBJECT) {
		int rx = json_int(json_get(reg, "x"), 0);
		int ry = json_int(json_get(reg, "y"), 0);
		int rw = json_int(json_get(reg, "w"), json_int(json_get(reg, "width"), d->w));
		int rh = json_int(json_get(reg, "h"), json_int(json_get(reg, "height"), d->h));
		sr = rect_isect(sr, rect_xywh(rx, ry, rw, rh));
	}
	if (rect_is_empty(sr)) {
		PC_ZONE_END();
		fail_res(out, "render region is empty");
		return;
	}
	int max_dim = iclamp(json_int(json_get(args, "max_dim"), 1024), 16, 4096);
	int sw = rect_w(sr), sh = rect_h(sr);
	int dw = sw, dh = sh;
	if (dw > max_dim || dh > max_dim) {
		if (dw >= dh) { dh = imax(1, (int)((int64_t)sh * max_dim / sw)); dw = max_dim; }
		else { dw = imax(1, (int)((int64_t)sw * max_dim / sh)); dh = max_dim; }
	}
	uint8_t *rgba = xmalloc_try((size_t)dw * (size_t)dh * 4);
	if (!rgba) { PC_ZONE_END(); fail_res(out, "out of memory for render"); return; }
	if (!render_downscaled_rgba(d, layer, sr, dw, dh, rgba)) {
		xfree(rgba);
		PC_ZONE_END();
		fail_res(out, "out of memory reading render bands");
		return;
	}
	uint8_t *png = NULL;
	size_t png_len = 0;
	bool enc = plat_image_encode_png_memory(dw, dh, rgba, &png, &png_len);
	xfree(rgba);
	PC_ZONE_END();
	if (!enc || !png || png_len == 0) {
		xfree(png);
		fail_res(out, "PNG encoding failed");
		return;
	}
	out->ok = true;
	out->is_image = true;
	out->png = png;
	out->png_len = png_len;
	out->png_w = dw;
	out->png_h = dh;
	JsonBuf b; jbuf_init(&b);
	jbuf_cstr(&b, "{\"width\":"); jbuf_int(&b, dw);
	jbuf_cstr(&b, ",\"height\":"); jbuf_int(&b, dh);
	jbuf_cstr(&b, ",\"source_rect\":{\"x\":"); jbuf_int(&b, sr.x0);
	jbuf_cstr(&b, ",\"y\":"); jbuf_int(&b, sr.y0);
	jbuf_cstr(&b, ",\"w\":"); jbuf_int(&b, sw);
	jbuf_cstr(&b, ",\"h\":"); jbuf_int(&b, sh);
	jbuf_cstr(&b, "},\"bytes\":"); jbuf_u64(&b, (uint64_t)png_len);
	jbuf_cstr(&b, "}");
	out->json = b.data;
}
