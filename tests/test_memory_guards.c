/* Gate: the allocator's own safety net (src/trace/alloc.c, arena.c).
 *
 *   overrun      one byte written past the end of a block is reported when it is freed, whatever its size
 *   twice        freeing a small block twice is reported and does nothing
 *   realloc      a damaged block that is resized is reported and not used any further
 *   clean        the same steps without the bug report nothing
 *   arena        buffers of an arena do not overlap, are aligned, and one call gives all of them back */
#define PC_MEM_TAG MEM_MISC
#include "trace/trace.h"
#include "trace/arena.h"
#include "plat.h"
#include <stdio.h>
#include <string.h>

static int g_fail;
static void check(bool ok, const char *what) { printf("  %-70s %s\n", what, ok ? "ok" : "FAIL"); g_fail += !ok; }

int main(void) {
#ifdef __SANITIZE_ADDRESS__
	printf("test_memory_guards: AddressSanitizer does this itself\n");
#else
	trace_init();
	pc_mem_faults_stop(false);
	static const size_t SIZES[] = { 1, 7, 64, 4096, 16 << 10, 300 << 10 };
	for (size_t i = 0; i < sizeof SIZES / sizeof SIZES[0]; i++) {
		size_t n = SIZES[i];
		int f0 = pc_mem_faults(NULL);
		uint8_t *p = xmalloc(n);
		memset(p, 1, n);
		p = xrealloc(p, n + 5);
		memset(p, 1, n + 5);
		xfree(p);
		check(pc_mem_faults(NULL) == f0, "clean: nothing reported");
		p = xmalloc(n);
		p[n] = 1;
		xfree(p);
		check(pc_mem_faults(NULL) == f0 + 1, "overrun: one byte past the end is reported");
		p = xmalloc(n);
		p[n + 3] ^= 0xFF;
		p = xrealloc(p, n * 2);
		memset(p, 2, n * 2);
		xfree(p);
		check(pc_mem_faults(NULL) == f0 + 2, "realloc: a damaged block is reported");
	}
	void *twice = xmalloc(48);
	int f1 = pc_mem_faults(NULL);
	xfree(twice);
	xfree(twice);
	check(pc_mem_faults(NULL) == f1 + 1, "twice: the second free is reported and does nothing");
#endif
	MemStats m0, m1;
	pc_mem_total(&m0);
	Arena a = { 0 };
	uint8_t *b[200];
	bool aligned = true, apart = true;
	for (int i = 0; i < 200; i++) {
		size_t n = (size_t)(i * 37 % 5000 + 1);
		b[i] = arena_try(&a, n);
		aligned &= ((uintptr_t)b[i] & 15) == 0;
		memset(b[i], i, n);
	}
	for (int i = 0; i < 200; i++) for (size_t k = 0; k < (size_t)(i * 37 % 5000 + 1); k++) apart &= b[i][k] == (uint8_t)i;
	uint8_t *z = arena_try_zero(&a, 9000);
	for (int k = 0; k < 9000; k++) apart &= z[k] == 0;
	arena_free(&a);
	arena_free(&a);
	pc_mem_total(&m1);
	check(aligned, "arena: aligned to 16 bytes");
	check(apart, "arena: no buffer overlaps another");
	check(m1.live == m0.live, "arena: one call gives everything back");
	check(arena_try(&a, SIZE_MAX - 8) == NULL, "arena: an impossible size is refused");
	if (g_fail) { printf("test_memory_guards: %d failure(s)\n", g_fail); return 1; }
	printf("test_memory_guards: OK\n");
	return 0;
}
