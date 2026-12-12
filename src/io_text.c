/* Variable-length rich text and vector path .pcc serialization, v11-v14 backward compatibility (L4). */
#define PC_MEM_TAG MEM_IO
#include "io_text.h"
#include "trace/alloc.h"
#include <string.h>

typedef struct {
	volatile long refs;
	char content[1024];
	char font_family[64];
	float font_size;
	bool bold, italic, underline, strikethrough;
	int align;
	float tracking;
	float leading;
	float color[4];
	double x, y;
	bool vertical;
} OldTextDataV11;

static bool wr(FILE *f, const void *p, size_t n) { return fwrite(p, 1, n, f) == n; }
static bool rd(FILE *f, void *p, size_t n) { return fread(p, 1, n, f) == n; }

bool pcc_wr_text(FILE *f, const TextData *td) {
	if (!td) return false;
	uint32_t tlen = (uint32_t)td->text_len;
	uint8_t flags[4] = {
		td->bold ? 1 : 0, td->italic ? 1 : 0,
		td->underline ? 1 : 0, td->strikethrough ? 1 : 0
	};
	uint8_t vert = td->vertical ? 1 : 0;
	int32_t align = (int32_t)td->align;
	float flts[3] = { td->font_size, td->tracking, td->leading };
	double geom[7] = { td->x, td->y, (double)td->wrap_width, td->mat[0], td->mat[1], td->mat[2], td->mat[3] };
	char font[64] = { 0 };
	memcpy(font, td->font_family, sizeof font);
	bool ok = wr(f, &tlen, 4) && (tlen == 0 || wr(f, td->text, tlen));
	ok = ok && wr(f, font, 64) && wr(f, flts, sizeof flts) && wr(f, flags, 4) &&
		wr(f, &align, 4) && wr(f, td->color, sizeof td->color) &&
		wr(f, geom, sizeof geom) && wr(f, &vert, 1);
	uint32_t nr = (uint32_t)td->nruns, np = (uint32_t)td->nparas;
	ok = ok && wr(f, &nr, 4);
	for (uint32_t i = 0; ok && i < nr; i++) {
		const TextRun *r = &td->runs[i];
		uint32_t se[2] = { r->start, r->end };
		char rf[64] = { 0 };
		memcpy(rf, r->font_family, sizeof rf);
		uint8_t rfl[4] = { r->bold ? 1 : 0, r->italic ? 1 : 0, r->underline ? 1 : 0, r->strikethrough ? 1 : 0 };
		float rsz[2] = { r->font_size, r->tracking };
		ok = wr(f, se, 8) && wr(f, rf, 64) && wr(f, rsz, 8) && wr(f, rfl, 4) && wr(f, r->color, 16);
	}
	ok = ok && wr(f, &np, 4);
	for (uint32_t i = 0; ok && i < np; i++) {
		const TextPara *p = &td->paras[i];
		uint32_t se[2] = { p->start, p->end };
		int32_t pal = (int32_t)p->align;
		float pfl[3] = { p->space_before, p->space_after, p->leading };
		uint8_t bl = p->bullet_level;
		ok = wr(f, se, 8) && wr(f, &pal, 4) && wr(f, pfl, 12) && wr(f, &bl, 1);
	}
	if (ok) {
		uint8_t hp = td->has_persp ? 1 : 0;
		ok = wr(f, &hp, 1);
		if (ok && hp) ok = wr(f, td->persp, sizeof td->persp);
	}
	/* 20: Warp Text on the layer */
	if (ok) {
		int32_t ws = (int32_t)td->warp_style;
		float wf[3] = { td->warp_bend, td->warp_h, td->warp_v };
		ok = wr(f, &ws, 4) && wr(f, wf, sizeof wf);
	}
	return ok;
}

static bool rd_text_v15(FILE *f, int ver, TextData *td) {
	uint32_t tlen = 0;
	if (!rd(f, &tlen, 4) || tlen > 16u * 1024u * 1024u) return false;
	char *buf = xmalloc((size_t)tlen + 1);
	if (tlen > 0 && !rd(f, buf, tlen)) { xfree(buf); return false; }
	buf[tlen] = 0;
	uint8_t flags[4], vert = 0;
	int32_t align = 0;
	float flts[3];
	double geom[7];
	char font[64];
	bool ok = rd(f, font, 64) && rd(f, flts, sizeof flts) && rd(f, flags, 4) &&
		rd(f, &align, 4) && rd(f, td->color, sizeof td->color) &&
		rd(f, geom, sizeof geom) && rd(f, &vert, 1);
	if (!ok) { xfree(buf); return false; }
	font[63] = 0;
	memcpy(td->font_family, font, 64);
	td->font_size = flts[0]; td->tracking = flts[1]; td->leading = flts[2];
	td->bold = flags[0] != 0; td->italic = flags[1] != 0;
	td->underline = flags[2] != 0; td->strikethrough = flags[3] != 0;
	td->align = align;
	td->x = geom[0]; td->y = geom[1]; td->wrap_width = (float)geom[2];
	td->mat[0] = geom[3]; td->mat[1] = geom[4]; td->mat[2] = geom[5]; td->mat[3] = geom[6];
	td->vertical = vert != 0;
	text_set_plain(td, buf);
	xfree(buf);
	uint32_t max_len = (uint32_t)(td->text_len >= 0 ? td->text_len : 0);
	uint32_t nr = 0, np = 0;
	if (!rd(f, &nr, 4) || nr > (1u << 20)) return false;
	if (nr > 0) {
		xfree(td->runs);
		td->runs = xcalloc(nr, sizeof(TextRun));
		td->nruns = td->cap_runs = (int)nr;
		for (uint32_t i = 0; i < nr; i++) {
			TextRun *r = &td->runs[i];
			uint32_t se[2]; uint8_t rfl[4]; float rsz[2];
			if (!rd(f, se, 8) || !rd(f, r->font_family, 64) || !rd(f, rsz, 8) || !rd(f, rfl, 4) || !rd(f, r->color, 16))
				return false;
			r->font_family[63] = 0;
			r->start = se[0] <= max_len ? se[0] : max_len;
			r->end = se[1] <= max_len ? se[1] : max_len;
			r->font_size = rsz[0]; r->tracking = rsz[1];
			r->bold = rfl[0] != 0; r->italic = rfl[1] != 0;
			r->underline = rfl[2] != 0; r->strikethrough = rfl[3] != 0;
		}
	}
	if (!rd(f, &np, 4) || np > (1u << 20)) return false;
	if (np > 0) {
		xfree(td->paras);
		td->paras = xcalloc(np, sizeof(TextPara));
		td->nparas = td->cap_paras = (int)np;
		for (uint32_t i = 0; i < np; i++) {
			TextPara *p = &td->paras[i];
			uint32_t se[2]; int32_t pal; float pfl[3]; uint8_t bl;
			if (!rd(f, se, 8) || !rd(f, &pal, 4) || !rd(f, pfl, 12) || !rd(f, &bl, 1)) return false;
			p->start = se[0] <= max_len ? se[0] : max_len;
			p->end = se[1] <= max_len ? se[1] : max_len;
			p->align = pal; p->space_before = pfl[0]; p->space_after = pfl[1]; p->leading = pfl[2];
			p->bullet_level = bl;
		}
	}
	if (ver >= 18) {
		uint8_t hp = 0;
		if (!rd(f, &hp, 1)) return false;
		td->has_persp = hp != 0;
		if (td->has_persp && !rd(f, td->persp, sizeof td->persp)) return false;
	}
	if (ver >= 20) {
		int32_t ws = 0;
		float wf[3];
		if (!rd(f, &ws, 4) || !rd(f, wf, sizeof wf)) return false;
		td->warp_style = ws >= 0 ? ws : 0;
		td->warp_bend = wf[0]; td->warp_h = wf[1]; td->warp_v = wf[2];
	}
	return true;
}

bool pcc_rd_text(FILE *f, int ver, TextData *td) {
	text_data_init(td);
	if (ver >= 15) return rd_text_v15(f, ver, td);
	OldTextDataV11 old;
	if (!rd(f, &old, sizeof old)) return false;
	old.content[sizeof old.content - 1] = 0;
	old.font_family[sizeof old.font_family - 1] = 0;
	memcpy(td->font_family, old.font_family, 64);
	td->font_size = old.font_size > 0.0f ? old.font_size : 48.0f;
	td->bold = old.bold; td->italic = old.italic;
	td->underline = old.underline; td->strikethrough = old.strikethrough;
	td->align = old.align; td->tracking = old.tracking;
	td->leading = old.leading > 0.0f ? old.leading : 1.2f;
	memcpy(td->color, old.color, sizeof td->color);
	td->x = old.x; td->y = old.y; td->vertical = old.vertical;
	text_set_plain(td, old.content);
	return true;
}

bool pcc_wr_path(FILE *f, const PathData *pd) {
	int32_t nsub = pd ? iclamp(pd->nsub, 0, PATH_MAX_SUBPATHS) : 0;
	if (!pd) return wr(f, &nsub, 4);
	bool ok = wr(f, &nsub, 4) && wr(f, pd->name, sizeof pd->name) && wr(f, &pd->fill_rule, 1);
	for (int s = 0; ok && s < nsub; s++) {
		int32_t n = iclamp(pd->subs[s].n, 0, PATH_MAX_ANCHORS);
		uint8_t cl = pd->subs[s].closed ? 1 : 0;
		ok = wr(f, &n, 4) && wr(f, &cl, 1) && wr(f, &pd->subs[s].op, 1);
		if (ok && n > 0) ok = wr(f, pd->subs[s].pts, (size_t)n * sizeof(PathAnchor));
	}
	return ok;
}

/* Paths (shape layers' custom paths and the Paths panel). 21 adds the fill rule and each subpath's operation; older paths stay one even-odd component */
bool pcc_rd_path(FILE *f, PathData **out, int ver) {
	int32_t nsub = 0;
	if (!rd(f, &nsub, 4) || nsub < 0 || nsub > PATH_MAX_SUBPATHS) return false;
	if (nsub == 0) { *out = NULL; return true; }
	PathData *pd = xcalloc(1, sizeof *pd);
	pd->refs = 1;
	pd->nsub = nsub;
	bool ok = rd(f, pd->name, sizeof pd->name) && (ver < 21 || rd(f, &pd->fill_rule, 1));
	pd->name[sizeof pd->name - 1] = 0;
	for (int s = 0; ok && s < nsub; s++) {
		int32_t n = 0;
		uint8_t cl = 0;
		ok = rd(f, &n, 4) && rd(f, &cl, 1) && (ver < 21 || rd(f, &pd->subs[s].op, 1)) && n >= 0 && n <= PATH_MAX_ANCHORS;
		pd->subs[s].n = n;
		pd->subs[s].closed = cl != 0;
		if (ok && n > 0) ok = rd(f, pd->subs[s].pts, (size_t)n * sizeof(PathAnchor));
	}
	if (!ok) { xfree(pd); *out = NULL; } else { *out = pd; }
	return ok;
}
