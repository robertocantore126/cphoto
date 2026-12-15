/* Gate: Curves smooth vs sharp corner spline interpolation + isfinite LUT guard. */
#define PC_MEM_TAG MEM_MISC
#include "adjust.h"
#include "trace/trace.h"
#include <math.h>
#include <stdio.h>

int main(void) {
	trace_init();
	CurveChannel sm = { 3, { { 0.0f, 0.0f, false }, { 0.5f, 0.8f, false }, { 1.0f, 1.0f, false } } };
	CurveChannel co = { 3, { { 0.0f, 0.0f, false }, { 0.5f, 0.8f, true  }, { 1.0f, 1.0f, false } } };
	if (curve_equal(&sm, &co)) { fprintf(stderr, "FAIL: curve_equal ignored corner flag\n"); return 1; }

	CurveSpline s_sm, s_co;
	curve_spline_init(&s_sm, &sm);
	curve_spline_init(&s_co, &co);

	/* Corner at (0.5, 0.8) splits into two linear segments:
	 * left slope = 1.6 -> at x=0.25, y = 0.40 exactly;
	 * right slope = 0.4 -> at x=0.75, y = 0.90 exactly. */
	float cy_l = curve_spline_at(&s_co, 0.25f);
	float cy_r = curve_spline_at(&s_co, 0.75f);
	if (fabsf(cy_l - 0.40f) > 1e-5f || fabsf(cy_r - 0.90f) > 1e-5f) {
		fprintf(stderr, "FAIL: corner curve not piecewise linear: (%.5f, %.5f)\n", cy_l, cy_r);
		return 1;
	}
	/* Smooth curve must overshoot linear midpoint on both sides */
	float sy_l = curve_spline_at(&s_sm, 0.25f);
	if (fabsf(sy_l - 0.40f) < 0.02f) {
		fprintf(stderr, "FAIL: smooth curve unexpectedly linear: %.5f\n", sy_l);
		return 1;
	}

	/* Verify adjust_lut_at handles NaN/Inf safely without crashing */
	Adjust a = adjust_default(ADJ_CURVES);
	a.curve[0] = co;
	AdjustLut lut;
	adjust_lut_build(&lut, &a, 255);
	float v_nan = adjust_lut_at(&lut, 0, NAN);
	float v_inf = adjust_lut_at(&lut, 0, INFINITY);
	if (!isfinite(v_nan) || !isfinite(v_inf)) {
		fprintf(stderr, "FAIL: adjust_lut_at returned non-finite for NaN/Inf\n");
		return 1;
	}
	printf("test_curve_corners: PASS (smooth@0.25=%.4f, corner@0.25=%.4f, corner@0.75=%.4f)\n", sy_l, cy_l, cy_r);
	return 0;
}
