/* The platform interface the engine (L0-L5) may use. Implemented in plat_win32.c and
 * plat_image_win32.c (L6), so the engine never includes windows.h (docs/RULES.md 4.1). */
#ifndef PC_PLAT_H
#define PC_PLAT_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <wchar.h>

/* time */
uint64_t plat_ticks(void);
uint64_t plat_tick_freq(void);

/* threads and atomics */
uint32_t plat_thread_id(void);
/* Heaps beside the C runtime's, for trace/alloc.c alone. NULL: no memory. */
enum { PLAT_HEAPS = 16 };
void *plat_heap_alloc(int heap, size_t n, bool zero);
void *plat_heap_realloc(int heap, void *p, size_t n);
void plat_heap_free(int heap, void *p);
int plat_cpu_count(void);
long plat_inc(volatile long *v);
long plat_dec(volatile long *v);
long plat_xchg(volatile long *v, long x);
int64_t plat_add64(volatile int64_t *v, int64_t x); /* returns the new value */
void plat_max64(volatile int64_t *v, int64_t x);
void plat_barrier(void);
long plat_cas(volatile long *v, long x, long cmp); /* returns the value seen; stored x if it was cmp */

/* Slim reader/writer lock; zero-initialised is unlocked (an SRWLOCK). Not recursive: a thread
 * must not take the same lock twice. Exclusive mode doubles as a mutex. */
typedef struct { void *p; } PlatRw;
void plat_rw_shared(PlatRw *l);
void plat_rw_shared_done(PlatRw *l);
void plat_rw_exclusive(PlatRw *l);
bool plat_rw_try_exclusive(PlatRw *l);
void plat_rw_exclusive_done(PlatRw *l);

/* A background thread (runs until the process ends) and an auto-reset event to wake it. */
bool plat_thread_start(void (*fn)(void *), void *ctx, const char *name);
void plat_thread_set_background(bool on);
void plat_thread_set_low_priority(bool on);
void plat_thread_first(void); /* the window's thread: it runs before the workers when every core is busy */
void *plat_event_create(void);
void plat_event_set(void *ev);
void plat_event_wait(void *ev, uint32_t ms);
void plat_event_wait_fine(void *ev, double ms); /* not rounded up to the system tick (15.6 ms); one thread only */
void plat_event_destroy(void *ev);
void plat_sleep(uint32_t ms); /* 1 is as long as the system tick, up to 15.6 ms */
void plat_sleep_fine(double ms); /* not rounded up; for a thread that a frame waits for */

/* Scratch file (plat_file_win32.c): created in dir, deleted when closed or when the process ends.
 * All I/O is positioned. Reads go through a pool of handles to the same file (one Windows handle
 * serialises reads, docs/RULES.md 5.8); writes go through the main handle. Errors set msg. */
typedef struct PlatFile PlatFile;
PlatFile *plat_scratch_create(const wchar_t *dir, char *msg, size_t cap);
void plat_file_close(PlatFile *f);
bool plat_file_write_at(PlatFile *f, uint64_t off, const void *p, size_t n, char *msg, size_t cap);
bool plat_file_read_at(PlatFile *f, uint64_t off, void *p, size_t n, char *msg, size_t cap);
bool plat_file_truncate(PlatFile *f, uint64_t size);
/* Free bytes on the volume holding dir, or UINT64_MAX if it cannot be measured. */
uint64_t plat_disk_free(const wchar_t *dir);
bool plat_dir_exists(const wchar_t *dir);
uint64_t plat_physical_memory(void);
uint64_t plat_available_memory(void);

/* Atomic file save helpers (plat_file_win32.c): write to a unique temp file in the same
 * directory as dest, flush to disk, and atomically replace dest on commit. */
bool plat_atomic_temp_path(const wchar_t *dest, wchar_t *tmp, size_t cap);
bool plat_atomic_commit_file(FILE *f, const wchar_t *tmp, const wchar_t *dest);
void plat_atomic_abort_file(FILE *f, const wchar_t *tmp);
bool plat_atomic_replace(const wchar_t *tmp, const wchar_t *dest);
void plat_file_delete(const wchar_t *path);
bool plat_file_exists(const wchar_t *path);
uint64_t plat_file_mtime(const wchar_t *path); /* 100 ns since 1601, 0 when missing */
/* The user's temp folder with sub made inside it (no trailing separator). */
bool plat_temp_dir(const wchar_t *sub, wchar_t *out, size_t cap);
void plat_temp_cleanup_old(const wchar_t *sub, uint32_t max_age_days);
uint32_t plat_process_id(void);
uint64_t plat_random64(void);

/* Read-only memory-mapped file (plat_file_win32.c, Step 6 lazy PSB backing store). */
typedef struct PlatMmap PlatMmap;
PlatMmap *plat_mmap_open(const wchar_t *path);
const uint8_t *plat_mmap_data(const PlatMmap *m, uint64_t *size_out);
void plat_mmap_close(PlatMmap *m);

/* Shared read-only file handle (plat_file_win32.c): positioned reads without locks,
 * shared for read/write/delete so other programs can read, rename or delete the file. */
typedef struct PlatRoFile PlatRoFile;
PlatRoFile *plat_ro_open(const wchar_t *path);
bool plat_ro_read_at(PlatRoFile *f, uint64_t off, void *p, size_t n);
void plat_ro_close(PlatRoFile *f);

/* process */
typedef struct {
	uint64_t private_bytes, peak_private_bytes;
	uint64_t working_set, peak_working_set;
	uint64_t page_faults;
} PlatMemory;
void plat_process_memory(PlatMemory *m);
_Noreturn void plat_fatal(const char *msg);
void plat_crash_handler_install(void);
void *plat_alloc_large(size_t bytes); /* X11: MEM_LARGE_PAGES with silent fallback to pc_alloc */

/* text */
size_t plat_utf16_to_utf8(const wchar_t *s, char *out, size_t cap);
size_t plat_utf8_to_utf16(const char *s, wchar_t *out, size_t cap);
bool plat_wfmt(wchar_t *out, size_t cap, const wchar_t *fmt, ...); /* always NUL-terminates; false on truncation */

/* image codecs (PNG, JPEG, BMP, GIF, TIFF in; PNG, JPEG out), straight RGBA8 rows */
bool plat_image_decode(const wchar_t *path, int *w, int *h, uint8_t **rgba);
bool plat_image_decode_icc(const wchar_t *path, int *w, int *h, uint8_t **rgba, uint8_t **icc_out, size_t *icc_len);
bool plat_icc_convert_rgba(uint8_t *rgba, int w, int h, const uint8_t *src_icc, size_t src_len, const uint8_t *dst_icc, size_t dst_len);
bool plat_icc_profile_name(const uint8_t *icc, size_t len, char *out, size_t cap);
bool plat_image_encode(const wchar_t *path, int w, int h, const uint8_t *rgba, bool jpeg, int quality);
typedef struct PlatImgEncoder PlatImgEncoder;
PlatImgEncoder *plat_image_encode_begin(const wchar_t *path, int w, int h, bool jpeg, int quality);
bool plat_image_encode_band(PlatImgEncoder *enc, int bh, const uint8_t *rgba);
bool plat_image_encode_end(PlatImgEncoder *enc, bool ok);
void plat_image_init(void);
bool plat_image_decode_memory(const void *data, size_t n, int *w, int *h, uint8_t **rgba);
bool plat_image_encode_png_memory(int w, int h, const uint8_t *rgba, uint8_t **out, size_t *n);

/* clipboard, straight RGBA8 images. get reads, in order of preference, the "PNG" format browsers
 * write, a 32/24-bit DIB, or the first image file of a copied file list. */
bool plat_clipboard_has_image(void);
bool plat_clipboard_get_image(int *w, int *h, uint8_t **rgba);
bool plat_clipboard_set_image(int w, int h, const uint8_t *rgba);
/* The same for a large image, made only when a program asks for it: make(ctx) returns it (pc_free), on
 * any thread, more than once; NULL without memory. drop(ctx) when another copy replaces it. */
typedef uint8_t *(*ClipImageFn)(void *ctx);
bool plat_clipboard_offer_image(int w, int h, ClipImageFn make, void *ctx, void (*drop)(void *));
void plat_clipboard_finish(void); /* before the program ends: an offered image is made, so that it stays */
uint32_t plat_clipboard_sequence(void);
bool plat_clipboard_set_text(const char *utf8, const char *html_fragment);
bool plat_clipboard_get_text(char **out_utf8, char **out_html);

/* D3D11 GPU compositor (plat_gpu_win32.c, E5): composites a tile of RGBA float layers
 * via an HLSL compute shader. Returns false if D3D11 is unavailable. */
typedef struct PlatGpu PlatGpu;
typedef struct {
	const float *rgba;   /* w*h*4 floats */
	const float *mask;   /* NULL or w*h floats */
	int blend;           /* BlendMode */
	float opacity;
	float fill_opacity;
	bool clipped;
	uint64_t rgba_key;   /* 0 = uncached; non-zero = resident GPU atlas key */
	uint64_t mask_key;   /* 0 = uncached; non-zero = resident GPU atlas key */
} PlatGpuLayer;
PlatGpu *plat_gpu_create(void);
void plat_gpu_destroy(PlatGpu *g);
bool plat_gpu_compose_tile(PlatGpu *g, int w, int h, const PlatGpuLayer *layers, int nlayers, float *out_rgba);

/* Zero-readback GPU tile atlas & view compositor (Step 4). */
typedef struct {
	int ox, oy;
	int blend;                 /* BlendMode */
	float opacity;
	float fill_opacity;
	bool clipped;
	int tx0, ty0, tw, th;      /* visible tile grid in layer space */
	const int32_t *rgba_slots; /* tw * th atlas slot indices (-1 = empty) */
	const int32_t *mask_slots; /* NULL or tw * th atlas slot indices (-1 = opaque 1.0) */
} PlatGpuViewLayer;

typedef struct {
	int dst_w, dst_h;
	int doc_w, doc_h;
	double pan_x, pan_y;
	double inv_zoom;
	uint32_t bg_argb;
	int checker_sz;
	int mip_shift;
	bool nearest;
} PlatGpuViewParams;

void plat_gpu_begin_frame(PlatGpu *g);

int32_t plat_gpu_atlas_find_rgba(PlatGpu *g, uint64_t key);
int32_t plat_gpu_atlas_upload_rgba(PlatGpu *g, uint64_t key, const float *rgba_256x256);
int32_t plat_gpu_atlas_find_mask(PlatGpu *g, uint64_t key);
int32_t plat_gpu_atlas_upload_mask(PlatGpu *g, uint64_t key, const float *mask_256x256);
bool plat_gpu_render_view(PlatGpu *g, const PlatGpuViewParams *vp,
                          const PlatGpuViewLayer *layers, int nlayers);
bool plat_gpu_read_view_rgba(PlatGpu *g, int w, int h, float *out_rgba);

PlatGpu *plat_gpu_create_on_device(void *d3d11_device, void *d3d11_context);
void *plat_gpu_view_srv(PlatGpu *g);
void *plat_gpu_view_target_begin(PlatGpu *g, int w, int h); /* presenter's view texture UAV, lock held */
void plat_gpu_view_target_end(PlatGpu *g);
void plat_gpu_lock(PlatGpu *g);
void plat_gpu_unlock(PlatGpu *g);
PlatGpu *plat_present_gpu(void);
typedef struct {
	float x0, y0, x1, y1; /* ring: (cx, cy, radius, inner_alpha); line: (x0, y0, x1, y1) */
	float p0, p1;         /* ring: (outer_alpha, thick); line: (thick, 0) */
	uint32_t col, kind;   /* kind: 0 = contrast SDF ring, 1 = AA line */
} PlatGpuOverlay;
void plat_present_clear_overlays(void);
void plat_present_add_overlay(const PlatGpuOverlay *ov);
bool plat_gpu_raw(PlatGpu *g, void **out_dev, void **out_ctx);
/* The view while layers are dragged (plat_gpu_drag_win32.c): pictures 0, 1, 2 laid over one another, premultiplied RGBA8,
 * and 3, 4, 5, seen where those end,
 * each covering doc_w x doc_h document pixels from (x0, y0); rgba NULL: none. draw: picture 1 through inv, from a document
 * pixel to the one it shows; front: the sign of its w on the visible side; soft: 1 is sampled between its pixels. */
bool plat_gpu_drag_set(PlatGpu *g, int which, const uint8_t *rgba, int w, int h, double x0, double y0, double doc_w, double doc_h);
bool plat_gpu_drag_draw(PlatGpu *g, const PlatGpuViewParams *vp, const float inv[9], float front, bool soft);
void plat_gpu_drag_shutdown(void);

/* G1: GPU drag overlay (BELOW + moved(offset/quad) + ABOVE). */
typedef struct {
	int w, h;
	int mov_w, mov_h;
	float inv_mat[6];  /* dst (x,y) -> moved (u,v): u = m[0]*x + m[1]*y + m[2], v = m[3]*x + m[4]*y + m[5] */
	float opacity;
	bool has_above;
	bool has_mask;
	bool bilinear;
} PlatGpuDragParams;
bool plat_gpu_drag_compose(PlatGpu *g, const PlatGpuDragParams *dp,
                           const float *below_rgba, const float *moved_rgba,
                           const float *moved_mask, const float *above_rgba,
                           float *out_rgba);

/* G2: GPU box-filter display mip chain matching CPU mip_rows rounding exactly. */
bool plat_gpu_mip_downsample(PlatGpu *g, const uint8_t *src_rgba8, int sw, int sh,
                             uint8_t *dst_rgba8, int dw, int dh);

/* G3: D3D11 compute shaders for heavy neighbourhood filters. */
typedef enum {
	GPU_FILTER_GAUSSIAN = 0,
	GPU_FILTER_BOX,
	GPU_FILTER_UNSHARP,
	GPU_FILTER_MOTION,
	GPU_FILTER_SURFACE,
	GPU_FILTER_MIN,
	GPU_FILTER_MAX
} PlatGpuFilterKind;

typedef struct {
	PlatGpuFilterKind kind;
	int w, h;
	int radius;
	float param1;        /* amount (unsharp) | angle_deg (motion) | threshold (surface) */
	float param2;        /* threshold (unsharp) | distance (motion) */
	const float *kernel; /* 2*radius+1 weights for GAUSSIAN / UNSHARP */
} PlatGpuFilterParams;

bool plat_gpu_filter(PlatGpu *g, const PlatGpuFilterParams *fp,
                     const float *in_rgba, float *out_rgba);

typedef struct {
	int src_x0, src_y0, src_w, src_h;
	int dst_x0, dst_y0, dst_w, dst_h;
	float inv_m[9];
	float foot_u, foot_v, front;
	int interp; /* 0=nearest, 1=bilinear, 2=bicubic */
} PlatGpuWarpParams;
bool plat_gpu_warp(PlatGpu *g, const PlatGpuWarpParams *wp,
                   const float *in_rgba, float *out_rgba);
bool plat_gpu_fx_tent(PlatGpu *g, float *map, int w, int h, int r, const float *kern);
PlatGpu *plat_gpu_shared(void);
void plat_gpu_set_shared(PlatGpu *g);

/* A3: Resident-tile GPU compositor (plat_gpu_res_win32.c). */
typedef struct PlatGpuRes PlatGpuRes;

typedef enum {
	GPU_OP_RASTER = 0,
	GPU_OP_FILL_SOLID = 1,
	GPU_OP_GROUP_BEGIN = 2,
	GPU_OP_GROUP_END = 3,
	GPU_OP_ADJUST_1D = 4,
	GPU_OP_ADJUST_3D = 5,
	GPU_OP_ADJUST_THRESHOLD = 6,
	GPU_OP_INTERIOR_BEGIN = 7, /* layer colour at fill opacity (opacity) inside its shape */
	GPU_OP_INTERIOR_PLANE = 8, /* an interior effect plane over it (pad[1] != 0: alpha = the shape) */
	GPU_OP_INTERIOR_END = 9,   /* clip to the shape, mask, clip base, compose at the layer's opacity */
	GPU_OP_BIF = 10,           /* P3.2.1: 4-channel (Gray/R/G/B) blend-if ranges for the next entry */
	GPU_OP_PASS_BASE_END = 11, /* P3.2.2: pop isolated pass-through base pass -> base_a = d.a * m */
	GPU_OP_INTERIOR_SCALE = 12 /* scale interior isrc.a by fill_opacity (blend_interior) */
} GpuResOpKind;

typedef struct {
	uint32_t op;
	uint32_t buf;       /* resident buffer index, or packed RGBA8 for FILL_SOLID */
	uint32_t slot;      /* tile slot inside buffer */
	uint32_t blend;     /* BlendMode */
	float opacity;      /* opacity * fill */
	uint32_t flags;     /* bit0 has_mask, bit1 clipped, bit2 pass-through group, bit3 solid (buf = RGBA), bit4 effect plane */
	uint32_t mask_buf;
	uint32_t mask_slot;
	uint32_t lut_idx;   /* 1D or 3D LUT index */
	uint32_t pad[3];
} GpuResEntry;

typedef struct {
	uint32_t start;
	uint32_t count;
} GpuResRange;

uint64_t plat_gpu_vram_bytes(PlatGpu *g);
bool plat_gpu_vram_info(PlatGpu *g, uint64_t *out_usage, uint64_t *out_budget, uint64_t *out_dedicated);
/* Non-blocking D3D11 timestamp queries (plat_gpu_timer_win32.c). */
typedef enum {
	GPU_TIMER_UPLOAD = 0,
	GPU_TIMER_COMPOSE = 1,
	GPU_TIMER_PRESENT = 2,
	GPU_TIMER_COUNT = 3
} PlatGpuTimerKind;
typedef struct {
	double last_ms[GPU_TIMER_COUNT];
	double avg_ms[GPU_TIMER_COUNT];
	uint32_t last_count[GPU_TIMER_COUNT];
	uint64_t frames;
} PlatGpuTiming;
int plat_gpu_timer_begin(PlatGpu *g, int kind);
void plat_gpu_timer_end(PlatGpu *g, int span);
void plat_gpu_timer_frame_end_locked(PlatGpu *g);
void plat_gpu_timer_frame_end(PlatGpu *g);
void plat_gpu_timer_stats(PlatGpu *g, PlatGpuTiming *out);
void plat_gpu_timer_shutdown(PlatGpu *g);
/* With have tiles of slot_bytes on the card: how many this program may have there now. */
uint32_t plat_gpu_slots_allowed(PlatGpu *g, uint32_t have, uint32_t slot_bytes);
PlatGpuRes *plat_gpu_res_create(PlatGpu *g);
void plat_gpu_res_destroy(PlatGpuRes *r);
bool plat_gpu_res_alloc_slot(PlatGpuRes *r, uint32_t *out_buf, uint32_t *out_slot);
void plat_gpu_res_free_slot(PlatGpuRes *r, uint32_t buf, uint32_t slot);
void plat_gpu_res_upload_begin(PlatGpuRes *r);
void plat_gpu_res_upload_end(PlatGpuRes *r);
void plat_gpu_res_upload_tile(PlatGpuRes *r, uint32_t buf, uint32_t slot, const uint8_t *rgba8_256x256);
void plat_gpu_res_upload_subtile(PlatGpuRes *r, uint32_t buf, uint32_t slot, uint32_t byte_off, uint32_t bytes, const uint8_t *data);
bool plat_gpu_res_alloc_gray_slot(PlatGpuRes *r, uint32_t *out_buf, uint32_t *out_packed_slot);
void plat_gpu_res_free_gray_slot(PlatGpuRes *r, uint32_t buf, uint32_t packed_slot);
void plat_gpu_res_upload_gray_tile(PlatGpuRes *r, uint32_t buf, uint32_t packed_slot, const uint8_t *g8_256x256);
uint32_t plat_gpu_res_used_slots(const PlatGpuRes *r);
uint32_t plat_gpu_res_max_slots(void);
bool plat_gpu_res_upload_lut1d(PlatGpuRes *r, uint32_t lut_idx, const uint8_t *rgb256_x3);
bool plat_gpu_res_upload_lut3d(PlatGpuRes *r, uint32_t lut_idx, const uint8_t *rgb17_cube_x4);
typedef struct {
	uint32_t lvl_info[7][4]; /* per shift 0..6: [0]=vx0, [1]=vy0, [2]=vw|(vh<<16), [3]=table_off */
	const uint32_t *slots;
	uint32_t nslots;
	uint32_t cur_shift;
} PlatGpuViewTable;
bool plat_gpu_res_ensure_target(PlatGpuRes *r, int doc_w, int doc_h);
bool plat_gpu_res_ensure_pool(PlatGpuRes *r, uint32_t need_slots);
void plat_gpu_res_clear_target(PlatGpuRes *r);
void plat_gpu_res_upload_out_tile(PlatGpuRes *r, uint32_t slot, const uint8_t *rgba8_256x256);
void plat_gpu_res_upload_out_subrect(PlatGpuRes *r, uint32_t slot, int dx, int dy, int w, int h, const uint8_t *rgba8);
bool plat_gpu_res_copy_out_to_pool(PlatGpuRes *r, uint32_t slot, uint32_t dst_buf, uint32_t dst_slot);
bool plat_gpu_res_compose(PlatGpuRes *r, int doc_w, int doc_h,
                          const GpuResEntry *entries, int nentries,
                          const GpuResRange *ranges, int nranges,
                          const uint32_t *tlist, int ntlist);
bool plat_gpu_res_compose_step(PlatGpuRes *r, int doc_w, int doc_h,
                               const GpuResEntry *entries, int nentries,
                               const GpuResRange *ranges, int nranges,
                               const uint32_t *tlist, int ntlist, int step);
bool plat_gpu_res_compose_slots(PlatGpuRes *r, int doc_w, int doc_h,
                                const GpuResEntry *entries, int nentries,
                                const GpuResRange *ranges, int nranges,
                                const uint32_t *tlist, const uint32_t *out_slots, int ntlist, int step);
bool plat_gpu_res_read_tile(PlatGpuRes *r, uint32_t slot, uint8_t *out_rgba8_256x256);
bool plat_gpu_res_present_vtable(PlatGpuRes *r, PlatGpu *g, const PlatGpuViewParams *vp, const PlatGpuViewTable *vt);
bool plat_gpu_res_upload_tf(PlatGpuRes *r, const uint32_t *rgba, size_t count_uints);
void plat_gpu_res_set_tf(PlatGpuRes *r, const float inv_m[9], float front);
void plat_gpu_res_clear_tf(PlatGpuRes *r);

/* Photo Look GPU spatial pass (plat_gpu_look_win32.c). */
typedef struct PlatGpuLook PlatGpuLook;
typedef struct {
	uint32_t tiles_x, doc_w, doc_h, step;
	uint32_t lut_idx, has_lut, sh_step, flags;
	float opt_vig, opt_vmid, nr_lum, nr_keep;
	float inv_2sig_l2, inv_2sig_c2, nr_kcol, sh_amt;
	float sh_det, sh_msk, vig, vig_lo;
	float inv_feath, vig_p, vig_inv_p, vig_vhi;
	uint32_t vig_style, g_step, halo_r, pad0;
	float g_w0, g_w1, mix_str, pad1;
	uint32_t v_shift, v_vx0, v_vy0, v_vw;
	uint32_t v_vh, pad2, pad3, pad4;
} GpuLookParams;

PlatGpuLook *plat_gpu_look_create(PlatGpuRes *res);
void plat_gpu_look_destroy(PlatGpuLook *lk);
typedef struct { uint32_t slot; int x, y, size; } PlatGpuLookPart; /* a square of a view tile, in its pixels */
/* Keeps what these parts show before the look is drawn over them. */
bool plat_gpu_look_copy_pre(PlatGpuLook *lk, PlatGpuRes *res, const PlatGpuLookPart *parts, int n);
bool plat_gpu_look_dispatch(PlatGpuLook *lk, PlatGpuRes *res, const GpuLookParams *p,
                            const uint32_t *tlist, const uint32_t *out_slots, int ntlist,
                            const uint32_t *vtable, int nvtable);

/* Multiresolution GPU layer-recipe evaluator (plat_gpu_recipe_win32.c). */
typedef struct PlatGpuRecipe PlatGpuRecipe;
typedef enum {
	GPU_RECIPE_INVERT = 0,
	GPU_RECIPE_LUT1D = 1,
	GPU_RECIPE_LUT3D = 2,
	GPU_RECIPE_THRESHOLD = 3,
	GPU_RECIPE_FILL = 4,
	GPU_RECIPE_BLUR = 5,
	GPU_RECIPE_TRANSFORM = 6,
	GPU_RECIPE_BOX_BLUR = 7,
	GPU_RECIPE_MOTION_BLUR = 8,
	GPU_RECIPE_UNSHARP_MASK = 9,
	GPU_RECIPE_SURFACE_BLUR = 10,
	GPU_RECIPE_RADIAL_BLUR = 11,
	GPU_RECIPE_DISTORT = 12,
	GPU_RECIPE_LIQUIFY = 13,
	GPU_RECIPE_CAMERA_RAW = 14
} GpuRecipeOpKind;
typedef struct {
	int kind;                /* GpuRecipeOpKind */
	int ax0, ay0, ax1, ay1;  /* clipped layer-space area */
	uint32_t lut_idx;        /* 1D or 3D LUT index in PlatGpuRes (DISTORT: wave seed) */
	float p[4];              /* FILL: rgba; THRESHOLD: p[0]=thresh; BLUR: p[0]=sigma_view */
	float ex[4];             /* DISTORT: extra shear/wave/edge params */
	float opacity;           /* FILL: opacity */
	int blend;               /* FILL: BlendMode */
	int flags;               /* FILL: bit0=preserve_alpha; TRANSFORM: interp */
	int blur_r;              /* BLUR: half-width in view pixels (1..64) */
	float inv_m[9];          /* TRANSFORM: dst layer -> src layer homography */
	float front;             /* TRANSFORM: w sign */
	int sx0, sy0, sx1, sy1;  /* TRANSFORM: src_bb in layer space */
} GpuRecipeStep;
PlatGpuRecipe *plat_gpu_recipe_create(PlatGpuRes *res);
void plat_gpu_recipe_destroy(PlatGpuRecipe *gr);
bool plat_gpu_recipe_upload(PlatGpuRecipe *gr, int buf_idx, const uint8_t *rgba8, int w, int h);
bool plat_gpu_recipe_run_step(PlatGpuRecipe *gr, int buf_idx, int w, int h,
                              int ox_l, int oy_l, float step, const GpuRecipeStep *st);
bool plat_gpu_recipe_run_transform(PlatGpuRecipe *gr, int src_idx, int sw, int sh,
                                   int src_ox, int src_oy, float src_step,
                                   int dst_idx, int dw, int dh,
                                   int dst_ox, int dst_oy, float dst_step,
                                   const GpuRecipeStep *st);
bool plat_gpu_recipe_run_liquify(PlatGpuRecipe *gr, int src_idx, int sw, int sh,
                                 int src_ox, int src_oy, float src_step,
                                 int dst_idx, int dw, int dh,
                                 int dst_ox, int dst_oy, float dst_step,
                                 int dom_x0, int dom_y0, const float *disp, int gw, int gh, float cell);
bool plat_gpu_recipe_run_camera_raw(PlatGpuRecipe *gr, int buf_idx, int w, int h, const float raw[10]);
bool plat_gpu_recipe_store_slot(PlatGpuRecipe *gr, int buf_idx, int w, int h,
                                int crop_x, int crop_y, int block, uint32_t dst_buf, uint32_t dst_slot);

/* AI segmentation (plat_ai_win32.c): runs BiRefNet-Lite (Select Subject) and EfficientSAM-ViTT
 * (Object Selection) via onnxruntime.dll when available; returns false if unavailable. */
bool plat_ai_available(void);
void plat_ai_warmup(void);
void plat_ai_shutdown(void);
bool plat_ai_subject(const float *nchw_rgb, int w, int h, float *out_logits);
bool plat_ai_sam_encode(uint64_t image_key, const float *nchw_rgb, int w, int h);
/* SAM's answers: three per prompt, logits in the model's own mask size. m is xmalloc'ed for the caller. */
typedef struct { int n, w, h; float *m, iou[9]; } PlatSamMasks;
/* Up to three boxes (x0 y0 x1 y1) asked at once, or one point, in encoder pixels. The model without
 * batches answers the first box only. */
bool plat_ai_sam_decode(uint64_t image_key, int enc_w, int enc_h, const float *boxes, int nboxes, const float *point, PlatSamMasks *out);

bool plat_gpu_dxbc_load(const char *src, size_t len, const char *entry, const char *target, void **out_data, size_t *out_len);
void plat_gpu_dxbc_save(const char *src, size_t len, const char *entry, const char *target, const void *data, size_t data_len);

#endif
