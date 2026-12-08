/* Parameter structs of the dialog shells. Each gui_dlg_<name>_ok is empty on purpose: it is where
 * the engine command behind the dialog goes when the feature arrives, and the shell then turns
 * itself on (the menu item calls it, so the entry is live). */
#ifndef PC_GUI_DLG_STUBS_H
#define PC_GUI_DLG_STUBS_H

#include "app.h"

typedef struct { int kind; float opacity, angle, scale; int mode; bool preserve; float color[4]; } FillParams;
typedef struct { float width, opacity; int position, mode; float color[4]; } StrokeParams;
typedef struct { float radius; bool canvas_bounds; } FeatherParams;
typedef struct {
	int select_kind, preview;
	float fuzziness, range;
	bool localized, invert;
	float color[4];
	ColorRangeSample samples[CR_MAX_SAMPLES];
	int nsamples;
	bool has_box;              /* the Lab box the samples span (ColorRangeOptions) */
	float box_lo[3], box_hi[3];
} ColorRangeParams;
typedef struct { int format, quality, scale; float width, height; } ExportParams;
typedef struct { int tab, language, ui_scale; bool auto_update; } PrefsParams;
typedef struct { char name[96]; int mode, color; float opacity; } GroupParams;
typedef struct { float color[4]; } SolidParams;
typedef struct { float scale, angle, opacity; int mode; char name[64]; } PatternParams;

void gui_dlg_fill_ok(App *a, const FillParams *p);
void gui_dlg_stroke_ok(App *a, const StrokeParams *p);
void gui_dlg_feather_ok(App *a, const FeatherParams *p);
void gui_dlg_color_range_ok(App *a, const ColorRangeParams *p);
void gui_dlg_export_ok(App *a, const ExportParams *p);
void gui_dlg_prefs_ok(App *a, const PrefsParams *p);
void gui_dlg_new_group_ok(App *a, const GroupParams *p);
void gui_dlg_solid_ok(App *a, const SolidParams *p);
void gui_dlg_pattern_ok(App *a, const PatternParams *p);

#endif
