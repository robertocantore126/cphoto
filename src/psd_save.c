/* PSD / PSB writer (EN7, CPHOTO_PSD_SAVE). Port of the structure photocraft-io psd_export writes:
 *
 *   - groups as Photoshop nests them: in file order (bottom to top) a section divider (lsct 3,
 *     "</Layer group>"), the group's children, then the group's own record (lsct 1 open, 2 closed,
 *     with its blend key, "pass" for pass-through);
 *   - every layer at its content bounds, with its mask at the mask's bounds and default colour,
 *     its fill opacity (iOpa), locks (lspf), Unicode name (luni) and Blend If ranges;
 *   - adjustment layers as their adjustment blocks (psd_save_adj.c);
 *   - layer effects as lfx2 and fxrp (psd_save_fx.c), and the patterns they paint with as the
 *     global Patt block (the document's own, and the built-in tiles under cphoto ids);
 *   - the merged composite, with its transparency as the first alpha channel (negative layer
 *     count), and the resolution resource.
 *
 * Layers Photoshop would need more than pixels for (text, shapes, smart objects, fill layers) are
 * written with the pixels cphoto shows for them, and the save says so. Channels are PackBits rows;
 * layer pixels are read a band at a time, and the composite is composed a band at a time. */
#define PC_MEM_TAG MEM_IO
#include "psd_save.h"
#include "compose.h"
#include "job.h"
#include "ops.h"
#include "trace/trace.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

#define BAND 64

/* ---- file ---- */

static bool wr_b(FILE *f, const void *p, size_t n) { return n == 0 || fwrite(p, 1, n, f) == n; }
static bool wr_u16(FILE *f, uint16_t v) { uint8_t b[2] = { (uint8_t)(v >> 8), (uint8_t)v }; return wr_b(f, b, 2); }
static bool wr_u32(FILE *f, uint32_t v) {
	uint8_t b[4] = { (uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v };
	return wr_b(f, b, 4);
}
static bool wr_len(FILE *f, bool psb, uint64_t v) {
	if (!psb && v > UINT32_MAX) return false;
	return psb ? wr_u32(f, (uint32_t)(v >> 32)) && wr_u32(f, (uint32_t)v) : wr_u32(f, (uint32_t)v);
}

static bool patch_len(FILE *f, bool psb, long long pos, uint64_t val) {
	if (pos < 0) return false;
	long long cur = _ftelli64(f);
	if (cur < 0) return false;
	if (_fseeki64(f, pos, SEEK_SET) != 0) return false;
	bool ok = wr_len(f, psb, val);
	if (_fseeki64(f, cur, SEEK_SET) != 0) return false;
	return ok;
}

/* PackBits for one row; dst holds at least n + n / 128 + 2 bytes. */
static size_t packbits(const uint8_t *src, int n, uint8_t *dst) {
	int i = 0;
	size_t o = 0;
	while (i < n) {
		int run = 1;
		while (i + run < n && run < 128 && src[i + run] == src[i]) run++;
		if (run >= 3) {
			dst[o++] = (uint8_t)(257 - run);
			dst[o++] = src[i];
			i += run;
			continue;
		}
		int start = i, lit = 0;
		while (i < n && lit < 128) {
			int r = 1;
			while (i + r < n && r < 3 && src[i + r] == src[i]) r++;
			if (r >= 3) break;
			i++;
			lit++;
		}
		dst[o++] = (uint8_t)(lit - 1);
		memcpy(dst + o, src + start, (size_t)lit);
		o += (size_t)lit;
	}
	return o;
}

/* ---- the patterns a save writes ---- */

void save_pattern_use(SavePatterns *sp, const char *id) {
	for (int i = 0; i < sp->nused; i++) if (!strcmp(sp->used[i], id)) return;
	if (sp->nused < 256) snprintf(sp->used[sp->nused++], FX_PAT_ID, "%s", id);
}

const char *save_pattern_builtin(SavePatterns *sp, int kind, const float fg[3], const float bg[3]) {
	kind = iclamp(kind, 0, PAT_CUSTOM - 1);
	char id[FX_PAT_ID];
	snprintf(id, sizeof id, "cphoto-%d-%02x%02x%02x-%02x%02x%02x", kind,
		(int)lroundf(fclamp(fg[0], 0, 1) * 255), (int)lroundf(fclamp(fg[1], 0, 1) * 255), (int)lroundf(fclamp(fg[2], 0, 1) * 255),
		(int)lroundf(fclamp(bg[0], 0, 1) * 255), (int)lroundf(fclamp(bg[1], 0, 1) * 255), (int)lroundf(fclamp(bg[2], 0, 1) * 255));
	for (int i = 0; i < sp->nbuiltin; i++) if (!strcmp(sp->builtin[i].id, id)) return sp->builtin[i].id;
	if (sp->nbuiltin >= SAVE_MAX_BUILTIN) return sp->builtin[SAVE_MAX_BUILTIN - 1].id;
	int k = sp->nbuiltin++;
	snprintf(sp->builtin[k].id, FX_PAT_ID, "%s", id);
	sp->builtin[k].kind = kind;
	memcpy(sp->builtin[k].fg, fg, sizeof sp->builtin[k].fg);
	memcpy(sp->builtin[k].bg, bg, sizeof sp->builtin[k].bg);
	return sp->builtin[k].id;
}

/* The global Patt block: the used document patterns and the built-in tiles. */
static bool write_patterns(FILE *f, const SavePatterns *sp) {
	int n = sp->nused + sp->nbuiltin;
	if (n == 0) return true;
	const DocPattern **list = xcalloc((size_t)n, sizeof *list);
	DocPattern *made = xcalloc((size_t)imax(sp->nbuiltin, 1), sizeof *made);
	int k = 0;
	for (int i = 0; i < sp->nused; i++) {
		const DocPattern *p = doc_pattern_find(sp->d, sp->used[i]);
		if (p) list[k++] = p;
	}
	static const char *names[6] = { "Checkerboard", "Diagonal Stripes", "Dots", "Crosshatch", "Brick", "Hex Grid" };
	for (int i = 0; i < sp->nbuiltin; i++) {
		float fg[4] = { sp->builtin[i].fg[0], sp->builtin[i].fg[1], sp->builtin[i].fg[2], 1 };
		float bg[4] = { sp->builtin[i].bg[0], sp->builtin[i].bg[1], sp->builtin[i].bg[2], 1 };
		PatternTile t = { 0 };
		op_pattern_generate((PatternKind)sp->builtin[i].kind, NULL, fg, bg, &t);
		if (!t.rgba || t.w <= 0 || t.h <= 0) { pattern_tile_free(&t); continue; }
		DocPattern *p = &made[i];
		snprintf(p->id, sizeof p->id, "%s", sp->builtin[i].id);
		snprintf(p->name, sizeof p->name, "%s", names[iclamp(sp->builtin[i].kind, 0, 5)]);
		p->w = t.w;
		p->h = t.h;
		p->rgba = t.rgba; /* freed below */
		list[k++] = p;
	}
	size_t len = 0;
	uint8_t *data = psd_patterns_write(list, k, &len);
	bool ok = true;
	if (data) {
		PsdW w;
		pw_init(&w);
		pw_block(&w, "Patt", data, len, 4);
		ok = wr_b(f, w.b, w.n);
		pw_free(&w);
		xfree(data);
	}
	for (int i = 0; i < sp->nbuiltin; i++) xfree(made[i].rgba);
	xfree(made);
	xfree(list);
	return ok;
}

/* ---- records ---- */

typedef struct { const Layer *l; bool divider; } Rec;

/* Children before their group's record, a divider before the children (bottom to top). */
static void collect(const Document *d, uint64_t parent, Rec *out, int *n, int depth) {
	for (int i = 0; i < d->nlayers; i++) {
		const Layer *l = d->layers[i];
		if (l->parent_id != parent) continue;
		/* the depth only stops a parent_id cycle; a group that deep is still written whole (before,
		 * its children were left out and the group went out as a plain layer) */
		bool open = l->kind == LAYER_GROUP && depth < 1000;
		if (open) {
			out[(*n)++] = (Rec){ l, true };
			collect(d, l->id, out, n, depth + 1);
		}
		out[(*n)++] = (Rec){ l, false };
	}
}

/* Layers whose parent_id names no group in d (collect never reaches them) go out at the top level:
 * a save drops nothing. */
static void collect_orphans(const Document *d, Rec *out, int *n) {
	for (int i = 0; i < d->nlayers; i++) {
		const Layer *l = d->layers[i];
		if (!l->parent_id) continue;
		int p = doc_find_layer_by_id(d, l->parent_id);
		if (p >= 0 && d->layers[p]->kind == LAYER_GROUP) continue;
		if (l->kind == LAYER_GROUP) {
			out[(*n)++] = (Rec){ l, true };
			collect(d, l->id, out, n, 1);
		}
		out[(*n)++] = (Rec){ l, false };
	}
}

typedef struct {
	Rect bounds;             /* document pixels the channels cover */
	Rect mbounds;            /* the mask's */
	bool mask, pixels_of_fill;
	long long len_at[5];     /* where each channel's length goes */
	int nch;
} RecInfo;

static const char *blend_key(BlendMode m) {
	switch (m) {
	case BLEND_PASS_THROUGH: return "pass";
	case BLEND_DISSOLVE: return "diss";
	case BLEND_DARKEN: return "dark";
	case BLEND_MULTIPLY: return "mul ";
	case BLEND_COLOR_BURN: return "idiv";
	case BLEND_LINEAR_BURN: return "lbrn";
	case BLEND_DARKER_COLOR: return "dkCl";
	case BLEND_LIGHTEN: return "lite";
	case BLEND_SCREEN: return "scrn";
	case BLEND_COLOR_DODGE: return "div ";
	case BLEND_LINEAR_DODGE: return "lddg";
	case BLEND_LIGHTER_COLOR: return "lgCl";
	case BLEND_OVERLAY: return "over";
	case BLEND_SOFT_LIGHT: return "sLit";
	case BLEND_HARD_LIGHT: return "hLit";
	case BLEND_VIVID_LIGHT: return "vLit";
	case BLEND_LINEAR_LIGHT: return "lLit";
	case BLEND_PIN_LIGHT: return "pLit";
	case BLEND_HARD_MIX: return "hMix";
	case BLEND_DIFFERENCE: return "diff";
	case BLEND_EXCLUSION: return "smud";
	case BLEND_SUBTRACT: return "fsub";
	case BLEND_DIVIDE: return "fdiv";
	case BLEND_HUE: return "hue ";
	case BLEND_SATURATION: return "sat ";
	case BLEND_COLOR: return "colr";
	case BLEND_LUMINOSITY: return "lum ";
	default: return "norm";
	}
}

static Rect shift(Rect r, int dx, int dy) { return rect_is_empty(r) ? r : rect_make(r.x0 + dx, r.y0 + dy, r.x1 + dx, r.y1 + dy); }

static bool has_pixels(const Rec *r) {
	return !r->divider && r->l->kind != LAYER_GROUP && r->l->kind != LAYER_ADJUSTMENT;
}

typedef struct { int as_pixels, adjust_left_out; } SaveNotes;

/* The record's extra blocks: name, section, fill opacity, locks, adjustment, effects. */
static void extra_blocks(PsdW *x, const Rec *r, const Document *d, SavePatterns *sp, SaveNotes *notes, bool *drop) {
	const Layer *l = r->l;
	const char *name = r->divider ? "</Layer group>" : l->name;
	{ /* luni: the name in UTF-16, no NUL */
		PsdW u;
		pw_init(&u);
		pw_text(&u, NULL, name); /* writes "TEXT" + count incl NUL + units: strip the OSType and NUL */
		uint32_t units = ((uint32_t)u.b[4] << 24 | (uint32_t)u.b[5] << 16 | (uint32_t)u.b[6] << 8 | u.b[7]) - 1;
		PsdW v;
		pw_init(&v);
		pw_u32(&v, units);
		pw_bytes(&v, u.b + 8, (size_t)units * 2);
		pw_block(x, "luni", v.b, v.n, 4);
		pw_free(&u);
		pw_free(&v);
	}
	if (r->divider || l->kind == LAYER_GROUP) {
		PsdW s;
		pw_init(&s);
		pw_u32(&s, r->divider ? 3u : (l->expanded ? 1u : 2u));
		if (!r->divider) {
			pw_bytes(&s, "8BIM", 4);
			pw_bytes(&s, blend_key(l->blend), 4);
		}
		pw_block(x, "lsct", s.b, s.n, 2);
		pw_free(&s);
	}
	if (r->divider) return;
	uint8_t fop[4] = { (uint8_t)lroundf(fclamp(l->fill_opacity, 0, 1) * 255.0f), 0, 0, 0 };
	pw_block(x, "iOpa", fop, 4, 2);
	uint32_t locks = (l->locks.transparent ? 1u : 0u) | (l->locks.pixels ? 2u : 0u) | (l->locks.position ? 4u : 0u) | (l->locks.all ? 0x80000000u : 0u);
	uint8_t lb[4] = { (uint8_t)(locks >> 24), (uint8_t)(locks >> 16), (uint8_t)(locks >> 8), (uint8_t)locks };
	pw_block(x, "lspf", lb, 4, 2);
	if (l->kind == LAYER_ADJUSTMENT && !psd_save_adjust(x, &l->adjust)) { notes->adjust_left_out++; *drop = true; return; }
	if (l->kind == LAYER_TEXT || l->kind == LAYER_SHAPE || l->kind == LAYER_SMART || l->kind == LAYER_FILL) notes->as_pixels++;
	if (l->kind != LAYER_ADJUSTMENT) psd_save_fx(x, l, d, sp);
}

static bool write_record(FILE *f, bool psb, const Rec *r, const Document *d, RecInfo *ri, SavePatterns *sp, SaveNotes *notes, bool *drop) {
	const Layer *l = r->l;
	memset(ri, 0, sizeof *ri);
	if (has_pixels(r)) {
		layer_ensure_loaded(l);
		ri->pixels_of_fill = l->kind == LAYER_FILL;
		ri->bounds = ri->pixels_of_fill ? doc_bounds(d) : shift(surface_content_bounds(&l->pixels), l->ox, l->oy);
	}
	ri->mask = !r->divider && l->has_mask;
	if (ri->mask) ri->mbounds = shift(surface_content_bounds(&l->mask), l->ox, l->oy);
	PsdW x;
	pw_init(&x);
	extra_blocks(&x, r, d, sp, notes, drop);
	if (*drop) { pw_free(&x); return true; }
	ri->nch = ri->mask ? 5 : 4;
	Rect b = ri->bounds;
	bool ok = wr_u32(f, (uint32_t)b.y0) && wr_u32(f, (uint32_t)b.x0) && wr_u32(f, (uint32_t)b.y1) && wr_u32(f, (uint32_t)b.x1) &&
		wr_u16(f, (uint16_t)ri->nch);
	static const int16_t ids[5] = { -1, 0, 1, 2, -2 };
	for (int c = 0; ok && c < ri->nch; c++) {
		ok = wr_u16(f, (uint16_t)ids[c]);
		ri->len_at[c] = _ftelli64(f);
		ok = ok && wr_len(f, psb, 2);
	}
	BlendMode bm = r->divider ? BLEND_NORMAL : l->blend;
	uint8_t op = r->divider ? 255 : (uint8_t)lroundf(fclamp(l->opacity, 0, 1) * 255.0f);
	uint8_t flags = (uint8_t)(((r->divider || l->visible) ? 0 : 2) | 8);
	ok = ok && wr_b(f, "8BIM", 4) && wr_b(f, blend_key(bm), 4) && wr_b(f, &op, 1);
	uint8_t clip = (!r->divider && l->clipped) ? 1 : 0, filler = 0;
	ok = ok && wr_b(f, &clip, 1) && wr_b(f, &flags, 1) && wr_b(f, &filler, 1);
	PsdW e;
	pw_init(&e);
	if (ri->mask) {
		Rect m = ri->mbounds;
		pw_u32(&e, 20);
		pw_u32(&e, (uint32_t)m.y0); pw_u32(&e, (uint32_t)m.x0); pw_u32(&e, (uint32_t)m.y1); pw_u32(&e, (uint32_t)m.x1);
		pw_u8(&e, l->mask.defbytes[0] >= 128 ? 255 : 0);
		pw_u8(&e, l->mask_enabled ? 0 : 2);
		pw_u16(&e, 0);
	} else {
		pw_u32(&e, 0);
	}
	if (!r->divider && !layer_blend_if_is_default(l)) {
		pw_u32(&e, 32);
		for (int ch = 0; ch < 4; ch++) pw_bytes(&e, l->blend_if[ch], 8);
	} else {
		pw_u32(&e, 0);
	}
	const char *name = r->divider ? "</Layer group>" : l->name;
	uint8_t pas[256];
	size_t nl = 0;
	for (const unsigned char *p = (const unsigned char *)name; *p && nl < 255; p++) {
		if (*p >= 0x80 && (*p & 0xC0) == 0x80) continue; /* UTF-8 continuation: the luni block has the real name */
		pas[nl++] = *p < 0x80 ? *p : '?';
	}
	pw_u8(&e, (uint8_t)nl);
	pw_bytes(&e, pas, nl);
	while ((1 + nl) % 4) { pw_u8(&e, 0); nl++; }
	pw_bytes(&e, x.b, x.n);
	ok = ok && wr_u32(f, (uint32_t)e.n) && wr_b(f, e.b, e.n);
	pw_free(&e);
	pw_free(&x);
	return ok;
}

typedef struct {
	const float *buf;
	int w, c;
	bool mask;
	size_t max_rle;
	uint8_t *rle_all;
	size_t *rle_len;
} PackChanCtx;

static void pack_chan_worker(void *p, int dy) {
	PackChanCtx *pc = p;
	int w = pc->w, c = pc->c;
	uint8_t *row = xmalloc((size_t)w);
	if (pc->mask) {
		const float *s = pc->buf + (size_t)dy * w;
		for (int x = 0; x < w; x++) row[x] = (uint8_t)lroundf(fclamp(s[x], 0, 1) * 255.0f);
	} else {
		const float *s = pc->buf + (size_t)dy * w * 4 + (c == 0 ? 3 : c - 1);
		for (int x = 0; x < w; x++) row[x] = (uint8_t)lroundf(fclamp(s[(size_t)x * 4], 0, 1) * 255.0f);
	}
	pc->rle_len[dy] = packbits(row, w, pc->rle_all + (size_t)dy * pc->max_rle);
	xfree(row);
}

typedef struct {
	FILE *f;
	const uint8_t *rle;
	const size_t *rle_len;
	size_t max_rle;
	int bh, y0;
	bool psb;
	size_t csz;
	uint8_t *counts;
	bool ok;
} WriteBandCtx;

static void write_band_job(void *ctx, int i) {
	(void)i;
	WriteBandCtx *wb = (WriteBandCtx *)ctx;
	for (int dy = 0; wb->ok && dy < wb->bh; dy++) {
		size_t n = wb->rle_len[dy];
		if (!wb->psb && n > 0xFFFFu) { wb->ok = false; break; }
		wb->ok = wr_b(wb->f, wb->rle + (size_t)dy * wb->max_rle, n);
		size_t at = (size_t)(wb->y0 + dy) * wb->csz;
		if (wb->psb) {
			wb->counts[at] = (uint8_t)(n >> 24); wb->counts[at + 1] = (uint8_t)(n >> 16);
			wb->counts[at + 2] = (uint8_t)(n >> 8); wb->counts[at + 3] = (uint8_t)n;
		} else {
			wb->counts[at] = (uint8_t)(n >> 8); wb->counts[at + 1] = (uint8_t)n;
		}
	}
}

/* One channel of a record: PackBits rows over its bounds, read a band at a time, pipelined
 * with a dedicated writer job (Step 6). c: 0 alpha, 1..3 red, green, blue, 4 the mask. */
static bool write_channel(FILE *f, bool psb, const Rec *r, const Document *d, const RecInfo *ri, int c) {
	const Layer *l = r->l;
	Rect b = c == 4 ? ri->mbounds : ri->bounds;
	long long start = _ftelli64(f);
	int w = rect_w(b), h = rect_h(b);
	bool ok;
	if (rect_is_empty(b) || (c < 4 && !has_pixels(r))) {
		ok = wr_u16(f, 0); /* raw, no rows */
	} else {
		ok = wr_u16(f, 1);
		size_t csz = psb ? 4 : 2;
		long long counts_at = _ftelli64(f);
		uint8_t *counts = xcalloc((size_t)h, csz);
		ok = ok && wr_b(f, counts, (size_t)h * csz);
		float *buf = xmalloc((size_t)w * BAND * 4 * sizeof(float));
		size_t max_rle = (size_t)w + (size_t)w / 64 + 16;
		uint8_t *rle[2] = { xmalloc((size_t)BAND * max_rle), xmalloc((size_t)BAND * max_rle) };
		size_t *rle_len[2] = { xmalloc((size_t)BAND * sizeof(size_t)), xmalloc((size_t)BAND * sizeof(size_t)) };
		WriteBandCtx wb = { 0 };
		wb.ok = true;
		JobHandle wh = JOB_HANDLE_NONE;
		int slot = 0;
		for (int y0 = 0; ok && y0 < h; y0 += BAND) {
			int bh = imin(BAND, h - y0);
			Rect lr = rect_make(b.x0 - l->ox, b.y0 + y0 - l->oy, b.x1 - l->ox, b.y0 + y0 + bh - l->oy);
			Rect dr = rect_make(b.x0, b.y0 + y0, b.x1, b.y0 + y0 + bh);
			if (c == 4) surface_read_mask_region(&l->mask, lr, buf);
			else if (ri->pixels_of_fill) compose_fill_layer(l, d, dr, buf);
			else surface_read_rgba_region(&l->pixels, lr, buf);

			PackChanCtx pc = { buf, w, c, c == 4, max_rle, rle[slot], rle_len[slot] };
			par_for(bh, pack_chan_worker, &pc);

			job_wait(wh);
			if (!wb.ok) { ok = false; break; }
			wb = (WriteBandCtx){ f, rle[slot], rle_len[slot], max_rle, bh, y0, psb, csz, counts, true };
			JobDesc wd = { JOB_PRIO_COMMIT, 1, write_band_job, NULL, &wb, 0, NULL };
			wh = job_submit(&wd);
			slot ^= 1;
		}
		job_wait(wh);
		if (!wb.ok) ok = false;
		long long end = _ftelli64(f);
		if (ok && (end < 0 || counts_at < 0 || _fseeki64(f, counts_at, SEEK_SET) != 0 ||
			!wr_b(f, counts, (size_t)h * csz) || _fseeki64(f, end, SEEK_SET) != 0))
			ok = false;
		xfree(counts); xfree(buf); xfree(rle[0]); xfree(rle[1]); xfree(rle_len[0]); xfree(rle_len[1]);
	}
	long long ch_end = _ftelli64(f);
	if (ok && (start < 0 || ch_end < start || !patch_len(f, psb, ri->len_at[c], (uint64_t)(ch_end - start))))
		ok = false;
	return ok;
}

/* The composite, R G B then its transparency, composed a band at a time: channel 0 streams
 * directly into f after a placeholder counts table; channels 1..3 stream to temp files and
 * are appended in order so peak RAM stays O(w * BAND). */
typedef struct {
	const float *band;
	int w, bh;
	size_t max_rle;
	uint8_t *rle_all;
	size_t *rle_len;
} PackMergedCtx;

static void pack_merged_worker(void *p, int job) {
	PackMergedCtx *pm = p;
	int c = job / pm->bh, dy = job % pm->bh, w = pm->w;
	uint8_t *row = xmalloc((size_t)w);
	const float *s = pm->band + (size_t)dy * w * 4 + c;
	for (int x = 0; x < w; x++) row[x] = (uint8_t)lroundf(fclamp(s[(size_t)x * 4], 0, 1) * 255.0f);
	pm->rle_len[job] = packbits(row, w, pm->rle_all + (size_t)job * pm->max_rle);
	xfree(row);
}

static bool write_merged(FILE *f, bool psb, const Document *d, const wchar_t *path) {
	int w = d->w, h = d->h;
	size_t csz = psb ? 4 : 2;
	size_t counts_bytes = (size_t)h * 4 * csz;
	uint8_t *counts = xcalloc((size_t)h * 4, csz);
	bool ok = wr_u16(f, 1);
	long long counts_at = _ftelli64(f);
	if (counts_at < 0) ok = false;
	ok = ok && wr_b(f, counts, counts_bytes);
	FILE *ch_f[4] = { f, NULL, NULL, NULL };
	wchar_t ch_tmp[4][600] = { { 0 } };
	for (int c = 1; ok && c < 4; c++) {
		if (!plat_atomic_temp_path(path, ch_tmp[c], 600) || !(ch_f[c] = _wfopen(ch_tmp[c], L"w+b")))
			ok = false;
	}
	float *band = xmalloc((size_t)w * BAND * 4 * sizeof(float));
	size_t max_rle = (size_t)w + (size_t)w / 64 + 16;
	bool par = true;
	uint8_t *row = NULL;
	uint8_t *rle = xmalloc(par ? (size_t)BAND * 4 * max_rle : max_rle);
	size_t *rle_len = par ? xmalloc((size_t)BAND * 4 * sizeof(size_t)) : NULL;
	for (int y0 = 0; ok && y0 < h; y0 += BAND) {
		int bh = imin(BAND, h - y0);
		adj_look_set_exact(true);
		compose_region(d, rect_make(0, y0, w, y0 + bh), band);
		adj_look_set_exact(false);
		if (par) {
			PackMergedCtx pm = { band, w, bh, max_rle, rle, rle_len };
			par_for(4 * bh, pack_merged_worker, &pm);
			for (int c = 0; ok && c < 4; c++)
				for (int dy = 0; ok && dy < bh; dy++) {
					int job = c * bh + dy;
					size_t n = rle_len[job];
					if (!psb && n > 0xFFFFu) { ok = false; break; }
					ok = wr_b(ch_f[c], rle + (size_t)job * max_rle, n);
					size_t at = ((size_t)c * h + (size_t)(y0 + dy)) * csz;
					if (psb) { counts[at] = (uint8_t)(n >> 24); counts[at + 1] = (uint8_t)(n >> 16); counts[at + 2] = (uint8_t)(n >> 8); counts[at + 3] = (uint8_t)n; }
					else { counts[at] = (uint8_t)(n >> 8); counts[at + 1] = (uint8_t)n; }
				}
		} else {
			for (int c = 0; ok && c < 4; c++)
				for (int dy = 0; ok && dy < bh; dy++) {
					for (int x = 0; x < w; x++) row[x] = (uint8_t)lroundf(fclamp(band[((size_t)dy * w + x) * 4 + c], 0, 1) * 255.0f);
					size_t n = packbits(row, w, rle);
					if (!psb && n > 0xFFFFu) { ok = false; break; }
					ok = wr_b(ch_f[c], rle, n);
					size_t at = ((size_t)c * h + (size_t)(y0 + dy)) * csz;
					if (psb) { counts[at] = (uint8_t)(n >> 24); counts[at + 1] = (uint8_t)(n >> 16); counts[at + 2] = (uint8_t)(n >> 8); counts[at + 3] = (uint8_t)n; }
					else { counts[at] = (uint8_t)(n >> 8); counts[at + 1] = (uint8_t)n; }
				}
		}
	}
	uint8_t copy[65536];
	for (int c = 1; c < 4; c++) {
		if (ok && ch_f[c]) {
			if (fflush(ch_f[c]) != 0 || _fseeki64(ch_f[c], 0, SEEK_SET) != 0) ok = false;
			while (ok) {
				size_t nr = fread(copy, 1, sizeof copy, ch_f[c]);
				if (nr > 0 && !wr_b(f, copy, nr)) ok = false;
				if (nr < sizeof copy) { if (ferror(ch_f[c])) ok = false; break; }
			}
		}
		if (ch_f[c]) fclose(ch_f[c]);
		if (ch_tmp[c][0]) plat_file_delete(ch_tmp[c]);
	}
	long long end_at = ok ? _ftelli64(f) : -1;
	if (ok && (end_at < 0 || _fseeki64(f, counts_at, SEEK_SET) != 0 ||
		!wr_b(f, counts, counts_bytes) || _fseeki64(f, end_at, SEEK_SET) != 0))
		ok = false;
	xfree(counts); xfree(band); xfree(row); xfree(rle); xfree(rle_len);
	return ok;
}

/* Image resources: resolution (1005) and optional ICC profile (1039 / 0x040F). */
static bool write_resources(FILE *f, const Document *d) {
	PsdW w;
	pw_init(&w);
	pw_bytes(&w, "8BIM", 4);
	pw_u16(&w, 1005);
	pw_u16(&w, 0); /* empty Pascal name, padded */
	pw_u32(&w, 16);
	float dpi = d->dpi > 0 ? d->dpi : 72.0f;
	uint32_t fixed = (uint32_t)lroundf(fclamp(dpi, 1.0f, 30000.0f) * 65536.0f);
	pw_u32(&w, fixed); pw_u16(&w, 1); pw_u16(&w, 1);
	pw_u32(&w, fixed); pw_u16(&w, 1); pw_u16(&w, 1);
	if (d->icc_data && d->icc_size > 0 && d->icc_size < 16u * 1024u * 1024u) {
		pw_bytes(&w, "8BIM", 4);
		pw_u16(&w, 0x040F);
		pw_u16(&w, 0);
		pw_u32(&w, (uint32_t)d->icc_size);
		pw_bytes(&w, d->icc_data, d->icc_size);
		if (d->icc_size & 1) pw_u8(&w, 0);
	}
	bool ok = wr_u32(f, (uint32_t)w.n) && wr_b(f, w.b, w.n);
	pw_free(&w);
	return ok;
}

bool psd_save(const Document *d, const wchar_t *path, bool psb, char *err, size_t errcap) {
	if (!d || !path) return false;
	doc_detach_lazy((Document *)d);
	SpillStats ss;
	spill_stats(&ss);
	if (ss.failed) {
		if (err && errcap) snprintf(err, errcap, "Scratch disk failed; cannot save the Photoshop file safely.");
		return false;
	}
	if (!psb && (d->w > 30000 || d->h > 30000)) psb = true;
	wchar_t tmp[600];
	FILE *f = plat_atomic_temp_path(path, tmp, 600) ? _wfopen(tmp, L"wb") : NULL;
	if (!f) { if (err && errcap) snprintf(err, errcap, "Could not create the Photoshop file."); return false; }
	PC_ZONE_BEGIN("psd.save", CAT_IO);
	SavePatterns *sp = xcalloc(1, sizeof *sp);
	sp->d = d;
	SaveNotes notes = { 0 };
	Rec *recs = xcalloc((size_t)imax(d->nlayers * 2, 1), sizeof *recs);
	int nrec = 0;
	collect(d, 0, recs, &nrec, 0);
	collect_orphans(d, recs, &nrec);
	bool ok = wr_b(f, "8BPS", 4) && wr_u16(f, psb ? 2 : 1) && wr_u32(f, 0) && wr_u16(f, 0) &&
		wr_u16(f, 4) && wr_u32(f, (uint32_t)d->h) && wr_u32(f, (uint32_t)d->w) && wr_u16(f, 8) && wr_u16(f, 3);
	ok = ok && wr_u32(f, 0) && write_resources(f, d); /* no colour mode data */
	long long lm_at = _ftelli64(f);
	ok = ok && wr_len(f, psb, 0);
	long long li_at = _ftelli64(f);
	ok = ok && wr_len(f, psb, 0);
	long long count_at = _ftelli64(f);
	ok = ok && wr_u16(f, 0);
	RecInfo *info = xcalloc((size_t)imax(nrec, 1), sizeof *info);
	bool *dropped = xcalloc((size_t)imax(nrec, 1), sizeof *dropped);
	int written = 0;
	for (int i = 0; ok && i < nrec; i++) {
		ok = write_record(f, psb, &recs[i], d, &info[i], sp, &notes, &dropped[i]);
		if (!dropped[i]) written++;
	}
	for (int i = 0; ok && i < nrec; i++)
		for (int c = 0; ok && !dropped[i] && c < info[i].nch; c++) ok = write_channel(f, psb, &recs[i], d, &info[i], c);
	long long li_end = ok ? _ftelli64(f) : -1;
	if (ok && li_end >= 0 && ((li_end - li_at) & 1)) { ok = wr_b(f, "", 1); li_end++; }
	if (ok && (li_end < li_at + (psb ? 8 : 4) || !patch_len(f, psb, li_at, (uint64_t)(li_end - li_at - (psb ? 8 : 4)))))
		ok = false;
	if (ok) { /* negative: the first alpha channel of the composite is its transparency */
		long long cur = _ftelli64(f);
		if (written > 32767 || cur < 0 || count_at < 0 || _fseeki64(f, count_at, SEEK_SET) != 0 ||
			!wr_u16(f, (uint16_t)(int16_t)-written) || _fseeki64(f, cur, SEEK_SET) != 0)
			ok = false;
	}
	ok = ok && wr_u32(f, 0); /* global layer mask info */
	ok = ok && write_patterns(f, sp);
	long long lm_end = ok ? _ftelli64(f) : -1;
	if (ok && (lm_end < lm_at + (psb ? 8 : 4) || !patch_len(f, psb, lm_at, (uint64_t)(lm_end - lm_at - (psb ? 8 : 4)))))
		ok = false;
	ok = ok && write_merged(f, psb, d, path);
	SpillStats sp_after; spill_stats(&sp_after);
	if (ok && sp_after.failed == 0) ok = plat_atomic_commit_file(f, tmp, path);
	else { ok = false; plat_atomic_abort_file(f, tmp); }
	PC_ZONE_END();
	if (err && errcap) {
		if (!ok) snprintf(err, errcap, "Could not write the Photoshop file.");
		else if (notes.as_pixels || notes.adjust_left_out)
			snprintf(err, errcap, "Saved. %d text, shape, smart object or fill layer(s) written as pixels; %d adjustment layer(s) Photoshop has no equivalent for left out.",
				notes.as_pixels, notes.adjust_left_out);
		else err[0] = 0;
	}
	xfree(info);
	xfree(dropped);
	xfree(recs);
	xfree(sp);
	return ok;
}
