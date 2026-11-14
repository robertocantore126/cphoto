/* File I/O: flat images through GDI+ (PNG, JPEG, BMP, GIF, TIFF in; PNG/JPEG out) and the native
 * layered .pcc document (header + layer records + raw tiles, like .pcraft's content tiles). */
#ifndef PC_IO_H
#define PC_IO_H

#include "doc.h"

void io_init(void);
Document *io_open(const wchar_t *path, char *err, size_t errcap);
bool io_save(const Document *d, const wchar_t *path, int jpeg_quality, char *err, size_t errcap);
bool io_is_native(const wchar_t *path);

#endif
