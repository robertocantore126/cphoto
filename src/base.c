#include "base.h"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>

void *xmalloc(size_t n) {
	void *p = malloc(n ? n : 1);
	if (!p) { MessageBoxA(NULL, "Out of memory", "PhotoCraft C", MB_ICONERROR); exit(1); }
	return p;
}
void *xcalloc(size_t n, size_t sz) {
	void *p = calloc(n ? n : 1, sz ? sz : 1);
	if (!p) { MessageBoxA(NULL, "Out of memory", "PhotoCraft C", MB_ICONERROR); exit(1); }
	return p;
}
void *xrealloc(void *p, size_t n) {
	void *q = realloc(p, n ? n : 1);
	if (!q) { MessageBoxA(NULL, "Out of memory", "PhotoCraft C", MB_ICONERROR); exit(1); }
	return q;
}
char *xstrdup(const char *s) {
	size_t n = strlen(s) + 1;
	char *d = xmalloc(n);
	memcpy(d, s, n);
	return d;
}

double now_ms(void) {
	static LARGE_INTEGER freq;
	LARGE_INTEGER t;
	if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
	QueryPerformanceCounter(&t);
	return (double)t.QuadPart * 1000.0 / (double)freq.QuadPart;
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

static void run_items(void) {
	for (;;) {
		LONG i = InterlockedIncrement(&g_next) - 1;
		if (i >= g_n) break;
		g_fn(g_ctx, (int)i);
		if (InterlockedDecrement(&g_left) == 0) SetEvent(g_done);
	}
}

static DWORD WINAPI worker(LPVOID arg) {
	(void)arg;
	for (;;) {
		WaitForSingleObject(g_start, INFINITE);
		run_items();
	}
}

void par_init(void) {
	SYSTEM_INFO si;
	GetSystemInfo(&si);
	g_threads = (int)si.dwNumberOfProcessors;
	if (g_threads < 1) g_threads = 1;
	if (g_threads > 32) g_threads = 32;
	InitializeCriticalSection(&g_job_lock);
	g_start = CreateSemaphoreA(NULL, 0, 1024, NULL);
	g_done = CreateEventA(NULL, FALSE, FALSE, NULL);
	for (int i = 0; i < g_threads - 1; i++) {
		HANDLE h = CreateThread(NULL, 0, worker, NULL, 0, NULL);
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
	MemoryBarrier();
	InterlockedExchange(&g_next, 0);
	ResetEvent(g_done);
	int wake = imin(n, g_threads) - 1;
	if (wake > 0) ReleaseSemaphore(g_start, wake, NULL);
	run_items();
	WaitForSingleObject(g_done, INFINITE);
	LeaveCriticalSection(&g_job_lock);
}
