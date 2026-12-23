/* Repository rule checker (docs/RULES.md, the rules marked [check]).
 *
 *   check.exe <repo>                   fails on any violation not listed in tools/check-baseline.txt,
 *                                      and on baseline entries that no longer occur (the list only shrinks)
 *   check.exe <repo> --write-baseline  records today's violations as the baseline
 *
 * Rules: file-lines (> 800), func-lines (> 120), raw-alloc (malloc/calloc/realloc/free outside
 * src/trace/alloc.c), platform-include (Win32 headers in L0-L5), layer-include (a header from a
 * higher layer), unknown-module (a source file the layer table does not know). */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <stdbool.h>

#define MAX_FILE_LINES 800
#define MAX_FUNC_LINES 120

typedef struct { char key[300]; char detail[200]; } Violation;
static Violation *g_v;
static int g_nv, g_capv;

static void add(const char *rule, const char *path, const char *name, const char *detail) {
	if (g_nv == g_capv) {
		g_capv = g_capv ? g_capv * 2 : 64;
		g_v = realloc(g_v, sizeof(Violation) * g_capv);
	}
	Violation *v = &g_v[g_nv++];
	snprintf(v->key, sizeof v->key, "%s %s%s%s", rule, path, name ? " " : "", name ? name : "");
	snprintf(v->detail, sizeof v->detail, "%s", detail);
}

/* ---- layers (docs/RULES.md 4.1) ---- */

static int layer_of(const char *module) {
	static const struct { const char *prefix; int layer; bool exact; } T[] = {
		{ "base", 0, true }, { "switches", 0, true }, { "job", 0, true }, { "color", 0, true }, { "cms", 0, true }, { "raster", 0, true }, { "raster_", 0, false }, { "spill", 0, true }, { "spill_", 0, false }, { "lz4", 0, true }, { "json", 0, true }, { "trace", 0, true }, { "alloc", 0, true }, { "arena", 0, true }, { "log", 0, true }, { "adjust", 0, true }, { "adjust_", 0, false },
		{ "plat", 0, true }, /* plat.h is the interface the engine may use; plat_*.c implement it in L6 */
		{ "doc", 1, true }, { "doc_", 1, false },
		{ "paint", 2, true }, { "paint_", 2, false }, { "ops", 2, true }, { "ops_", 2, false }, { "filters", 2, true }, { "filters_", 2, false }, { "inpaint", 2, true }, { "inpaint_", 2, false },
		{ "compose", 3, true }, { "compose_", 3, false },
		{ "io", 4, true }, { "io_", 4, false }, { "psd", 4, true }, { "psd_", 4, false },
		{ "engine", 5, true }, { "engine_", 5, false }, { "bench", 5, true }, { "llm", 5, true }, { "llm_", 5, false },
		{ "plat_", 6, false }, { "gfx", 6, true }, { "gfx_", 6, false }, { "svg", 6, true }, { "ui", 6, true }, { "app", 6, false }, { "gui_", 6, false }, { "menu_catalog", 6, false }, { "main", 6, true },
	};
	for (size_t i = 0; i < sizeof T / sizeof T[0]; i++) {
		size_t n = strlen(T[i].prefix);
		if (T[i].exact ? strcmp(module, T[i].prefix) == 0 : strncmp(module, T[i].prefix, n) == 0) return T[i].layer;
	}
	return -1;
}

static void module_name(const char *file, char *out, size_t cap) {
	const char *b = strrchr(file, '/');
	b = b ? b + 1 : file;
	snprintf(out, cap, "%s", b);
	char *dot = strrchr(out, '.');
	if (dot) *dot = 0;
}

/* ---- scanning ---- */

static bool word_call(const char *line, const char *word) {
	size_t n = strlen(word);
	for (const char *p = strstr(line, word); p; p = strstr(p + 1, word)) {
		bool left = p == line || !(isalnum((unsigned char)p[-1]) || p[-1] == '_' || p[-1] == '.' || p[-1] == '>');
		const char *q = p + n;
		while (*q == ' ') q++;
		if (left && *q == '(') return true;
	}
	return false;
}

static bool has_doc_dims(const char *code) {
	if (strstr(code, "d->w") && strstr(code, "d->h")) return true;
	if (strstr(code, "doc->w") && strstr(code, "doc->h")) return true;
	if (strstr(code, "rect_w(db)") && strstr(code, "rect_h(db)")) return true;
	return false;
}

static bool has_doc_wh(const char *code, bool has_alias_wh, bool has_alias_np) {
	if (has_doc_dims(code)) return true;
	if (has_alias_wh && (strstr(code, "w * h") || strstr(code, "w * (size_t)h") || strstr(code, "(size_t)w * h"))) return true;
	if (has_alias_np && (strstr(code, "(size_t)np") || strstr(code, "(size_t)n ") || strstr(code, "(size_t)n)") || strstr(code, "(size_t)n *"))) return true;
	return false;
}

static void check_file(const char *path) {
	FILE *f = fopen(path, "rb");
	if (!f) return;
	char module[128];
	module_name(path, module, sizeof module);
	int layer = layer_of(module);
	if (layer < 0) add("unknown-module", path, NULL, "add the module to the layer table in tools/check.c");
	bool is_alloc = strstr(path, "src/trace/alloc.c") != NULL;
	char line[4096];
	int n = 0, fstart = 0, raw_allocs = 0;
	bool func_has_db = false, func_has_db_np = false, func_flagged_doc_alloc = false;
	char fname[128] = "";
	bool in_block_comment = false;
	while (fgets(line, sizeof line, f)) {
		n++;
		/* crude comment stripping: enough for our style */
		char code[4096];
		size_t k = 0;
		for (size_t i = 0; line[i] && k + 1 < sizeof code; i++) {
			if (in_block_comment) {
				if (line[i] == '*' && line[i + 1] == '/') { in_block_comment = false; i++; }
				continue;
			}
			if (line[i] == '/' && line[i + 1] == '*') { in_block_comment = true; i++; continue; }
			if (line[i] == '/' && line[i + 1] == '/') break;
			if (line[i] == '"') { /* skip string literals */
				code[k++] = '"';
				for (i++; line[i] && line[i] != '"'; i++) if (line[i] == '\\' && line[i + 1]) i++;
				if (!line[i]) break;
				code[k++] = '"';
				continue;
			}
			code[k++] = line[i];
		}
		code[k] = 0;
		/* functions: a definition starts at column 0 and ends with "{"; it closes with "}" at column 0 */
		size_t len = strlen(line);
		while (len && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = 0;
		if (!fstart && len && (isalpha((unsigned char)line[0]) || line[0] == '_') && strchr(line, '(') && line[len - 1] == '{' &&
			strncmp(line, "typedef", 7) && strncmp(line, "struct", 6) && strncmp(line, "enum", 4)) {
			fstart = n;
			func_has_db = false;
			func_has_db_np = false;
			func_flagged_doc_alloc = false;
			const char *paren = strchr(line, '(');
			const char *e = paren;
			while (e > line && (e[-1] == ' ')) e--;
			const char *s = e;
			while (s > line && (isalnum((unsigned char)s[-1]) || s[-1] == '_')) s--;
			snprintf(fname, sizeof fname, "%.*s", (int)(e - s), s);
		} else if (fstart && line[0] == '}') {
			int lines = n - fstart + 1;
			if (lines > MAX_FUNC_LINES) {
				char d[64];
				snprintf(d, sizeof d, "%d lines (max %d)", lines, MAX_FUNC_LINES);
				add("func-lines", path, fname, d);
			}
			fstart = 0;
			func_has_db = false;
			func_has_db_np = false;
			func_flagged_doc_alloc = false;
		}
		if (fstart) {
			if (has_doc_dims(code)) {
				if (strstr(code, "w =") && strstr(code, "h =")) func_has_db = true;
				if (strstr(code, "np =") || strstr(code, "n =")) func_has_db_np = true;
			}
			if (!func_flagged_doc_alloc &&
				(word_call(code, "xmalloc") || word_call(code, "xcalloc") || word_call(code, "pc_alloc")) &&
				has_doc_wh(code, func_has_db, func_has_db_np)) {
				add("doc-alloc", path, fname, "document-sized allocation must use xmalloc_try or bands");
				func_flagged_doc_alloc = true;
			}
		}
		/* writes without knowing how much room there is */
		static const char *unbounded[] = { "strcpy", "strcat", "sprintf", "vsprintf", "gets", "wcscpy", "wcscat", "alloca", "_alloca" };
		for (size_t i = 0; i < sizeof unbounded / sizeof unbounded[0]; i++)
			if (word_call(code, unbounded[i])) add("unbounded-call", path, unbounded[i], "use snprintf / swprintf with the size of the buffer, or xmalloc");
		if (word_call(code, "sscanf") && (strstr(line, "%s") || strstr(line, "%["))) add("unbounded-call", path, "sscanf", "give %s and %[ a width");
		if (!is_alloc && (word_call(code, "malloc") || word_call(code, "calloc") || word_call(code, "realloc") || word_call(code, "free"))) raw_allocs++;
		if (!strncmp(line, "#include", 8)) {
			char inc[128];
			if (sscanf(line, "#include <%127[^>]>", inc) == 1) {
				static const char *win[] = { "windows.h", "commdlg.h", "shellapi.h", "dwmapi.h", "shlobj.h", "gdiplus.h", "winuser.h" };
				for (size_t i = 0; i < sizeof win / sizeof win[0]; i++)
					if (_stricmp(inc, win[i]) == 0 && layer >= 0 && layer <= 5) add("platform-include", path, inc, "Win32 header below L6: go through plat.h");
			} else if (sscanf(line, "#include \"%127[^\"]\"", inc) == 1) {
				char m[128];
				module_name(inc, m, sizeof m);
				int il = layer_of(m);
				if (layer >= 0 && il > layer) {
					char d[96];
					snprintf(d, sizeof d, "L%d includes L%d", layer, il);
					add("layer-include", path, inc, d);
				}
			}
		}
	}
	fclose(f);
	if (n > MAX_FILE_LINES) {
		char d[64];
		snprintf(d, sizeof d, "%d lines (max %d)", n, MAX_FILE_LINES);
		add("file-lines", path, NULL, d);
	}
	if (raw_allocs) {
		char d[64];
		snprintf(d, sizeof d, "%d lines use malloc/calloc/realloc/free", raw_allocs);
		add("raw-alloc", path, NULL, d);
	}
}

static void scan_dir(const char *root, const char *rel) {
	char pattern[MAX_PATH];
	snprintf(pattern, sizeof pattern, "%s/%s/*", root, rel);
	WIN32_FIND_DATAA fd;
	HANDLE h = FindFirstFileA(pattern, &fd);
	if (h == INVALID_HANDLE_VALUE) return;
	do {
		if (fd.cFileName[0] == '.') continue;
		char sub[MAX_PATH];
		snprintf(sub, sizeof sub, "%s/%s", rel, fd.cFileName);
		if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) { scan_dir(root, sub); continue; }
		const char *ext = strrchr(fd.cFileName, '.');
		if (!ext || (_stricmp(ext, ".c") && _stricmp(ext, ".h"))) continue;
		char full[MAX_PATH];
		snprintf(full, sizeof full, "%s/%s", root, sub);
		/* report repo-relative paths */
		char *saved = _strdup(sub);
		FILE *probe = fopen(full, "rb");
		if (probe) {
			fclose(probe);
			/* check_file reads by full path; the report uses the repo-relative one */
			int nbefore = g_nv;
			check_file(full);
			for (int i = nbefore; i < g_nv; i++) {
				/* rewrite "<rule> <root>/<rel> ..." to "<rule> <rel> ..." */
				char *p = strstr(g_v[i].key, full);
				if (p) {
					char tail[300];
					snprintf(tail, sizeof tail, "%s", p + strlen(full));
					snprintf(p, sizeof g_v[i].key - (p - g_v[i].key), "%s%s", saved, tail);
				}
			}
		}
		free(saved);
	} while (FindNextFileA(h, &fd));
	FindClose(h);
}

static int cmp_v(const void *a, const void *b) { return strcmp(((const Violation *)a)->key, ((const Violation *)b)->key); }

int main(int argc, char **argv) {
	if (argc < 2) { fprintf(stderr, "usage: check <repo> [--write-baseline]\n"); return 2; }
	const char *root = argv[1];
	bool write = argc > 2 && strcmp(argv[2], "--write-baseline") == 0;
	scan_dir(root, "src");
	qsort(g_v, g_nv, sizeof(Violation), cmp_v);
	char bpath[MAX_PATH];
	snprintf(bpath, sizeof bpath, "%s/tools/check-baseline.txt", root);
	if (write) {
		FILE *f = fopen(bpath, "wb");
		if (!f) return 2;
		fprintf(f, "# Known rule violations (docs/RULES.md). This list may only shrink: fix one, delete its line.\n");
		for (int i = 0; i < g_nv; i++) fprintf(f, "%s\n", g_v[i].key);
		fclose(f);
		printf("check: wrote %d baseline entries\n", g_nv);
		return 0;
	}
	/* load the baseline */
	char **base = NULL;
	int nb = 0, cap = 0;
	FILE *f = fopen(bpath, "rb");
	if (f) {
		char line[400];
		while (fgets(line, sizeof line, f)) {
			size_t l = strlen(line);
			while (l && (line[l - 1] == '\n' || line[l - 1] == '\r' || line[l - 1] == ' ')) line[--l] = 0;
			if (!l || line[0] == '#') continue;
			if (nb == cap) { cap = cap ? cap * 2 : 64; base = realloc(base, sizeof(char *) * cap); }
			base[nb++] = _strdup(line);
		}
		fclose(f);
	}
	int errors = 0, known = 0;
	for (int i = 0; i < g_nv; i++) {
		bool in = false;
		for (int j = 0; j < nb; j++) if (base[j] && strcmp(base[j], g_v[i].key) == 0) { in = true; break; }
		if (in) known++;
		else { printf("check: NEW %s  (%s)\n", g_v[i].key, g_v[i].detail); errors++; }
	}
	for (int j = 0; j < nb; j++) {
		bool found = false;
		for (int i = 0; i < g_nv; i++) if (strcmp(base[j], g_v[i].key) == 0) { found = true; break; }
		if (!found) { printf("check: FIXED %s  -> delete this line from tools/check-baseline.txt\n", base[j]); errors++; }
	}
	printf("check: %d known violation(s) in the baseline, %d error(s)\n", known, errors);
	return errors ? 1 : 0;
}
