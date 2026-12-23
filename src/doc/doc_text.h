#pragma once
#include "doc.h"

enum {
	TEXT_STYLE_FONT      = 1u << 0,
	TEXT_STYLE_SIZE      = 1u << 1,
	TEXT_STYLE_BOLD      = 1u << 2,
	TEXT_STYLE_ITALIC    = 1u << 3,
	TEXT_STYLE_UNDERLINE = 1u << 4,
	TEXT_STYLE_STRIKE    = 1u << 5,
	TEXT_STYLE_TRACKING  = 1u << 6,
	TEXT_STYLE_COLOR     = 1u << 7,
	TEXT_STYLE_ALL       = 0xFFu
};

enum {
	TEXT_PARA_ALIGN        = 1u << 0,
	TEXT_PARA_SPACE_BEFORE = 1u << 1,
	TEXT_PARA_SPACE_AFTER  = 1u << 2,
	TEXT_PARA_LEADING      = 1u << 3,
	TEXT_PARA_BULLET       = 1u << 4,
	TEXT_PARA_ALL          = 0x1Fu
};

void text_data_init(TextData *td);
void text_data_free(TextData *td);
void text_data_copy(TextData *dst, const TextData *src);

void text_run_from_defaults(const TextData *td, TextRun *out);
void text_set_plain(TextData *td, const char *utf8);
void text_insert(TextData *td, size_t pos, const char *utf8, size_t len, const TextRun *style);
void text_delete(TextData *td, size_t start, size_t end);
void text_apply_style(TextData *td, size_t start, size_t end, const TextRun *style, uint32_t mask);
void text_apply_para(TextData *td, size_t start, size_t end, const TextPara *para, uint32_t mask);
void text_sync_paras(TextData *td);
void text_style_at(const TextData *td, size_t pos, TextRun *out);
int text_para_index(const TextData *td, size_t pos);

size_t text_utf8_prev(const char *s, size_t pos);
size_t text_utf8_next(const char *s, size_t len, size_t pos);
size_t text_utf8_word_prev(const char *s, size_t pos);
size_t text_utf8_word_next(const char *s, size_t len, size_t pos);
size_t text_utf8_line_start(const char *s, size_t pos);
size_t text_utf8_line_end(const char *s, size_t len, size_t pos);
