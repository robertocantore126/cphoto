#define PC_MEM_TAG MEM_SCRATCH
#include "arena.h"
#include "alloc.h"
#include <string.h>

/* Small requests share a block, a large one gets its own, so the guard behind every block (alloc.c)
 * still watches the large buffers one by one. */
struct ArenaBlock { ArenaBlock *before; size_t used, size; uint64_t pad; };
enum { ARENA_BLOCK = 16 << 10, ARENA_OWN = 2 << 10 };

void *arena_try(Arena *a, size_t n) {
	if (n > SIZE_MAX - sizeof(ArenaBlock) - 15) return NULL;
	n = (n + 15) & ~(size_t)15;
	ArenaBlock *b = a->last;
#ifdef __SANITIZE_ADDRESS__ /* it sees the end of a block, not of a part of one */
	bool own = true;
#else
	bool own = n > ARENA_OWN;
#endif
	if (own || !b || b->size - b->used < n) {
		size_t size = own ? n : ARENA_BLOCK;
		b = xmalloc_try(sizeof *b + size);
		if (!b) return NULL;
		*b = (ArenaBlock){ .before = a->last, .size = size };
		a->last = b;
	}
	void *p = (uint8_t *)(b + 1) + b->used;
	b->used += n;
	return p;
}

void *arena_try_zero(Arena *a, size_t n) {
	void *p = arena_try(a, n);
	if (p) memset(p, 0, n);
	return p;
}

void arena_free(Arena *a) {
	for (ArenaBlock *b = a->last; b; ) { ArenaBlock *before = b->before; xfree(b); b = before; }
	a->last = NULL;
}
