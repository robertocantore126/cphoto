/* Win32 implementation of plat.h's locks, background threads and scratch file. */
#define PC_MEM_TAG MEM_MISC
#include "plat.h"
#include "base.h"
#include "trace/trace.h"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <corecrt_io.h>
#include <stdio.h>
#include <stdarg.h>
#include <errno.h>

_Static_assert(sizeof(PlatRw) == sizeof(SRWLOCK), "PlatRw must hold an SRWLOCK");

long plat_cas(volatile long *v, long x, long cmp) { return InterlockedCompareExchange(v, x, cmp); }

void plat_rw_shared(PlatRw *l) { AcquireSRWLockShared((PSRWLOCK)l); }
void plat_rw_shared_done(PlatRw *l) { ReleaseSRWLockShared((PSRWLOCK)l); }
void plat_rw_exclusive(PlatRw *l) { AcquireSRWLockExclusive((PSRWLOCK)l); }
bool plat_rw_try_exclusive(PlatRw *l) { return TryAcquireSRWLockExclusive((PSRWLOCK)l) != 0; }
void plat_rw_exclusive_done(PlatRw *l) { ReleaseSRWLockExclusive((PSRWLOCK)l); }

typedef struct { void (*fn)(void *); void *ctx; char name[32]; } ThreadStart;

static DWORD WINAPI thread_main(LPVOID arg) {
	ThreadStart ts = *(ThreadStart *)arg;
	xfree(arg);
	trace_thread_name(ts.name);
	ts.fn(ts.ctx);
	return 0;
}

bool plat_thread_start(void (*fn)(void *), void *ctx, const char *name) {
	ThreadStart *ts = xmalloc(sizeof *ts);
	ts->fn = fn;
	ts->ctx = ctx;
	snprintf(ts->name, sizeof ts->name, "%s", name);
	HANDLE h = CreateThread(NULL, 0, thread_main, ts, 0, NULL);
	if (!h) { xfree(ts); return false; }
	CloseHandle(h);
	return true;
}

void plat_thread_set_background(bool on) {
	SetThreadPriority(GetCurrentThread(), on ? THREAD_MODE_BACKGROUND_BEGIN : THREAD_MODE_BACKGROUND_END);
}

void plat_thread_set_low_priority(bool on) {
	SetThreadPriority(GetCurrentThread(), on ? THREAD_PRIORITY_BELOW_NORMAL : THREAD_PRIORITY_NORMAL);
}

void plat_thread_first(void) { SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL); }

void *plat_event_create(void) { return CreateEventA(NULL, FALSE, FALSE, NULL); }
void plat_event_set(void *ev) { SetEvent((HANDLE)ev); }
void plat_event_wait(void *ev, uint32_t ms) { WaitForSingleObject((HANDLE)ev, ms); }
static HANDLE fine_timer(void) { return CreateWaitableTimerExW(NULL, NULL, 0x2 /* CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, Windows 10 1803 */, TIMER_ALL_ACCESS); }
void plat_event_wait_fine(void *ev, double ms) {
	static HANDLE timer;
	if (!timer) timer = fine_timer();
	LARGE_INTEGER due = { .QuadPart = -(LONGLONG)(ms * 10000.0) };
	HANDLE h[2] = { (HANDLE)ev, timer };
	if (timer && SetWaitableTimer(timer, &due, 0, NULL, NULL, FALSE)) WaitForMultipleObjects(2, h, FALSE, INFINITE);
	else WaitForSingleObject((HANDLE)ev, (DWORD)ms);
}
void plat_event_destroy(void *ev) { if (ev) CloseHandle((HANDLE)ev); }
void plat_sleep(uint32_t ms) { Sleep(ms); }
void plat_sleep_fine(double ms) {
	static __declspec(thread) HANDLE timer; /* the few threads that draw frames; they live as long as the program */
	if (!timer) timer = fine_timer();
	LARGE_INTEGER due = { .QuadPart = -(LONGLONG)(ms * 10000.0) };
	if (timer && SetWaitableTimer(timer, &due, 0, NULL, NULL, FALSE)) WaitForSingleObject(timer, INFINITE);
	else Sleep(1);
}

uint64_t plat_disk_free(const wchar_t *dir) {
	ULARGE_INTEGER avail;
	if (!GetDiskFreeSpaceExW(dir, &avail, NULL, NULL)) return UINT64_MAX;
	return avail.QuadPart;
}

bool plat_dir_exists(const wchar_t *dir) {
	DWORD a = GetFileAttributesW(dir);
	return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

uint64_t plat_physical_memory(void) {
	static volatile LONG64 total; /* asked for on every new tile: 40 us a call added up to seconds */
	if (total) return (uint64_t)total;
	MEMORYSTATUSEX ms = { sizeof ms };
	return GlobalMemoryStatusEx(&ms) ? (uint64_t)(total = (LONG64)ms.ullTotalPhys) : 0;
}

uint64_t plat_available_memory(void) {
	MEMORYSTATUSEX ms = { sizeof ms };
	return GlobalMemoryStatusEx(&ms) ? ms.ullAvailPhys : 0;
}

/* ---- scratch file ---- */

#define READERS 16

struct PlatFile {
	HANDLE main;
	HANDLE readers[READERS];  /* ReOpenFile handles, opened on first use */
	volatile long busy[READERS];
	PlatRw open_lock;
};

static void last_error(char *msg, size_t cap, const char *what) {
	if (cap) snprintf(msg, cap, "%s (Win32 error %lu)", what, (unsigned long)GetLastError());
}

PlatFile *plat_scratch_create(const wchar_t *dir, char *msg, size_t cap) {
	wchar_t path[MAX_PATH + 64];
	_snwprintf(path, MAX_PATH + 63, L"%s\\cphoto-scratch-%lu-%llu.tmp", dir, (unsigned long)GetCurrentProcessId(), (unsigned long long)plat_ticks());
	path[MAX_PATH + 63] = 0;
	/* Delete-on-close: the space comes back when the process ends, even on a crash.
	 * Disallow external writers (no FILE_SHARE_WRITE on main). */
	HANDLE h = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL,
		CREATE_NEW, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, NULL);
	if (h == INVALID_HANDLE_VALUE) { last_error(msg, cap, "could not create the scratch file"); return NULL; }
	PlatFile *f = xcalloc(1, sizeof *f);
	f->main = h;
	return f;
}

void plat_file_close(PlatFile *f) {
	if (!f) return;
	for (int i = 0; i < READERS; i++) if (f->readers[i]) CloseHandle(f->readers[i]);
	CloseHandle(f->main);
	xfree(f);
}

static bool io_at(HANDLE h, uint64_t off, void *p, size_t n, bool write) {
	uint8_t *b = p;
	while (n) {
		DWORD chunk = n > (1u << 30) ? (1u << 30) : (DWORD)n, done = 0;
		OVERLAPPED ov = { 0 };
		ov.Offset = (DWORD)off;
		ov.OffsetHigh = (DWORD)(off >> 32);
		BOOL ok = write ? WriteFile(h, b, chunk, &done, &ov) : ReadFile(h, b, chunk, &done, &ov);
		if (!ok || done == 0) return false;
		b += done;
		off += done;
		n -= done;
	}
	return true;
}

bool plat_file_write_at(PlatFile *f, uint64_t off, const void *p, size_t n, char *msg, size_t cap) {
	if (io_at(f->main, off, (void *)p, n, true)) return true;
	last_error(msg, cap, "scratch write failed");
	return false;
}

/* Take a free reader handle (opening it on first use); falls back to waiting on one. */
static int take_reader(PlatFile *f) {
	int start = (int)(plat_thread_id() % READERS);
	for (int k = 0; k < READERS; k++) {
		int i = (start + k) % READERS;
		if (plat_cas(&f->busy[i], 1, 0) != 0) continue;
		if (!f->readers[i]) {
			HANDLE h = ReOpenFile(f->main, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, 0);
			if (h == INVALID_HANDLE_VALUE) { plat_xchg(&f->busy[i], 0); return -1; }
			f->readers[i] = h;
		}
		return i;
	}
	return -1;
}

bool plat_file_read_at(PlatFile *f, uint64_t off, void *p, size_t n, char *msg, size_t cap) {
	int i = take_reader(f);
	bool ok;
	if (i < 0) {
		ok = io_at(f->main, off, p, n, false); /* every reader busy: the main handle still works */
	} else {
		ok = io_at(f->readers[i], off, p, n, false);
		plat_xchg(&f->busy[i], 0);
	}
	if (!ok) last_error(msg, cap, "scratch read failed");
	return ok;
}

bool plat_file_truncate(PlatFile *f, uint64_t size) {
	FILE_END_OF_FILE_INFO eof;
	eof.EndOfFile.QuadPart = (LONGLONG)size;
	return SetFileInformationByHandle(f->main, FileEndOfFileInfo, &eof, sizeof eof) != 0;
}

static volatile LONG g_atomic_seq = 0;

bool plat_atomic_temp_path(const wchar_t *dest, wchar_t *tmp, size_t cap) {
	if (!dest || !dest[0] || !tmp || cap == 0) return false;
	LONG seq = InterlockedIncrement(&g_atomic_seq);
	int n = _snwprintf(tmp, cap, L"%s.tmp.%lu.%ld", dest, (unsigned long)GetCurrentProcessId(), (long)seq);
	if (n < 0 || (size_t)n >= cap) {
		tmp[0] = 0;
		return false;
	}
	return true;
}

/* Replaces dest while it is open for reading with delete sharing (an unloaded layer's handle, which
 * goes on reading the old file). MoveFileEx refuses that; NTFS can do it. */
static bool replace_open_file(const wchar_t *tmp, const wchar_t *dest) {
	wchar_t full[1024];
	DWORD n = GetFullPathNameW(dest, 1024, full, NULL);
	if (n == 0 || n >= 1024) return false;
	HANDLE h = CreateFileW(tmp, DELETE | SYNCHRONIZE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
		NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
	if (h == INVALID_HANDLE_VALUE) return false;
	size_t bytes = sizeof(FILE_RENAME_INFO) + (size_t)n * sizeof(wchar_t);
	FILE_RENAME_INFO *ri = xcalloc(1, bytes);
	ri->Flags = 0x1 | 0x2; /* FILE_RENAME_FLAG_REPLACE_IF_EXISTS | FILE_RENAME_FLAG_POSIX_SEMANTICS */
	ri->FileNameLength = n * (DWORD)sizeof(wchar_t);
	memcpy(ri->FileName, full, (size_t)n * sizeof(wchar_t));
	bool ok = SetFileInformationByHandle(h, FileRenameInfoEx, ri, (DWORD)bytes) != 0;
	xfree(ri);
	CloseHandle(h);
	return ok;
}

bool plat_atomic_replace(const wchar_t *tmp, const wchar_t *dest) {
	if (!tmp || !dest) return false;
	if (MoveFileExW(tmp, dest, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
	DWORD gle = GetLastError();
	if ((gle == ERROR_ACCESS_DENIED || gle == ERROR_SHARING_VIOLATION) && replace_open_file(tmp, dest)) return true;
	DeleteFileW(tmp);
	if (gle == ERROR_DISK_FULL || gle == ERROR_HANDLE_DISK_FULL) errno = ENOSPC;
	else if (gle == ERROR_ACCESS_DENIED || gle == ERROR_SHARING_VIOLATION) errno = EACCES;
	else if (gle == ERROR_WRITE_PROTECT) errno = EROFS;
	else if (gle == ERROR_PATH_NOT_FOUND || gle == ERROR_FILE_NOT_FOUND) errno = ENOENT;
	return false;
}

bool plat_file_exists(const wchar_t *path) {
	if (!path || !path[0]) return false;
	DWORD a = GetFileAttributesW(path);
	return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

uint64_t plat_file_mtime(const wchar_t *path) {
	if (!path || !path[0]) return 0;
	WIN32_FILE_ATTRIBUTE_DATA fad;
	if (!GetFileAttributesExW(path, GetFileExInfoStandard, &fad)) return 0;
	ULARGE_INTEGER u;
	u.HighPart = fad.ftLastWriteTime.dwHighDateTime;
	u.LowPart = fad.ftLastWriteTime.dwLowDateTime;
	return (uint64_t)u.QuadPart;
}

void plat_file_delete(const wchar_t *path) {
	if (path && path[0]) DeleteFileW(path);
}

bool plat_temp_dir(const wchar_t *sub, wchar_t *out, size_t cap) {
	wchar_t dir[MAX_PATH];
	DWORD n = GetTempPathW(MAX_PATH, dir);
	if (n == 0 || n >= MAX_PATH) return false;
	int w = _snwprintf(out, cap, L"%s%s", dir, sub ? sub : L"");
	if (w <= 0 || (size_t)w >= cap) return false;
	CreateDirectoryW(out, NULL);
	return plat_dir_exists(out);
}

uint32_t plat_process_id(void) { return (uint32_t)GetCurrentProcessId(); }

static volatile int64_t g_rand_seq;
uint64_t plat_random64(void) {
	FILETIME ft;
	GetSystemTimeAsFileTime(&ft);
	uint64_t x = ((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
	x ^= plat_ticks() ^ ((uint64_t)GetCurrentProcessId() << 32) ^ (uint64_t)GetCurrentThreadId();
	x ^= (uint64_t)plat_add64(&g_rand_seq, 0x9E3779B97F4A7C15ULL);
	x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
	x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;
	return x ^ (x >> 31);
}

void plat_temp_cleanup_old(const wchar_t *sub, uint32_t max_age_days) {
	wchar_t dir[MAX_PATH + 64], pat[MAX_PATH + 80], full[MAX_PATH + 128];
	if (!plat_temp_dir(sub, dir, MAX_PATH + 64)) return;
	int n = _snwprintf(pat, sizeof pat / sizeof *pat, L"%s\\*", dir);
	if (n <= 0 || (size_t)n >= sizeof pat / sizeof *pat) return;
	FILETIME now_ft;
	GetSystemTimeAsFileTime(&now_ft);
	ULARGE_INTEGER now_u = { .LowPart = now_ft.dwLowDateTime, .HighPart = now_ft.dwHighDateTime };
	uint64_t max_age = (uint64_t)max_age_days * 86400ULL * 10000000ULL;
	WIN32_FIND_DATAW fd;
	HANDLE h = FindFirstFileW(pat, &fd);
	if (h == INVALID_HANDLE_VALUE) return;
	do {
		if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
		ULARGE_INTEGER fu = { .LowPart = fd.ftLastWriteTime.dwLowDateTime, .HighPart = fd.ftLastWriteTime.dwHighDateTime };
		if (now_u.QuadPart > fu.QuadPart && now_u.QuadPart - fu.QuadPart > max_age) {
			int w = _snwprintf(full, sizeof full / sizeof *full, L"%s\\%s", dir, fd.cFileName);
			if (w > 0 && (size_t)w < sizeof full / sizeof *full) DeleteFileW(full);
		}
	} while (FindNextFileW(h, &fd));
	FindClose(h);
}

bool plat_atomic_commit_file(FILE *f, const wchar_t *tmp, const wchar_t *dest) {
	if (!f) { plat_file_delete(tmp); return false; }
	bool ok = fflush(f) == 0;
	if (ok) {
		int fd = _fileno(f);
		if (fd >= 0) {
			HANDLE h = (HANDLE)_get_osfhandle(fd);
			if (h != INVALID_HANDLE_VALUE && !FlushFileBuffers(h) && GetLastError() != ERROR_INVALID_FUNCTION) ok = false;
		}
	}
	if (fclose(f) != 0) ok = false;
	if (!ok) {
		int e = errno;
		plat_file_delete(tmp);
		errno = e;
		return false;
	}
	return plat_atomic_replace(tmp, dest);
}

void plat_atomic_abort_file(FILE *f, const wchar_t *tmp) {
	if (f) fclose(f);
	plat_file_delete(tmp);
}

struct PlatMmap {
	HANDLE file;
	HANDLE map;
	const uint8_t *view;
	uint64_t size;
};

PlatMmap *plat_mmap_open(const wchar_t *path) {
	if (!path) return NULL;
	HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
	if (f == INVALID_HANDLE_VALUE) return NULL;
	LARGE_INTEGER sz;
	if (!GetFileSizeEx(f, &sz) || sz.QuadPart <= 0) {
		CloseHandle(f);
		return NULL;
	}
	HANDLE m = CreateFileMappingW(f, NULL, PAGE_READONLY, 0, 0, NULL);
	if (!m) {
		CloseHandle(f);
		return NULL;
	}
	const void *v = MapViewOfFile(m, FILE_MAP_READ, 0, 0, 0);
	if (!v) {
		CloseHandle(m);
		CloseHandle(f);
		return NULL;
	}
	PlatMmap *mm = xcalloc(1, sizeof *mm);
	mm->file = f;
	mm->map = m;
	mm->view = (const uint8_t *)v;
	mm->size = (uint64_t)sz.QuadPart;
	return mm;
}

const uint8_t *plat_mmap_data(const PlatMmap *m, uint64_t *size_out) {
	if (!m) {
		if (size_out) *size_out = 0;
		return NULL;
	}
	if (size_out) *size_out = m->size;
	return m->view;
}

bool plat_wfmt(wchar_t *out, size_t cap, const wchar_t *fmt, ...) {
	if (!out || cap == 0) return false;
	va_list ap;
	va_start(ap, fmt);
	int n = _vsnwprintf(out, cap, fmt, ap);
	va_end(ap);
	out[cap - 1] = 0;
	return n >= 0 && (size_t)n < cap;
}

void plat_mmap_close(PlatMmap *m) {
	if (!m) return;
	if (m->view) UnmapViewOfFile(m->view);
	if (m->map) CloseHandle(m->map);
	if (m->file && m->file != INVALID_HANDLE_VALUE) CloseHandle(m->file);
	xfree(m);
}

struct PlatRoFile { HANDLE h; };

PlatRoFile *plat_ro_open(const wchar_t *path) {
	if (!path || !path[0]) return NULL;
	HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
		NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
	if (h == INVALID_HANDLE_VALUE) return NULL;
	PlatRoFile *f = xmalloc(sizeof *f);
	f->h = h;
	return f;
}

bool plat_ro_read_at(PlatRoFile *f, uint64_t off, void *p, size_t n) {
	return f && f->h != INVALID_HANDLE_VALUE && io_at(f->h, off, p, n, false);
}

void plat_ro_close(PlatRoFile *f) {
	if (!f) return;
	if (f->h != INVALID_HANDLE_VALUE) CloseHandle(f->h);
	xfree(f);
}
