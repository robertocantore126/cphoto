/* Shape layers in .pcc files (io_shape.c). */
#ifndef PC_IO_SHAPE_H
#define PC_IO_SHAPE_H

#include "io.h"
#include <stdio.h>

bool pcc_shape_is_26(const ShapeData *s);  /* has what only a .pcc 26 can hold */
bool pcc_doc_is_26(const Document *d);
bool pcc_wr_shape(FILE *f, const ShapeData *sh);
ShapeData *pcc_rd_shapes(FILE *f, int ver, bool is_26, bool *ok); /* never NULL, also where it fails */

#endif
