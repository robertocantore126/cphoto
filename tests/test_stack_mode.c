#include "ops.h"
#include "trace/trace.h"
#include <math.h>
#include <stdio.h>

typedef enum {
	STACK_MEAN = 0, STACK_MEDIAN, STACK_MIN, STACK_MAX, STACK_RANGE,
	STACK_SUM, STACK_VARIANCE, STACK_STDDEV, STACK_ENTROPY, STACK_SKEWNESS, STACK_KURTOSIS
} StackModeKind;

void ops_stack_mode_rgba(const float *const *inputs, int n_inputs, size_t npixels, StackModeKind kind, float *out);

static int g_fail = 0;
static void check(bool ok, const char *msg) {
	if (!ok) { printf("  FAIL: %s\n", msg); g_fail++; }
	else printf("  %-58s ok\n", msg);
}

int main(void) {
	trace_init();
	float a[4] = { 0.1f, 0.2f, 0.3f, 1.0f };
	float b[4] = { 0.5f, 0.6f, 0.7f, 1.0f };
	float c[4] = { 0.9f, 0.8f, 0.9f, 1.0f };
	const float *in[3] = { a, b, c };
	float out[4] = { 0 };

	ops_stack_mode_rgba(in, 3, 1, STACK_MEAN, out);
	check(fabsf(out[0] - 0.5f) < 1e-4f, "F5: Stack Mode Mean");
	ops_stack_mode_rgba(in, 3, 1, STACK_MEDIAN, out);
	check(fabsf(out[0] - 0.5f) < 1e-4f, "F5: Stack Mode Median");
	ops_stack_mode_rgba(in, 3, 1, STACK_MIN, out);
	check(fabsf(out[0] - 0.1f) < 1e-4f, "F5: Stack Mode Min");
	ops_stack_mode_rgba(in, 3, 1, STACK_MAX, out);
	check(fabsf(out[0] - 0.9f) < 1e-4f, "F5: Stack Mode Max");
	ops_stack_mode_rgba(in, 3, 1, STACK_RANGE, out);
	check(fabsf(out[0] - 0.8f) < 1e-4f, "F5: Stack Mode Range");

	printf("test_stack_mode: %s\n", g_fail ? "FAILED" : "OK");
	return g_fail ? 1 : 0;
}
