/* App input recorder & replayer (M0 P0.5): --record <file>, --replay <file>, --replay-check <file>.
 * Records mouse, keyboard and wheel messages with timestamps in wndproc and replays them through
 * the real window and message loop, exporting a trace or checking final state against .expected. */
#ifndef PC_APP_REPLAY_H
#define PC_APP_REPLAY_H

#include "app.h"

void app_replay_record_start(const wchar_t *path, int win_w, int win_h, const wchar_t *doc_path);
void app_replay_record_msg(UINT msg, WPARAM wp, LPARAM lp, int mods);
void app_replay_record_stop(void);

bool app_replay_mods_active(int *mods_out);

/* Parse window dimensions from a .rec file before CreateWindowExW (returns false if none). */
bool app_replay_peek_window(const wchar_t *path, int *w_out, int *h_out);

/* Run a .rec file against the created hwnd/App. If check_mode is true, compares final state with
 * <path>.expected (or writes it when update_expected is true) and returns 0 on pass, 1 on fail. */
int app_replay_run(App *a, HWND hwnd, const wchar_t *path, const wchar_t *trace_out,
	bool check_mode, bool update_expected);

#endif
