/* Rich text model: styled runs, paragraphs, and UTF-8 editing helpers (L1). */
#define PC_MEM_TAG MEM_DOC
#include "doc_text.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static void ensure_text_cap(TextData *td, size_t need) {
	if (need <= td->text_cap) return;
	size_t cap = td->text_cap ? td->text_cap : 64;
	while (cap < need) cap *= 2;
	td->text = xrealloc(td->text, cap);
	td->text_cap = cap;
}

static void ensure_runs_cap(TextData *td, int need) {
	if (need <= td->cap_runs) return;
	int cap = td->cap_runs ? td->cap_runs : 8;
	while (cap < need) cap *= 2;
	td->runs = xrealloc(td->runs, (size_t)cap * sizeof(TextRun));
	td->cap_runs = cap;
}

static void ensure_paras_cap(TextData *td, int need) {
	if (need <= td->cap_paras) return;
	int cap = td->cap_paras ? td->cap_paras : 8;
	while (cap < need) cap *= 2;
	td->paras = xrealloc(td->paras, (size_t)cap * sizeof(TextPara));
	td->cap_paras = cap;
}

static bool runs_equal(const TextRun *a, const TextRun *b) {
	return strcmp(a->font_family, b->font_family) == 0 &&
		fabsf(a->font_size - b->font_size) < 1e-4f &&
		a->bold == b->bold && a->italic == b->italic &&
		a->underline == b->underline && a->strikethrough == b->strikethrough &&
		fabsf(a->tracking - b->tracking) < 1e-4f &&
		fabsf(a->color[0] - b->color[0]) < 1e-4f &&
		fabsf(a->color[1] - b->color[1]) < 1e-4f &&
		fabsf(a->color[2] - b->color[2]) < 1e-4f &&
		fabsf(a->color[3] - b->color[3]) < 1e-4f;
}

static void normalize_runs(TextData *td) {
	int w = 0;
	for (int i = 0; i < td->nruns; i++) {
		TextRun r = td->runs[i];
		if (r.end <= r.start) continue;
		if (w > 0 && td->runs[w - 1].end == r.start && runs_equal(&td->runs[w - 1], &r)) {
			td->runs[w - 1].end = r.end;
		} else {
			td->runs[w++] = r;
		}
	}
	td->nruns = w;
}

void text_run_from_defaults(const TextData *td, TextRun *out) {
	memset(out, 0, sizeof *out);
	snprintf(out->font_family, sizeof out->font_family, "%s",
		td->font_family[0] ? td->font_family : "Segoe UI");
	out->font_size = td->font_size > 0.0f ? td->font_size : 48.0f;
	out->bold = td->bold;
	out->italic = td->italic;
	out->underline = td->underline;
	out->strikethrough = td->strikethrough;
	out->tracking = td->tracking;
	memcpy(out->color, td->color, sizeof out->color);
}

void text_data_init(TextData *td) {
	memset(td, 0, sizeof *td);
	td->refs = 1;
	ensure_text_cap(td, 64);
	td->text[0] = 0;
	snprintf(td->font_family, sizeof td->font_family, "Segoe UI");
	td->font_size = 48.0f;
	td->leading = 1.2f;
	td->color[3] = 1.0f;
	td->mat[0] = 1.0; td->mat[1] = 0.0;
	td->mat[2] = 0.0; td->mat[3] = 1.0;
	td->has_persp = false;
	td->persp[0] = 1.0; td->persp[4] = 1.0; td->persp[8] = 1.0;
	text_sync_paras(td);
}

void text_data_free(TextData *td) {
	if (!td) return;
	xfree(td->text);
	xfree(td->runs);
	xfree(td->paras);
	td->text = NULL;
	td->runs = NULL;
	td->paras = NULL;
	td->text_len = td->text_cap = 0;
	td->nruns = td->cap_runs = 0;
	td->nparas = td->cap_paras = 0;
}

void text_data_copy(TextData *dst, const TextData *src) {
	text_data_free(dst);
	*dst = *src;
	dst->refs = 1;
	dst->text = NULL; dst->text_cap = 0;
	dst->runs = NULL; dst->cap_runs = 0;
	dst->paras = NULL; dst->cap_paras = 0;
	ensure_text_cap(dst, src->text_len + 1);
	if (src->text && src->text_len > 0) memcpy(dst->text, src->text, src->text_len);
	dst->text[src->text_len] = 0;
	dst->text_len = src->text_len;
	if (src->nruns > 0 && src->runs) {
		ensure_runs_cap(dst, src->nruns);
		memcpy(dst->runs, src->runs, (size_t)src->nruns * sizeof(TextRun));
		dst->nruns = src->nruns;
	}
	if (src->nparas > 0 && src->paras) {
		ensure_paras_cap(dst, src->nparas);
		memcpy(dst->paras, src->paras, (size_t)src->nparas * sizeof(TextPara));
		dst->nparas = src->nparas;
	}
}

void text_sync_paras(TextData *td) {
	TextPara *old = td->paras;
	int nold = td->nparas;
	td->paras = NULL; td->nparas = 0; td->cap_paras = 0;
	const char *s = td->text ? td->text : "";
	size_t len = td->text_len;
	size_t pstart = 0;
	int idx = 0;
	for (size_t i = 0; i <= len; i++) {
		if (i == len || s[i] == '\n') {
			ensure_paras_cap(td, idx + 1);
			TextPara p = { 0 };
			if (idx < nold && old) {
				p = old[idx];
			} else if (nold > 0 && old) {
				p = old[nold - 1];
			} else {
				p.align = td->align;
				p.leading = td->leading > 0.0f ? td->leading : 1.2f;
			}
			p.start = (uint32_t)pstart;
			p.end = (uint32_t)i;
			td->paras[td->nparas++] = p;
			idx++;
			pstart = i + 1;
		}
	}
	xfree(old);
}

void text_set_plain(TextData *td, const char *utf8) {
	size_t len = utf8 ? strlen(utf8) : 0;
	ensure_text_cap(td, len + 1);
	if (len > 0) memcpy(td->text, utf8, len);
	td->text[len] = 0;
	td->text_len = len;
	td->nruns = 0;
	if (len > 0) {
		ensure_runs_cap(td, 1);
		text_run_from_defaults(td, &td->runs[0]);
		td->runs[0].start = 0;
		td->runs[0].end = (uint32_t)len;
		td->nruns = 1;
	}
	td->nparas = 0;
	text_sync_paras(td);
}

void text_style_at(const TextData *td, size_t pos, TextRun *out) {
	if (!td) return;
	text_run_from_defaults(td, out);
	if (td->nruns == 0) return;
	for (int i = 0; i < td->nruns; i++) {
		if (pos > td->runs[i].start && pos <= td->runs[i].end) { *out = td->runs[i]; return; }
	}
	for (int i = 0; i < td->nruns; i++) {
		if (pos >= td->runs[i].start && pos < td->runs[i].end) { *out = td->runs[i]; return; }
	}
	*out = td->runs[td->nruns - 1];
}

int text_para_index(const TextData *td, size_t pos) {
	if (!td || td->nparas == 0) return 0;
	for (int i = 0; i < td->nparas; i++) {
		if (pos >= td->paras[i].start && pos <= td->paras[i].end) return i;
	}
	return td->nparas - 1;
}

static size_t count_newlines(const char *s, size_t n) {
	size_t k = 0;
	for (size_t i = 0; i < n; i++) k += s[i] == '\n';
	return k;
}

/* text_sync_paras keeps attributes by paragraph index, so an edit that adds or removes newlines
 * must add or remove the entries at the edited paragraph first; otherwise every paragraph below
 * would take its neighbour's bullet/alignment. New paragraphs copy the one they split from. */
static void paras_split(TextData *td, size_t pos, size_t nl) {
	if (nl == 0) return;
	if (td->nparas == 0) text_sync_paras(td);
	int pi = text_para_index(td, pos);
	ensure_paras_cap(td, td->nparas + (int)nl);
	memmove(&td->paras[pi + 1 + nl], &td->paras[pi + 1], (size_t)(td->nparas - pi - 1) * sizeof(TextPara));
	for (size_t k = 0; k < nl; k++) td->paras[pi + 1 + k] = td->paras[pi];
	td->nparas += (int)nl;
}

static void paras_join(TextData *td, size_t start, size_t nl) {
	if (nl == 0 || td->nparas == 0) return;
	int pi = text_para_index(td, start);
	int drop = (int)nl;
	if (pi + 1 + drop > td->nparas) drop = td->nparas - pi - 1;
	if (drop <= 0) return;
	memmove(&td->paras[pi + 1], &td->paras[pi + 1 + drop], (size_t)(td->nparas - pi - 1 - drop) * sizeof(TextPara));
	td->nparas -= drop;
}

void text_insert(TextData *td, size_t pos, const char *utf8, size_t len, const TextRun *style) {
	if (!utf8 || len == 0) return;
	if (pos > td->text_len) pos = td->text_len;
	TextRun st;
	if (style) st = *style;
	else text_style_at(td, pos, &st);
	paras_split(td, pos, count_newlines(utf8, len));

	ensure_text_cap(td, td->text_len + len + 1);
	memmove(td->text + pos + len, td->text + pos, td->text_len - pos + 1);
	memcpy(td->text + pos, utf8, len);
	td->text_len += len;

	/* Split any run straddling pos and insert the new run */
	int new_cap = td->nruns + 3;
	TextRun *nr = xmalloc((size_t)new_cap * sizeof(TextRun));
	int nw = 0;
	bool inserted = false;
	for (int i = 0; i < td->nruns; i++) {
		TextRun r = td->runs[i];
		if (!inserted && pos >= r.start && pos <= r.end) {
			if (pos > r.start) {
				TextRun left = r; left.end = (uint32_t)pos;
				nr[nw++] = left;
			}
			TextRun mid = st;
			mid.start = (uint32_t)pos;
			mid.end = (uint32_t)(pos + len);
			nr[nw++] = mid;
			if (pos < r.end) {
				TextRun right = r;
				right.start = (uint32_t)(pos + len);
				right.end = (uint32_t)(r.end + len);
				nr[nw++] = right;
			}
			inserted = true;
		} else {
			if (r.start >= pos) r.start += (uint32_t)len;
			if (r.end > pos) r.end += (uint32_t)len;
			nr[nw++] = r;
		}
	}
	if (!inserted) {
		TextRun mid = st;
		mid.start = (uint32_t)pos;
		mid.end = (uint32_t)(pos + len);
		nr[nw++] = mid;
	}
	xfree(td->runs);
	td->runs = nr;
	td->nruns = nw;
	td->cap_runs = new_cap;
	normalize_runs(td);
	text_sync_paras(td);
}

void text_delete(TextData *td, size_t start, size_t end) {
	if (start >= end || start >= td->text_len) return;
	if (end > td->text_len) end = td->text_len;
	size_t del = end - start;
	paras_join(td, start, count_newlines(td->text + start, del));
	memmove(td->text + start, td->text + end, td->text_len - end + 1);
	td->text_len -= del;
	for (int i = 0; i < td->nruns; i++) {
		TextRun *r = &td->runs[i];
		if (r->end <= start) continue;
		if (r->start >= end) {
			r->start -= (uint32_t)del;
			r->end -= (uint32_t)del;
		} else {
			if (r->start < start) r->end = (uint32_t)(r->end > end ? r->end - del : start);
			else if (r->end > end) { r->start = (uint32_t)start; r->end -= (uint32_t)del; }
			else r->end = r->start;
		}
	}
	normalize_runs(td);
	text_sync_paras(td);
}

static void patch_run(TextRun *r, const TextRun *st, uint32_t mask) {
	if (mask & TEXT_STYLE_FONT) snprintf(r->font_family, sizeof r->font_family, "%s", st->font_family);
	if (mask & TEXT_STYLE_SIZE) r->font_size = st->font_size;
	if (mask & TEXT_STYLE_BOLD) r->bold = st->bold;
	if (mask & TEXT_STYLE_ITALIC) r->italic = st->italic;
	if (mask & TEXT_STYLE_UNDERLINE) r->underline = st->underline;
	if (mask & TEXT_STYLE_STRIKE) r->strikethrough = st->strikethrough;
	if (mask & TEXT_STYLE_TRACKING) r->tracking = st->tracking;
	if (mask & TEXT_STYLE_COLOR) memcpy(r->color, st->color, sizeof r->color);
}

void text_apply_style(TextData *td, size_t start, size_t end, const TextRun *style, uint32_t mask) {
	if (!td || !style || start >= end || start >= td->text_len) return;
	if (end > td->text_len) end = td->text_len;
	int new_cap = td->nruns + 4;
	TextRun *nr = xmalloc((size_t)new_cap * sizeof(TextRun));
	int nw = 0;
	for (int i = 0; i < td->nruns; i++) {
		TextRun r = td->runs[i];
		if (r.end <= start || r.start >= end) { nr[nw++] = r; continue; }
		if (r.start < start) {
			TextRun pre = r; pre.end = (uint32_t)start;
			nr[nw++] = pre;
		}
		TextRun mid = r;
		if (mid.start < start) mid.start = (uint32_t)start;
		if (mid.end > end) mid.end = (uint32_t)end;
		patch_run(&mid, style, mask);
		nr[nw++] = mid;
		if (r.end > end) {
			TextRun post = r; post.start = (uint32_t)end;
			nr[nw++] = post;
		}
	}
	xfree(td->runs);
	td->runs = nr;
	td->nruns = nw;
	td->cap_runs = new_cap;
	normalize_runs(td);
}

void text_apply_para(TextData *td, size_t start, size_t end, const TextPara *para, uint32_t mask) {
	if (!td || !para) return;
	if (td->nparas == 0) text_sync_paras(td);
	for (int i = 0; i < td->nparas; i++) {
		TextPara *p = &td->paras[i];
		if (p->end < start || p->start > end) continue;
		if (mask & TEXT_PARA_ALIGN) p->align = para->align;
		if (mask & TEXT_PARA_SPACE_BEFORE) p->space_before = para->space_before;
		if (mask & TEXT_PARA_SPACE_AFTER) p->space_after = para->space_after;
		if (mask & TEXT_PARA_LEADING) p->leading = para->leading;
		if (mask & TEXT_PARA_BULLET) p->bullet_level = para->bullet_level;
	}
}

size_t text_utf8_prev(const char *s, size_t pos) {
	if (!s || pos == 0) return 0;
	pos--;
	while (pos > 0 && ((unsigned char)s[pos] & 0xC0) == 0x80) pos--;
	return pos;
}

size_t text_utf8_next(const char *s, size_t len, size_t pos) {
	if (!s || pos >= len) return len;
	pos++;
	while (pos < len && ((unsigned char)s[pos] & 0xC0) == 0x80) pos++;
	return pos;
}

static bool is_word_byte(unsigned char c) {
	return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_' || c >= 0x80;
}

size_t text_utf8_word_prev(const char *s, size_t pos) {
	while (pos > 0 && !is_word_byte((unsigned char)s[pos - 1])) pos = text_utf8_prev(s, pos);
	while (pos > 0 && is_word_byte((unsigned char)s[pos - 1])) pos = text_utf8_prev(s, pos);
	return pos;
}

size_t text_utf8_word_next(const char *s, size_t len, size_t pos) {
	while (pos < len && is_word_byte((unsigned char)s[pos])) pos = text_utf8_next(s, len, pos);
	while (pos < len && !is_word_byte((unsigned char)s[pos])) pos = text_utf8_next(s, len, pos);
	return pos;
}

size_t text_utf8_line_start(const char *s, size_t pos) {
	while (pos > 0 && s[pos - 1] != '\n') pos--;
	return pos;
}

size_t text_utf8_line_end(const char *s, size_t len, size_t pos) {
	while (pos < len && s[pos] != '\n') pos++;
	return pos;
}
