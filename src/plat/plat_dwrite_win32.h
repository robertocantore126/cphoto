#pragma once
#include "doc_text.h"

typedef struct {
	float x, y, w, h;
} PlatTextRect;

bool plat_text_fonts(const char ***out_names, int *out_count);
bool plat_text_rasterize(const TextData *td, float doc_dpi, uint8_t **out_rgba, int *out_w, int *out_h, int *out_x, int *out_y);
/* The glyph outlines of td's DirectWrite layout (runs, wrapping, vertical, warp) as path anchors. */
bool plat_text_glyph_path(const TextData *td, float doc_dpi, PathData *out);
bool plat_text_cursor_rect(const TextData *td, float doc_dpi, size_t byte_pos, float *out_x, float *out_y, float *out_h);
bool plat_text_hit_test(const TextData *td, float doc_dpi, float local_x, float local_y, size_t *out_byte_pos);
bool plat_text_sel_rects(const TextData *td, float doc_dpi, size_t start, size_t end, PlatTextRect *out_rects, int max_rects, int *out_count);
bool plat_text_move_line(const TextData *td, float doc_dpi, size_t byte_pos, int dir, float *io_x, size_t *out_byte_pos);
