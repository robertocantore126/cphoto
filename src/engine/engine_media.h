/* The brushes of the Paint mode: pencils and watercolors on PaintTool SAI's mixing engine (paint_sai.h), each a tip, a
 * paper and a way of mixing. engine_media.c: the stroke. engine_media_lib.c: the brushes and their papers. */
#ifndef PC_ENGINE_MEDIA_H
#define PC_ENGINE_MEDIA_H

#include "engine.h"
#include "paint_sai.h"

typedef struct {
	const char *name, *tip;     /* the button, and what it says when the pointer rests on it */
	const char *form, *texture; /* papers, by file name; NULL: none */
	float fringe;               /* how much color gathers along the edge of a wet stroke, 0..1 */
	SaiParams p;
} MediaBrush;

const MediaBrush *media_brush(int i);  /* 0 .. MEDIA_COUNT - 1 */
bool media_ready(int i);               /* its papers are here: the Sugimori brushes use textures cphoto may not ship */
void media_set_folder(const wchar_t *assets); /* where brushes\\ is, once at the start */
const SaiGray *media_paper(const char *name); /* read once, kept; NULL: not found */

void engine_media_init(Session *s);
bool engine_media_down(Session *s, double x, double y, float pressure, int mods);
void engine_media_move(Session *s, double x, double y, float pressure);
void engine_media_up(Session *s);
void engine_media_cancel(Session *s);

/* engine_area.c: the closed shape at (x, y), whatever layer its lines are on. False, with a message, when it is open.
 * pencil: its line is soft and may have small gaps. */
bool session_area_fill(Session *s, double x, double y, bool pencil); /* with fg, on the active layer */
bool session_area_select(Session *s, double x, double y, SelOp op);

#endif
