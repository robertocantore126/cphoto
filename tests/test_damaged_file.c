/* Gate: a .pcc that is damaged. One bad tile leaves out that tile only and says so; Save then asks for a new name. Numbers
 * of the file that are no number are put right instead of drawn. A cut file is refused. */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "io.h"
#include "plat.h"
#include "trace/trace.h"
#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static int g_fail;
static void check(bool ok, const char *what) { printf("  %-74s %s\n", what, ok ? "ok" : "FAIL"); g_fail += !ok; }

static uint8_t *slurp(const wchar_t *p, size_t *n) {
	FILE *f = _wfopen(p, L"rb");
	if (!f) return NULL;
	fseek(f, 0, SEEK_END); *n = (size_t)ftell(f); fseek(f, 0, SEEK_SET);
	uint8_t *b = xmalloc(*n);
	*n = fread(b, 1, *n, f);
	fclose(f);
	return b;
}
static void spit(const wchar_t *p, const uint8_t *b, size_t n) { FILE *f = _wfopen(p, L"wb"); if (f) { fwrite(b, 1, n, f); fclose(f); } }
static size_t find(const uint8_t *b, size_t n, const void *what, size_t len, size_t from) {
	for (size_t i = from; i + len <= n; i++) if (b[i] == *(const uint8_t *)what && memcmp(b + i, what, len) == 0) return i;
	return (size_t)-1;
}

static const char *const NAME[3] = { "noise one", "noise two", "noise three" };

int main(void) {
	par_init(); trace_init(); io_init();
	const wchar_t *path = L"obj\\test_damaged.pcc";
	CreateDirectoryW(L"obj", NULL);
	Session s;
	session_init(&s, (Services){ 0 });
	session_new_document(&s, 600, 300, 0, "d");
	uint8_t head[64]; /* the start of the second layer's first tile, as the file holds it */
	uint32_t r = 1;
	for (int i = 0; i < 3; i++) {
		cmd_run(&s, "layer.new");
		Layer *l = doc_layer_mut(s.doc, s.doc->active);
		snprintf(l->name, sizeof l->name, "%s", NAME[i]);
		for (int tx = 0; tx < 2; tx++) {
			Tile *t = surface_tile_mut(&l->pixels, tx, 0);
			uint8_t *px = tile_pin_mut(t);
			for (size_t k = 0; k < (size_t)TILE_SIZE * TILE_SIZE * 4; k++) { r = r * 1664525u + 1013904223u; px[k] = (uint8_t)(r >> 24); }
			if (i == 1 && tx == 0) memcpy(head, px, sizeof head);
			tile_unpin_mut(t);
		}
	}
	char err[200] = "";
	check(io_save(s.doc, path, 90, err, sizeof err), "a document of three layers is saved");
	size_t n = 0;
	uint8_t *file = slurp(path, &n), *b = xmalloc(n);

	Document *d = io_open(path, err, sizeof err);
	check(d && d->path[0] && !io_last_import_notes()[0], "it opens without a note");
	if (d) doc_free(d);

	size_t at = find(file, n, head, sizeof head, 0);
	check(at != (size_t)-1, "the tile to damage is in the file");
	memcpy(b, file, n); b[at + 5] ^= 0x40; spit(path, b, n);
	d = io_open(path, err, sizeof err);
	check(d != NULL, "one damaged tile: the document opens");
	if (d) {
		int first = d->nlayers - 3;
		check(d->layers[first]->pixels.count == 2 && d->layers[first + 1]->pixels.count == 1 && d->layers[first + 2]->pixels.count == 2, "only that tile is missing");
		printf("    note: %s\n", io_last_import_notes());
		check(strstr(io_last_import_notes(), "noise two") != NULL, "the note names the layer");
		check(d->path[0] == 0, "Save asks for a name");
		doc_free(d);
	}

	/* opacity, 12 bytes after the name */
	size_t nm = find(file, n, NAME[0], strlen(NAME[0]) + 1, 0);
	float bad = NAN;
	memcpy(b, file, n);
	if (nm != (size_t)-1) memcpy(b + nm + sizeof ((Layer *)0)->name + 12, &bad, 4);
	spit(path, b, n);
	d = io_open(path, err, sizeof err);
	check(d && d->layers[d->nlayers - 3]->opacity == 1.0f, "an opacity that is no number becomes 100%");
	if (d) doc_free(d);

	spit(path, file, n / 2);
	d = io_open(path, err, sizeof err);
	check(d == NULL && err[0], "a file cut in half is refused with a message");
	if (d) doc_free(d);
	spit(path, file, n);
	d = io_open(path, err, sizeof err);
	check(d && !io_last_import_notes()[0], "the whole file opens again without a note");
	if (d) doc_free(d);
	DeleteFileW(path);
	xfree(file); xfree(b);
	printf(g_fail ? "FAIL (%d)\n" : "PASS\n", g_fail);
	return g_fail != 0;
}
