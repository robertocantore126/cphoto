/* F5: Smart Object Stack Modes (Mean, Median, Min, Max, Range, Sum, Variance, Std Dev,
 * Entropy, Skewness, Kurtosis) over N aligned RGBA8/float images. */
#define PC_MEM_TAG MEM_MISC
#include "ops.h"
#include "trace/alloc.h"
#include <math.h>
#include <stdlib.h>

typedef enum {
	STACK_MEAN = 0, STACK_MEDIAN, STACK_MIN, STACK_MAX, STACK_RANGE,
	STACK_SUM, STACK_VARIANCE, STACK_STDDEV, STACK_ENTROPY, STACK_SKEWNESS, STACK_KURTOSIS
} StackModeKind;

static int cmp_flt(const void *a, const void *b) {
	float fa = *(const float *)a, fb = *(const float *)b;
	return fa < fb ? -1 : fa > fb ? 1 : 0;
}

void ops_stack_mode_rgba(const float *const *inputs, int n_inputs, size_t npixels, StackModeKind kind, float *out) {
	if (!inputs || n_inputs <= 0 || npixels == 0 || !out) return;
	float *tmp = (float *)xmalloc((size_t)n_inputs * sizeof(float));
	for (size_t i = 0; i < npixels; i++) {
		for (int c = 0; c < 4; c++) {
			float sum = 0.0f, mn = 1e9f, mx = -1e9f;
			for (int k = 0; k < n_inputs; k++) {
				float v = inputs[k][i * 4 + c];
				tmp[k] = v; sum += v;
				if (v < mn) mn = v;
				if (v > mx) mx = v;
			}
			float mean = sum / (float)n_inputs, res = mean;
			if (kind == STACK_MIN) res = mn;
			else if (kind == STACK_MAX) res = mx;
			else if (kind == STACK_RANGE) res = mx - mn;
			else if (kind == STACK_SUM) res = fclamp(sum, 0.0f, 1.0f);
			else if (kind == STACK_MEDIAN) {
				qsort(tmp, (size_t)n_inputs, sizeof(float), cmp_flt);
				res = (n_inputs & 1) ? tmp[n_inputs / 2] : 0.5f * (tmp[n_inputs / 2 - 1] + tmp[n_inputs / 2]);
			} else if (kind == STACK_VARIANCE || kind == STACK_STDDEV || kind == STACK_SKEWNESS || kind == STACK_KURTOSIS) {
				float m2 = 0.0f, m3 = 0.0f, m4 = 0.0f;
				for (int k = 0; k < n_inputs; k++) {
					float d = tmp[k] - mean, d2 = d * d;
					m2 += d2; m3 += d2 * d; m4 += d2 * d2;
				}
				float var = m2 / (float)n_inputs;
				float sd = sqrtf(fmaxf(var, 0.0f));
				if (kind == STACK_VARIANCE) res = var;
				else if (kind == STACK_STDDEV) res = sd;
				else if (kind == STACK_SKEWNESS) res = sd > 1e-6f ? (m3 / n_inputs) / (sd * sd * sd) * 0.5f + 0.5f : 0.5f;
				else res = var > 1e-6f ? (m4 / n_inputs) / (var * var) * 0.1f : 0.0f;
			} else if (kind == STACK_ENTROPY) {
				int bins[16] = { 0 };
				for (int k = 0; k < n_inputs; k++) bins[iclamp((int)(tmp[k] * 15.0f + 0.5f), 0, 15)]++;
				float ent = 0.0f;
				for (int b = 0; b < 16; b++) {
					if (bins[b] > 0) { float p = (float)bins[b] / (float)n_inputs; ent -= p * log2f(p); }
				}
				res = ent / 4.0f;
			}
			out[i * 4 + c] = fclamp(res, 0.0f, 1.0f);
		}
	}
	xfree(tmp);
}
