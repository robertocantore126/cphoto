#pragma once
#include "doc_text.h"
#include <stdio.h>

bool pcc_wr_text(FILE *f, const TextData *td);
bool pcc_rd_text(FILE *f, int ver, TextData *td);
/* io_look.c: Photo Look's parameters (format 22) */
bool pcc_wr_look(FILE *f, const Adjust *a);
bool pcc_rd_look(FILE *f, Adjust *a);
/* io_look.c: a Gradient Map's stops (format 23) */
bool pcc_wr_gradient_map(FILE *f, const Adjust *a);
bool pcc_rd_gradient_map(FILE *f, Adjust *a);
bool pcc_wr_path(FILE *f, const PathData *pd);
bool pcc_rd_path(FILE *f, PathData **out, int ver);
