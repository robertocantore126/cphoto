/* Probe: a small window of a document's composite next to the copy Photoshop flattened beside it
 * (`<name>-flat.psd`), pixel by pixel, to see what a fixture's worst pixels actually look like.
 *   probe_fx_win.exe file.psd x y [radius] [oracle.psd]
 * Prints `ours r,g,b (a)` and `file r,g,b` for each pixel of the window. */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "io.h"
#include "psd.h"
#include "plat.h"
#include "trace/trace.h"
#include <stdio.h>
#include <stdlib.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

int main(int argc, char **argv) {
	par_init();
	io_init();
	trace_init();
	if (argc < 4) { printf("usage: probe_fx_win file.psd x y [radius]\n"); return 1; }
	int cx = atoi(argv[2]), cy = atoi(argv[3]), r = argc > 4 ? atoi(argv[4]) : 4;
	wchar_t path[520];
	MultiByteToWideChar(CP_UTF8, 0, argv[1], -1, path, 520);
	wchar_t fpath[520];
	wcscpy(fpath, path);
	size_t fl = wcslen(fpath);
	if (fl > 4) wcscpy(fpath + fl - 4, L"-flat.psd");
	if (argc > 5) MultiByteToWideChar(CP_UTF8, 0, argv[5], -1, fpath, 520); /* the oracle, when it is not <name>-flat.psd */
	char err[256] = "";
	PsdFile *p = psd_open(fpath, err, sizeof err);
	uint8_t *ref = p ? xmalloc((size_t)p->w * p->h * 4) : NULL;
	if (!p || !psd_read_merged(p, ref, err, sizeof err)) { printf("oracle: %s\n", err); return 1; }
	int w = p->w, h = p->h;
	psd_close(p);
	Session s;
	session_init(&s, (Services){ 0 });
	if (!session_open_path(&s, path)) { printf("open failed\n"); return 1; }
	cache_invalidate_all(&s.cache);
	while (!rect_is_empty(cache_update(&s.cache, s.doc))) {}
	printf("status bar says: %s\n", s.status);
	printf("window %d,%d +-%d of %s\n", cx, cy, r, argv[1]);
	for (int y = cy - r; y <= cy + r; y++) {
		for (int x = cx - r; x <= cx + r; x++) {
			if (x < 0 || y < 0 || x >= w || y >= h) continue;
			size_t i = (size_t)y * w + x;
			const uint8_t *q = s.cache.lvl[0] + i * 4, *f = ref + i * 4;
			int v[3];
			for (int k = 0; k < 3; k++) v[k] = imin(255, (q[k] * 255 + (255 - q[3]) * 255 + 127) / 255);
			printf("  %3d,%3d ours %3d,%3d,%3d (a%3d) file %3d,%3d,%3d  d %+4d\n", x, y, v[0], v[1], v[2], q[3],
				f[0], f[1], f[2], v[2] - f[2]);
		}
	}
	session_close_document(&s);
	xfree(ref);
	return 0;
}
