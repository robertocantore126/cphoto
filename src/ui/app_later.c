/* What the user does while a transform is still being applied in the background. Its layers hold a preview, so nothing may
 * act on them yet; waiting for it stopped the window for as long as the transform took (8 s for 7,000 layers). A short one is
 * waited for; otherwise clicks, keys and commands are kept and come, in order, when it is done. */
#define PC_MEM_TAG MEM_UI
#include "app.h"
#include "plat.h"
#include <stdio.h>
#include <string.h>

typedef struct {
	char cmd[96]; /* a command; or, empty, a frame's input: */
	int mx, my, mods, press_x, press_y, nkeys, nchars;
	bool down, pressed, released, rdown, rpressed, rreleased, dbl;
	float wheel;
	int keys[32];
	wchar_t chars[64];
} Kept;

enum { KEPT_MAX = 32, WAIT_MS = 120 };
static Kept g_kept[KEPT_MAX];
static int g_nkept;
static bool g_played; /* the pointer was put where a kept click had been */

static Kept *keep(App *a) {
	snprintf(a->s.status, sizeof a->s.status, "Finishing transform...");
	return g_nkept < KEPT_MAX ? memset(&g_kept[g_nkept++], 0, sizeof *g_kept) : NULL;
}

bool app_later_any(void) { return g_nkept > 0; }

bool app_later_settle(App *a) {
	uint64_t t0 = plat_ticks();
	while (app_transform_busy(a)) {
		if (g_nkept || (double)(plat_ticks() - t0) * 1000.0 > WAIT_MS * (double)plat_tick_freq()) return false;
		app_transform_poll(a);
		if (app_transform_busy(a)) Sleep(1);
	}
	return true;
}

bool app_later_command(App *a, const char *id) {
	if (app_later_settle(a)) return false;
	Kept *k = keep(a);
	if (k) snprintf(k->cmd, sizeof k->cmd, "%s", id);
	return true;
}

static void put_input(App *a) {
	const Ui *u = &a->ui;
	Kept *k = keep(a);
	if (!k) return;
	*k = (Kept){ .mx = u->mx, .my = u->my, .mods = u->mods, .press_x = u->press_x, .press_y = u->press_y, .nkeys = u->nkeys, .nchars = u->nchars,
		.down = u->down, .pressed = u->pressed, .released = u->released, .rdown = u->rdown, .rpressed = u->rpressed, .rreleased = u->rreleased,
		.dbl = u->dbl, .wheel = u->wheel };
	memcpy(k->keys, u->keys, sizeof k->keys);
	memcpy(k->chars, u->chars, sizeof k->chars);
}

static void clear_input(Ui *u) {
	u->pressed = u->released = u->rpressed = u->rreleased = u->dbl = false;
	u->wheel = 0.0f;
	u->nkeys = u->nchars = 0;
}

static void play(App *a) {
	Kept k = g_kept[0];
	memmove(g_kept, g_kept + 1, sizeof *g_kept * (size_t)--g_nkept);
	Ui *u = &a->ui;
	clear_input(u);
	if (k.cmd[0]) { app_command(a, k.cmd); return; }
	u->mx = k.mx; u->my = k.my; u->mods = k.mods; u->press_x = k.press_x; u->press_y = k.press_y;
	u->down = k.down; u->rdown = k.rdown;
	u->pressed = k.pressed; u->released = k.released; u->rpressed = k.rpressed; u->rreleased = k.rreleased; u->dbl = k.dbl;
	u->wheel = k.wheel; u->nkeys = k.nkeys; u->nchars = k.nchars;
	memcpy(u->keys, k.keys, sizeof k.keys);
	memcpy(u->chars, k.chars, sizeof k.chars);
	g_played = true;
}

void app_later_frame(App *a) {
	Ui *u = &a->ui;
	if (g_played) { /* back to where the pointer is */
		POINT p;
		g_played = false;
		if (GetCursorPos(&p) && ScreenToClient(a->hwnd, &p)) { u->mx = p.x; u->my = p.y; }
	}
	bool busy = app_transform_busy(a);
	if (!busy && !g_nkept) return;
	bool panel_wheel = u->wheel != 0.0f && !rect_contains(a->canvas_r, u->mx, u->my);
	bool any = u->pressed || u->rpressed || u->nkeys > 0 || panel_wheel || (g_nkept && (u->released || u->rreleased || u->nchars > 0));
	if (any && busy && u->my >= a->canvas_r.y1 && !g_nkept) return; /* the status bar: Cancel */
	if (any && busy && app_later_settle(a)) return;
	if (any) { put_input(a); clear_input(u); }
	if (app_transform_busy(a) || !g_nkept) return;
	play(a);
	a->dirty_chrome = true;
	InvalidateRect(a->hwnd, NULL, FALSE);
}
