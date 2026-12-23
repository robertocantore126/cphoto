/* A shape layer in a .pcc file (L3). The first shape is stored as it always was; what .pcc 26 added (turned shapes, the
 * flower and the others, an outline with a gradient, the more shapes of a Vector layer) comes after it, and only in
 * layers that have it: a document without them is still a .pcc 25, which an older cphoto opens. */
#define PC_MEM_TAG MEM_IO
#include "io_shape.h"
#include "io_text.h"
#include "io_tiles.h"
#include <string.h>

static bool wr(FILE *f, const void *p, size_t n) { return fwrite(p, 1, n, f) == n; }
static bool rd(FILE *f, void *p, size_t n) { return fread(p, 1, n, f) == n; }

bool pcc_shape_is_26(const ShapeData *s) {
	return s && (s->nmore || s->rot != 0.0f || s->kind > SHAPE_CUSTOM || s->stroke_kind > 1);
}

bool pcc_doc_is_26(const Document *d) {
	for (int i = 0; i < d->nlayers; i++) if (pcc_shape_is_26(d->layers[i]->shape)) return true;
	return false;
}

static bool wr_one(FILE *f, const ShapeData *sh) {
	/* Zero-padded copy with custom_path cleared so heap pointers/padding never leak to disk. */
	ShapeData c;
	memset(&c, 0, sizeof c);
	c.kind = sh->kind;
	c.x = sh->x; c.y = sh->y; c.w = sh->w; c.h = sh->h;
	c.sides = sh->sides; c.corner_r = sh->corner_r; c.inner_ratio = sh->inner_ratio;
	c.fill_kind = sh->fill_kind; memcpy(c.fill_rgb, sh->fill_rgb, sizeof c.fill_rgb);
	c.fill_grad = sh->fill_grad;
	c.stroke_kind = sh->stroke_kind; memcpy(c.stroke_rgb, sh->stroke_rgb, sizeof c.stroke_rgb);
	c.stroke_width = sh->stroke_width; c.stroke_align = sh->stroke_align;
	c.line_x0 = sh->line_x0; c.line_y0 = sh->line_y0; c.line_x1 = sh->line_x1; c.line_y1 = sh->line_y1;
	return wr(f, &c, PCC_SHAPE_BYTES) && pcc_wr_path(f, sh->custom_path);
}

static bool wr_one_26(FILE *f, const ShapeData *sh) {
	uint8_t how[2] = { sh->stroke_along, sh->stroke_kind == 2 };
	return wr(f, &sh->rot, 4) && wr(f, how, 2) && (!how[1] || wr(f, &sh->stroke_grad, sizeof sh->stroke_grad));
}

bool pcc_wr_shape(FILE *f, const ShapeData *sh) {
	bool ok = wr_one(f, sh);
	if (!ok || !pcc_shape_is_26(sh)) return ok;
	int32_t more = sh->nmore;
	ok = wr_one_26(f, sh) && wr(f, &more, 4);
	for (int i = 0; ok && i < more; i++) ok = wr_one(f, sh->more[i]) && wr_one_26(f, sh->more[i]);
	return ok;
}

static bool rd_one(FILE *f, int ver, ShapeData *sh) {
	bool ok = pcc_rd_shape(f, ver, sh);
	sh->refs = 1;
	sh->custom_path = NULL;
	return ok && pcc_rd_path(f, &sh->custom_path, ver);
}

static bool rd_one_26(FILE *f, int ver, ShapeData *sh) {
	uint8_t how[2];
	if (!rd(f, &sh->rot, 4) || !rd(f, how, 2)) return false;
	sh->stroke_along = how[0] != 0;
	return !how[1] || pcc_rd_grad(f, ver, &sh->stroke_grad);
}

ShapeData *pcc_rd_shapes(FILE *f, int ver, bool is_26, bool *ok) {
	ShapeData *sh = xcalloc(1, sizeof *sh);
	int32_t more = 0;
	*ok = rd_one(f, ver, sh) && (!is_26 || (rd_one_26(f, ver, sh) && rd(f, &more, 4) && more >= 0 && more < VEC_MAX_ITEMS));
	if (!*ok || !more) return sh;
	sh->more = xcalloc((size_t)more, sizeof *sh->more);
	while (*ok && sh->nmore < more) {
		ShapeData *it = sh->more[sh->nmore++] = xcalloc(1, sizeof *it);
		*ok = rd_one(f, ver, it) && rd_one_26(f, ver, it);
	}
	return sh;
}
