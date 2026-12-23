/* Tile records of the .pcc format 06: each stored tile is
 *   int32 x, int32 y, uint8 kind, uint32 n, uint32 crc, n bytes
 * kind 0 = raw tile bytes (n = tile bytes), 1 = uniform (n = bytes per pixel, one pixel repeated
 * over the tile), 2 = LZ4 block (decodes to the tile bytes). crc is the CRC-32 of the n bytes:
 * a damaged tile is left out and counted (pcc_damaged_tiles), never shown with wrong pixels. Tiles are encoded and decoded in
 * batches on the worker pool; the file is read and written in order on the calling thread. */
#ifndef PC_IO_TILES_H
#define PC_IO_TILES_H

#include "doc.h"
#include "job.h"
#include <stdio.h>

#define CODEC_BATCH 64

typedef struct {
	size_t len, slot;                 /* tile bytes; bytes per batch slot (LZ4 bound) */
	int bpp;
	uint8_t *buf;                     /* CODEC_BATCH slots, kept for the whole save or open */
	Tile *tiles[CODEC_BATCH];
	int32_t xy[CODEC_BATCH][2];
	uint8_t kind[CODEC_BATCH];
	uint32_t n[CODEC_BATCH], crc[CODEC_BATCH];
	bool ok[CODEC_BATCH];
	bool lazy;                        /* defer LZ4 decompression until first tile_pin */
	int64_t raw, uniform, packed;     /* tiles written or read per kind */
} TileCodec;

#define IO_DECODE_BATCH 256

typedef struct {
	Surface *s;
	Tile *tile;
	int32_t x, y;
	uint8_t kind;
	uint32_t n, crc;
	size_t len, off;
} TileDecodeItem;

typedef struct {
	TileDecodeItem items[IO_DECODE_BATCH];
	int count;
	uint8_t *buf;
	size_t buf_used, buf_cap;
	JobHandle jh;
	volatile long failed;
	bool lazy;
} TileDecodeChunk;

typedef struct {
	TileDecodeChunk chunks[2];
	int cur;
	bool lazy;
	int prio;
	int64_t raw, uniform, packed;
} TileReadBatch;

/* Lazy .pcc layer load: record where each tile payload starts, skip it on open, read it on demand. */
typedef struct { int32_t x, y; uint8_t kind; uint32_t n, crc; int64_t off; } PccLazyTile;
typedef struct PccLazyFile PccLazyFile;
void pcc_lazy_file_release(PccLazyFile *pf);
bool pcc_skip_tiles(FILE *f, Surface *s, int count, PccLazyTile **out, int *out_n);
void pcc_lazy_attach(Layer *l, const wchar_t *path, PccLazyFile **shared, PccLazyTile *px, int npx, PccLazyTile *mask, int nmask);
bool pcc_load_layers_batch(Layer *const *layers, int count, bool retry_failed, bool low_prio);
bool pcc_prepare_save_layers(const Document *d, char *err, size_t errcap);

/* Left out since the last call; first (may be NULL): the surface of the first. */
int pcc_damaged_tiles(const Surface **first);
/* io_check.c: the numbers of a file, which have no checksum. */
void pcc_check_floats(float *v, size_t n);
void pcc_check_parents(const Document *d, int32_t *parent);
void pcc_check_document(Document *d, char *notes, size_t cap);

void pcc_batch_init(TileReadBatch *b);
bool pcc_submit_chunk(TileReadBatch *b);
bool pcc_batch_read_tiles(FILE *f, Surface *s, int count, TileReadBatch *b, TileInterner *in);
bool pcc_read_mask_any_depth(FILE *f, Surface *mask, int count);
bool pcc_batch_read_preview(FILE *f, Surface *s, TileReadBatch *b, TileInterner *in);
bool pcc_batch_flush(TileReadBatch *b);
void pcc_batch_free(TileReadBatch *b);

void doc_rebuild_all_fx_par(Document *d);
bool pcc_write_doc_preview(FILE *f, const Document *d);
bool pcc_read_doc_preview(FILE *f, Document *d);
bool pcc_wr_smart_filter_base(FILE *f, const SmartFilterEntry *fe);
bool pcc_rd_smart_filter_base(FILE *f, SmartFilterEntry *fe);
bool pcc_wr_smart_filters_v24(FILE *f, const SmartData *sm, TileCodec *codec);
bool pcc_rd_smart_filters_v24(FILE *f, SmartData *sm, TileReadBatch *batch, TileInterner *in);
bool pcc_check_smart_raw_save(const Document *d, char *err, size_t errcap);
void pcc_set_io_error(char *err, size_t errcap, int err_no, const char *fallback);
bool pcc_rd_smart_raw(FILE *f, SmartData *sm, int32_t raw_len, int64_t file_size, char *err, size_t errcap);

/* A layer's effects record (io_fx.c), written when the layer has effects. */
bool pcc_wr_fx(FILE *f, const Layer *l);
bool pcc_rd_fx(FILE *f, Layer *l, int ver);

void codec_free(TileCodec *c);
bool pcc_write_tiles(FILE *f, const Surface *s, TileCodec *c);
/* Reads count records into s (fresh tiles; uniform ones shared through in). */
bool pcc_read_tiles(FILE *f, Surface *s, int count, TileCodec *c, TileInterner *in);
/* M2 (.pcc 17): embedded 1/16 RGBA8 layer preview so coarse open needs zero full-res tile unpacks. */
bool pcc_write_preview(FILE *f, const Surface *s, TileCodec *c);
bool pcc_read_preview(FILE *f, Surface *s, TileCodec *c, TileInterner *in);
/* M3: test hook (-1 = env CPHOTO_PCC_STREAM_SAVE, 0 = serial, 1 = parallel streaming). */
void pcc_set_stream_save_override(int mode);
/* A fill or shape layer's raw FxGradient / ShapeData (io_fx.c): .pcc 12 and older hold the
 * shorter gradient layout, converted here. */
bool pcc_rd_grad(FILE *f, int ver, FxGradient *g);
bool pcc_rd_shape(FILE *f, int ver, ShapeData *sh);

/* These go into the file as they lie in memory, so their size is the format: a field more and every document with a shape,
 * a gradient or a path no longer opens. New fields of ShapeData that are not saved go after custom_path. */
#define PCC_SHAPE_BYTES 424
_Static_assert(offsetof(ShapeData, whole_ver) == PCC_SHAPE_BYTES, "ShapeData changed: .pcc files need a new version");
_Static_assert(sizeof(FxGradient) == 312, "FxGradient changed: .pcc files need a new version");
_Static_assert(sizeof(PathAnchor) == 28, "PathAnchor changed: .pcc files need a new version");

#endif
