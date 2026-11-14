/* Win32 implementation of plat.h and of the worker pool declared in base.h. */
#define PC_MEM_TAG MEM_MISC
#include "plat.h"
#include "base.h"
#include "trace/trace.h"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <psapi.h>
#include <stdio.h>

uint64_t plat_ticks(void) {
	LARGE_INTEGER t;
	QueryPerformanceCounter(&t);
	return (uint64_t)t.QuadPart;
}

uint64_t plat_tick_freq(void) {
	static LARGE_INTEGER f;
	if (!f.QuadPart) QueryPerformanceFrequency(&f);
	return (uint64_t)f.QuadPart;
}

double now_ms(void) { return (double)plat_ticks() * 1000.0 / (double)plat_tick_freq(); }

uint32_t plat_thread_id(void) { return GetCurrentThreadId(); }

int plat_cpu_count(void) {
	SYSTEM_INFO si;
	GetSystemInfo(&si);
	return (int)si.dwNumberOfProcessors;
}

long plat_inc(volatile long *v) { return InterlockedIncrement(v); }
long plat_dec(volatile long *v) { return InterlockedDecrement(v); }
long plat_xchg(volatile long *v, long x) { return InterlockedExchange(v, x); }
int64_t plat_add64(volatile int64_t *v, int64_t x) { return InterlockedAdd64((volatile LONG64 *)v, x); }
void plat_max64(volatile int64_t *v, int64_t x) {
	int64_t cur = *v;
	while (x > cur) {
		int64_t seen = InterlockedCompareExchange64((volatile LONG64 *)v, x, cur);
		if (seen == cur) break;
		cur = seen;
	}
}
void plat_barrier(void) { MemoryBarrier(); }

void plat_process_memory(PlatMemory *m) {
	PROCESS_MEMORY_COUNTERS_EX pmc = { sizeof pmc };
	memset(m, 0, sizeof *m);
	if (K32GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)&pmc, sizeof pmc)) {
		m->private_bytes = pmc.PrivateUsage;
		m->peak_private_bytes = pmc.PeakPagefileUsage;
		m->working_set = pmc.WorkingSetSize;
		m->peak_working_set = pmc.PeakWorkingSetSize;
	}
}

void plat_fatal(const char *msg) {
	MessageBoxA(NULL, msg, "PhotoCraft C", MB_ICONERROR);
	ExitProcess(1);
}

size_t plat_utf16_to_utf8(const wchar_t *s, char *out, size_t cap) {
	int n = WideCharToMultiByte(CP_UTF8, 0, s, -1, out, (int)cap, NULL, NULL);
	if (n <= 0) { if (cap) out[0] = 0; return 0; }
	return (size_t)n - 1;
}

/* ---- worker pool: one job at a time, items handed out by an atomic counter ---- */

static int g_threads = 1;
static HANDLE g_start;      /* semaphore: one release per worker per job */
static HANDLE g_done;       /* event: set when the last item finishes */
static volatile LONG g_next, g_left;
static int g_n;
static ParFn g_fn;
static void *g_ctx;
static CRITICAL_SECTION g_job_lock;
static __declspec(thread) int t_worker_index; /* 0 = the thread that called par_for */

int par_worker_index(void) { return t_worker_index; }

static void run_items(void) {
	for (;;) {
		LONG i = InterlockedIncrement(&g_next) - 1;
		if (i >= g_n) break;
		g_fn(g_ctx, (int)i);
		if (InterlockedDecrement(&g_left) == 0) SetEvent(g_done);
	}
}

static DWORD WINAPI worker(LPVOID arg) {
	t_worker_index = (int)(intptr_t)arg;
	char name[32];
	snprintf(name, sizeof name, "worker %d", t_worker_index);
	trace_thread_name(name);
	for (;;) {
		WaitForSingleObject(g_start, INFINITE);
		run_items();
	}
}

void par_init(void) {
	g_threads = plat_cpu_count();
	if (g_threads < 1) g_threads = 1;
	if (g_threads > PAR_MAX_THREADS) g_threads = PAR_MAX_THREADS;
	InitializeCriticalSection(&g_job_lock);
	g_start = CreateSemaphoreA(NULL, 0, 1024, NULL);
	g_done = CreateEventA(NULL, FALSE, FALSE, NULL);
	for (int i = 1; i < g_threads; i++) {
		HANDLE h = CreateThread(NULL, 0, worker, (LPVOID)(intptr_t)i, 0, NULL);
		if (h) CloseHandle(h);
	}
}

int par_threads(void) { return g_threads; }

void par_for(int n, ParFn fn, void *ctx) {
	if (n <= 0) return;
	if (n == 1 || g_threads <= 1) {
		for (int i = 0; i < n; i++) fn(ctx, i);
		return;
	}
	EnterCriticalSection(&g_job_lock);
	/* A worker woken for an earlier job may still be about to take an item: park the counter
	 * out of range while the job fields change, then open it. */
	InterlockedExchange(&g_next, 0x40000000);
	g_fn = fn;
	g_ctx = ctx;
	g_n = n;
	g_left = n;
	/* Reset before opening: once g_next is 0 a straggler may finish the whole job and set the
	 * event, and a reset after that would erase the signal and leave us waiting forever. */
	ResetEvent(g_done);
	MemoryBarrier();
	InterlockedExchange(&g_next, 0);
	int wake = imin(n, g_threads) - 1;
	if (wake > 0) ReleaseSemaphore(g_start, wake, NULL);
	run_items();
	WaitForSingleObject(g_done, INFINITE);
	LeaveCriticalSection(&g_job_lock);
}
