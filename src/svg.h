/* A small SVG rasterizer for PhotoCraft's icon set (Lucide-style 24x24 stroke icons): path (all
 * commands incl. arcs), line, circle, ellipse, rect (rx), polyline, polygon, stroke-dasharray,
 * currentColor fills and a horizontal linear-gradient fill. Output is an alpha mask, tinted when
 * drawn (the same "white icons, tinted per use" scheme as ui-egui icons.rs). */
#ifndef PC_SVG_H
#define PC_SVG_H

#include "base.h"

/* Renders svg text into size*size alpha bytes. stroke_width replaces the root stroke-width
 * (PhotoCraft draws its icons at 1.75). Returns false if nothing could be parsed. */
bool svg_render(const char *svg, int size, float stroke_width, uint8_t *out);

#endif
