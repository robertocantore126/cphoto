/* A window station of this process's own: its clipboard is not the user's. Call before the first window
 * and before the first clipboard call; false: the test must leave the clipboard alone. */
#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdbool.h>

static bool private_clipboard(void) {
	HWINSTA own = CreateWindowStationW(NULL, 0, GENERIC_ALL, NULL);
	if (!own || !SetProcessWindowStation(own)) return false;
	HDESK desk = CreateDesktopW(L"test", NULL, NULL, 0, GENERIC_ALL, NULL);
	return desk && SetThreadDesktop(desk);
}
