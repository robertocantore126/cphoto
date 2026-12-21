/* Periodic recovery autosave (Part F item 1): every 10 minutes while modified and no gesture is
 * active, save a document snapshot as .pcc from a worker into %LOCALAPPDATA%\cphoto\recovery. */
#define PC_MEM_TAG MEM_UI
#include "app.h"
#include "io.h"
#include "plat.h"
#include <shlobj.h>
#include <stdio.h>

#define AUTOSAVE_INTERVAL_MS (10ULL * 60ULL * 1000ULL)

typedef struct {
	Document *snap;
	wchar_t path[520];
	uint64_t doc_id;
	uint32_t serial;
} AutosaveJob;

static volatile long g_running;
static uint64_t g_last_doc_id;
static ULONGLONG g_last_ms;
static uint64_t g_saved_doc_id;
static uint32_t g_saved_serial;

static bool recovery_dir(wchar_t *out, size_t cap) {
	wchar_t local[480];
	if (!SUCCEEDED(SHGetFolderPathW(NULL, CSIDL_LOCAL_APPDATA, NULL, 0, local))) return false;
	if (!plat_wfmt(out, cap, L"%s\\cphoto", local)) return false;
	CreateDirectoryW(out, NULL);
	if (!plat_wfmt(out, cap, L"%s\\cphoto\\recovery", local)) return false;
	CreateDirectoryW(out, NULL);
	return plat_dir_exists(out);
}

static void autosave_worker(void *ctx) {
	AutosaveJob *j = (AutosaveJob *)ctx;
	char err[256] = "";
	plat_thread_set_low_priority(true);
	if (io_save(j->snap, j->path, 90, err, sizeof err)) {
		g_saved_doc_id = j->doc_id;
		g_saved_serial = j->serial;
	}
	plat_thread_set_low_priority(false);
	doc_free(j->snap);
	xfree(j);
	plat_barrier();
	plat_xchg(&g_running, 0);
}

static bool gesture_active(App *a) {
	return a->gesture != GESTURE_NONE || a->s.dragging || a->s.poly_active ||
		app_transform_busy(a) || app_transform_active(a) || app_puppet_active(a);
}

void app_autosave_poll(App *a) {
	if (!a || !a->s.doc) { g_last_doc_id = 0; g_last_ms = 0; return; }
	ULONGLONG now = GetTickCount64();
	if (a->s.doc->id != g_last_doc_id || !a->s.modified) {
		g_last_doc_id = a->s.doc->id;
		g_last_ms = now;
		return;
	}
	if (now - g_last_ms < AUTOSAVE_INTERVAL_MS || gesture_active(a)) return;
	g_last_ms = now;
	if (plat_cas(&g_running, 1, 0) != 0) return; /* previous round still running: skip */
	if (a->s.doc->id == g_saved_doc_id && a->s.edit_serial == g_saved_serial) {
		plat_xchg(&g_running, 0);
		return;
	}
	wchar_t dir[480], path[520];
	if (!recovery_dir(dir, sizeof dir / sizeof *dir) ||
		!plat_wfmt(path, sizeof path / sizeof *path, L"%s\\recovery-%u-%llu.pcc",
			dir, (unsigned)plat_process_id(), (unsigned long long)a->s.doc->id)) {
		plat_xchg(&g_running, 0);
		return;
	}
	AutosaveJob *j = xcalloc(1, sizeof *j);
	j->snap = doc_clone(a->s.doc);
	wcsncpy(j->path, path, 519);
	j->doc_id = a->s.doc->id;
	j->serial = a->s.edit_serial;
	if (!plat_thread_start(autosave_worker, j, "autosave")) {
		doc_free(j->snap);
		xfree(j);
		plat_xchg(&g_running, 0);
	}
}
