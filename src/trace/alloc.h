/* Tagged allocator (docs/RULES.md 4.3): every allocation in src/ goes through here, so the live
 * bytes, the peak and the allocation counts are known per category at any time.
 *
 * Each .c file defines PC_MEM_TAG (its default category) before using xmalloc/xcalloc/xrealloc/
 * xstrdup; a file that forgets gets a compile error. pc_alloc takes an explicit tag. */
#ifndef PC_ALLOC_H
#define PC_ALLOC_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

typedef enum {
	MEM_TILE,     /* surface tiles (raster) */
	MEM_CACHE,    /* composite cache and mips, icon cache */
	MEM_SCRATCH,  /* temporary buffers of one operation */
	MEM_STROKE,   /* brush coverage of the stroke in progress */
	MEM_DOC,      /* document and layer structures */
	MEM_HISTORY,  /* undo history snapshots and retained states */
	MEM_UI,       /* frame buffer helpers, widgets, selection outline */
	MEM_IO,       /* decode/encode buffers */
	MEM_TRACE,    /* the tracer's own buffers */
	MEM_MISC,
	MEM_COUNT
} MemTag;

void *pc_alloc(size_t n, MemTag tag);
/* NULL instead of plat_fatal: for buffers sized by the document, where running out is a message,
 * not a crash */
void *pc_try_alloc(size_t n, MemTag tag);
void *pc_calloc(size_t n, size_t size, MemTag tag);
void *pc_realloc(void *p, size_t n, MemTag tag);
void pc_free(void *p);
char *pc_strdup(const char *s, MemTag tag);
/* Blocks found damaged or freed twice so far, and what the first one was. Only a release build goes on. */
int pc_mem_faults(const char **first);
void pc_mem_faults_stop(bool on); /* off: count them and go on, as a release build does (tests) */

typedef struct {
	int64_t live;            /* bytes allocated now */
	int64_t peak;            /* most bytes ever allocated at once */
	int64_t allocs, frees;   /* totals since start */
	int64_t bytes_allocated; /* total bytes ever requested */
} MemStats;

void pc_mem_stats(MemTag tag, MemStats *out);
void pc_mem_total(MemStats *out);
const char *mem_tag_name(MemTag tag);

/* Optional live-object leak tracker (enabled by CPHOTO_LOG=leaks or pc_track_set_enabled). */
void pc_track_set_enabled(bool on);
bool pc_track_enabled(void);
void pc_track_add(const void *ptr, const char *kind, uint64_t id, const char *name);
void pc_track_del(const void *ptr);
int pc_track_live_count(void);
int pc_track_report(void *stdio_file); /* FILE * or NULL for stderr */

#define xmalloc(n) pc_alloc((n), PC_MEM_TAG)
#define xcalloc(n, s) pc_calloc((n), (s), PC_MEM_TAG)
#define xrealloc(p, n) pc_realloc((p), (n), PC_MEM_TAG)
#define xstrdup(s) pc_strdup((s), PC_MEM_TAG)
#define xfree(p) pc_free(p)
#define xmalloc_try(n) pc_try_alloc((n), PC_MEM_TAG)

#endif
