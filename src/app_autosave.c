/* Autosave for recovery. While the document has unsaved changes, a worker saves a snapshot of it
 * every 10 minutes (Preferences > General) as %LOCALAPPDATA%\cphoto\recovery\recovery.pcc.
 *
 * There is only one recovery file: the newest autosave replaces the one before, whichever window it
 * came from. recovery.txt beside it says which process wrote it. The file goes away when its document
 * is saved, closed or discarded; if its process ended without doing that, the next start offers it. */
#define PC_MEM_TAG MEM_UI
#include "gui_dialog.h"
#include "io.h"
#include "plat.h"
#include <shellapi.h>
#include <shlobj.h>
#include <stdio.h>
#include <string.h>

#define LOCK_WAIT_MS 5000 /* the worker and the start; the UI thread waits UI_WAIT_MS and tries again */
#define UI_WAIT_MS 50
#define EXIT_WAIT_MS 3000

typedef struct {
	uint32_t pid;
	uint64_t start, mtime; /* the process start time (a pid is reused); the .pcc this text belongs to */
	char name[260];
	wchar_t path[520];
} RecoveryInfo;

typedef struct {
	Document *snap;
	uint32_t serial;
} AutosaveJob;

/* have and serial are written with the recovery lock held */
static volatile long g_running, g_have, g_discard, g_failed;
static uint64_t g_doc_id;           /* the document the file (or the running save) belongs to; UI thread */
static volatile uint32_t g_serial;  /* the edit the file holds */
static char g_err[256];
static uint64_t g_clock_doc;
static ULONGLONG g_clock_ms;
static RecoveryInfo g_offer;

/* ---- the file and its owner ---- */

static bool recovery_file(const wchar_t *leaf, wchar_t *out, size_t cap) {
	wchar_t local[MAX_PATH];
	if (!SUCCEEDED(SHGetFolderPathW(NULL, CSIDL_LOCAL_APPDATA, NULL, 0, local))) return false;
	if (!plat_wfmt(out, cap, L"%s\\cphoto", local)) return false;
	CreateDirectoryW(out, NULL);
	if (!plat_wfmt(out, cap, L"%s\\cphoto\\recovery", local)) return false;
	CreateDirectoryW(out, NULL);
	return plat_dir_exists(out) && plat_wfmt(out, cap, L"%s\\cphoto\\recovery\\%s", local, leaf);
}

/* One lock for the threads and the windows (each window is a process). */
static HANDLE recovery_lock(DWORD wait_ms) {
	HANDLE m = CreateMutexW(NULL, FALSE, L"Local\\cphoto-recovery");
	if (!m) return NULL;
	DWORD r = WaitForSingleObject(m, wait_ms);
	if (r == WAIT_OBJECT_0 || r == WAIT_ABANDONED) return m;
	CloseHandle(m);
	return NULL;
}

static void recovery_unlock(HANDLE m) {
	ReleaseMutex(m);
	CloseHandle(m);
}

static uint64_t process_start(HANDLE p) {
	FILETIME c, e, k, u;
	if (!GetProcessTimes(p, &c, &e, &k, &u)) return 0;
	return ((uint64_t)c.dwHighDateTime << 32) | c.dwLowDateTime;
}

static bool owner_is_me(const RecoveryInfo *i) {
	return i->pid == plat_process_id() && i->start == process_start(GetCurrentProcess());
}

static bool owner_runs(const RecoveryInfo *i) {
	HANDLE p = i->pid ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, i->pid) : NULL;
	if (!p) return false;
	bool runs = WaitForSingleObject(p, 0) == WAIT_TIMEOUT && process_start(p) == i->start;
	CloseHandle(p);
	return runs;
}

static void info_read(RecoveryInfo *i) {
	memset(i, 0, sizeof *i);
	wchar_t p[520];
	FILE *f = recovery_file(L"recovery.txt", p, 520) ? _wfopen(p, L"rb") : NULL;
	if (!f) return;
	char line[1700];
	while (fgets(line, sizeof line, f)) {
		line[strcspn(line, "\r\n")] = 0;
		unsigned long long v = 0;
		if (sscanf(line, "pid=%llu", &v) == 1) i->pid = (uint32_t)v;
		else if (sscanf(line, "start=%llu", &v) == 1) i->start = v;
		else if (sscanf(line, "mtime=%llu", &v) == 1) i->mtime = v;
		else if (!strncmp(line, "name=", 5)) snprintf(i->name, sizeof i->name, "%s", line + 5);
		else if (!strncmp(line, "path=", 5)) plat_utf8_to_utf16(line + 5, i->path, 520);
	}
	fclose(f);
}

static bool info_write(const char *name, const wchar_t *path, uint64_t mtime) {
	wchar_t p[520], tmp[600];
	char u8[1600] = "";
	if (!recovery_file(L"recovery.txt", p, 520) || !plat_atomic_temp_path(p, tmp, 600)) return false;
	if (path[0]) plat_utf16_to_utf8(path, u8, sizeof u8);
	FILE *f = _wfopen(tmp, L"wb");
	if (!f) return false;
	bool ok = fprintf(f, "pid=%u\nstart=%llu\nmtime=%llu\nname=%s\npath=%s\n", (unsigned)plat_process_id(),
		(unsigned long long)process_start(GetCurrentProcess()), (unsigned long long)mtime, name, u8) > 0;
	if (ok) return plat_atomic_commit_file(f, tmp, p);
	plat_atomic_abort_file(f, tmp);
	return false;
}

static void files_delete(void) {
	wchar_t p[520];
	if (recovery_file(L"recovery.pcc", p, 520)) plat_file_delete(p);
	if (recovery_file(L"recovery.txt", p, 520)) plat_file_delete(p);
}

/* ---- saving ---- */

/* The snapshot gets what File > Save does to the open document: hidden Smart Objects brought up to
 * date and kept Move offsets written into the pixels (a .pcc has no field for them). One hidden
 * layer is read at a time, so an edit that needs one never waits for all of them. */
static bool save_snapshot(Document *d, const wchar_t *path, char *err, size_t cap) {
	for (int i = 0; i < d->nlayers; i++) layer_ensure_loaded(d->layers[i]);
	for (int i = 0; i < d->nlayers; i++)
		if (d->layers[i]->smart_dirty) smart_rebuild_layer_force(d, doc_layer_mut(d, i));
	engine_bake_all_offsets(d);
	return io_save(d, path, 90, err, cap);
}

static bool commit_snapshot(const AutosaveJob *j, const wchar_t *fresh, char *err, size_t cap) {
	wchar_t dest[520];
	HANDLE m = recovery_lock(LOCK_WAIT_MS);
	if (!m) { snprintf(err, cap, "the recovery file is in use"); plat_file_delete(fresh); return false; }
	bool ok = true;
	if (g_discard) plat_file_delete(fresh); /* saved or closed meanwhile */
	else {
		ok = recovery_file(L"recovery.pcc", dest, 520) && plat_atomic_replace(fresh, dest) &&
			info_write(j->snap->name, j->snap->path, plat_file_mtime(dest));
		if (ok) { g_serial = j->serial; plat_xchg(&g_have, 1); }
		else snprintf(err, cap, "the recovery file could not be replaced");
	}
	recovery_unlock(m);
	return ok;
}

static void autosave_worker(void *ctx) {
	AutosaveJob *j = (AutosaveJob *)ctx;
	char err[256] = "";
	wchar_t leaf[64], fresh[520];
	par_adopt_thread(PAR_OWN_AUTOSAVE);
	plat_thread_set_low_priority(true);
	bool ok = plat_wfmt(leaf, 64, L"recovery-new-%u.pcc", (unsigned)plat_process_id()) && recovery_file(leaf, fresh, 520);
	if (!ok) snprintf(err, sizeof err, "the recovery folder could not be created");
	if (ok) ok = save_snapshot(j->snap, fresh, err, sizeof err) && commit_snapshot(j, fresh, err, sizeof err);
	if (!ok) {
		snprintf(g_err, sizeof g_err, "%s", err);
		plat_barrier();
		plat_xchg(&g_failed, 1);
	}
	plat_thread_set_low_priority(false);
	doc_free(j->snap);
	xfree(j);
	plat_barrier();
	plat_xchg(&g_running, 0);
}

static bool busy(App *a) {
	if (a->gesture != GESTURE_NONE || a->dialog || a->s.dragging || a->s.poly_active ||
		app_transform_busy(a) || app_transform_active(a) || app_puppet_active(a)) return true;
	for (int i = 0; i < a->s.doc->nlayers; i++)
		if (a->s.doc->layers[i]->xf.active) return true; /* its pixels are still to be baked */
	return false;
}

static bool file_is_current(App *a) {
	if (!g_have || g_doc_id != a->s.doc->id || g_serial != a->s.edit_serial) return false;
	RecoveryInfo i;
	info_read(&i);
	return owner_is_me(&i); /* another window may have replaced it */
}

/* Called by a timer. The 10 minutes count from the first unsaved change. */
void app_autosave_poll(App *a) {
	app_autosave_frame(a);
	if (g_failed) {
		plat_xchg(&g_failed, 0);
		snprintf(a->s.status, sizeof a->s.status, "Autosave failed: %s", g_err);
		a->dirty_chrome = true;
		InvalidateRect(a->hwnd, NULL, FALSE);
	}
	ULONGLONG now = GetTickCount64(), every = (ULONGLONG)app_prefs_autosave_minutes() * 60000ULL;
	if (!a->s.doc || !a->s.modified || !every || a->s.doc->id != g_clock_doc) {
		g_clock_doc = a->s.doc && a->s.modified && every ? a->s.doc->id : 0;
		g_clock_ms = now;
		return;
	}
	if (now - g_clock_ms < every || busy(a) || g_running) return;
	g_clock_ms = now;
	if (file_is_current(a)) return;
	AutosaveJob *j = xcalloc(1, sizeof *j);
	j->snap = doc_clone(a->s.doc);
	j->serial = a->s.edit_serial;
	g_doc_id = a->s.doc->id;
	plat_xchg(&g_discard, 0);
	plat_xchg(&g_running, 1);
	if (plat_thread_start(autosave_worker, j, "autosave")) return;
	doc_free(j->snap);
	xfree(j);
	plat_xchg(&g_running, 0);
	snprintf(a->s.status, sizeof a->s.status, "Autosave failed: no thread could be started");
}

/* Saved, closed, discarded or turned off: the file, and a save still running, are not wanted. */
static void drop_file(DWORD wait_ms) {
	if (!g_have && (!g_running || g_discard)) return;
	plat_xchg(&g_discard, 1);
	HANDLE m = recovery_lock(wait_ms);
	if (!m) { plat_xchg(&g_discard, 0); return; } /* tried again on the next frame or poll */
	RecoveryInfo i;
	info_read(&i);
	if (g_have && owner_is_me(&i)) files_delete();
	plat_xchg(&g_have, 0);
	recovery_unlock(m);
}

/* Called after every frame; does nothing while there is no file and no save running. */
void app_autosave_frame(App *a) {
	bool wanted = a->s.doc && a->s.modified && a->s.doc->id == g_doc_id && app_prefs_autosave_minutes() > 0;
	if (!wanted) drop_file(UI_WAIT_MS);
}

/* A normal exit. A save still running is given up; what it leaves is removed at the next start. */
void app_autosave_shutdown(void) {
	drop_file(LOCK_WAIT_MS);
	for (ULONGLONG t0 = GetTickCount64(); g_running && GetTickCount64() - t0 < EXIT_WAIT_MS; ) plat_sleep(10);
}

/* ---- the offer at start ---- */

/* Half-written saves left by processes that have ended. */
static void sweep_partial(void) {
	wchar_t pat[520], p[520];
	WIN32_FIND_DATAW fd;
	if (!recovery_file(L"recovery-new-*", pat, 520)) return;
	HANDLE h = FindFirstFileW(pat, &fd);
	if (h == INVALID_HANDLE_VALUE) return;
	do {
		unsigned pid = 0;
		if (swscanf(fd.cFileName, L"recovery-new-%u", &pid) != 1) continue;
		HANDLE owner = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
		if (owner) { CloseHandle(owner); continue; }
		if (recovery_file(fd.cFileName, p, 520)) plat_file_delete(p);
	} while (FindNextFileW(h, &fd));
	FindClose(h);
}

static bool find_abandoned(RecoveryInfo *i) {
	wchar_t p[520];
	if (!recovery_file(L"recovery.pcc", p, 520) || !plat_file_exists(p)) return false;
	info_read(i);
	if (owner_runs(i)) return false;
	uint64_t mt = plat_file_mtime(p);
	if (i->mtime != mt) { i->name[0] = 0; i->path[0] = 0; i->mtime = mt; } /* the crash came between the two files */
	return true;
}

static Document *open_recovery(RecoveryInfo *i, char *err, size_t cap) {
	wchar_t p[520];
	if (!find_abandoned(i) || !recovery_file(L"recovery.pcc", p, 520)) { snprintf(err, cap, "It is no longer there."); return NULL; }
	Document *d = io_open(p, err, cap);
	if (!d) return NULL;
	doc_detach_lazy(d); /* the next autosave replaces the file: nothing may still read from it */
	for (int k = 0; k < d->nlayers; k++) {
		if (!d->layers[k]->lazy) continue;
		snprintf(err, cap, "Layer \"%s\" could not be read.", d->layers[k]->name);
		doc_free(d);
		return NULL;
	}
	return d;
}

static void recover_here(App *a) {
	char err[256] = "It is in use by another window.", base[200];
	RecoveryInfo i;
	HANDLE m = recovery_lock(LOCK_WAIT_MS);
	Document *d = m ? open_recovery(&i, err, sizeof err) : NULL;
	if (d) {
		snprintf(base, sizeof base, "%s", i.name[0] ? i.name : "Untitled");
		char *dot = strrchr(base, '.');
		if (dot && dot != base) *dot = 0;
		snprintf(d->name, sizeof d->name, "%s (Recovered)", base);
		d->path[0] = 0; /* Save asks for a name: the original is never replaced unasked */
		session_set_document(&a->s, d, "Recover");
		a->s.modified = true;
		a->s.saved_pos = -1;
		app_after_document(a);
		/* the file stays, now as this window's autosave, until the document is saved or closed */
		if (info_write(i.name, i.path, i.mtime)) {
			g_doc_id = a->s.doc->id;
			g_serial = a->s.edit_serial;
			plat_xchg(&g_have, 1);
		}
		snprintf(a->s.status, sizeof a->s.status, "Recovered %s: save it to keep it", base);
	} else app_post_toast(a, "Could not recover the document", err, true);
	if (m) recovery_unlock(m);
}

static void recover_in_new_window(App *a) {
	wchar_t exe[MAX_PATH], cmd[MAX_PATH + 32];
	STARTUPINFOW si = { sizeof si };
	PROCESS_INFORMATION pi;
	GetModuleFileNameW(NULL, exe, MAX_PATH);
	if (!plat_wfmt(cmd, MAX_PATH + 32, L"\"%s\" --recover", exe) || !CreateProcessW(exe, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
		app_post_toast(a, "Could not recover the document", "A new window could not be opened.", true);
		return;
	}
	CloseHandle(pi.hThread);
	CloseHandle(pi.hProcess);
}

void app_autosave_offer(App *a) {
	bool now = false;
	int argc = 0;
	wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
	for (int i = 1; argv && i < argc; i++) if (!wcscmp(argv[i], L"--recover")) now = true;
	if (argv) LocalFree(argv);
	sweep_partial();
	if (now) { recover_here(a); return; }
	HANDLE m = recovery_lock(LOCK_WAIT_MS);
	if (!m) return;
	if (find_abandoned(&g_offer)) { a->dialog = DLG_RECOVER; a->ui.focus = 0; }
	recovery_unlock(m);
}

void gui_dlg_recover(App *a) {
	Ui *u = &a->ui;
	int w = S(u, 520), h = S(u, 200), y = 0, pad = S(u, 18), bh = S(u, 30), bw = S(u, 110);
	Rect c = gui_dialog_begin(a, "Recover Document", w, h, &y);
	char line[1700], when[64] = "", orig[1600] = "never saved";
	FILETIME ft = { (DWORD)g_offer.mtime, (DWORD)(g_offer.mtime >> 32) }, lt;
	SYSTEMTIME st;
	if (FileTimeToLocalFileTime(&ft, &lt) && FileTimeToSystemTime(&lt, &st))
		snprintf(when, sizeof when, "%04d-%02d-%02d %02d:%02d", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute);
	if (g_offer.path[0]) plat_utf16_to_utf8(g_offer.path, orig, sizeof orig);
	snprintf(line, sizeof line, "\"%s\" was not saved before cphoto stopped.", g_offer.name[0] ? g_offer.name : "A document");
	draw_text(&u->fb, rect_make(c.x0 + pad, y, c.x1 - pad, y + S(u, 24)), line, FONT_BODY, u->t.text, ALIGN_LEFT);
	y += S(u, 26);
	snprintf(line, sizeof line, "Last autosave: %s", when);
	draw_text(&u->fb, rect_make(c.x0 + pad, y, c.x1 - pad, y + S(u, 24)), line, FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	y += S(u, 24);
	snprintf(line, sizeof line, "Original: %s", orig);
	draw_text(&u->fb, rect_make(c.x0 + pad, y, c.x1 - pad, y + S(u, 24)), line, FONT_BODY, u->t.text_dim, ALIGN_LEFT);
	Rect drop = rect_xywh(c.x1 - pad - bw, c.y1 - pad - bh, bw, bh);
	Rect take = rect_xywh(drop.x0 - S(u, 8) - bw, drop.y0, bw, bh);
	if (ui_text_button(u, uid("rc.take", 0), take, "Recover", true, true) || (u->focus == 0 && ui_key(u, VK_RETURN))) {
		a->dialog = DLG_NONE;
		if (a->s.doc) recover_in_new_window(a); /* one document per window: keep the one just opened */
		else recover_here(a);
	} else if (ui_text_button(u, uid("rc.drop", 0), drop, "Discard", false, true)) {
		a->dialog = DLG_NONE;
		RecoveryInfo i;
		HANDLE m = recovery_lock(LOCK_WAIT_MS);
		if (m && find_abandoned(&i)) files_delete();
		if (m) recovery_unlock(m);
	}
}
