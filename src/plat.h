/* The platform interface the engine (L0-L5) may use. Implemented in plat_win32.c and
 * plat_image_win32.c (L6), so the engine never includes windows.h (docs/RULES.md 4.1). */
#ifndef PC_PLAT_H
#define PC_PLAT_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <wchar.h>

/* time */
uint64_t plat_ticks(void);
uint64_t plat_tick_freq(void);

/* threads and atomics */
uint32_t plat_thread_id(void);
int plat_cpu_count(void);
long plat_inc(volatile long *v);
long plat_dec(volatile long *v);
long plat_xchg(volatile long *v, long x);
int64_t plat_add64(volatile int64_t *v, int64_t x); /* returns the new value */
void plat_max64(volatile int64_t *v, int64_t x);
void plat_barrier(void);

/* process */
typedef struct {
	uint64_t private_bytes, peak_private_bytes;
	uint64_t working_set, peak_working_set;
} PlatMemory;
void plat_process_memory(PlatMemory *m);
void plat_fatal(const char *msg);

/* text */
size_t plat_utf16_to_utf8(const wchar_t *s, char *out, size_t cap);

/* image codecs (PNG, JPEG, BMP, GIF, TIFF in; PNG, JPEG out), straight RGBA8 rows */
bool plat_image_decode(const wchar_t *path, int *w, int *h, uint8_t **rgba);
bool plat_image_encode(const wchar_t *path, int w, int h, const uint8_t *rgba, bool jpeg, int quality);
void plat_image_init(void);
bool plat_image_decode_memory(const void *data, size_t n, int *w, int *h, uint8_t **rgba);
bool plat_image_encode_png_memory(int w, int h, const uint8_t *rgba, uint8_t **out, size_t *n);

/* clipboard, straight RGBA8 images. get reads, in order of preference, the "PNG" format browsers
 * write, a 32/24-bit DIB, or the first image file of a copied file list. */
bool plat_clipboard_has_image(void);
bool plat_clipboard_get_image(int *w, int *h, uint8_t **rgba);
bool plat_clipboard_set_image(int w, int h, const uint8_t *rgba);
uint32_t plat_clipboard_sequence(void);

#endif
