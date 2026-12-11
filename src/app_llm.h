/* L6 MCP stdio transport, GUI named-pipe server, --attach forwarder, and ui_screenshot. */
#ifndef PC_APP_LLM_H
#define PC_APP_LLM_H

#include "app.h"

#define WM_APP_LLM_REQ (WM_APP + 101)

/* Run cphoto.exe --mcp [--attach] [--pipe <name>]. Headless or attached to running GUI. */
int app_llm_run_cli(int argc, wchar_t **argv, int at);

/* Start/stop the GUI named-pipe server (called from wWinMain when the window is alive). */
/* cphoto.exe --llm-selftest [report.txt]: the LLM contract gate; exit code = failures */
int app_llm_selftest_cli(int argc, wchar_t **argv, int at);
void app_llm_server_start(App *a, HWND hwnd, const wchar_t *pipe_name);
void app_llm_server_stop(void);

/* Called from wndproc on WM_APP_LLM_REQ: executes the pending request on the UI thread. */
void app_llm_handle_msg(App *a, HWND hwnd);

#endif
