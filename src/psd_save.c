/* PSD / PSB writer (EN7, gated by CPHOTO_PSD_SAVE). Streams layer channels and the merged
 * composite band-by-band using PackBits RLE so large documents do not allocate full-doc buffers. */
#define PC_MEM_TAG MEM_IO
#include "psd.h"
#include "compose.h"
#include "trace/trace.h"
#include <stdio.h>
#include <string.h>
#include <math.h>

static bool wr_b(FILE *f, const void *p, size_t n) { return fwrite(p, 1, n, f) == n; }
static bool wr_u8(FILE *f, uint8_t v) { return wr_b(f, &v, 1); }
static bool wr_u16(FILE *f, uint16_t v) { uint8_t b[2] = { (uint8_t)(v >> 8), (uint8_t)v }; return wr_b(f, b, 2); }
static bool wr_u32(FILE *f, uint32_t v) {
	uint8_t b[4] = { (uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v };
	return wr_b(f, b, 4);
}
static bool wr_u64(FILE *f, uint64_t v) {
	return wr_u32(f, (uint32_t)(v >> 32)) && wr_u32(f, (uint32_t)v);
}
static bool wr_len(FILE *f, bool psb, uint64_t v) { return psb ? wr_u64(f, v) : wr_u32(f, (uint32_t)v); }

static void patch_len(FILE *f, bool psb, long pos, uint64_t val) {
	long cur = ftell(f);
	fseek(f, pos, SEEK_SET);
	wr_len(f, psb, val);
	fseek(f, cur, SEEK_SET);
}

static const char *blend_key(BlendMode m) {
	switch (m) {
	case BLEND_PASS_THROUGH: return "pass";
	case BLEND_MULTIPLY:     return "mul ";
	case BLEND_SCREEN:       return "scrn";
	case BLEND_OVERLAY:      return "over";
	case BLEND_DARKEN:       return "dark";
	case BLEND_LIGHTEN:      return "lite";
	case BLEND_COLOR_DODGE:  return "div ";
	case BLEND_COLOR_BURN:   return "idiv";
	case BLEND_SOFT_LIGHT:   return "sLit";
	case BLEND_HARD_LIGHT:   return "hLit";
	case BLEND_DIFFERENCE:   return "diff";
	case BLEND_EXCLUSION:    return "smud";
	case BLEND_HUE:          return "hue ";
	case BLEND_SATURATION:   return "sat ";
	case BLEND_COLOR:        return "colr";
	case BLEND_LUMINOSITY:   return "lum ";
	default:                 return "norm";
	}
}

/* PackBits RLE encoder for one scanline of n bytes; dst must hold at least n + (n + 127) / 128 + 2. */
static size_t packbits_encode(const uint8_t *src, int n, uint8_t *dst) {
	int i = 0;
	size_t o = 0;
	while (i < n) {
		int run = 1;
		while (i + run < n && run < 128 && src[i + run] == src[i]) run++;
		if (run >= 3) {
			dst[o++] = (uint8_t)(257 - run);
			dst[o++] = src[i];
			i += run;
		} else {
			int lit_start = i;
			int lit = 0;
			while (i < n && lit < 128) {
				int r2 = 1;
				while (i + r2 < n && r2 < 3 && src[i + r2] == src[i]) r2++;
				if (r2 >= 3 && lit > 0) break;
				i++;
				lit++;
			}
			dst[o++] = (uint8_t)(lit - 1);
			memcpy(dst + o, src + lit_start, (size_t)lit);
			o += (size_t)lit;
		}
	}
	return o;
}

static bool write_layer_record(FILE *f, bool psb, const Layer *l, int w, int h, long *ch_len_pos) {
	bool has_pixels = l->kind != LAYER_GROUP;
	int32_t top = 0, left = 0, bottom = has_pixels ? h : 0, right = has_pixels ? w : 0;
	bool ok = wr_u32(f, (uint32_t)top) && wr_u32(f, (uint32_t)left) &&
		wr_u32(f, (uint32_t)bottom) && wr_u32(f, (uint32_t)right);
	int nch = l->has_mask ? 5 : 4;
	ok = ok && wr_u16(f, (uint16_t)nch);
	const int16_t ids[5] = { -1, 0, 1, 2, -2 };
	for (int c = 0; ok && c < nch; c++) {
		ok = wr_u16(f, (uint16_t)ids[c]);
		ch_len_pos[c] = ftell(f);
		ok = ok && wr_len(f, psb, 2);
	}
	uint8_t op = (uint8_t)(fclamp(l->opacity, 0, 1) * 255.0f + 0.5f);
	uint8_t fl = (l->visible ? 0 : 2) | (l->locks.all ? 16 : 0);
	ok = ok && wr_b(f, "8BIM", 4) && wr_b(f, blend_key(l->blend), 4) &&
		wr_u8(f, op) && wr_u8(f, l->clipped ? 1 : 0) && wr_u8(f, fl) && wr_u8(f, 0);
	long extra_pos = ftell(f);
	ok = ok && wr_u32(f, 0);
	if (l->has_mask) {
		ok = ok && wr_u32(f, 20) && wr_u32(f, 0) && wr_u32(f, 0) &&
			wr_u32(f, (uint32_t)h) && wr_u32(f, (uint32_t)w) &&
			wr_u8(f, 255) && wr_u8(f, l->mask_enabled ? 0 : 2) && wr_u16(f, 0);
	} else {
		ok = ok && wr_u32(f, 0);
	}
	ok = ok && wr_u32(f, 0); /* blending ranges */
	size_t nlen = strlen(l->name);
	if (nlen > 255) nlen = 255;
	ok = ok && wr_u8(f, (uint8_t)nlen) && wr_b(f, l->name, nlen);
	size_t pad = (4 - ((1 + nlen) & 3)) & 3;
	for (size_t p = 0; ok && p < pad; p++) ok = wr_u8(f, 0);
	/* iOpa: fill opacity */
	uint8_t fop = (uint8_t)(fclamp(l->fill_opacity, 0, 1) * 255.0f + 0.5f);
	ok = ok && wr_b(f, "8BIMiOpa", 8) && wr_u32(f, 4) && wr_u8(f, fop) && wr_u8(f, 0) && wr_u8(f, 0) && wr_u8(f, 0);
	if (l->kind == LAYER_GROUP) {
		uint32_t sec = l->expanded ? 1u : 2u;
		ok = ok && wr_b(f, "8BIMlsct", 8) && wr_u32(f, 4) && wr_u32(f, sec);
	}
	long extra_end = ftell(f);
	patch_len(f, false, extra_pos, (uint64_t)(extra_end - extra_pos - 4));
	return ok;
}

static bool write_channel_rle(FILE *f, bool psb, const Surface *s, int ch_idx, int w, int h,
	uint8_t *row_raw, uint8_t *row_rle, long len_pos) {
	long ch_start = ftell(f);
	if (!wr_u16(f, 1)) return false; /* compression = 1 (RLE) */
	long counts_pos = ftell(f);
	size_t cnt_sz = (size_t)h * (psb ? 4 : 2);
	uint8_t *zeros = xcalloc(1, cnt_sz);
	bool ok = wr_b(f, zeros, cnt_sz);
	xfree(zeros);
	uint8_t *counts_buf = xmalloc(cnt_sz);
	for (int y = 0; ok && y < h; y++) {
		for (int x = 0; x < w; x++) {
			float px[4];
			if (ch_idx == 4) {
				float v = surface_sample0(s, x, y);
				row_raw[x] = (uint8_t)(fclamp(v, 0, 1) * 255.0f + 0.5f);
			} else {
				surface_read_rgba(s, x, y, px);
				int si = ch_idx == 0 ? 3 : ch_idx - 1;
				row_raw[x] = (uint8_t)(fclamp(px[si], 0, 1) * 255.0f + 0.5f);
			}
		}
		size_t rlen = packbits_encode(row_raw, w, row_rle);
		ok = wr_b(f, row_rle, rlen);
		if (psb) {
			counts_buf[y * 4 + 0] = (uint8_t)(rlen >> 24); counts_buf[y * 4 + 1] = (uint8_t)(rlen >> 16);
			counts_buf[y * 4 + 2] = (uint8_t)(rlen >> 8);  counts_buf[y * 4 + 3] = (uint8_t)rlen;
		} else {
			counts_buf[y * 2 + 0] = (uint8_t)(rlen >> 8);  counts_buf[y * 2 + 1] = (uint8_t)rlen;
		}
	}
	long ch_end = ftell(f);
	fseek(f, counts_pos, SEEK_SET);
	ok = ok && wr_b(f, counts_buf, cnt_sz);
	fseek(f, ch_end, SEEK_SET);
	xfree(counts_buf);
	patch_len(f, psb, len_pos, (uint64_t)(ch_end - ch_start));
	return ok;
}

static bool write_merged_rle(FILE *f, bool psb, const Document *d, uint8_t *row_raw, uint8_t *row_rle) {
	int w = d->w, h = d->h;
	if (!wr_u16(f, 1)) return false;
	long counts_pos = ftell(f);
	size_t row_cnt_sz = (size_t)h * (psb ? 4 : 2);
	uint8_t *counts_buf = xcalloc(4, row_cnt_sz);
	bool ok = wr_b(f, counts_buf, row_cnt_sz * 4);
	float *band = xmalloc((size_t)w * TILE_SIZE * 4 * sizeof(float));
	for (int ch = 0; ok && ch < 4; ch++) {
		for (int y0 = 0; ok && y0 < h; y0 += TILE_SIZE) {
			int bh = imin(TILE_SIZE, h - y0);
			compose_region(d, rect_make(0, y0, w, y0 + bh), band);
			for (int dy = 0; ok && dy < bh; dy++) {
				int y = y0 + dy;
				const float *src = band + (size_t)dy * w * 4;
				for (int x = 0; x < w; x++)
					row_raw[x] = (uint8_t)(fclamp(src[x * 4 + ch], 0, 1) * 255.0f + 0.5f);
				size_t rlen = packbits_encode(row_raw, w, row_rle);
				ok = wr_b(f, row_rle, rlen);
				size_t idx = (size_t)ch * h + (size_t)y;
				if (psb) {
					counts_buf[idx * 4 + 0] = (uint8_t)(rlen >> 24); counts_buf[idx * 4 + 1] = (uint8_t)(rlen >> 16);
					counts_buf[idx * 4 + 2] = (uint8_t)(rlen >> 8);  counts_buf[idx * 4 + 3] = (uint8_t)rlen;
				} else {
					counts_buf[idx * 2 + 0] = (uint8_t)(rlen >> 8);  counts_buf[idx * 2 + 1] = (uint8_t)rlen;
				}
			}
		}
	}
	long end = ftell(f);
	fseek(f, counts_pos, SEEK_SET);
	ok = ok && wr_b(f, counts_buf, row_cnt_sz * 4);
	fseek(f, end, SEEK_SET);
	xfree(band);
	xfree(counts_buf);
	return ok;
}

bool psd_save(const Document *d, const wchar_t *path, bool psb, char *err, size_t errcap) {
	if (!d || !path) return false;
	if (!psb && (d->w > 30000 || d->h > 30000)) psb = true;
	FILE *f = _wfopen(path, L"wb");
	if (!f) { snprintf(err, errcap, "Could not create PSD/PSB file."); return false; }
	bool ok = wr_b(f, "8BPS", 4) && wr_u16(f, psb ? 2 : 1) && wr_u32(f, 0) && wr_u16(f, 0) &&
		wr_u16(f, 4) && wr_u32(f, (uint32_t)d->h) && wr_u32(f, (uint32_t)d->w) && wr_u16(f, 8) && wr_u16(f, 3);
	ok = ok && wr_u32(f, 0) && wr_u32(f, 0); /* Color Mode Data + Image Resources */
	long lmi_pos = ftell(f);
	ok = ok && wr_len(f, psb, 0);
	long li_pos = ftell(f);
	ok = ok && wr_len(f, psb, 0);
	ok = ok && wr_u16(f, (uint16_t)d->nlayers);
	long (*ch_pos)[5] = d->nlayers > 0 ? xcalloc((size_t)d->nlayers, sizeof *ch_pos) : NULL;
	for (int i = 0; ok && i < d->nlayers; i++)
		ok = write_layer_record(f, psb, &d->layers[i], d->w, d->h, ch_pos[i]);
	uint8_t *row_raw = xmalloc((size_t)d->w);
	uint8_t *row_rle = xmalloc((size_t)d->w + (size_t)d->w / 64 + 16);
	for (int i = 0; ok && i < d->nlayers; i++) {
		const Layer *l = &d->layers[i];
		int nch = l->has_mask ? 5 : 4;
		if (l->kind == LAYER_GROUP) {
			for (int c = 0; ok && c < nch; c++) ok = wr_u16(f, 0);
		} else {
			for (int c = 0; ok && c < nch; c++) {
				const Surface *s = (c == 4) ? &l->mask : &l->pixels;
				ok = write_channel_rle(f, psb, s, c, d->w, d->h, row_raw, row_rle, ch_pos[i][c]);
			}
		}
	}
	if ((ftell(f) - (li_pos + (psb ? 8 : 4))) & 1) ok = ok && wr_u8(f, 0);
	long li_end = ftell(f);
	patch_len(f, psb, li_pos, (uint64_t)(li_end - li_pos - (psb ? 8 : 4)));
	ok = ok && wr_u32(f, 0); /* Global layer mask info */
	long lmi_end = ftell(f);
	patch_len(f, psb, lmi_pos, (uint64_t)(lmi_end - lmi_pos - (psb ? 8 : 4)));
	ok = ok && write_merged_rle(f, psb, d, row_raw, row_rle);
	xfree(ch_pos);
	xfree(row_raw);
	xfree(row_rle);
	if (fclose(f) != 0) ok = false;
	if (!ok && err && errcap) snprintf(err, errcap, "Could not write PSD/PSB file.");
	return ok;
}
