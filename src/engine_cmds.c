/* Extra command registry entries for M1-M4 commands (engine_image, tools, select, edit, etc.). */
#define PC_MEM_TAG MEM_DOC
#include "engine.h"

static bool has_doc(Session *s) { return s && s->doc != NULL; }
static bool has_sel(Session *s) { return s && s->doc && s->doc->has_selection; }

static void c_rot_180(Session *s) { session_rotate_canvas_90(s, 2); }
static void c_rot_90cw(Session *s) { session_rotate_canvas_90(s, 1); }
static void c_rot_90ccw(Session *s) { session_rotate_canvas_90(s, 3); }
static void c_reveal_all(Session *s) { session_reveal_all(s); }
static void c_mode_rgb(Session *s) { session_convert_mode(s, MODE_RGB); }
static void c_mode_gray(Session *s) { session_convert_mode(s, MODE_GRAYSCALE); }
static void c_bits8(Session *s) { session_convert_depth(s, SAMPLE_U8); }
static void c_bits16(Session *s) { session_convert_depth(s, SAMPLE_U16); }
static void c_bits32(Session *s) { session_convert_depth(s, SAMPLE_F32); }
static void c_crop_sel(Session *s) {
	if (!s || !s->doc || !s->doc->has_selection) return;
	Rect r = sel_bounds(s->doc);
	if (!rect_is_empty(r)) session_crop_rect(s, r, true, false, "Crop");
}

const Command EXTRA_COMMANDS[] = {
	{ "image.mode.rgb", "RGB Color", "", c_mode_rgb, has_doc },
	{ "image.mode.grayscale", "Grayscale", "", c_mode_gray, has_doc },
	{ "image.mode.bits8", "8 Bits/Channel", "", c_bits8, has_doc },
	{ "image.mode.bits16", "16 Bits/Channel", "", c_bits16, has_doc },
	{ "image.mode.bits32", "32 Bits/Channel", "", c_bits32, has_doc },
	{ "image.crop", "Crop", "", c_crop_sel, has_sel },
	{ "image.rotation.180", "Rotate Canvas 180", "", c_rot_180, has_doc },
	{ "image.rotation.90cw", "Rotate Canvas 90 Clockwise", "", c_rot_90cw, has_doc },
	{ "image.rotation.90ccw", "Rotate Canvas 90 Counter Clockwise", "", c_rot_90ccw, has_doc },
	{ "image.revealAll", "Reveal All", "", c_reveal_all, has_doc },
};
const int EXTRA_COMMAND_COUNT = (int)(sizeof EXTRA_COMMANDS / sizeof EXTRA_COMMANDS[0]);
