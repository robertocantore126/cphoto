/* PSD / PSB reader, not a priority (docs/RULES.md 1; port of the parts of PhotoCraft's crates/psd and
 * crates/io/src/psd_import.rs this build can show).
 *
 * psd_open reads the structure only (header, layer records, masks, the tagged blocks cphoto
 * uses, and where every channel's bytes are), the way PhotoCraft's lazy.rs does: the pixels stay
 * in the file. psd_to_document then streams the channels once, in file order, decoding each band
 * of 256 rows straight into the layer's tiles on the worker pool (the tiles go to the scratch disk
 * when over budget, as Photoshop writes its scratch file during the open).
 *
 * Supported: 8-bit RGB, raw and RLE (PackBits) channels, layer masks, blend modes, opacity and
 * fill, clipping, visibility, pass-through groups (flattened: exact at 100% opacity), and the
 * adjustment layers cphoto has (psd_adjust.c: Levels, Curves, Hue/Saturation, Color Balance,
 * Brightness/Contrast, Exposure, Vibrance, Black & White, Photo Filter, Channel Mixer, Selective
 * Color, two-stop Gradient Map, Invert, Posterize, Threshold), and the layer effects of the
 * `lfx2`/`lmfx` block (`psd_fx.h`): stored on `Layer.fx` and prebuilt as effect planes (`Layer.fx_stack`)
 * under or over the layer it decorates. Everything else is reported in PsdReport and shown with
 * the pixels the file holds. */
#ifndef PC_PSD_H
#define PC_PSD_H

#include "doc.h"
#include <stdio.h>

#define PSD_MAX_CHANNELS 16

typedef struct { int16_t id; uint64_t off, len; } PsdChannel; /* off: the channel's compression word */

typedef struct {
	int32_t top, left, bottom, right;
	int nch;
	PsdChannel ch[PSD_MAX_CHANNELS];
	char blend[4];
	uint8_t opacity, clipping, flags, fill;
	uint32_t lspf;            /* lspf: layer protection flags (locks) */
	bool has_mask;
	int32_t mtop, mleft, mbottom, mright;
	uint8_t mdefault, mflags;
	char name[96];
	int section;              /* lsct: 0 other, 1 open group, 2 closed group, 3 group end */
	char section_blend[4];    /* lsct's blend key (a group's real mode: "pass" lives only here), or zeros */
	char adj[4];              /* adjustment key, or zeros */
	uint8_t adj_data[2048];   /* its record */
	uint32_t adj_len;
	bool adj_truncated;       /* longer than adj_data: not read */
	uint8_t cged[512];        /* CgEd: Brightness/Contrast's modern settings */
	uint32_t cged_len;
	bool effects, smart, text, fill_layer;
	uint8_t *fx;              /* the lfx2/lmfx block (psd_fx.c): version + effects descriptor */
	uint32_t fx_len;
	uint8_t *lrfx;            /* its legacy lrFX block (Photoshop 5), when it has one instead */
	uint32_t lrfx_len;
	bool has_fxrp;            /* fxrp: the effects reference point linked patterns tile from */
	double fxrp[2];
} PsdLayer;

typedef struct {
	FILE *f;
	struct PlatMmap *mmap;
	bool psb;
	int w, h, depth, mode, channels;
	int nlayers;
	PsdLayer *layers;         /* bottom to top, as in the file */
	uint64_t merged_off;      /* the composite image the file carries */
	uint64_t layer_bytes;     /* channel bytes of every layer */
	uint8_t *patt;            /* the global Patt block (8-bit patterns), read by psd_patt.c */
	uint32_t patt_len;
	uint8_t *icc_data;
	size_t icc_size;
} PsdFile;

typedef struct {
	int layers, groups, adjustments, pixel_layers;
	int approx_groups;        /* groups that are not pass-through at 100%: flattened, not exact */
	int unsupported_adjust;   /* adjustment layers left out */
	char why[6][64];          /* distinct reasons they were left out, with counts */
	int why_count[6];
	int effects, smart, text, fill_layers; /* layers carrying effects, smart objects, text, fills */
	int fx_applied, fx_skipped, fx_layers; /* layer effects turned into layers, and what was left out */
	int fx_none;              /* layers whose effects block holds nothing live (all switched off) */
	char fx_why[3][48];
	int fx_why_n[3];
	char notes[512];
} PsdReport;

bool psd_is_path(const wchar_t *path);
PsdFile *psd_open(const wchar_t *path, char *err, size_t cap);
void psd_close(PsdFile *p);
Document *psd_to_document(PsdFile *p, const char *name, PsdReport *rep, char *err, size_t cap);
bool psd_save(const Document *d, const wchar_t *path, bool psb, char *err, size_t errcap);
/* The composite image stored in the file, straight RGBA8 (w*h*4); false if it cannot be read. */
bool psd_read_merged(PsdFile *p, uint8_t *rgba, char *err, size_t cap);

/* Photoshop action descriptors (psd_desc.c), read by key at the top level. */
typedef struct { const uint8_t *p; size_t n; } PsdBytes;
bool psd_versioned(const uint8_t *p, size_t n, PsdBytes *out); /* skips the 4-byte version */
bool psd_desc_number(PsdBytes d, const char *key, double *out);  /* long, doub or UntF */
bool psd_desc_bool(PsdBytes d, const char *key, bool *out);
bool psd_desc_object(PsdBytes d, const char *key, PsdBytes *out);
int psd_desc_count(PsdBytes d);
bool psd_desc_enum(PsdBytes d, const char *key, char *out, size_t cap);
bool psd_desc_text(PsdBytes d, const char *key, char *out, size_t cap); /* TEXT, as UTF-8 */
/* The descriptors of a list value; the count (which may exceed max), or -1. */
int psd_desc_list(PsdBytes d, const char *key, PsdBytes *items, int max);

/* An adjustment layer's record as cphoto's Adjust (psd_adjust.c); false with the reason when
 * cphoto cannot reproduce it exactly. */
bool psd_map_adjust(const PsdLayer *pl, Adjust *a, char *why, size_t cap);

/* The patterns of a Patt block (psd_patt.c) into the document's store; returns how many. */
int psd_patterns_load(const uint8_t *data, size_t len, Document *d);
/* Patterns as a Patt block's data (psd_patt.c); NULL when n is 0. */
uint8_t *psd_patterns_write(const DocPattern *const *pats, int n, size_t *out_len);

/* PackBits rows (psd_load.c): decodes into exactly n bytes; false when the row is malformed. */
bool packbits_row(const uint8_t *src, size_t srclen, uint8_t *out, size_t n);

/* Zlib inflate/deflate and horizontal byte prediction for PSD ZIP channels (psd_zip.c). */
bool psd_zlib_inflate(const uint8_t *src, size_t srclen, uint8_t *dst, size_t dstlen);
uint8_t *psd_zlib_deflate(const uint8_t *src, size_t srclen, size_t *out_len);
void psd_zip_unpredict(uint8_t *buf, int w, int h);
void psd_zip_predict(uint8_t *buf, int w, int h);

#endif
