#include "ops.h"
#include "trace/trace.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

typedef enum {
	WARP_NONE = 0, WARP_ARC, WARP_ARC_LOWER, WARP_ARC_UPPER, WARP_ARCH, WARP_BULGE
} WarpKind;
typedef enum { BOOL_UNITE = 0, BOOL_SUBTRACT, BOOL_INTERSECT, BOOL_EXCLUDE } BoolOp;

void ops_warp_eval_preset(WarpKind kind, float bend, float h_dist, float v_dist, float u, float v, float *out_u, float *out_v);
void ops_warp_mesh_rgba8(const uint8_t *in, uint8_t *out, int w, int h, const float cp_xy[16][2]);
bool ops_poly_bool_eval(const float *a_xy, int na, const float *b_xy, int nb, BoolOp op, float px, float py);

static int g_fail = 0;
static void check(bool ok, const char *msg) {
	if (!ok) { printf("  FAIL: %s\n", msg); g_fail++; }
	else printf("  %-58s ok\n", msg);
}

int main(void) {
	trace_init();
	float ou = 0, ov = 0;
	ops_warp_eval_preset(WARP_ARC, 0.5f, 0.0f, 0.0f, 0.0f, 0.0f, &ou, &ov);
	check(ov > 0.2f, "F6: Warp Text Arc bends center vertically");

	const int W = 16, H = 16;
	uint8_t in[16 * 16 * 4], out[16 * 16 * 4];
	for (int i = 0; i < W * H * 4; i++) in[i] = (uint8_t)(i & 255);
	float cp[16][2];
	for (int j = 0; j < 4; j++)
		for (int i = 0; i < 4; i++) {
			cp[j * 4 + i][0] = (i / 3.0f) * (W - 1);
			cp[j * 4 + i][1] = (j / 3.0f) * (H - 1);
		}
	ops_warp_mesh_rgba8(in, out, W, H, cp);
	check(memcmp(in, out, sizeof in) == 0, "F7: Warp identity grid == input bit-exact");

	float sqA[8] = { 0, 0, 10, 0, 10, 10, 0, 10 };
	float sqB[8] = { 5, 5, 15, 5, 15, 15, 5, 15 };
	check(ops_poly_bool_eval(sqA, 4, sqB, 4, BOOL_UNITE, 12, 12), "F7: Combine Shapes Unite");
	check(!ops_poly_bool_eval(sqA, 4, sqB, 4, BOOL_SUBTRACT, 7, 7), "F7: Combine Shapes Subtract");
	check(ops_poly_bool_eval(sqA, 4, sqB, 4, BOOL_INTERSECT, 7, 7), "F7: Combine Shapes Intersect");
	check(!ops_poly_bool_eval(sqA, 4, sqB, 4, BOOL_EXCLUDE, 7, 7), "F7: Combine Shapes Exclude");

	printf("test_warp_design: %s\n", g_fail ? "FAILED" : "OK");
	return g_fail ? 1 : 0;
}
