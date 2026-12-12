/* Adaptive time-sliced chunk controller (L3, inspired by GIMP's GimpChunkIterator).
 * Maintains a 3-sample sliding window of measured throughput (units/ms) and scales
 * batch sizes up or down (capped at 2x growth per step, matching MAX_AREA_RATIO)
 * so both light gigapixel docs and heavy deep-stack docs hit their frame budget. */
#define PC_MEM_TAG MEM_CACHE
#include "compose.h"
#include "trace/trace.h"

void chunk_ctrl_init(CompChunkCtrl *cc, int init_batch, int min_batch, int max_batch) {
	if (!cc) return;
	memset(cc, 0, sizeof *cc);
	cc->min_batch = imax(1, min_batch);
	cc->max_batch = imax(cc->min_batch, max_batch);
	cc->cur_batch = iclamp(init_batch, cc->min_batch, cc->max_batch);
}

int chunk_ctrl_batch(const CompChunkCtrl *cc, double target_ms) {
	if (!cc) return 1;
	int lo = imax(1, cc->min_batch), hi = imax(lo, cc->max_batch);
	int cur = iclamp(cc->cur_batch > 0 ? cc->cur_batch : lo, lo, hi);
	if (cc->hist_n <= 0 || target_ms <= 0.0) return cur;
	double sum = 0.0;
	for (int i = 0; i < cc->hist_n; i++) sum += cc->rate_hist[i];
	double avg_rate = sum / (double)cc->hist_n;
	int want = (int)(avg_rate * target_ms + 0.5);
	if (want < lo) want = lo;
	if (want > hi) want = hi;
	if (want > cur * 2) want = cur * 2;
	return iclamp(want, lo, hi);
}

void chunk_ctrl_record(CompChunkCtrl *cc, int units, double elapsed_ms) {
	if (!cc || units <= 0) return;
	double ms = elapsed_ms > 0.05 ? elapsed_ms : 0.05;
	cc->rate_hist[cc->hist_i] = (double)units / ms;
	cc->hist_i = (cc->hist_i + 1) % COMP_CHUNK_HIST;
	if (cc->hist_n < COMP_CHUNK_HIST) cc->hist_n++;
	cc->cur_batch = iclamp(units, imax(1, cc->min_batch), imax(1, cc->max_batch));
}
