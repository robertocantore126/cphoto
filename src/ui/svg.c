#define PC_MEM_TAG MEM_UI
#include "svg.h"
#include <ctype.h>
#include <stdio.h>

typedef struct { float x, y; } V2;

typedef struct {
	V2 *pts;
	int n, cap;
	bool closed;
} Poly;

typedef struct {
	Poly *polys;
	int n, cap;
	bool stroke, fill;
	float width;
	float dash[8];
	int ndash;
	/* fill="url(#...)": alpha ramps from a0 at x = gx0 to a1 at x = gx1 */
	bool grad;
	float gx0, gx1, ga0, ga1;
} Shape;

typedef struct {
	Shape *shapes;
	int n, cap;
	float root_width;
	bool root_stroke, root_fill;
	float grad_x0, grad_x1, grad_a0, grad_a1;
	bool has_grad;
} Scene;

static void poly_add(Poly *p, float x, float y) {
	if (p->n && fabsf(p->pts[p->n - 1].x - x) < 1e-6f && fabsf(p->pts[p->n - 1].y - y) < 1e-6f) return;
	if (p->n == p->cap) {
		p->cap = p->cap ? p->cap * 2 : 16;
		p->pts = xrealloc(p->pts, sizeof(V2) * p->cap);
	}
	p->pts[p->n].x = x;
	p->pts[p->n].y = y;
	p->n++;
}

static Poly *shape_new_poly(Shape *s) {
	if (s->n == s->cap) {
		s->cap = s->cap ? s->cap * 2 : 4;
		s->polys = xrealloc(s->polys, sizeof(Poly) * s->cap);
	}
	Poly *p = &s->polys[s->n++];
	memset(p, 0, sizeof *p);
	return p;
}

static Shape *scene_new_shape(Scene *sc) {
	if (sc->n == sc->cap) {
		sc->cap = sc->cap ? sc->cap * 2 : 8;
		sc->shapes = xrealloc(sc->shapes, sizeof(Shape) * sc->cap);
	}
	Shape *s = &sc->shapes[sc->n++];
	memset(s, 0, sizeof *s);
	return s;
}

/* ---- attribute helpers ---- */

/* Finds attr="value" inside [tag, end); copies value. */
static bool attr(const char *tag, const char *end, const char *name, char *out, size_t cap) {
	size_t nl = strlen(name);
	for (const char *p = tag; p + nl + 2 < end; p++) {
		if ((p == tag || isspace((unsigned char)p[-1])) && strncmp(p, name, nl) == 0 && p[nl] == '=' && (p[nl + 1] == '"' || p[nl + 1] == '\'')) {
			char q = p[nl + 1];
			const char *v = p + nl + 2;
			const char *e = v;
			while (e < end && *e != q) e++;
			size_t n = (size_t)(e - v);
			if (n >= cap) n = cap - 1;
			memcpy(out, v, n);
			out[n] = 0;
			return true;
		}
	}
	return false;
}

static float attrf(const char *tag, const char *end, const char *name, float def) {
	char v[64];
	if (!attr(tag, end, name, v, sizeof v)) return def;
	return (float)atof(v);
}

/* ---- path data ---- */

static const char *skip_sep(const char *p) {
	while (*p && (isspace((unsigned char)*p) || *p == ',')) p++;
	return p;
}

static bool read_num(const char **pp, float *out) {
	const char *p = skip_sep(*pp);
	char *e;
	if (!*p || !(isdigit((unsigned char)*p) || *p == '-' || *p == '+' || *p == '.')) return false;
	*out = strtof(p, &e);
	if (e == p) return false;
	*pp = e;
	return true;
}

static bool read_flag(const char **pp, float *out) {
	const char *p = skip_sep(*pp);
	if (*p != '0' && *p != '1') return false;
	*out = (float)(*p - '0');
	*pp = p + 1;
	return true;
}

static void flatten_cubic(Poly *p, V2 a, V2 b, V2 c, V2 d) {
	const int N = 16;
	for (int i = 1; i <= N; i++) {
		float t = (float)i / N, u = 1 - t;
		float x = u * u * u * a.x + 3 * u * u * t * b.x + 3 * u * t * t * c.x + t * t * t * d.x;
		float y = u * u * u * a.y + 3 * u * u * t * b.y + 3 * u * t * t * c.y + t * t * t * d.y;
		poly_add(p, x, y);
	}
}

static void flatten_quad(Poly *p, V2 a, V2 b, V2 c) {
	const int N = 12;
	for (int i = 1; i <= N; i++) {
		float t = (float)i / N, u = 1 - t;
		poly_add(p, u * u * a.x + 2 * u * t * b.x + t * t * c.x, u * u * a.y + 2 * u * t * b.y + t * t * c.y);
	}
}

/* SVG endpoint arc -> centre parameterisation (SVG 1.1 implementation notes F.6.5). */
static void flatten_arc(Poly *p, V2 a, float rx, float ry, float rot_deg, bool large, bool sweep, V2 b) {
	if (rx == 0 || ry == 0) { poly_add(p, b.x, b.y); return; }
	rx = fabsf(rx); ry = fabsf(ry);
	float phi = rot_deg * 3.14159265f / 180.0f, cp = cosf(phi), sp = sinf(phi);
	float dx = (a.x - b.x) / 2, dy = (a.y - b.y) / 2;
	float x1 = cp * dx + sp * dy, y1 = -sp * dx + cp * dy;
	float lam = (x1 * x1) / (rx * rx) + (y1 * y1) / (ry * ry);
	if (lam > 1) { float s = sqrtf(lam); rx *= s; ry *= s; }
	float num = rx * rx * ry * ry - rx * rx * y1 * y1 - ry * ry * x1 * x1;
	float den = rx * rx * y1 * y1 + ry * ry * x1 * x1;
	float co = den > 0 ? sqrtf(fmax2(0, num / den)) : 0;
	if (large == sweep) co = -co;
	float cxp = co * rx * y1 / ry, cyp = -co * ry * x1 / rx;
	float cx = cp * cxp - sp * cyp + (a.x + b.x) / 2, cy = sp * cxp + cp * cyp + (a.y + b.y) / 2;
	float t1 = atan2f((y1 - cyp) / ry, (x1 - cxp) / rx);
	float t2 = atan2f((-y1 - cyp) / ry, (-x1 - cxp) / rx);
	float dt = t2 - t1;
	const float TAU = 6.2831853f;
	if (sweep && dt < 0) dt += TAU;
	if (!sweep && dt > 0) dt -= TAU;
	int n = (int)ceilf(fabsf(dt) / (TAU / 48)) + 1;
	for (int i = 1; i <= n; i++) {
		float t = t1 + dt * i / n;
		float ex = rx * cosf(t), ey = ry * sinf(t);
		poly_add(p, cp * ex - sp * ey + cx, sp * ex + cp * ey + cy);
	}
}

static void parse_path(Shape *s, const char *d) {
	const char *p = d;
	V2 cur = { 0, 0 }, start = { 0, 0 }, ctrl = { 0, 0 };
	char cmd = 0, prev = 0;
	Poly *poly = NULL;
	for (;;) {
		p = skip_sep(p);
		if (!*p) break;
		if (isalpha((unsigned char)*p)) cmd = *p++;
		else if (!cmd) break;
		bool rel = islower((unsigned char)cmd);
		char C = (char)toupper((unsigned char)cmd);
		float v[7];
		if (C == 'Z') {
			if (poly) { poly->closed = true; cur = start; }
			poly = NULL;
			prev = 'Z';
			cmd = 0;
			continue;
		}
		int need = C == 'M' || C == 'L' || C == 'T' ? 2 : C == 'H' || C == 'V' ? 1 : C == 'C' ? 6 : C == 'S' || C == 'Q' ? 4 : C == 'A' ? 7 : 0;
		if (!need) break;
		bool ok = true;
		for (int i = 0; i < need && ok; i++) ok = (C == 'A' && (i == 3 || i == 4)) ? read_flag(&p, &v[i]) : read_num(&p, &v[i]);
		if (!ok) break;
		if (!poly && C != 'M') { poly = shape_new_poly(s); poly_add(poly, cur.x, cur.y); start = cur; }
		V2 o = rel ? cur : (V2){ 0, 0 };
		switch (C) {
		case 'M':
			cur = (V2){ o.x + v[0], o.y + v[1] };
			start = cur;
			poly = shape_new_poly(s);
			poly_add(poly, cur.x, cur.y);
			cmd = rel ? 'l' : 'L'; /* following pairs are line-tos */
			break;
		case 'L': cur = (V2){ o.x + v[0], o.y + v[1] }; poly_add(poly, cur.x, cur.y); break;
		case 'H': cur.x = (rel ? cur.x : 0) + v[0]; poly_add(poly, cur.x, cur.y); break;
		case 'V': cur.y = (rel ? cur.y : 0) + v[0]; poly_add(poly, cur.x, cur.y); break;
		case 'C': {
			V2 b = { o.x + v[0], o.y + v[1] }, c = { o.x + v[2], o.y + v[3] }, e = { o.x + v[4], o.y + v[5] };
			flatten_cubic(poly, cur, b, c, e);
			ctrl = c; cur = e;
			break;
		}
		case 'S': {
			V2 b = (toupper((unsigned char)prev) == 'C' || toupper((unsigned char)prev) == 'S') ? (V2){ 2 * cur.x - ctrl.x, 2 * cur.y - ctrl.y } : cur;
			V2 c = { o.x + v[0], o.y + v[1] }, e = { o.x + v[2], o.y + v[3] };
			flatten_cubic(poly, cur, b, c, e);
			ctrl = c; cur = e;
			break;
		}
		case 'Q': {
			V2 b = { o.x + v[0], o.y + v[1] }, e = { o.x + v[2], o.y + v[3] };
			flatten_quad(poly, cur, b, e);
			ctrl = b; cur = e;
			break;
		}
		case 'T': {
			V2 b = (toupper((unsigned char)prev) == 'Q' || toupper((unsigned char)prev) == 'T') ? (V2){ 2 * cur.x - ctrl.x, 2 * cur.y - ctrl.y } : cur;
			V2 e = { o.x + v[0], o.y + v[1] };
			flatten_quad(poly, cur, b, e);
			ctrl = b; cur = e;
			break;
		}
		case 'A': {
			V2 e = { o.x + v[5], o.y + v[6] };
			flatten_arc(poly, cur, v[0], v[1], v[2], v[3] != 0, v[4] != 0, e);
			cur = e;
			break;
		}
		}
		prev = C == 'M' ? 'L' : cmd;
		if (C != 'M') prev = C;
	}
}

static void add_ellipse(Shape *s, float cx, float cy, float rx, float ry) {
	Poly *p = shape_new_poly(s);
	int n = 64;
	for (int i = 0; i < n; i++) {
		float t = 6.2831853f * i / n;
		poly_add(p, cx + rx * cosf(t), cy + ry * sinf(t));
	}
	p->closed = true;
}

static void add_rect(Shape *s, float x, float y, float w, float h, float rx, float ry) {
	if (rx <= 0 && ry > 0) rx = ry;
	if (ry <= 0 && rx > 0) ry = rx;
	rx = fmin2(rx, w / 2);
	ry = fmin2(ry, h / 2);
	Poly *p = shape_new_poly(s);
	if (rx <= 0) {
		poly_add(p, x, y); poly_add(p, x + w, y); poly_add(p, x + w, y + h); poly_add(p, x, y + h);
	} else {
		const int N = 8;
		float cx[4] = { x + w - rx, x + w - rx, x + rx, x + rx }, cy[4] = { y + ry, y + h - ry, y + h - ry, y + ry };
		float a0[4] = { -1.5707963f, 0, 1.5707963f, 3.1415926f };
		for (int c = 0; c < 4; c++)
			for (int i = 0; i <= N; i++) {
				float t = a0[c] + 1.5707963f * i / N;
				poly_add(p, cx[c] + rx * cosf(t), cy[c] + ry * sinf(t));
			}
	}
	p->closed = true;
}

static void add_points(Shape *s, const char *pts, bool closed) {
	Poly *p = shape_new_poly(s);
	const char *q = pts;
	float x, y;
	while (read_num(&q, &x) && read_num(&q, &y)) poly_add(p, x, y);
	p->closed = closed;
}

/* ---- scene ---- */

static void parse(Scene *sc, const char *svg, float stroke_override) {
	sc->root_width = 2.0f;
	sc->root_stroke = true;
	sc->root_fill = false;
	const char *p = svg;
	while ((p = strchr(p, '<')) != NULL) {
		const char *end = strchr(p, '>');
		if (!end) break;
		char name[32] = { 0 };
		int k = 0;
		const char *q = p + 1;
		while (k < 31 && (isalnum((unsigned char)*q) || *q == '-')) name[k++] = *q++;
		char v[4096];
		if (strcmp(name, "svg") == 0) {
			sc->root_width = stroke_override > 0 ? stroke_override : attrf(p, end, "stroke-width", 2.0f);
			if (attr(p, end, "stroke", v, sizeof v)) sc->root_stroke = strcmp(v, "none") != 0;
			if (attr(p, end, "fill", v, sizeof v)) sc->root_fill = strcmp(v, "none") != 0;
		} else if (strcmp(name, "linearGradient") == 0) {
			sc->has_grad = true;
			sc->grad_x0 = attrf(p, end, "x1", 0);
			sc->grad_x1 = attrf(p, end, "x2", 24);
			sc->grad_a0 = -1;
		} else if (strcmp(name, "stop") == 0) {
			float a = attrf(p, end, "stop-opacity", 1.0f);
			if (sc->grad_a0 < 0) sc->grad_a0 = a;
			sc->grad_a1 = a;
		} else if (!strcmp(name, "path") || !strcmp(name, "line") || !strcmp(name, "circle") || !strcmp(name, "ellipse") ||
			!strcmp(name, "rect") || !strcmp(name, "polyline") || !strcmp(name, "polygon")) {
			Shape *s = scene_new_shape(sc);
			s->stroke = sc->root_stroke;
			s->fill = sc->root_fill;
			s->width = sc->root_width;
			if (attr(p, end, "stroke", v, sizeof v)) s->stroke = strcmp(v, "none") != 0;
			if (attr(p, end, "fill", v, sizeof v)) {
				s->fill = strcmp(v, "none") != 0;
				if (strncmp(v, "url(", 4) == 0 && sc->has_grad) {
					s->grad = true;
					s->gx0 = sc->grad_x0; s->gx1 = sc->grad_x1; s->ga0 = sc->grad_a0 < 0 ? 1 : sc->grad_a0; s->ga1 = sc->grad_a1;
				}
			}
			if (attr(p, end, "stroke-width", v, sizeof v)) s->width = (float)atof(v);
			if (attr(p, end, "stroke-dasharray", v, sizeof v)) {
				const char *d = v;
				float x;
				while (s->ndash < 8 && read_num(&d, &x)) s->dash[s->ndash++] = x;
				if (s->ndash % 2 == 1 && s->ndash < 8) { s->dash[s->ndash] = s->dash[s->ndash - 1]; s->ndash++; }
			}
			if (!strcmp(name, "path")) {
				char *d = xmalloc(16384);
				if (attr(p, end, "d", d, 16384)) parse_path(s, d);
				xfree(d);
			} else if (!strcmp(name, "line")) {
				Poly *l = shape_new_poly(s);
				poly_add(l, attrf(p, end, "x1", 0), attrf(p, end, "y1", 0));
				poly_add(l, attrf(p, end, "x2", 0), attrf(p, end, "y2", 0));
			} else if (!strcmp(name, "circle")) {
				float r = attrf(p, end, "r", 0);
				add_ellipse(s, attrf(p, end, "cx", 0), attrf(p, end, "cy", 0), r, r);
			} else if (!strcmp(name, "ellipse")) {
				add_ellipse(s, attrf(p, end, "cx", 0), attrf(p, end, "cy", 0), attrf(p, end, "rx", 0), attrf(p, end, "ry", 0));
			} else if (!strcmp(name, "rect")) {
				add_rect(s, attrf(p, end, "x", 0), attrf(p, end, "y", 0), attrf(p, end, "width", 0), attrf(p, end, "height", 0),
					attrf(p, end, "rx", 0), attrf(p, end, "ry", 0));
			} else {
				char *pts = xmalloc(8192);
				if (attr(p, end, "points", pts, 8192)) add_points(s, pts, !strcmp(name, "polygon"));
				xfree(pts);
			}
		}
		p = end + 1;
	}
}

static void scene_free(Scene *sc) {
	for (int i = 0; i < sc->n; i++) {
		for (int j = 0; j < sc->shapes[i].n; j++) xfree(sc->shapes[i].polys[j].pts);
		xfree(sc->shapes[i].polys);
	}
	xfree(sc->shapes);
}

/* Split a polyline into dash pieces (as new polys). */
static void dash_poly(const Poly *src, const float *dash, int ndash, Shape *out) {
	int n = src->n + (src->closed ? 1 : 0);
	int di = 0;
	float left = dash[0];
	bool on = true;
	Poly *cur = shape_new_poly(out);
	poly_add(cur, src->pts[0].x, src->pts[0].y);
	for (int i = 1; i < n; i++) {
		V2 a = src->pts[i - 1], b = src->pts[i % src->n];
		float len = hypotf(b.x - a.x, b.y - a.y), pos = 0;
		while (len - pos > left) {
			pos += left;
			float t = pos / len;
			V2 m = { a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t };
			if (on) poly_add(cur, m.x, m.y);
			on = !on;
			di = (di + 1) % ndash;
			left = dash[di];
			if (on) { cur = shape_new_poly(out); poly_add(cur, m.x, m.y); }
		}
		left -= len - pos;
		if (on) poly_add(cur, b.x, b.y);
	}
}

static float seg_dist2(float px, float py, V2 a, V2 b) {
	float dx = b.x - a.x, dy = b.y - a.y;
	float l2 = dx * dx + dy * dy;
	float t = l2 > 0 ? ((px - a.x) * dx + (py - a.y) * dy) / l2 : 0;
	t = fclamp(t, 0, 1);
	float ex = a.x + dx * t - px, ey = a.y + dy * t - py;
	return ex * ex + ey * ey;
}

static int winding(const Shape *s, float x, float y) {
	int w = 0;
	for (int i = 0; i < s->n; i++) {
		const Poly *p = &s->polys[i];
		for (int j = 0; j < p->n; j++) {
			V2 a = p->pts[j], b = p->pts[(j + 1) % p->n];
			if (a.y <= y) {
				if (b.y > y && (b.x - a.x) * (y - a.y) - (x - a.x) * (b.y - a.y) > 0) w++;
			} else if (b.y <= y && (b.x - a.x) * (y - a.y) - (x - a.x) * (b.y - a.y) < 0) {
				w--;
			}
		}
	}
	return w;
}

bool svg_render(const char *svg, int size, float stroke_width, uint8_t *out) {
	Scene sc = { 0 };
	sc.grad_a0 = -1;
	parse(&sc, svg, stroke_width);
	memset(out, 0, (size_t)size * size);
	float scale = size / 24.0f;
	float *acc = xcalloc((size_t)size * size, sizeof(float));
	for (int si = 0; si < sc.n; si++) {
		Shape *s = &sc.shapes[si];
		if (s->fill) {
			for (int y = 0; y < size; y++)
				for (int x = 0; x < size; x++) {
					float cov = 0;
					for (int sy = 0; sy < 4; sy++)
						for (int sx = 0; sx < 4; sx++) {
							float ux = (x + (sx + 0.5f) / 4) / scale, uy = (y + (sy + 0.5f) / 4) / scale;
							if (winding(s, ux, uy) != 0) cov += 1.0f / 16;
						}
					if (s->grad) {
						float ux = (x + 0.5f) / scale;
						float t = s->gx1 != s->gx0 ? fclamp((ux - s->gx0) / (s->gx1 - s->gx0), 0, 1) : 0;
						cov *= s->ga0 + (s->ga1 - s->ga0) * t;
					}
					float *a = &acc[y * size + x];
					*a = *a + cov * (1 - *a);
				}
		}
		if (s->stroke && s->width > 0) {
			Shape dashed = { 0 };
			const Shape *st = s;
			if (s->ndash >= 2) {
				for (int i = 0; i < s->n; i++) if (s->polys[i].n > 1) dash_poly(&s->polys[i], s->dash, s->ndash, &dashed);
				st = &dashed;
			}
			float hw = s->width * scale * 0.5f;
			for (int i = 0; i < st->n; i++) {
				const Poly *p = &st->polys[i];
				if (p->n == 0) continue;
				int segs = p->n == 1 ? 1 : p->n - 1 + (p->closed ? 1 : 0);
				/* bounding box in pixels */
				float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
				for (int j = 0; j < p->n; j++) {
					x0 = fmin2(x0, p->pts[j].x * scale); x1 = fmax2(x1, p->pts[j].x * scale);
					y0 = fmin2(y0, p->pts[j].y * scale); y1 = fmax2(y1, p->pts[j].y * scale);
				}
				int bx0 = imax(0, (int)floorf(x0 - hw - 1)), by0 = imax(0, (int)floorf(y0 - hw - 1));
				int bx1 = imin(size, (int)ceilf(x1 + hw + 1)), by1 = imin(size, (int)ceilf(y1 + hw + 1));
				for (int y = by0; y < by1; y++)
					for (int x = bx0; x < bx1; x++) {
						float px = x + 0.5f, py = y + 0.5f, best = 1e30f;
						for (int j = 0; j < segs; j++) {
							V2 a = p->pts[j], b = p->pts[(j + 1) % p->n];
							a.x *= scale; a.y *= scale; b.x *= scale; b.y *= scale;
							float d2 = seg_dist2(px, py, a, b);
							if (d2 < best) best = d2;
						}
						float cov = fclamp(hw + 0.5f - sqrtf(best), 0, 1);
						float *a = &acc[y * size + x];
						if (cov > *a) *a = cov;
					}
			}
			if (st == &dashed) {
				for (int j = 0; j < dashed.n; j++) xfree(dashed.polys[j].pts);
				xfree(dashed.polys);
			}
		}
	}
	for (int i = 0; i < size * size; i++) out[i] = (uint8_t)(fclamp(acc[i], 0, 1) * 255 + 0.5f);
	xfree(acc);
	bool any = sc.n > 0;
	scene_free(&sc);
	return any;
}
