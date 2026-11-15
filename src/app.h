/* The desktop shell: PhotoCraft's Pro workspace (menu bar, options bar, two-column toolbar,
 * document tab, canvas, right dock with Color / History / Layers, status bar). */
#ifndef PC_APP_H
#define PC_APP_H

#include "ui.h"
#include "engine.h"

/* What the canvas buffer was drawn for: any difference means a full redraw. */
typedef struct {
	double zoom, panx, pany;
	Rect cr;
	uint64_t doc_id;
	int dw, dh;
	const void *lvl0;
	Color bg;
	float sc;
} CanvasView;

typedef struct App {
	Ui ui;
	Session s;
	HWND hwnd;
	int theme;

	/* view: screen = (doc - pan) * zoom + canvas origin */
	double zoom, panx, pany;
	bool view_fitted;
	Rect canvas_r;

	/* canvas pointer */
	bool canvas_drag;
	bool hand_drag, zoom_drag;
	double hand_sx, hand_sy, pan0x, pan0y;
	bool space;
	bool pen_active;
	float pressure;

	/* menus */
	int menu_open;
	Rect menu_bar;

	/* color panel */
	int color_target;   /* 0 foreground, 1 background */
	float hsv[3];
	bool hsv_drag;

	/* layers */
	int rename_index;
	char rename_buf[96];
	int drag_layer, drag_target;
	bool layer_dragging;
	int layer_scroll;
	float opacity_live, fill_live;

	/* dialogs */
	int dialog;          /* 0 none, 1 new document, 2 a filter, 3 Layer Style */
	float new_w, new_h;
	int new_bg;
	/* the filter dialog, kept between uses as Photoshop's dialogs are */
	int filter;          /* FilterKind */
	float f_radius, f_amount, f_threshold;
	int f_gauss, f_mono, f_seed;
	int f_seen;          /* a bit per filter: its defaults have been put in place */
	/* the Layer Style dialog (app_fx.c) */
	int fx_layer;        /* layer index being styled */
	int fx_page;         /* -1 Blending Options, else FxKind */
	bool fx_preview;     /* live canvas preview while editing */
	Fx fx_saved;         /* snapshot of layer->fx when dialog opened (restored on Cancel) */
	BlendMode fx_saved_blend;
	float fx_saved_op, fx_saved_fill;

	/* Properties panel (app_props.c) */
	bool show_props;
	int props_tab;       /* 0 Properties, 1 Adjustments */
	int adj_channel;     /* Levels/Curves: 0 composite, 1..3 red, green, blue; Color Balance: the tone */
	int props_scroll;    /* rows scrolled under the header, in pixels */
	int adj_range;       /* Hue/Saturation: 0 Master, 1..6 reds .. magentas */
	int curve_point;     /* Curves: the selected point of the selected channel */
	bool curve_drag;     /* Curves: a point is being dragged */

	/* selection outline cache (doc-sized, 1 = inside) */
	uint8_t *selmask;
	int selw, selh;
	int ants_phase;
	bool ants_timer;

	double frame_ms;
	bool hud;            /* F12: the tracer's live readout */

	/* canvas view buffer (app_canvas.c) */
	uint32_t *cbuf;
	int cbw, cbh;
	CanvasView cview;
	uint32_t *ants;      /* screen pixels of the selection outline, (y << 16) | x */
	int nants, capants;
	bool ants_valid;
	bool verify_canvas;  /* --verify-canvas */
} App;

static inline double app_to_doc_x(const App *a, double sx) { return (sx - a->canvas_r.x0) / a->zoom + a->panx; }
static inline double app_to_doc_y(const App *a, double sy) { return (sy - a->canvas_r.y0) / a->zoom + a->pany; }
static inline double app_to_scr_x(const App *a, double dx) { return (dx - a->panx) * a->zoom + a->canvas_r.x0; }
static inline double app_to_scr_y(const App *a, double dy) { return (dy - a->pany) * a->zoom + a->canvas_r.y0; }

/* app_canvas.c */
void app_render_canvas(App *a);
void app_draw_overlays(App *a);

/* app_props.c: the Properties | Adjustments group and the Layers footer's adjustment menu */
void app_draw_properties_panel(App *a, Rect body);
void app_adjustment_menu_button(App *a, Rect r);

/* app_props_curves.c: Curves' graph editor and the selected point's Input/Output fields */
void app_props_curves(App *a, Rect body, Rect content, int *y, Adjust *next, bool *changed, bool *commit);

/* app_fx.c: the Layers footer's fx menu, effect sub-rows and the Layer Style dialog */
void app_fx_menu_button(App *a, Rect r);
void app_open_fx_dialog(App *a, int layer_index, int page);
void app_draw_fx_dialog(App *a);
bool app_fx_can_style(const Session *s);
void app_layer_row_clicks(App *a, int i, Layer *l, Rect th, Rect mth, Rect nr);
int app_layer_fx_subrows(const Layer *l);
void app_draw_layer_fx_badge(App *a, Rect row, int layer_index, Layer *l, int *right_x);
int app_draw_layer_fx_rows(App *a, Rect list, int x0, int y, int w, int layer_index, Layer *l);

/* app_hud.c: tracer HUD and trace capture */
void app_draw_hud(App *a);
void app_toggle_hud(App *a);
void app_toggle_capture(App *a);

/* app_menus.c & app_image.c: modular menu data, shortcuts and dialogs */
int app_menu_count(void);
const char *app_menu_title(int m);
const char *app_menu_item(int m, int i, const char **cmd, bool *sep);
const char *app_extra_shortcut(const char *id);
bool app_extra_menu_enabled(App *a, const char *id);
bool app_extra_menu_checked(App *a, const char *id);
bool app_extra_command(App *a, const char *id);
void app_extra_dialog(App *a);
bool app_extra_key(App *a, int vk, int mods);

void app_init(App *a, HWND hwnd, float dpi_scale);
void app_frame(App *a);                   /* lay out, handle input, draw into a->ui.fb */
void app_set_scale(App *a, float scale);

/* Canvas pointer from the window procedure (client coordinates). Returns true if the canvas took it. */
bool app_canvas_press(App *a, int sx, int sy, int button, float pressure, int mods, bool pen);
void app_canvas_motion(App *a, double sx, double sy, float pressure, int mods);
void app_canvas_release(App *a, int sx, int sy, int mods);
bool app_canvas_wants(App *a, int sx, int sy);
void app_wheel(App *a, int sx, int sy, float delta, int mods, bool horizontal);
bool app_key(App *a, int vk, int mods);   /* global shortcuts; true if handled */
void app_key_up(App *a, int vk);
bool app_char(App *a, wchar_t c);
void app_tick(App *a);                    /* marching ants */
void app_fit(App *a);
void app_zoom_at(App *a, double factor_or_level, int sx, int sy, bool absolute);
void app_command(App *a, const char *id);
bool app_wants_close(App *a);
void app_after_document(App *a);
bool app_cursor_hidden(void);

#endif
