/* Photoshop action descriptors, written (the inverse of psd_desc.c): the effects block lfx2 and
 * the adjustments stored as descriptors (vibA, blwh, CgEd). A writer appends to a growing buffer
 * and patches each descriptor's and list's item count when it closes:
 *
 *   descriptor := name (unicode) + class id + u32 count + items
 *   item       := key id + OSType + value
 *   id         := u32 length, 0 meaning a 4-byte key follows, else that many bytes
 *   values     := Objc (descriptor), VlLs (u32 count + typed values), UntF (unit + double),
 *                 doub, long, bool, TEXT (unicode), enum (type id + value id)
 *
 * Inside a list, values carry their OSType but no key: pass key NULL. */
#ifndef PC_PSD_DESCW_H
#define PC_PSD_DESCW_H

#include "base.h"

#define PW_DEPTH 16

typedef struct {
	uint8_t *b;
	size_t n, cap;
	int depth;
	size_t count_at[PW_DEPTH]; /* where each open descriptor's or list's count goes */
	uint32_t count[PW_DEPTH];
	bool ok;
} PsdW;

void pw_init(PsdW *w);
void pw_free(PsdW *w);
void pw_bytes(PsdW *w, const void *p, size_t n);
void pw_u8(PsdW *w, uint8_t v);
void pw_u16(PsdW *w, uint16_t v);
void pw_u32(PsdW *w, uint32_t v);
void pw_f64(PsdW *w, double v);
void pw_pad(PsdW *w, size_t multiple); /* zero bytes up to a multiple of the length */
/* A tagged block: 8BIM, key, u32 length, data zero-padded to `pad` bytes, the pad counted in the
 * length (Photoshop's own grdm does so, and every reader then agrees where the next block is). */
void pw_block(PsdW *w, const char key[4], const void *data, size_t n, size_t pad);

/* A versioned descriptor (u32 16, then the descriptor) at the top level; close with pw_end. */
void pw_versioned(PsdW *w, const char *cls);
void pw_end(PsdW *w); /* closes the innermost descriptor or list */

void pw_obj(PsdW *w, const char *key, const char *cls); /* opens a nested descriptor */
void pw_list(PsdW *w, const char *key);                 /* opens a list */
void pw_bool(PsdW *w, const char *key, bool v);
void pw_long(PsdW *w, const char *key, int32_t v);
void pw_doub(PsdW *w, const char *key, double v);
void pw_unit(PsdW *w, const char *key, const char unit[4], double v); /* #Prc, #Ang, #Pxl */
void pw_enum(PsdW *w, const char *key, const char *type, const char *value);
void pw_text(PsdW *w, const char *key, const char *utf8);

#endif
