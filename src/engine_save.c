/* Saving. The window saves in the background: a worker writes a snapshot of the document to a file beside the
 * target while the user goes on, and the window's thread then puts that file in the target's place. "Saved" is
 * the snapshot: edits made meanwhile stay unsaved. Scripts and tests (session_save_path) wait for the file. */
#define PC_MEM_TAG MEM_HISTORY
#include "engine.h"
#include "engine_fx_later.h"
#include "ops_recipe.h"
#include "io.h"
#include "plat.h"
#include "psd.h"
#include "trace/trace.h"
#include <stdio.h>
#include <string.h>

typedef struct {
	Document *snap;
	wchar_t path[520], fresh[600];
	char name[260], err[256];
	bool copy;               /* Save a Copy: the document's own path, name and dirty mark stay */
	bool ok, replacing;
	int quality;
	uint64_t doc_id;
	uint32_t serial;         /* the edit the snapshot holds */
	int was_pos;             /* the state of the file on disk before this save */
	bool was_modified;
} SaveJob;

static SaveJob *g_job;                                        /* window's thread */
static struct { bool waiting, copy; wchar_t path[520]; } g_next; /* asked for while one runs */
static volatile long g_done;

/* ---- hidden layers still in the file that is about to be replaced ---- */

static void doc_detach_lazy_in_place(Document *d) {
	if (!d) return;
	for (int i = 0; i < d->nlayers; i++) {
		Layer *l = (Layer *)d->layers[i];
		if (!l || !l->lazy) continue;
		layer_ensure_loaded(l);
		LayerLazy *lz = l->lazy;
		if (l->lazy_state == 3) {
			if (lz->close_handle && lz->ctx) lz->close_handle(lz->ctx);
			continue;
		}
		l->lazy = NULL;
		l->lazy_state = 2;
		layer_lazy_release(lz);
	}
}

static void collect_lazy_doc(const Document *d, Layer ***arr, int *n, int *cap) {
	for (int i = 0; d && i < d->nlayers; i++) {
		const Layer *l = d->layers[i];
		if (!l || !l->lazy || l->lazy_state != 0) continue;
		if (*n == *cap) { *cap = *cap ? *cap * 2 : 32; *arr = xrealloc(*arr, sizeof(Layer *) * (size_t)*cap); }
		(*arr)[(*n)++] = (Layer *)l;
	}
}

static void session_detach_lazy(Session *s) {
	doc_lazy_prefetch_wait();
	Layer **todo = NULL; int ntodo = 0, cap = 0;
	collect_lazy_doc(s->doc, &todo, &ntodo, &cap);
	for (int i = 0; i < s->nhist; i++) collect_lazy_doc(&s->hist[i].doc, &todo, &ntodo, &cap);
	for (int i = 0; i < s->nsnaps; i++) collect_lazy_doc(s->snaps[i].doc, &todo, &ntodo, &cap);
	if (ntodo > 1) doc_load_layers_batch(todo, ntodo, false, false);
	xfree(todo);
	doc_detach_lazy_in_place(s->doc);
	for (int i = 0; i < s->nhist; i++) doc_detach_lazy_in_place(&s->hist[i].doc);
	for (int i = 0; i < s->nsnaps; i++) doc_detach_lazy_in_place(s->snaps[i].doc);
}

/* ---- waiting for the file ---- */

static void leaf_utf8(const wchar_t *path, char *out, size_t cap) {
	const wchar_t *b = wcsrchr(path, L'\\');
	plat_utf16_to_utf8(b ? b + 1 : path, out, cap);
}

static bool save_failed(Session *s, bool copy, const char *err) {
	if (s->sv.message) s->sv.message(s->sv.app, copy ? "Save a Copy" : "Save", err);
	return false;
}

static bool save_now(Session *s, const wchar_t *path, bool copy) {
	char err[256] = "";
	cache_async_wait(&s->cache);
	for (int i = 0; i < s->doc->nlayers; i++)
		if (s->doc->layers[i]->smart_dirty) smart_rebuild_layer_force(s->doc, doc_layer_mut(s->doc, i));
	engine_xf_bake_wait(s);
	session_fx_settle(s);
	session_detach_lazy(s);
	if (io_is_native(path) || psd_is_path(path)) ops_recipe_materialize_doc(s->doc);
	if (io_is_native(path)) engine_bake_all_offsets(s->doc); /* the .pcc file has no offset field */
	if (!io_save(s->doc, path, s->jpeg_quality, err, sizeof err)) return save_failed(s, copy, err);
	if (copy) { snprintf(s->status, sizeof s->status, "Saved a copy"); return true; }
	if (io_is_native(path)) {
		wcsncpy(s->doc->path, path, 519);
		leaf_utf8(path, s->doc->name, sizeof s->doc->name);
		s->modified = false;
		/* the state the file now holds: Undo, then Redo back to it, leaves the title clean. With a
		 * snapshot selected the file holds the snapshot, which is no state of the history. */
		s->saved_pos = s->active_snap >= 0 ? -1 : s->hist_pos;
	}
	snprintf(s->status, sizeof s->status, "Saved %s", s->doc->name);
	return true;
}

bool session_save_path(Session *s, const wchar_t *path) {
	session_save_finish(s);
	return s->doc && save_now(s, path, false);
}

/* ---- in the background ---- */

/* The snapshot gets what a save does to the open document: hidden Smart Objects brought up to date and kept Move
 * offsets written into the pixels. One hidden layer is read at a time, so an edit that needs one never waits for
 * all of them. */
bool doc_save_snapshot(Document *d, const wchar_t *path, int quality, char *err, size_t cap) {
	for (int i = 0; i < d->nlayers; i++) layer_ensure_loaded(d->layers[i]);
	for (int i = 0; i < d->nlayers; i++)
		if (d->layers[i]->smart_dirty) smart_rebuild_layer_force(d, doc_layer_mut(d, i));
	doc_fx_settle(d);
	if (io_is_native(path) || psd_is_path(path)) ops_recipe_materialize_doc(d);
	if (io_is_native(path)) engine_bake_all_offsets(d);
	return io_save(d, path, quality, err, cap);
}

static void save_worker(void *ctx) {
	SaveJob *j = ctx;
	par_adopt_thread(PAR_OWN_SAVE);
	PC_ZONE_BEGIN("save.background", CAT_IO);
	j->ok = doc_save_snapshot(j->snap, j->fresh, j->quality, j->err, sizeof j->err);
	doc_free(j->snap);
	j->snap = NULL;
	PC_ZONE_END();
	plat_barrier();
	plat_xchg(&g_done, 1);
}

/* Taking the place of a file of some GB takes a tenth of a second: the old one is deleted. */
static void replace_worker(void *ctx) {
	SaveJob *j = ctx;
	j->ok = plat_atomic_replace(j->fresh, j->path);
	if (!j->ok) snprintf(j->err, sizeof j->err, "The file could not be replaced. It may be read-only or open in another program.");
	plat_barrier();
	plat_xchg(&g_done, 1);
}

/* The file is written. False: it is being put in place, save_end comes when g_done is set again. */
static bool save_replace(Session *s) {
	SaveJob *j = g_job;
	if (!j->ok || j->replacing) return true;
	if (s->doc) session_detach_lazy(s); /* nothing may still read from the file that goes away */
	j->replacing = true;
	plat_xchg(&g_done, 0);
	if (!plat_thread_start(replace_worker, j, "save.replace")) replace_worker(j);
	return false;
}

bool session_saving(const Session *s) { return s->saving; }

static bool save_start(Session *s, const wchar_t *path, bool copy) {
	SaveJob *j = xcalloc(1, sizeof *j);
	const wchar_t *ext = wcsrchr(path, L'.');
	/* the same folder, so that taking the target's place is only a rename; the same extension, which picks the format */
	if (!plat_wfmt(j->path, 520, L"%s", path) || !plat_wfmt(j->fresh, 600, L"%s.saving-%u%s", path, (unsigned)plat_process_id(), ext ? ext : L"")) {
		xfree(j);
		return save_failed(s, copy, "The file name is too long.");
	}
	cache_async_wait(&s->cache);
	engine_xf_bake_wait(s);
	leaf_utf8(path, j->name, sizeof j->name);
	j->copy = copy || !io_is_native(path);
	j->quality = s->jpeg_quality;
	j->doc_id = s->doc->id;
	j->serial = s->edit_serial;
	j->was_pos = s->saved_pos;
	j->was_modified = s->modified;
	j->snap = doc_clone(s->doc);
	plat_xchg(&g_done, 0);
	if (!plat_thread_start(save_worker, j, "save")) {
		doc_free(j->snap);
		xfree(j);
		return save_now(s, path, copy);
	}
	g_job = j;
	s->saving = true;
	if (!j->copy) { /* from here saved_pos follows the state being written; modified stays set until it is in the file */
		s->saved_pos = s->active_snap >= 0 ? -1 : s->hist_pos;
		s->modified = true;
	}
	snprintf(s->status, sizeof s->status, "Saving %s... You can go on working.", j->name);
	return true;
}

static bool save_end(Session *s) {
	SaveJob *j = g_job;
	bool same_doc = s->doc && s->doc->id == j->doc_id, same_edit = same_doc && s->edit_serial == j->serial;
	if (plat_file_exists(j->fresh)) plat_file_delete(j->fresh);
	g_job = NULL;
	s->saving = false;
	if (same_doc && !j->copy) {
		if (j->ok) {
			wcsncpy(s->doc->path, j->path, 519);
			snprintf(s->doc->name, sizeof s->doc->name, "%s", j->name);
			s->modified = !same_edit && s->hist_pos != s->saved_pos;
		} else {
			s->saved_pos = same_edit ? j->was_pos : -1;
			s->modified = same_edit ? j->was_modified : true;
		}
	}
	bool ok = s->save_ok = j->ok;
	if (ok) snprintf(s->status, sizeof s->status, !j->copy && s->modified ? "Saved %s, without the changes made since" : "Saved %s", j->name);
	else save_failed(s, j->copy, j->err[0] ? j->err : "The file could not be written.");
	xfree(j);
	return ok;
}

bool session_save_start(Session *s, const wchar_t *path, bool copy) {
	if (!s->doc) return false;
	if (!s->sv.polls || psd_is_path(path)) { /* writing a PSD changes the layers it reads */
		session_save_finish(s);
		return save_now(s, path, copy);
	}
	if (!g_job) return save_start(s, path, copy);
	if (!s->saving) return save_now(s, path, copy);
	g_next.waiting = true;
	g_next.copy = copy;
	wcsncpy(g_next.path, path, 519);
	snprintf(s->status, sizeof s->status, "Saving again when the first save is done");
	return true;
}

/* One save ends, or the one asked for meanwhile starts: true when something changed. */
bool session_save_poll(Session *s) {
	if (!s->saving || !g_done) return false; /* another Session never ends it */
	if (!save_replace(s)) return false;
	bool ok = save_end(s);
	bool again = g_next.waiting && ok && s->doc;
	g_next.waiting = false;
	if (again) save_start(s, g_next.path, g_next.copy);
	return true;
}

/* Waits for the save that runs and the one behind it. */
void session_save_finish(Session *s) {
	while (s->saving) {
		while (!g_done) plat_sleep(1);
		session_save_poll(s);
	}
}

/* The path a plain Save writes to: also right while the first save of a new document still runs. */
const wchar_t *session_save_target(const Session *s) {
	if (s->saving && !g_job->copy && s->doc && g_job->doc_id == s->doc->id) return g_job->path;
	return s->doc && s->doc->path[0] && io_is_native(s->doc->path) ? s->doc->path : NULL;
}
