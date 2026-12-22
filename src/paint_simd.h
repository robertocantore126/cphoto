/* AVX2 rows of the brush (paint_simd.c). Call them only if cpu_has_avx2(). They do a multiple of 8 pixels and return how many. */
#ifndef PC_PAINT_SIMD_H
#define PC_PAINT_SIMD_H

#include "base.h"

/* Coverage of a soft tip, looked up by squared distance: dst += v * flow * (ceil - dst). px0: the first pixel, cx: the centre. */
int paint_simd_dab_span(float *dst, int n, const float *lut, int lut_n, float px0, float cx, float dy2, float inv, float flow, float ceil_);
/* The brush colour over the layer as it was (pre; NULL: def_px everywhere), at coverage crow * srow * op. */
int paint_simd_row_normal(uint8_t *dst, const uint8_t *pre, uint32_t def_px, const float *crow, const float *srow, int n,
                          float op, const float src[4], uint32_t solid_px, bool lock_alpha);

#endif
