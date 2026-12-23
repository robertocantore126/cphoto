/* Win32 implementation of plat.h and of the worker pool declared in base.h. */
#define PC_MEM_TAG MEM_MISC
#include "plat.h"
#include "base.h"
#include "trace/trace.h"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <intrin.h>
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

bool cpu_has_avx2(void) {
	if (CPHOTO_SW(CPHOTO_NO_SIMD)) return false;
	static volatile long g_avx2 = -1;
	long v = g_avx2;
	if (v >= 0) return v != 0;
	int info[4] = { 0 };
	__cpuid(info, 0);
	bool ok = false;
	if (info[0] >= 7) {
		__cpuid(info, 1);
		bool osxsave = (info[2] & (1 << 27)) != 0;
		bool avx = (info[2] & (1 << 28)) != 0;
		if (osxsave && avx && ((_xgetbv(0) & 6) == 6)) {
			__cpuidex(info, 7, 0);
			ok = (info[1] & (1 << 5)) != 0;
		}
	}
	InterlockedExchange(&g_avx2, ok ? 1 : 0);
	return ok;
}

uint32_t plat_thread_id(void) { return GetCurrentThreadId(); }

static HANDLE volatile g_heaps[PLAT_HEAPS];
void *plat_heap_alloc(int heap, size_t n, bool zero) {
	if (!g_heaps[heap]) {
		HANDLE h = HeapCreate(0, 0, 0);
		if (!h) return NULL;
		if (InterlockedCompareExchangePointer((PVOID volatile *)&g_heaps[heap], h, NULL)) HeapDestroy(h);
	}
	return HeapAlloc(g_heaps[heap], zero ? HEAP_ZERO_MEMORY : 0, n);
}
void *plat_heap_realloc(int heap, void *p, size_t n) { return HeapReAlloc(g_heaps[heap], 0, p, n); }
void plat_heap_free(int heap, void *p) { HeapFree(g_heaps[heap], 0, p); }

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
		m->page_faults = pmc.PageFaultCount;
	}
}

void plat_fatal(const char *msg) {
	MessageBoxA(NULL, msg, "cphoto", MB_ICONERROR);
	/* Fail fast instead of ExitProcess: Windows Error Reporting then writes a dump
	 * (%LOCALAPPDATA%\CrashDumps) with the stack that hit the fatal error. */
	RaiseFailFastException(NULL, NULL, 0);
	ExitProcess(1);
}

size_t plat_utf16_to_utf8(const wchar_t *s, char *out, size_t cap) {
	int n = WideCharToMultiByte(CP_UTF8, 0, s, -1, out, (int)cap, NULL, NULL);
	if (n <= 0) { if (cap) out[0] = 0; return 0; }
	return (size_t)n - 1;
}

size_t plat_utf8_to_utf16(const char *s, wchar_t *out, size_t cap) {
	if (!out || cap == 0) return 0;
	if (!s) { out[0] = 0; return 0; }
	int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, out, (int)cap);
	if (n <= 0) { out[0] = 0; return 0; }
	return (size_t)(n - 1);
}

/* ---- worker pool: one job at a time, items handed out by an atomic counter ---- */

/* par_init, par_threads, par_worker_index, par_for are implemented in job.c. */

void *plat_alloc_large(size_t bytes) {
	if (bytes == 0) return NULL;
	if (!CPHOTO_SW(CPHOTO_NO_LARGE_PAGES)) {
		SIZE_T lp = GetLargePageMinimum();
		if (lp > 0) {
			size_t sz = (bytes + (size_t)lp - 1u) & ~((size_t)lp - 1u);
			void *p = VirtualAlloc(NULL, sz, MEM_RESERVE | MEM_COMMIT | MEM_LARGE_PAGES, PAGE_READWRITE);
			if (p) return p;
		}
	}
	return pc_alloc(bytes, MEM_TILE);
}

static char g_crash_buf[8192];

static LONG WINAPI crash_exception_filter(EXCEPTION_POINTERS *ep) {
	CreateDirectoryW(L"traces", NULL);
	HANDLE f = CreateFileW(L"traces\\crash.txt", GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
	if (f != INVALID_HANDLE_VALUE) {
		void *frames[32];
		USHORT nf = RtlCaptureStackBackTrace(0, 32, frames, NULL);
		HMODULE mod = GetModuleHandleW(NULL);
		int n = snprintf(g_crash_buf, sizeof g_crash_buf,
			"cphoto unhandled exception\r\ncode=0x%08lX addr=%p thread=%lu base=%p\r\nframes=%u:\r\n",
			ep && ep->ExceptionRecord ? ep->ExceptionRecord->ExceptionCode : 0ul,
			ep && ep->ExceptionRecord ? ep->ExceptionRecord->ExceptionAddress : NULL,
			GetCurrentThreadId(), (void *)mod, (unsigned)nf);
		for (USHORT i = 0; i < nf && n > 0 && (size_t)n < sizeof g_crash_buf - 64; i++) {
			uintptr_t off = mod ? (uintptr_t)frames[i] - (uintptr_t)mod : 0;
			n += snprintf(g_crash_buf + n, sizeof g_crash_buf - (size_t)n,
				"  #%02u %p (base+0x%llX)\r\n", (unsigned)i, frames[i], (unsigned long long)off);
		}
		if (n > 0) { DWORD wr = 0; WriteFile(f, g_crash_buf, (DWORD)n, &wr, NULL); }
		CloseHandle(f);
	}
	return EXCEPTION_CONTINUE_SEARCH;
}

void plat_crash_handler_install(void) {
	SetUnhandledExceptionFilter(crash_exception_filter);
}
