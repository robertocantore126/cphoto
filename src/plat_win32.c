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
	MessageBoxA(NULL, msg, "cphoto", MB_ICONERROR);
	ExitProcess(1);
}

size_t plat_utf16_to_utf8(const wchar_t *s, char *out, size_t cap) {
	int n = WideCharToMultiByte(CP_UTF8, 0, s, -1, out, (int)cap, NULL, NULL);
	if (n <= 0) { if (cap) out[0] = 0; return 0; }
	return (size_t)n - 1;
}

/* ---- worker pool: one job at a time, items handed out by an atomic counter ---- */

/* par_init, par_threads, par_worker_index, par_for are implemented in job.c. */
