/* Fixed-budget LRU layer-stack checkpoint cache keyed by (row, shift, vx, vy) (Plan 2.2, Step 6).
 * Replaces the document-sized cp_tiles array so checkpoints stay active at any document size
 * (including 30,000 x 30,000) without switching off above ~11,600 px. */
#ifndef COMPOSE_GPU_CP_H
#define COMPOSE_GPU_CP_H

#include "plat.h"
#include <stdint.h>
#include <stdbool.h>

#define GPU_CP_MAX_ENTRIES 1024u /* 1024 * 256 KB = 256 MB max checkpoint VRAM */

typedef struct GpuCpCache GpuCpCache;
typedef bool (*GpuCpAllocFn)(void *ctx, uint32_t *out_buf, uint32_t *out_slot);

GpuCpCache *gpu_cp_create(void);
void gpu_cp_destroy(GpuCpCache *cc, PlatGpuRes *res);
void gpu_cp_clear(GpuCpCache *cc, PlatGpuRes *res, bool keep_hot, int hot_from_row);

bool gpu_cp_lookup(GpuCpCache *cc, int row, int shift, int vx, int vy,
                   uint64_t fp, uint8_t step, uint32_t *out_buf, uint32_t *out_slot);
bool gpu_cp_acquire(GpuCpCache *cc, PlatGpuRes *res, int row, int shift, int vx, int vy,
                    uint32_t *out_buf, uint32_t *out_slot, GpuCpAllocFn alloc_fn, void *alloc_ctx);
void gpu_cp_commit(GpuCpCache *cc, int row, int shift, int vx, int vy, uint64_t fp, uint8_t step);
uint32_t gpu_cp_count(const GpuCpCache *cc);

struct Document;
struct GpuTreeState;
void gpu_cp_update_prefix_fp(const struct Document *d, struct GpuTreeState *ts,
                             uint64_t **prefix_fp, int *prefix_fp_cap);

#endif
