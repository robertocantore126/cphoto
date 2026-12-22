/* Non-blocking D3D11 GPU timestamp queries (docs/RULES.md 2.2, Plan 2.1).
 * Brackets upload, compose, and present spans on the GPU command stream using a
 * 4-frame ring of disjoint + timestamp queries; harvests completed frames 2-3 frames
 * later with D3D11_ASYNC_GETDATA_DONOTFLUSH and never waits for the GPU. */
#define PC_MEM_TAG MEM_MISC
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include "plat.h"
#include "base.h"
#include "trace/trace.h"
#include <windows.h>
#include <d3d11.h>
#include <string.h>

#define TIMER_RING 4
#define TIMER_MAX_SPANS 64

typedef struct {
	ID3D11Query *disjoint;
	ID3D11Query *q_begin[TIMER_MAX_SPANS];
	ID3D11Query *q_end[TIMER_MAX_SPANS];
	uint8_t kind[TIMER_MAX_SPANS];
	int nspans;
	bool active;
	bool pending;
} TimerFrame;

static struct {
	void *dev_key; /* ID3D11Device* currently owning the queries */
	ID3D11Device *dev;
	ID3D11DeviceContext *ctx;
	TimerFrame ring[TIMER_RING];
	int cur;
	PlatGpuTiming stats;
	bool ok;
} g_tm;

static void release_ring(void) {
	for (int f = 0; f < TIMER_RING; f++) {
		TimerFrame *tf = &g_tm.ring[f];
		if (tf->disjoint) { ID3D11Query_Release(tf->disjoint); tf->disjoint = NULL; }
		for (int i = 0; i < TIMER_MAX_SPANS; i++) {
			if (tf->q_begin[i]) { ID3D11Query_Release(tf->q_begin[i]); tf->q_begin[i] = NULL; }
			if (tf->q_end[i]) { ID3D11Query_Release(tf->q_end[i]); tf->q_end[i] = NULL; }
		}
		tf->nspans = 0;
		tf->active = false;
		tf->pending = false;
	}
	g_tm.dev_key = NULL;
	g_tm.dev = NULL;
	g_tm.ctx = NULL;
	g_tm.cur = 0;
	g_tm.ok = false;
	memset(&g_tm.stats, 0, sizeof g_tm.stats);
}

static bool ensure_init(PlatGpu *g) {
	void *dv = NULL, *cv = NULL;
	if (!plat_gpu_raw(g, &dv, &cv) || !dv || !cv) return false;
	if (g_tm.dev_key == dv) return g_tm.ok;
	release_ring();
	g_tm.dev_key = dv;
	g_tm.dev = (ID3D11Device *)dv;
	g_tm.ctx = (ID3D11DeviceContext *)cv;
	D3D11_QUERY_DESC dd = { D3D11_QUERY_TIMESTAMP_DISJOINT, 0 };
	D3D11_QUERY_DESC td = { D3D11_QUERY_TIMESTAMP, 0 };
	for (int f = 0; f < TIMER_RING; f++) {
		if (FAILED(ID3D11Device_CreateQuery(g_tm.dev, &dd, &g_tm.ring[f].disjoint))) {
			release_ring();
			g_tm.dev_key = dv;
			return false;
		}
		for (int i = 0; i < TIMER_MAX_SPANS; i++) {
			if (FAILED(ID3D11Device_CreateQuery(g_tm.dev, &td, &g_tm.ring[f].q_begin[i])) ||
				FAILED(ID3D11Device_CreateQuery(g_tm.dev, &td, &g_tm.ring[f].q_end[i]))) {
				release_ring();
				g_tm.dev_key = dv;
				return false;
			}
		}
	}
	g_tm.ok = true;
	return true;
}

/* Caller MUST hold plat_gpu_lock(g). Returns span index >= 0, or -1 if skipped. */
int plat_gpu_timer_begin(PlatGpu *g, int kind) {
	if (!g || kind < 0 || kind >= GPU_TIMER_COUNT || !ensure_init(g)) return -1;
	TimerFrame *tf = &g_tm.ring[g_tm.cur];
	if (tf->pending || tf->nspans >= TIMER_MAX_SPANS) return -1;
	if (!tf->active) {
		ID3D11DeviceContext_Begin(g_tm.ctx, (ID3D11Asynchronous *)tf->disjoint);
		tf->active = true;
	}
	int s = tf->nspans++;
	tf->kind[s] = (uint8_t)kind;
	ID3D11DeviceContext_End(g_tm.ctx, (ID3D11Asynchronous *)tf->q_begin[s]);
	return s;
}

/* Caller MUST hold plat_gpu_lock(g). */
void plat_gpu_timer_end(PlatGpu *g, int span) {
	if (!g || span < 0 || span >= TIMER_MAX_SPANS || !g_tm.ok) return;
	TimerFrame *tf = &g_tm.ring[g_tm.cur];
	if (!tf->active || span >= tf->nspans) return;
	ID3D11DeviceContext_End(g_tm.ctx, (ID3D11Asynchronous *)tf->q_end[span]);
}

static bool try_harvest_frame(TimerFrame *tf) {
	D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj;
	HRESULT hr = ID3D11DeviceContext_GetData(g_tm.ctx, (ID3D11Asynchronous *)tf->disjoint, &dj, sizeof dj, D3D11_ASYNC_GETDATA_DONOTFLUSH);
	if (hr != S_OK) return false;
	if (dj.Disjoint || dj.Frequency == 0) {
		tf->pending = false;
		tf->nspans = 0;
		return true;
	}
	double sum[GPU_TIMER_COUNT] = { 0 };
	uint32_t cnt[GPU_TIMER_COUNT] = { 0 };
	double inv_freq = 1000.0 / (double)dj.Frequency;
	for (int i = 0; i < tf->nspans; i++) {
		UINT64 t0 = 0, t1 = 0;
		if (ID3D11DeviceContext_GetData(g_tm.ctx, (ID3D11Asynchronous *)tf->q_begin[i], &t0, sizeof t0, D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK ||
			ID3D11DeviceContext_GetData(g_tm.ctx, (ID3D11Asynchronous *)tf->q_end[i], &t1, sizeof t1, D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK)
			return false;
		int k = tf->kind[i];
		if (k >= 0 && k < GPU_TIMER_COUNT && t1 >= t0) {
			sum[k] += (double)(t1 - t0) * inv_freq;
			cnt[k]++;
		}
	}
	for (int k = 0; k < GPU_TIMER_COUNT; k++) {
		g_tm.stats.last_ms[k] = sum[k];
		g_tm.stats.last_count[k] = cnt[k];
		g_tm.stats.avg_ms[k] = g_tm.stats.frames == 0 ? sum[k] : g_tm.stats.avg_ms[k] * 0.9 + sum[k] * 0.1;
	}
	g_tm.stats.frames++;
	tf->pending = false;
	tf->nspans = 0;
	return true;
}

/* Caller MUST hold plat_gpu_lock(g). */
void plat_gpu_timer_frame_end_locked(PlatGpu *g) {
	if (!g || !ensure_init(g)) return;
	TimerFrame *tf = &g_tm.ring[g_tm.cur];
	if (tf->active) {
		ID3D11DeviceContext_End(g_tm.ctx, (ID3D11Asynchronous *)tf->disjoint);
		tf->active = false;
		tf->pending = true;
		g_tm.cur = (g_tm.cur + 1) % TIMER_RING;
	}
	/* Harvest oldest pending frames first without blocking. */
	for (int i = 0; i < TIMER_RING; i++) {
		int idx = (g_tm.cur + i) % TIMER_RING;
		if (g_tm.ring[idx].pending) {
			if (!try_harvest_frame(&g_tm.ring[idx])) break;
		}
	}
	trace_gauge(G_GPU_UPLOAD_MS, g_tm.stats.last_ms[GPU_TIMER_UPLOAD]);
	trace_gauge(G_GPU_COMPOSE_MS, g_tm.stats.last_ms[GPU_TIMER_COMPOSE]);
	trace_gauge(G_GPU_PRESENT_MS, g_tm.stats.last_ms[GPU_TIMER_PRESENT]);
	uint64_t used = 0, budget = 0, ded = 0;
	if (plat_gpu_vram_info(g, &used, &budget, &ded)) {
		trace_gauge(G_GPU_VRAM_USED_MB, (double)used / 1048576.0);
		trace_gauge(G_GPU_VRAM_BUDGET_MB, (double)budget / 1048576.0);
	}
}

void plat_gpu_timer_frame_end(PlatGpu *g) {
	if (!g) return;
	plat_gpu_lock(g);
	plat_gpu_timer_frame_end_locked(g);
	plat_gpu_unlock(g);
}

void plat_gpu_timer_stats(PlatGpu *g, PlatGpuTiming *out) {
	if (!out) return;
	memset(out, 0, sizeof *out);
	if (!g || !g_tm.ok) return;
	*out = g_tm.stats;
}

void plat_gpu_timer_shutdown(PlatGpu *g) {
	if (!g) { release_ring(); return; }
	void *dv = NULL, *cv = NULL;
	if (plat_gpu_raw(g, &dv, &cv) && dv == g_tm.dev_key) {
		plat_gpu_lock(g);
		release_ring();
		plat_gpu_unlock(g);
	}
}
