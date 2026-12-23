/* A brush stroke on the active layer: each pointer sample, and the end of it (engine.c has the press). */
#define PC_MEM_TAG MEM_STROKE
#include "engine.h"
#include "compose.h"
#include "doc_recipe.h"
#include "raster_defer.h"
#include "trace/trace.h"

/* Effects are made from the whole layer when the pen lifts, so nothing is left for later there. */
void engine_brush_add(Session *s, StrokePoint p) {
	Document *d = s->doc;
	Layer *l = doc_active_mut(d);
	if (!engine_layer_has_fx(l)) stroke_set_view(&s->stroke, s->cache.view_rect, compose_gpu_view_shown_step());
	Rect r = rect_isect(stroke_add(&s->stroke, p, s->stroke.mask_mode ? &l->mask : &l->pixels), doc_bounds(d));
	if (rect_is_empty(r)) return;
	cache_invalidate_layer(&s->cache, d, l, r);
	s->damage = rect_union(s->damage, r);
}

void engine_brush_up(Session *s) {
	Document *d = s->doc;
	const Layer *l = doc_active(d);
	PC_ZONE_BEGIN("tool.up.stroke_commit", CAT_CPU);
	bool painted = s->stroke.ndabs > 0;
	s->has_last_paint = true;
	s->last_paint_x = s->stroke.last.x;
	s->last_paint_y = s->stroke.last.y;
	Tool t = s->drag_tool;
	if (painted) {
		PC_ZONE_BEGIN_ID(fd, "tool.up.fade", CAT_CPU);
		session_record_fade(s, l, &s->stroke.pre, s->stroke.mask_mode);
		PC_ZONE_END_ID(fd);
	}
	PC_ZONE_BEGIN_ID(se, "tool.up.stroke_end", CAT_CPU);
	bool minis, left = stroke_left_tiles(&s->stroke, &minis), mask = s->stroke.mask_mode;
	stroke_end(&s->stroke);
	if (left) { /* the rest of a big brush's stroke, while nothing else wants the cores */
		defer_fill(mask ? &l->mask : &l->pixels);
		if (minis) layer_recipe_shown(l); /* session_pixels_poll draws it again from the real pixels */
	}
	PC_ZONE_END_ID(se);
	if (painted) {
		PC_ZONE_BEGIN_ID(fx, "tool.up.fx_refresh", CAT_CPU);
		session_refresh_layer_fx(s, doc_active_mut(d));
		PC_ZONE_END_ID(fx);
		PC_ZONE_BEGIN_ID(hp, "tool.up.history", CAT_CPU);
		history_push(s, tool_name(t));
		PC_ZONE_END_ID(hp);
	}
	PC_ZONE_END();
}
