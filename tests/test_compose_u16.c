/* Gate: 16-bit premultiplied CPU compositing vs float32 composite() ground truth. */
#define PC_MEM_TAG MEM_MISC
#include "compose.h"
#include "trace/trace.h"
#include <math.h>
#include <stdio.h>

int main(void) {
	trace_init(); par_init();
	const int N = 256;
	float *dst_f = xmalloc((size_t)N * 4 * sizeof(float));
	float *src_f = xmalloc((size_t)N * 4 * sizeof(float));
	uint16_t *dst_u = xmalloc((size_t)N * 4 * sizeof(uint16_t));
	uint16_t *src_u = xmalloc((size_t)N * 4 * sizeof(uint16_t));
	float *out_u_f = xmalloc((size_t)N * 4 * sizeof(float));

	for (int i = 0; i < N; i++) {
		dst_f[i * 4 + 0] = (float)((i * 37 + 13) & 255) / 255.0f;
		dst_f[i * 4 + 1] = (float)((i * 73 + 29) & 255) / 255.0f;
		dst_f[i * 4 + 2] = (float)((i * 19 + 97) & 255) / 255.0f;
		dst_f[i * 4 + 3] = (i % 17 == 0) ? 0.0f : (i % 13 == 0) ? 1.0f : (float)((i * 41 + 7) & 255) / 255.0f;
		src_f[i * 4 + 0] = (float)((i * 53 + 11) & 255) / 255.0f;
		src_f[i * 4 + 1] = (float)((i * 23 + 61) & 255) / 255.0f;
		src_f[i * 4 + 2] = (float)((i * 89 + 3) & 255) / 255.0f;
		src_f[i * 4 + 3] = (i % 19 == 0) ? 0.0f : (i % 11 == 0) ? 1.0f : (float)((i * 67 + 5) & 255) / 255.0f;
	}

	BlendMode modes[] = { BLEND_NORMAL, BLEND_MULTIPLY, BLEND_SCREEN, BLEND_DARKEN, BLEND_LIGHTEN };
	float opacities[] = { 1.0f, 0.5f, 0.25f };
	float worst = 0.0f;

	for (size_t mi = 0; mi < sizeof modes / sizeof modes[0]; mi++) {
		for (size_t oi = 0; oi < sizeof opacities / sizeof opacities[0]; oi++) {
			float op = opacities[oi];
			uint16_t op16 = (uint16_t)(op * 65535.0f + 0.5f);
			tree_pack_premul_u16(dst_u, dst_f, N);
			tree_pack_premul_u16(src_u, src_f, N);
			if (!compose_u16_blend(modes[mi], dst_u, src_u, N, op16)) {
				fprintf(stderr, "FAIL: compose_u16_blend returned false for mode %d\n", (int)modes[mi]);
				return 1;
			}
			tree_unpack_premul_u16(out_u_f, dst_u, N);
			for (int i = 0; i < N; i++) {
				float ref[4];
				composite(modes[mi], dst_f + i * 4, src_f + i * 4, op, ref);
				/* Compare in premultiplied space (straight RGB is undefined at tiny alpha) */
				for (int c = 0; c < 3; c++) {
					float d = fabsf(out_u_f[i * 4 + c] * out_u_f[i * 4 + 3] - ref[c] * ref[3]);
					if (d > worst) worst = d;
				}
				float da = fabsf(out_u_f[i * 4 + 3] - ref[3]);
				if (da > worst) worst = da;
			}
		}
	}

	if (worst > 2e-4f) {
		fprintf(stderr, "FAIL: compose_u16 worst premul diff=%.6f (> 2e-4)\n", worst);
		return 1;
	}
	xfree(dst_f); xfree(src_f); xfree(dst_u); xfree(src_u); xfree(out_u_f);
	printf("test_compose_u16: PASS (5 modes x 3 opacities, worst_premul_diff=%.6f)\n", worst);
	return 0;
}
