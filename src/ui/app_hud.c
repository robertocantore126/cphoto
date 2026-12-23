/* The tracer's live readout (F12) and trace capture (Ctrl+Alt+P), docs/RULES.md 2.3. */
#define PC_MEM_TAG MEM_UI
#include "app.h"
#include "plat.h"
#include "trace/trace.h"
#include <stdio.h>
#include <direct.h>
#include <time.h>
#include <commdlg.h>

#define HUD_ZONES 14

static double mb(int64_t b) { return b / 1048576.0; }

static int hud_line(App *a, Rect panel, int y, const char *text, Color c) {
	Ui *u = &a->ui;
	int lh = S(u, 15);
	draw_text(&u->fb, rect_make(panel.x0 + S(u, 10), y, panel.x1 - S(u, 8), y + lh), text, FONT_MONO, c, ALIGN_LEFT);
	return y + lh;
}

static int pct(int64_t hit, int64_t miss) { return hit + miss ? (int)(100 * hit / (hit + miss)) : 100; }

/* The zones of the last frame, slowest first. */
static int sorted_zones(ZoneSite **out, int cap) {
	int n = 0;
	for (ZoneSite *s = trace_sites(); s; s = s->next) {
		if (!s->last_count && s->avg_ms < 0.005) continue;
		if (n < cap) out[n++] = s;
		else if (s->last_ticks > out[cap - 1]->last_ticks) out[cap - 1] = s;
		for (int i = n - 1; i > 0 && out[i]->last_ticks > out[i - 1]->last_ticks; i--) {
			ZoneSite *t = out[i]; out[i] = out[i - 1]; out[i - 1] = t;
		}
	}
	return n;
}

static int hud_draw_gpu(App *a, Rect p, int y, Color head, Color hi, Color lo) {
	Ui *u = &a->ui;
	PlatGpu *g = plat_present_gpu();
	if (!g) g = plat_gpu_shared();
	if (!g) return y;
	char t[200];
	PlatGpuTiming gt;
	plat_gpu_timer_stats(g, &gt);
	y = hud_line(a, p, y + S(u, 4), "GPU (timestamp queries)     ms     avg   spans", head);
	snprintf(t, sizeof t, "upload  %6.2f ms (avg %5.2f, %u)   compose %6.2f ms (avg %5.2f, %u)",
		gt.last_ms[GPU_TIMER_UPLOAD], gt.avg_ms[GPU_TIMER_UPLOAD], gt.last_count[GPU_TIMER_UPLOAD],
		gt.last_ms[GPU_TIMER_COMPOSE], gt.avg_ms[GPU_TIMER_COMPOSE], gt.last_count[GPU_TIMER_COMPOSE]);
	y = hud_line(a, p, y, t, hi);
	snprintf(t, sizeof t, "present %6.2f ms (avg %5.2f, %u)   frames %llu",
		gt.last_ms[GPU_TIMER_PRESENT], gt.avg_ms[GPU_TIMER_PRESENT], gt.last_count[GPU_TIMER_PRESENT],
		(unsigned long long)gt.frames);
	y = hud_line(a, p, y, t, lo);
	uint64_t used = 0, budget = 0, ded = 0;
	if (plat_gpu_vram_info(g, &used, &budget, &ded)) {
		snprintf(t, sizeof t, "VRAM    %.0f / %.0f MB budget   (%.0f MB dedicated)",
			mb((int64_t)used), mb((int64_t)budget), mb((int64_t)ded));
		y = hud_line(a, p, y, t, hi);
	}
	snprintf(t, sizeof t, "pools   layer %.1f MB   view %.1f MB",
		trace_gauge_last(G_GPU_LAYER_MB), trace_gauge_last(G_GPU_VIEW_MB));
	y = hud_line(a, p, y, t, lo);
	return y;
}

void app_draw_hud(App *a) {
	Ui *u = &a->ui;
	Fb *fb = &u->fb;
	int w = S(u, 520), h = S(u, 745);
	Rect p = rect_xywh(a->canvas_r.x1 - w - S(u, 10), a->canvas_r.y0 + S(u, 10), w, h);
	fb_set_clip(fb, a->canvas_r);
	fill_rrect(fb, p, u->t.radius * 2, rgba(20, 20, 20, 225));
	Color hi = rgb(240, 240, 240), lo = rgb(170, 170, 170), head = rgb(110, 175, 250);
	char t[200];
	int y = p.y0 + S(u, 8);
	/* lines with values stay ASCII: gfx_text.c draws those glyph by glyph, outside the string cache */
	snprintf(t, sizeof t, "frame %.2f ms   input latency %.2f ms", a->frame_ms, trace_gauge_last(G_INPUT_LATENCY_MS));
	if (trace_capture_active())
		draw_text(fb, rect_make(p.x0, y, p.x1 - S(u, 8), y + S(u, 15)), "\xE2\x97\x8F REC", FONT_MONO, rgb(250, 120, 100), ALIGN_RIGHT);
	y = hud_line(a, p, y, t, hi);
	app_state_describe(a, t, sizeof t); /* overlay, gesture, edit mode, ticks (app_state.c) */
	y = hud_line(a, p, y, t, lo);

	y = hud_line(a, p, y + S(u, 4), "ZONES (last frame)          ms    calls     max    avg    peak", head);
	ZoneSite *z[HUD_ZONES];
	int nz = sorted_zones(z, HUD_ZONES);
	int64_t zones_total = 0;
	for (ZoneSite *s = trace_sites(); s; s = s->next) zones_total += s->last_count;
	for (int i = 0; i < nz; i++) {
		snprintf(t, sizeof t, "%-24.24s %7.2f %7lld %7.2f %6.2f %7.2f", z[i]->name, trace_ticks_ms(z[i]->last_ticks), z[i]->last_count,
			trace_ticks_ms(z[i]->last_max_ticks), z[i]->avg_ms, trace_ticks_ms(z[i]->peak_ticks));
		y = hud_line(a, p, y, t, i < 3 ? hi : lo);
	}

	y = hud_line(a, p, y + S(u, 4), "TILES / CACHES (last frame)", head);
	snprintf(t, sizeof t, "composed %lld   mip %lld   created %lld   COW %lld   freed %lld",
		trace_counter_last(C_TILES_COMPOSED), trace_counter_last(C_MIP_TILES), trace_counter_last(C_TILE_CREATED),
		trace_counter_last(C_TILE_COW_COPY), trace_counter_last(C_TILE_FREED));
	y = hud_line(a, p, y, t, lo);
	int64_t ch = trace_counter_last(C_COMP_CACHE_HIT), cm = trace_counter_last(C_COMP_CACHE_MISS);
	int64_t ih = trace_counter_last(C_ICON_HIT), im = trace_counter_last(C_ICON_MISS);
	snprintf(t, sizeof t, "composite cache %d%% hit (%lld/%lld)   icons %d%% hit (%lld miss)", pct(ch, cm), ch, ch + cm, pct(ih, im), im);
	y = hud_line(a, p, y, t, lo);
	int64_t ah = trace_counter_last(C_ADJ_LUT_HIT), am = trace_counter_last(C_ADJ_LUT_MISS);
	snprintf(t, sizeof t, "adjustment px %lld   curve tables %d%% hit (%lld rebuilt)", trace_counter_last(C_ADJUST_PIXELS), pct(ah, am), am);
	y = hud_line(a, p, y, t, lo);
	snprintf(t, sizeof t, "dabs %lld   stroke px %lld   canvas px %lld   thumb px %lld", trace_counter_last(C_DABS),
		trace_counter_last(C_STROKE_PIXELS), trace_counter_last(C_CANVAS_PIXELS), trace_counter_last(C_THUMB_PIXELS));
	y = hud_line(a, p, y, t, lo);
	snprintf(t, sizeof t, "commands %lld   history %.1f MB (pushes %lld, expired %lld)   input %lld", trace_counter_last(C_COMMANDS),
		mb((int64_t)trace_gauge_last(G_HISTORY_BYTES)), trace_counter_last(C_HISTORY_PUSH), trace_counter_total(C_HIST_EXPIRED), trace_counter_last(C_INPUT_EVENTS));
	y = hud_line(a, p, y, t, lo);

	y = hud_line(a, p, y + S(u, 4), "MEMORY                live MB   peak MB   allocs   frees", head);
	for (int m = 0; m < MEM_COUNT; m++) {
		MemStats st;
		pc_mem_stats((MemTag)m, &st);
		if (!st.allocs) continue;
		snprintf(t, sizeof t, "%-18s %9.1f %9.1f %8lld %7lld", mem_tag_name((MemTag)m), mb(st.live), mb(st.peak), st.allocs, st.frees);
		y = hud_line(a, p, y, t, lo);
	}
	MemStats tot;
	pc_mem_total(&tot);
	PlatMemory pm;
	plat_process_memory(&pm);
	snprintf(t, sizeof t, "%-18s %9.1f %9.1f %8lld %7lld", "total (allocator)", mb(tot.live), mb(tot.peak), tot.allocs, tot.frees);
	y = hud_line(a, p, y, t, hi);
	snprintf(t, sizeof t, "process private %.1f MB (peak %.1f)   working set %.1f MB", mb((int64_t)pm.private_bytes),
		mb((int64_t)pm.peak_private_bytes), mb((int64_t)pm.working_set));
	y = hud_line(a, p, y, t, hi);
	snprintf(t, sizeof t, "allocs this frame %lld (%.2f MB)   frees %lld", trace_counter_last(C_ALLOCS),
		mb(trace_counter_last(C_ALLOC_BYTES)), trace_counter_last(C_FREES));
	y = hud_line(a, p, y, t, lo);
	SpillStats ss;
	spill_stats(&ss);
	snprintf(t, sizeof t, "tiles %.0f / %.0f MB budget (peak %.0f)   tree %.1f / %.0f MB   scratch %.0f MB%s", mb(ss.resident), mb(ss.budget),
		mb(ss.peak_resident), mb((int64_t)a->s.cache.tree.bytes), mb((int64_t)a->s.cache.tree.budget),
		mb(ss.scratch_used), ss.active ? "" : ss.paused ? "   PAUSED" : "   off");
	y = hud_line(a, p, y, t, ss.paused || ss.failed ? rgb(250, 120, 100) : hi);
	snprintf(t, sizeof t, "packed in RAM %.0f MB (%lld packed, %lld unpacked)", mb(ss.packed_bytes), ss.packs, ss.unpacks);
	y = hud_line(a, p, y, t, lo);
	snprintf(t, sizeof t, "spill: %lld out, %lld back, %lld waits (frame %lld/%lld/%lld)%s", ss.evictions, ss.reloads, ss.waits,
		trace_counter_last(C_SPILL_EVICT), trace_counter_last(C_SPILL_RELOAD), trace_counter_last(C_SPILL_WAIT), ss.failed ? "   READ FAILED" : "");
	y = hud_line(a, p, y, t, lo);
	y = hud_draw_gpu(a, p, y, head, hi, lo);

	y = hud_line(a, p, y + S(u, 4), "TRACER", head);
	double over = zones_total * trace_zone_cost_ns() / 1e6;
	snprintf(t, sizeof t, "%lld zones/frame x %.0f ns = %.3f ms (%.1f%% of the frame)   CPU side only", zones_total,
		trace_zone_cost_ns(), over, a->frame_ms > 0 ? 100.0 * over / a->frame_ms : 0.0);
	y = hud_line(a, p, y, t, lo);
	y = hud_line(a, p, y, "F12 hide   Ctrl+Alt+P record a trace for ui.perfetto.dev", lo);
	int by = y + S(u, 4), bh = S(u, 22);
	Rect r_rec = rect_xywh(p.x0 + S(u, 10), by, S(u, 110), bh);
	Rect r_dl = rect_xywh(r_rec.x1 + S(u, 8), by, S(u, 130), bh);
	if (ui_text_button(u, uid("hud.rec", 0), r_rec, trace_capture_active() ? "Stop & Save" : "Record Trace", trace_capture_active(), true))
		app_toggle_capture(a);
	if (ui_text_button(u, uid("hud.dl", 0), r_dl, "Download JSON", false, true))
		app_download_trace_json(a);
	fb_reset_clip(fb);
}

void app_toggle_hud(App *a) {
	a->hud = !a->hud;
	if (!trace_capture_active()) trace_set_enabled(a->hud);
}

void app_toggle_capture(App *a) {
	if (!trace_capture_active()) {
		trace_capture_start();
		snprintf(a->s.status, sizeof a->s.status, "Recording a trace: Ctrl+Alt+P again to stop");
		return;
	}
	/* traces/ next to the executable (assets/ lives there too) */
	wchar_t dir[MAX_PATH], path[MAX_PATH];
	swprintf(dir, MAX_PATH, L"%s", a->ui.asset_dir);
	wchar_t *slash = wcsrchr(dir, L'\\');
	if (slash) *slash = 0;
	wcsncat(dir, L"\\traces", sizeof dir / sizeof dir[0] - wcslen(dir) - 1);
	_wmkdir(dir);
	time_t now = time(NULL);
	struct tm tm;
	localtime_s(&tm, &now);
	swprintf(path, MAX_PATH, L"%s\\%04d%02d%02d-%02d%02d%02d.json", dir, tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
	char summary[160], p8[MAX_PATH * 2];
	bool ok = trace_capture_stop(path, summary, sizeof summary);
	if (!a->hud) trace_set_enabled(false);
	plat_utf16_to_utf8(path, p8, sizeof p8);
	snprintf(a->s.status, sizeof a->s.status, ok ? "%s -> %s (open in ui.perfetto.dev)" : "%s", summary, p8);
}

void app_download_trace_json(App *a) {
	if (!a) return;
	wchar_t path[MAX_PATH];
	time_t now = time(NULL);
	struct tm tm;
	localtime_s(&tm, &now);
	swprintf(path, MAX_PATH, L"cphoto-trace-%04d%02d%02d-%02d%02d%02d.json",
		tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
	OPENFILENAMEW ofn = { sizeof ofn };
	ofn.hwndOwner = a->hwnd;
	ofn.lpstrFilter = L"Chrome / Perfetto Trace JSON (*.json)\0*.json\0All Files\0*.*\0";
	ofn.lpstrDefExt = L"json";
	ofn.lpstrFile = path;
	ofn.nMaxFile = MAX_PATH;
	ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
	if (!GetSaveFileNameW(&ofn)) return;
	char summary[160], p8[MAX_PATH * 2];
	bool ok = trace_export_json(path, summary, sizeof summary);
	if (!a->hud && !trace_capture_active()) trace_set_enabled(false);
	plat_utf16_to_utf8(path, p8, sizeof p8);
	snprintf(a->s.status, sizeof a->s.status, ok ? "%s -> %s (open in ui.perfetto.dev)" : "%s", summary, p8);
	app_post_toast(a, ok ? "Trace JSON Saved" : "Trace Export Failed", summary, !ok);
}
