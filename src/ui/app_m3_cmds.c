/* M3 in the shell: Place (file picker), Export As (save dialog), the Lock Layers and Defringe
 * dialogs, and the stack-mode / Combine Shapes dispatch. The document work is engine_m3.c. */
#define PC_MEM_TAG MEM_UI
#include "app_vec.h"
#include "gui_dialog.h"
#include <stdio.h>
#include <string.h>
#include <windows.h>

static struct {
	Locks lock;
	float fringe;
	bool dup_merged;
} g_m3 = { .fringe = 1.0f };

static void status(App *a, const char *msg) {
	snprintf(a->s.status, sizeof a->s.status, "%s", msg);
}

/* stackMode.suffix -> the menu order in engine_m3.c (0 = None, 1 = Entropy ... 11 = Variance), -1 unknown */
static int stack_kind(const char *suffix) {
	static const char *const NAMES[] = {
		"none", "entropy", "kurtosis", "maximum", "mean", "median", "minimum", "range",
		"skewness", "standardDeviation", "summation", "variance"
	};
	for (int i = 0; i < 12; i++) if (strcmp(NAMES[i], suffix) == 0) return i;
	return -1;
}

bool app_m3_stack_checked(App *a, const char *suffix) {
	int k = stack_kind(suffix);
	return k >= 0 && m3_stack_mode_of(&a->s) == k;
}

static int combine_op(const char *suffix) {
	static const char *const NAMES[] = {
		"unite", "subtractFrontShape", "intersectShapeAreas", "excludeOverlappingShapes",
		"mergeShapeComponents"
	};
	for (int i = 0; i < 5; i++) if (strcmp(NAMES[i], suffix) == 0) return i;
	return -1;
}

static void place(App *a, bool linked) {
	if (!a->s.doc) return;
	wchar_t path[520];
	if (!a->s.sv.pick_open_path || !a->s.sv.pick_open_path(a, path, 520)) return;
	if (!m3_place(&a->s, path, linked)) status(a, "Could not place that file");
}

static void export_layer(App *a) {
	if (!a->s.doc || !doc_active(a->s.doc)) return;
	char suggested[128];
	snprintf(suggested, sizeof suggested, "%s.png", doc_active(a->s.doc)->name);
	wchar_t path[520];
	if (!a->s.sv.pick_save_path || !a->s.sv.pick_save_path(a, path, 520, suggested, true)) return;
	if (!m3_export_layer_as(&a->s, path)) status(a, "Could not export the layer");
}

static void open_lock(App *a) {
	const Layer *l = a->s.doc ? doc_active(a->s.doc) : NULL;
	if (!l) return;
	g_m3.lock = l->locks;
	a->dialog = DLG_LOCK;
	a->ui.focus = 0;
}

static void open_fringe(App *a) {
	if (!a->s.doc || !doc_active(a->s.doc)) return;
	a->dialog = DLG_DEFRINGE;
	a->ui.focus = 0;
}

bool app_m3_cmd(App *a, const char *id) {
	if (!strcmp(id, "file.placeEmbedded")) { place(a, false); return true; }
	if (!strcmp(id, "file.placeLinked")) { place(a, true); return true; }
	if (!strcmp(id, "layer.exportAs")) { export_layer(a); return true; }
	if (!strcmp(id, "image.duplicate")) {
		if (!a->s.doc) return true;
		g_m3.dup_merged = false;
		a->dialog = DLG_DUPLICATE;
		a->ui.focus = 0;
		return true;
	}
	if (!strcmp(id, "layer.lockLayers")) { open_lock(a); return true; }
	if (!strcmp(id, "layer.matting.defringe")) { open_fringe(a); return true; }
	if (!strcmp(id, "layer.matting.removeBlackMatte")) { m3_remove_matte(&a->s, true); return true; }
	if (!strcmp(id, "layer.matting.removeWhiteMatte")) { m3_remove_matte(&a->s, false); return true; }
	if (!strncmp(id, "layer.smartObjects.stackMode.", 29)) {
		int k = stack_kind(id + 29);
		if (k >= 0) m3_stack_mode(&a->s, k);
		return true;
	}
	if (!strcmp(id, "select.convertToShape")) { app_shape_from_selection(a); return true; }
	if (!strncmp(id, "layer.combineShapes.", 20)) {
		int op = combine_op(id + 20);
		if (!strcmp(id + 20, "vectorLayer")) { vec_merge_layers(&a->s); return true; }
		if (op >= 0 && op < 4 && app_vec_count(a) > 1) { /* shapes picked inside one layer */
			static const PathOp IN_LAYER[4] = { PATH_OP_COMBINE, PATH_OP_SUBTRACT, PATH_OP_INTERSECT, PATH_OP_EXCLUDE };
			vec_combine(&a->s, a->s.doc->active, &g_vec.pick, IN_LAYER[op]);
			return true;
		}
		if (op >= 0 && !m3_combine_shapes(&a->s, op)) status(a, "Combine Shapes: select two shape layers");
		return true;
	}
	return false;
}

/* Image > Duplicate: the copy opens untitled in a second cphoto window (one document per window). */
static void duplicate_open(App *a, bool merged) {
	wchar_t path[520], exe[MAX_PATH], cmd[MAX_PATH + 600];
	if (!m3_duplicate_doc_write(&a->s, merged, path, 520)) return;
	GetModuleFileNameW(NULL, exe, MAX_PATH);
	if (!plat_wfmt(cmd, sizeof cmd / sizeof *cmd, L"\"%s\" --untitled \"%s\"", exe, path)) {
		status(a, "Could not open a window: path is too long");
		return;
	}
	STARTUPINFOW si = { sizeof si };
	PROCESS_INFORMATION pi;
	if (!CreateProcessW(exe, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
		status(a, "Could not open a window for the duplicate");
		return;
	}
	CloseHandle(pi.hThread);
	CloseHandle(pi.hProcess);
}

void app_m3_dialog(App *a) {
	Ui *u = &a->ui;
	if (a->dialog == DLG_LOCK) {
		int w = S(u, 380), h = S(u, 250), y = 0;
		Rect c = gui_dialog_begin(a, "Lock Layers", w, h, &y);
		int row = S(u, 26);
		Rect r = gui_dialog_field(a, c, &y, "Transparent Pixels:", S(u, 200));
		ui_checkbox(u, uid("lk.tr", 0), r, " &nbsp;", &g_m3.lock.transparent);
		y += S(u, 2);
		r = gui_dialog_field(a, c, &y, "Image Pixels:", S(u, 200));
		ui_checkbox(u, uid("lk.px", 0), r, " &nbsp;", &g_m3.lock.pixels);
		y += S(u, 2);
		r = gui_dialog_field(a, c, &y, "Position:", S(u, 200));
		ui_checkbox(u, uid("lk.pos", 0), r, " &nbsp;", &g_m3.lock.position);
		y += S(u, 2);
		r = gui_dialog_field(a, c, &y, "All:", S(u, 200));
		ui_checkbox(u, uid("lk.all", 0), r, " &nbsp;", &g_m3.lock.all);
		(void)row;
		int res = gui_dialog_buttons(a, c, uid("lk.btn", 0));
		if (res > 0) {
			if (!m3_lock_layers(&a->s, &g_m3.lock)) status(a, "Select a layer to lock");
			a->dialog = DLG_NONE;
		} else if (res < 0) {
			a->dialog = DLG_NONE;
		}
	} else if (a->dialog == DLG_DUPLICATE) {
		int w = S(u, 400), h = S(u, 170), y = 0;
		Rect c = gui_dialog_begin(a, "Duplicate Image", w, h, &y);
		Rect r = gui_dialog_field(a, c, &y, "Merged Layers Only:", S(u, 200));
		ui_checkbox(u, uid("dup.m", 0), r, " &nbsp;", &g_m3.dup_merged);
		int res = gui_dialog_buttons(a, c, uid("dup.btn", 0));
		if (res != 0) a->dialog = DLG_NONE;
		if (res > 0) duplicate_open(a, g_m3.dup_merged);
	} else if (a->dialog == DLG_DEFRINGE) {
		int w = S(u, 400), h = S(u, 200), y = 0;
		Rect c = gui_dialog_begin(a, "Defringe", w, h, &y);
		ui_number(u, uid("df.w", 0), gui_dialog_field(a, c, &y, "Width:", S(u, 110)), &g_m3.fringe, 1.0f, 32.0f, 1.0f, "px", 0);
		int res = gui_dialog_buttons(a, c, uid("df.btn", 0));
		if (res > 0) {
			if (!m3_defringe(&a->s, g_m3.fringe)) status(a, "Defringe needs a raster layer, and memory for a copy of it");
			a->dialog = DLG_NONE;
		} else if (res < 0) {
			a->dialog = DLG_NONE;
		}
	}
}
