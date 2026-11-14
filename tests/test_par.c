/* Gate: par_for must never lose its completion signal. Runs many tiny jobs (the shape the
 * canvas, compositor and mip passes produce every frame) and fails if one does not finish in
 * time, which is how a lost wake-up shows: every thread waiting, no CPU used. */
#define PC_MEM_TAG MEM_MISC
#include "base.h"
#include "plat.h"
#include <stdio.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

static volatile long g_sum;
static volatile long g_jobs_done;

static void item(void *ctx, int i) {
	(void)ctx;
	plat_inc(&g_sum);
	if ((i & 3) == 0) Sleep(0); /* vary timing so stragglers happen */
}

static DWORD WINAPI driver(LPVOID arg) {
	int jobs = (int)(intptr_t)arg;
	for (int j = 0; j < jobs; j++) {
		par_for(2 + (j % 5), item, NULL);
		plat_inc(&g_jobs_done);
	}
	return 0;
}

int main(int argc, char **argv) {
	int jobs = argc > 1 ? atoi(argv[1]) : 300000;
	int seconds = argc > 2 ? atoi(argv[2]) : 60;
	par_init();
	HANDLE h = CreateThread(NULL, 0, driver, (LPVOID)(intptr_t)jobs, 0, NULL);
	long last = -1;
	for (int t = 0; t < seconds * 10; t++) {
		if (WaitForSingleObject(h, 100) == WAIT_OBJECT_0) {
			printf("test_par: OK, %d jobs on %d threads\n", jobs, par_threads());
			return 0;
		}
		if (t % 10 == 9) {
			if (g_jobs_done == last) {
				printf("test_par: FAIL, stuck after %ld of %d jobs (no progress for 1 s)\n", g_jobs_done, jobs);
				fflush(stdout);
				ExitProcess(1);
			}
			last = g_jobs_done;
		}
	}
	printf("test_par: FAIL, %ld of %d jobs after %d s\n", g_jobs_done, jobs, seconds);
	ExitProcess(1);
}
