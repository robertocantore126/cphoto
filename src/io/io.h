/* File I/O: flat images through GDI+ (PNG, JPEG, BMP, GIF, TIFF in; PNG/JPEG out) and the native
 * layered .pcc document (header + layer records + raw tiles, like .pcraft's content tiles). */
#ifndef PC_IO_H
#define PC_IO_H

#include "doc.h"

void io_init(void);
Document *io_open(const wchar_t *path, char *err, size_t errcap);
/* What the last PSD/PSB import could not draw ("3 effects not drawn, 16 adjustment layers not
 * computed"), empty when it drew everything or the file was not a layered Photoshop document. */
const char *io_last_import_notes(void);
/* Long opens report how far they are (a fraction 0..1 and what they are doing); the app draws a
 * loading bar from it. fn NULL: nobody listens. Reports come from the thread that opens. */
typedef void (*IoProgressFn)(void *ctx, float frac, const char *what);
void io_set_progress(IoProgressFn fn, void *ctx);
bool io_has_progress(void);
void io_progress(float frac, const char *what);
bool io_save(const Document *d, const wchar_t *path, int jpeg_quality, char *err, size_t errcap);
bool io_is_native(const wchar_t *path);

#endif
