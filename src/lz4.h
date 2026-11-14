/* LZ4 block format (the format lz4_flex::block writes, which PhotoCraft's scratch disk uses) and
 * CRC-32 (IEEE), for tiles going to the scratch file. No frame format, no dictionary. */
#ifndef PC_LZ4_H
#define PC_LZ4_H

#include <stdint.h>
#include <stddef.h>

/* Worst-case compressed size of n bytes. */
static inline size_t lz4_bound(size_t n) { return n + n / 255 + 16; }
/* Compresses src into dst (at least lz4_bound(n) bytes); returns the compressed length. */
size_t lz4_compress(const uint8_t *src, size_t n, uint8_t *dst);
/* Decompresses into dst of exactly cap bytes. Returns the bytes written, or (size_t)-1 when the
 * input is malformed or would overflow dst. */
size_t lz4_decompress(const uint8_t *src, size_t n, uint8_t *dst, size_t cap);

uint32_t crc32_ieee(const uint8_t *p, size_t n);

#endif
