/* PSD / PSB structure (see psd.h): header, layer records and the offsets of their channels. */
#define PC_MEM_TAG MEM_IO
#include "psd.h"
#include "plat.h"
#include "trace/trace.h"
#include <wchar.h>

bool psd_is_path(const wchar_t *path) {
	const wchar_t *dot = wcsrchr(path, L'.');
	return dot && (_wcsicmp(dot, L".psd") == 0 || _wcsicmp(dot, L".psb") == 0);
}

/* ---- big-endian reads with a sticky error ---- */

typedef struct { FILE *f; bool ok; } Rd;

static void rbytes(Rd *r, void *p, size_t n) { if (r->ok && fread(p, 1, n, r->f) != n) r->ok = false; }
static uint8_t r8(Rd *r) { uint8_t b[1] = { 0 }; rbytes(r, b, 1); return b[0]; }
static uint16_t r16(Rd *r) { uint8_t b[2] = { 0 }; rbytes(r, b, 2); return (uint16_t)(b[0] << 8 | b[1]); }
static uint32_t r32(Rd *r) { uint8_t b[4] = { 0 }; rbytes(r, b, 4); return (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3]; }
static uint64_t r64(Rd *r) { uint64_t hi = r32(r); return hi << 32 | r32(r); }
static uint64_t rlen(Rd *r, bool psb) { return psb ? r64(r) : r32(r); }
static uint64_t tell(Rd *r) { return (uint64_t)_ftelli64(r->f); }
static void seek(Rd *r, uint64_t pos) { if (r->ok && _fseeki64(r->f, (long long)pos, SEEK_SET) != 0) r->ok = false; }
static void skip(Rd *r, uint64_t n) { seek(r, tell(r) + n); }

static bool key_is(const char k[4], const char *s) { return memcmp(k, s, 4) == 0; }

/* Keys whose length is 8 bytes in a PSB (photocraft-psd PSB_LONG_KEYS). */
static bool long_key(const char k[4]) {
	static const char *L[] = { "LMsk", "Lr16", "Lr32", "Layr", "Mt16", "Mt32", "Mtrn", "Alph", "FMsk", "lnk2", "FEid",
		"FXid", "PxSD", "lnk3", "lnkE", "pths", "extd", "extn", "FELS", "cinf", "artd" };
	for (size_t i = 0; i < sizeof L / sizeof *L; i++) if (key_is(k, L[i])) return true;
	return false;
}

/* Adjustment keys (the layer is an adjustment layer; psd_adjust.c decides if cphoto has it). */
static bool adj_key(const char k[4]) {
	static const char *A[] = { "levl", "curv", "brit", "blnc", "blwh", "hue2", "hue ", "selc", "mixr", "grdm", "phfl",
		"expA", "vibA", "nvrt", "thrs", "post", "clrL" };
	for (size_t i = 0; i < sizeof A / sizeof *A; i++) if (key_is(k, A[i])) return true;
	return false;
}

static void read_unicode_name(Rd *r, uint32_t len, char *out, size_t cap) {
	uint32_t n = r32(r);
	if (len < 4) return;
	if ((uint64_t)n * 2 + 4 > (uint64_t)len) n = (len - 4) / 2;
	wchar_t w[96];
	uint32_t k = 0;
	for (uint32_t i = 0; i < n; i++) {
		uint16_t c = r16(r);
		if (k < 95) w[k++] = (wchar_t)c;
	}
	w[k] = 0;
	plat_utf16_to_utf8(w, out, cap);
}

/* One tagged block of a layer record's extra data; leaves the cursor after it. */
static void read_block(Rd *r, PsdLayer *l, bool psb, uint64_t end) {
	char sig[4], key[4];
	rbytes(r, sig, 4);
	rbytes(r, key, 4);
	if (!r->ok || (!key_is(sig, "8BIM") && !key_is(sig, "8B64"))) { seek(r, end); return; }
	uint64_t len = (psb && long_key(key)) ? r64(r) : r32(r);
	uint64_t start = tell(r);
	uint64_t rem = start <= end ? end - start : 0;
	uint64_t next = (len >= rem) ? end : start + len + (len & 1); /* layer blocks pad to even */
	if (next > end) next = end;
	if (key_is(key, "luni") && len >= 4) read_unicode_name(r, (uint32_t)len, l->name, sizeof l->name);
	else if ((key_is(key, "lsct") || key_is(key, "lsdk")) && len >= 4) {
		l->section = (int)r32(r);
		if (len >= 12) { /* 8BIM, then the group's blend key: Photoshop keeps pass-through here only */
			char sig[4];
			rbytes(r, sig, 4);
			if (key_is(sig, "8BIM")) rbytes(r, l->section_blend, 4);
		}
	}
	else if (key_is(key, "iOpa") && len >= 1) l->fill = r8(r);
	else if (key_is(key, "lspf") && len >= 4) l->lspf = r32(r);
	else if (key_is(key, "lfx2") || key_is(key, "lmfx")) {
		l->effects = true;
		if (len <= (1u << 20)) { /* psd_fx.c reads it; a bigger block is not a real record */
			xfree(l->fx);
			l->fx = xmalloc((size_t)len);
			rbytes(r, l->fx, (size_t)len);
			l->fx_len = (uint32_t)len;
		}
	}
	else if (key_is(key, "lrFX")) { /* the legacy (Photoshop 5) layout, binary rather than a descriptor */
		l->effects = true;
		if (len <= (1u << 20) && !l->lrfx) {
			l->lrfx = xmalloc((size_t)len);
			rbytes(r, l->lrfx, (size_t)len);
			l->lrfx_len = (uint32_t)len;
		}
	}
	else if (key_is(key, "SoLd") || key_is(key, "PlLd") || key_is(key, "SoLE")) l->smart = true;
	else if (key_is(key, "TySh") || key_is(key, "tySh")) l->text = true;
	else if (key_is(key, "SoCo") || key_is(key, "GdFl") || key_is(key, "PtFl")) l->fill_layer = true;
	else if (key_is(key, "fxrp") && len >= 16) { /* two big-endian doubles, x then y */
		for (int k = 0; k < 2; k++) {
			uint64_t bits = r64(r);
			memcpy(&l->fxrp[k], &bits, 8);
		}
		l->has_fxrp = r->ok;
	}
	else if (key_is(key, "CgEd") && len <= sizeof l->cged) {
		rbytes(r, l->cged, (size_t)len);
		l->cged_len = (uint32_t)len;
	}
	else if (adj_key(key) && !l->adj[0]) {
		memcpy(l->adj, key, 4);
		if (len <= sizeof l->adj_data) {
			rbytes(r, l->adj_data, (size_t)len);
			l->adj_len = (uint32_t)len;
		} else {
			l->adj_truncated = true;
		}
	}
	seek(r, next);
}

static bool read_record(Rd *r, PsdLayer *l, bool psb, char *err, size_t cap) {
	l->top = (int32_t)r32(r); l->left = (int32_t)r32(r); l->bottom = (int32_t)r32(r); l->right = (int32_t)r32(r);
	l->nch = r16(r);
	if (l->nch > PSD_MAX_CHANNELS) { snprintf(err, cap, "A layer has %d channels; at most %d are read.", l->nch, PSD_MAX_CHANNELS); return false; }
	for (int c = 0; c < l->nch; c++) {
		l->ch[c].id = (int16_t)r16(r);
		l->ch[c].len = rlen(r, psb);
	}
	char sig[4];
	rbytes(r, sig, 4);
	rbytes(r, l->blend, 4);
	l->opacity = r8(r); l->clipping = r8(r); l->flags = r8(r);
	r8(r);
	l->fill = 255;
	uint32_t extra = r32(r);
	uint64_t end = tell(r) + extra;
	uint32_t mlen = r32(r);
	uint64_t mend = tell(r) + mlen;
	if (mlen >= 18) {
		l->has_mask = true;
		l->mtop = (int32_t)r32(r); l->mleft = (int32_t)r32(r); l->mbottom = (int32_t)r32(r); l->mright = (int32_t)r32(r);
		l->mdefault = r8(r);
		l->mflags = r8(r);
	}
	seek(r, mend);
	skip(r, r32(r)); /* blending ranges */
	uint8_t nl = r8(r);
	char pascal[256];
	rbytes(r, pascal, nl);
	pascal[nl] = 0;
	snprintf(l->name, sizeof l->name, "%s", pascal);
	skip(r, (4 - (nl + 1) % 4) % 4);
	while (r->ok && tell(r) + 12 <= end) read_block(r, l, psb, end);
	seek(r, end);
	if (!r->ok) snprintf(err, cap, "The layer records are truncated.");
	return r->ok;
}

/* Whether a tagged block starts at pos (8BIM or 8B64). */
static bool block_at(Rd *r, uint64_t pos, uint64_t end) {
	if (pos + 12 > end) return false;
	seek(r, pos);
	char sig[4];
	rbytes(r, sig, 4);
	return r->ok && (key_is(sig, "8BIM") || key_is(sig, "8B64"));
}

/* The tagged blocks after the layer info and the global layer mask: cphoto keeps the Patt block
 * (an 8-bit document's patterns). Photoshop pads these blocks to 4 bytes, other writers to 2, so
 * the next block is looked for at either. A failure here never fails the open: the patterns are
 * only missing, and the effects that need them are reported as left out. */
static void read_global_blocks(Rd *r, PsdFile *p, uint64_t li_end, uint64_t lm_end) {
	if (!r->ok || li_end + 4 > lm_end) return;
	seek(r, li_end);
	uint64_t gm = r32(r); /* global layer mask info */
	uint64_t pos = tell(r) + gm;
	while (r->ok && block_at(r, pos, lm_end)) {
		char key[4];
		rbytes(r, key, 4);
		uint64_t len = (p->psb && long_key(key)) ? r64(r) : r32(r);
		uint64_t start = tell(r);
		if (!r->ok || start > lm_end || len > lm_end - start) break;
		if (key_is(key, "Patt") && !p->patt && len > 0 && len <= (256u << 20)) {
			p->patt = xmalloc((size_t)len);
			rbytes(r, p->patt, (size_t)len);
			p->patt_len = r->ok ? (uint32_t)len : 0;
		}
		uint64_t next = start + len;
		uint64_t pad4 = start + ((len + 3) & ~(uint64_t)3), pad2 = start + ((len + 1) & ~(uint64_t)1);
		if (pad4 >= start && block_at(r, pad4, lm_end)) next = pad4;
		else if (pad2 >= start && block_at(r, pad2, lm_end)) next = pad2;
		if (next <= pos) break;
		pos = next;
	}
	r->ok = true; /* the layer structure is already read: a short tail is not an error */
}

static bool read_layers(Rd *r, PsdFile *p, char *err, size_t cap) {
	uint64_t lm_len = rlen(r, p->psb), lm_start = tell(r);
	if (lm_len > UINT64_MAX - lm_start) { snprintf(err, cap, "The layer section length is invalid."); return false; }
	p->merged_off = lm_start + lm_len;
	if (lm_len == 0) return true;
	uint64_t li_len = rlen(r, p->psb), li_start = tell(r);
	if (li_len > lm_len || li_len > UINT64_MAX - li_start - 8) { snprintf(err, cap, "The layer info section length is invalid."); return false; }
	if (li_len == 0) return true;
	int16_t count = (int16_t)r16(r);
	p->nlayers = count < 0 ? -count : count;
	p->layers = pc_calloc((size_t)imax(p->nlayers, 1), sizeof(PsdLayer), MEM_IO);
	for (int i = 0; i < p->nlayers; i++) if (!read_record(r, &p->layers[i], p->psb, err, cap)) return false;
	uint64_t off = tell(r), limit = li_start + li_len + 8; /* channel image data: every layer's channels, in record order */
	for (int i = 0; i < p->nlayers; i++)
		for (int c = 0; c < p->layers[i].nch; c++) {
			uint64_t clen = p->layers[i].ch[c].len;
			if (off > limit || clen > limit - off) { snprintf(err, cap, "The channel data runs past its section."); return false; }
			p->layers[i].ch[c].off = off;
			off += clen;
		}
	p->layer_bytes = off - tell(r);
	read_global_blocks(r, p, li_start + li_len, lm_start + lm_len);
	return true;
}

static void read_resources(Rd *r, PsdFile *p) {
	uint32_t res_len = r32(r);
	uint64_t end = tell(r) + res_len;
	while (r->ok && tell(r) + 12 <= end) {
		char sig[4];
		rbytes(r, sig, 4);
		if (!key_is(sig, "8BIM")) break;
		uint16_t id = r16(r);
		uint8_t nlen = r8(r);
		skip(r, nlen + ((nlen + 1) & 1));
		uint32_t dlen = r32(r);
		uint64_t next = tell(r) + dlen + (dlen & 1);
		if (id == 0x040F && dlen > 0 && dlen < 16u * 1024u * 1024u && !p->icc_data) {
			p->icc_data = xmalloc(dlen);
			rbytes(r, p->icc_data, dlen);
			p->icc_size = dlen;
		}
		seek(r, next);
	}
	seek(r, end);
}

PsdFile *psd_open(const wchar_t *path, char *err, size_t cap) {
	PC_ZONE_BEGIN("psd.structure", CAT_IO);
	FILE *f = _wfopen(path, L"rb");
	if (!f) { snprintf(err, cap, "Could not open the file."); PC_ZONE_END(); return NULL; }
	setvbuf(f, NULL, _IOFBF, 1 << 20); /* Photoshop reads in 1 MB blocks too */
	PsdFile *p = pc_calloc(1, sizeof *p, MEM_IO);
	p->f = f;
	p->mmap = plat_mmap_open(path);
	Rd r = { f, true };
	char sig[4];
	rbytes(&r, sig, 4);
	uint16_t ver = r16(&r);
	skip(&r, 6);
	p->channels = r16(&r); p->h = (int)r32(&r); p->w = (int)r32(&r); p->depth = r16(&r); p->mode = r16(&r);
	p->psb = ver == 2;
	bool ok = r.ok && key_is(sig, "8BPS") && (ver == 1 || ver == 2);
	if (!ok) snprintf(err, cap, "Not a Photoshop document.");
	else if (p->mode != 3 || p->depth != 8 || p->channels < 3) { ok = false; snprintf(err, cap, "Only 8-bit RGB Photoshop documents open for now (this one is mode %d, %d bits).", p->mode, p->depth); }
	else if (p->w <= 0 || p->h <= 0 || p->w > 300000 || p->h > 300000) { ok = false; snprintf(err, cap, "The document size is not valid."); }
	if (ok) {
		skip(&r, r32(&r)); /* color mode data */
		read_resources(&r, p); /* image resources (ICC profile 0x040F) */
		ok = r.ok && read_layers(&r, p, err, cap);
		if (ok && !r.ok) { ok = false; snprintf(err, cap, "The file is truncated."); }
		_fseeki64(f, 0, SEEK_END);
		if (ok && (uint64_t)_ftelli64(f) < p->merged_off + 2) { ok = false; snprintf(err, cap, "The file is truncated: its layers end past the end of the file."); }
	}
	PC_ZONE_END();
	if (!ok) { psd_close(p); return NULL; }
	return p;
}

void psd_close(PsdFile *p) {
	if (!p) return;
	if (p->mmap) plat_mmap_close(p->mmap);
	if (p->f) fclose(p->f);
	for (int i = 0; i < p->nlayers; i++) {
		xfree(p->layers[i].fx);
		xfree(p->layers[i].lrfx);
	}
	xfree(p->layers);
	xfree(p->patt);
	xfree(p->icc_data);
	xfree(p);
}
