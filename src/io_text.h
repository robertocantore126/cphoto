#pragma once
#include "doc_text.h"
#include <stdio.h>

bool pcc_wr_text(FILE *f, const TextData *td);
bool pcc_rd_text(FILE *f, int ver, TextData *td);
bool pcc_wr_path(FILE *f, const PathData *pd);
bool pcc_rd_path(FILE *f, PathData **out, int ver);
