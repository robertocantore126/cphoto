/* Working memory of one operation (docs/RULES.md 4.3): take as many buffers as it needs, give all of
 * them back with one call. No single buffer is freed, so none is forgotten on an early return and
 * none is freed twice.
 *
 *   Arena a = { 0 };
 *   float *in = arena_floats(&a, n), *out = arena_floats(&a, n);
 *   if (!in || !out) { arena_free(&a); return false; }
 *   ...
 *   arena_free(&a);
 *
 * One thread per arena. For what lives longer than the call that made it, use xmalloc. */
#ifndef PC_ARENA_H
#define PC_ARENA_H

#include <stddef.h>
#include <stdint.h>

typedef struct ArenaBlock ArenaBlock;
typedef struct { ArenaBlock *last; } Arena;

void *arena_try(Arena *a, size_t n);              /* 16-byte aligned, contents undefined; NULL: no memory */
void *arena_try_zero(Arena *a, size_t n);
static inline float *arena_floats(Arena *a, size_t n) { return n > SIZE_MAX / sizeof(float) ? NULL : arena_try(a, n * sizeof(float)); }
void arena_free(Arena *a);                        /* everything; the arena is empty again */

#endif
