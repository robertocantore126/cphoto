/* Probe (not a gate): open a file through the real door and write its composite as raw
 * premultiplied RGBA8 (w, h as two int32 first), for comparing with another program's output.
 *   probe_dump.exe file.psd out.raw */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "io.h"
#include "plat.h"
#include "trace/trace.h"
#include <stdio.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h> /* CommandLineToArgvW: without its prototype C truncates the pointer to int */

int main(void) {
	int argc = 0;
	wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
	if (argc < 3) { printf("usage: probe_dump.exe file out.raw\n"); return 2; }
	par_init();
	io_init();
	trace_init();
	Session s;
	session_init(&s, (Services){ 0 });
	if (!session_open_path(&s, argv[1])) { printf("could not open\n"); return 1; }
	while (!rect_is_empty(cache_update(&s.cache, s.doc))) {}
	FILE *f = _wfopen(argv[2], L"wb");
	if (!f) return 1;
	int wh[2] = { s.doc->w, s.doc->h };
	fwrite(wh, sizeof wh, 1, f);
	fwrite(s.cache.lvl[0], 4, (size_t)wh[0] * wh[1], f);
	fclose(f);
	printf("%d x %d\n", wh[0], wh[1]);
	return 0;
}
