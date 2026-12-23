/* The LLM contract gate (L5). build.bat links a candidate cphoto.exe, runs it with
 * --llm-selftest and keeps it only when this returns 0 failures; tests/test_llm_api.c runs it
 * too. What it holds every feature to:
 *  - coverage: every FilterKind and AdjustKind has a parameter table, every table row an LLM
 *    schema, every hand-written operation and MCP tool a case (llm_selftest_cases.c) saying
 *    where it runs and what it must do, every dialog command an operation (or a debt entry);
 *  - schemas: each lints (ranges on numbers, limits on arrays) and is enforced: out-of-range
 *    values, wrong enums and unknown keys are refused with the key named and nothing changed;
 *  - effects, on a varied fixture: an operation is one history step, changes what it says it
 *    changes, undo restores the composite, and every table parameter moves the output between
 *    its two ends; no call changes the user's tool, brush or colours.
 * A check that cannot hold names its reason in ST_EXEMPT; an exemption nothing needs fails. */
#define PC_MEM_TAG MEM_MISC
#include "llm_selftest.h"
#include "filters_params.h"
#include "adjust_params.h"
#include "compose.h"
#include "doc_text.h"
#include "plat.h"
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

typedef struct {
	Session *s;
	char *report;
	size_t cap, len;
	int fails, checks;
	bool used_exempt[256];
	char tmp[400];      /* the temp folder, forward slashes */
	bool have_png;      /* %TMP%/fx.png was written */
	const LlmMenuItem *menu;
	int nmenu;
} St;

static St g;

static void st_fail(const char *fmt, ...) {
	g.fails++;
	if (g.len + 2 >= g.cap) return;
	va_list ap;
	va_start(ap, fmt);
	int n = vsnprintf(g.report + g.len, g.cap - g.len - 1, fmt, ap);
	va_end(ap);
	if (n > 0) g.len += (size_t)n < g.cap - g.len - 1 ? (size_t)n : g.cap - g.len - 1;
	g.report[g.len++] = '\n';
	g.report[g.len] = 0;
}

static void st_check(bool ok, const char *what, const char *name, const char *detail) {
	g.checks++;
	if (!ok) st_fail("FAIL %s: %s%s%s", name, what, detail && detail[0] ? " - " : "", detail ? detail : "");
}

/* the exemption for op/key, marked used, or NULL */
static const StExempt *exempt(const char *op, const char *key) {
	for (int i = 0; i < ST_NEXEMPT; i++)
		if (!strcmp(ST_EXEMPT[i].op, op) && !strcmp(ST_EXEMPT[i].key, key)) {
			if (i < 256) g.used_exempt[i] = true;
			return &ST_EXEMPT[i];
		}
	return NULL;
}

/* ---- fixtures ---- */

static void hsv(float h, float sat, float v, float out[3]) {
	float c = v * sat, x = c * (1.0f - fabsf(fmodf(h * 6.0f, 2.0f) - 1.0f)), m = v - c;
	int k = (int)(h * 6.0f) % 6;
	float r = k == 0 || k == 5 ? c : k == 1 || k == 4 ? x : 0;
	float gg = k == 1 || k == 2 ? c : k == 0 || k == 3 ? x : 0;
	float b = k == 3 || k == 4 ? c : k == 2 || k == 5 ? x : 0;
	out[0] = r + m; out[1] = gg + m; out[2] = b + m;
}

/* a raster layer: every hue across x, value and saturation across y, a soft left edge (partial
 * alpha for the matting commands), a 4 px transparent border at the top and left (trim, shadows,
 * glows) and content up to the right and bottom edges (blocks and tiles that do not fit) */
static void raster_layer(Session *s, float phase) {
	cmd_run(s, "layer.new");
	enum { N = 64, B = 4 };
	float *px = xcalloc((size_t)N * N * 4, sizeof(float));
	for (int y = B; y < N; y++)
		for (int x = B; x < N; x++) {
			float *p = px + ((size_t)y * N + x) * 4;
			float h = fmodf((float)(x - B) / (N - B) + phase, 1.0f);
			float t = (float)(y - B) / (N - B);
			hsv(h, t < 0.5f ? 1.0f : 2.0f - 2.0f * t, t < 0.5f ? 0.3f + 1.4f * t : 1.0f, p);
			unsigned n = (unsigned)(x * 73856093u ^ y * 19349663u);
			for (int c = 0; c < 3; c++) p[c] = fminf(1.0f, fmaxf(0.0f, p[c] + ((n >> (c * 4)) & 15) / 300.0f - 0.025f));
			p[3] = x < B + 8 ? (float)(x - B + 1) / 9.0f : 1.0f;
		}
	Layer *l = doc_layer_mut(s->doc, s->doc->active);
	surface_write_rgba_region(&l->pixels, rect_make(0, 0, N, N), px);
	xfree(px);
	session_invalidate_layer(s, l);
	history_push(s, "Fixture");
}

static void text_layer(Session *s) {
	TextData td;
	text_data_init(&td);
	text_set_plain(&td, "Hi");
	td.x = 10.0f; td.y = 10.0f;
	layer_new_text(s, &td);
	text_data_free(&td);
}

static void shape_layer(Session *s, ShapeKind kind, float x, float y, float r, float gg, float b) {
	ShapeData sd = { 0 };
	sd.kind = kind; sd.x = x; sd.y = y; sd.w = 30.0f; sd.h = 24.0f;
	sd.fill_kind = 1; sd.fill_rgb[0] = r; sd.fill_rgb[1] = gg; sd.fill_rgb[2] = b; sd.fill_rgb[3] = 1.0f;
	layer_new_shape(s, &sd, "Shape");
}

static bool run_tool_text(const char *name, const char *args, LlmResult *out);

static void fixture(StFixture f) {
	Session *s = g.s;
	if (s->doc) session_close_document(s);
	if (f == FX_NONE) return;
	session_new_document(s, 64, 64, 0, "llm-selftest");
	if (f == FX_SHAPES) {
		shape_layer(s, SHAPE_RECT, 8, 10, 0.9f, 0.2f, 0.1f);
		shape_layer(s, SHAPE_ELLIPSE, 22, 20, 0.1f, 0.3f, 0.9f);
		layer_select(s, s->doc->nlayers - 2);
		layer_select_toggle(s, s->doc->nlayers - 1);
		llm_settle(s);
		return;
	}
	raster_layer(s, 0.0f);
	if (f == FX_SEL) {
		LlmResult r;
		run_tool_text("select_rect", "{\"x\":16,\"y\":16,\"w\":32,\"h\":28}", &r);
		llm_result_free(&r);
	} else if (f == FX_UNDONE) {
		cmd_run(s, "image.adjustments.invert");
		history_undo(s);
	} else if (f == FX_FADE) {
		cmd_run(s, "image.adjustments.invert");
	} else if (f == FX_FX) {
		char err[128];
		llm_op_run(s, "layer.layerStyle.dropShadow", NULL, err, sizeof err);
	} else if (f == FX_TEXT) {
		text_layer(s);
	} else if (f == FX_SMART) {
		raster_layer(s, 0.5f);
		layer_select(s, s->doc->nlayers - 2);
		layer_select_toggle(s, s->doc->nlayers - 1);
		cmd_run(s, "layer.smartObjects.convertToSmartObject");
	}
	llm_settle(s);
}

/* ---- what a call did ---- */

typedef struct {
	const Document *doc;
	uint64_t doc_id, hist_id;
	int nhist, pos, w, h;
	float *px;
	uint64_t sel;
	Tool tool;
	float fg[4], bg[4];
	BrushSettings brush, pencil, eraser;
} Snap;

static uint64_t sel_hash(const Document *d) {
	if (!d || !d->has_selection) return 0;
	float *m = xmalloc_try((size_t)d->w * d->h * sizeof(float));
	if (!m) return 1;
	surface_read_mask_region(&d->selection, doc_bounds(d), m);
	uint64_t h = 1469598103934665603ull;
	for (size_t i = 0; i < (size_t)d->w * d->h; i++) h = (h ^ (uint64_t)lroundf(m[i] * 255.0f)) * 1099511628211ull;
	xfree(m);
	return h | 1;
}

static void snap_take(Snap *n, bool pixels) {
	Session *s = g.s;
	memset(n, 0, sizeof *n);
	n->doc = s->doc;
	n->tool = s->tool;
	memcpy(n->fg, s->fg, sizeof n->fg); memcpy(n->bg, s->bg, sizeof n->bg);
	n->brush = s->brush; n->pencil = s->pencil; n->eraser = s->eraser;
	if (!s->doc) return;
	llm_settle(s);
	n->doc_id = s->doc->id;
	n->nhist = s->nhist; n->pos = s->hist_pos;
	n->hist_id = s->hist_pos >= 0 && s->hist_pos < s->nhist ? s->hist[s->hist_pos].id : 0;
	n->w = s->doc->w; n->h = s->doc->h;
	n->sel = sel_hash(s->doc);
	if (pixels) {
		n->px = xmalloc_try((size_t)n->w * n->h * 4 * sizeof(float));
		if (n->px) compose_region(s->doc, doc_bounds(s->doc), n->px);
	}
}

static void snap_free(Snap *n) { xfree(n->px); n->px = NULL; }

/* pixels that differ by more than one 8-bit step, or every pixel when the size changed */
static int px_diff(const Snap *a, const Snap *b) {
	if (!a->px || !b->px) return 0;
	if (a->w != b->w || a->h != b->h) return a->w * a->h + 1;
	int n = 0;
	for (size_t i = 0; i < (size_t)a->w * a->h; i++)
		for (int c = 0; c < 4; c++)
			if (fabsf(a->px[i * 4 + c] - b->px[i * 4 + c]) > 1.5f / 255.0f) { n++; break; }
	return n;
}

static bool same_user_state(const Snap *a, const Snap *b) {
	return a->tool == b->tool && !memcmp(a->fg, b->fg, sizeof a->fg) && !memcmp(a->bg, b->bg, sizeof a->bg) &&
		!memcmp(&a->brush, &b->brush, sizeof a->brush) && !memcmp(&a->pencil, &b->pencil, sizeof a->pencil) &&
		!memcmp(&a->eraser, &b->eraser, sizeof a->eraser);
}

/* ---- calls ---- */

/* text with %TMP% replaced by the temp folder */
static void expand_tmp(const char *in, char *out, size_t cap) {
	size_t o = 0;
	for (const char *p = in; *p && o + 1 < cap; ) {
		if (!strncmp(p, "%TMP%", 5)) {
			for (const char *t = g.tmp; *t && o + 1 < cap; t++) out[o++] = *t;
			p += 5;
		} else out[o++] = *p++;
	}
	out[o] = 0;
}

static bool run_tool_text(const char *name, const char *args, LlmResult *out) {
	char text[4096], err[128] = "";
	expand_tmp(args ? args : "{}", text, sizeof text);
	JsonVal *a = json_parse(text, strlen(text), err, sizeof err);
	if (!a) {
		memset(out, 0, sizeof *out);
		snprintf(out->error, sizeof out->error, "the gate's own JSON does not parse: %s", err);
		return false;
	}
	llm_dispatch_tool(g.s, NULL, name, a, out);
	json_free(a);
	return out->ok;
}

/* an operation through command_run, as an LLM calls it */
static bool run_op_text(const char *id, const char *settings, LlmResult *out) {
	JsonBuf b; jbuf_init(&b);
	jbuf_cstr(&b, "{\"id\":"); jbuf_str(&b, id);
	jbuf_cstr(&b, ",\"settings\":"); jbuf_cstr(&b, settings && settings[0] ? settings : "{}");
	jbuf_cstr(&b, "}");
	bool ok = run_tool_text("command_run", b.data, out);
	jbuf_free(&b);
	return ok;
}

static bool run_any(const char *name, bool tool, const char *args, LlmResult *out) {
	return tool ? run_tool_text(name, args, out) : run_op_text(name, args, out);
}

/* runs the call on the current fixture and checks it against expect; label names it in the report */
static void check_call(const char *label, const char *name, bool tool, const char *args, StExpect expect) {
	Snap a, b;
	snap_take(&a, expect == EX_PIXELS);
	LlmResult r;
	bool ok = run_any(name, tool, args, &r);
	snap_take(&b, expect == EX_PIXELS);
	char detail[320];
	snprintf(detail, sizeof detail, "%s", r.error);
	st_check(same_user_state(&a, &b), "changed the user's tool, brush or colours", label, NULL);
	st_check(!b.doc || b.doc != a.doc || b.pos <= a.pos + 1, "made more than one history step", label, NULL);
	if (expect == EX_FAIL) {
		st_check(!ok, "succeeded where it must be refused", label, NULL);
		st_check(b.doc != a.doc || b.hist_id == a.hist_id, "a refused call changed the document", label, NULL);
	} else if (!ok) {
		st_check(false, "failed", label, detail);
	} else if (expect == EX_PIXELS) {
		bool step = b.pos == a.pos + 1 && b.nhist == b.pos + 1;
		st_check(step, "did not make exactly one history step", label, NULL);
		int d = px_diff(&a, &b);
		st_check(d > 0, "left the composite unchanged", label, detail);
		if (step && d > 0) {
			LlmResult u;
			run_tool_text("undo", "{}", &u);
			llm_result_free(&u);
			Snap c;
			snap_take(&c, true);
			int back = px_diff(&a, &c);
			snprintf(detail, sizeof detail, "%d pixels differ", back);
			st_check(back == 0, "undo did not restore the composite", label, detail);
			snap_free(&c);
		}
	} else if (expect == EX_STEP) {
		st_check(b.pos == a.pos + 1, "did not make one history step", label, NULL);
	} else if (expect == EX_SEL) {
		st_check(b.sel != a.sel, "left the selection unchanged", label, NULL);
	} else if (expect == EX_DOC) {
		st_check(b.doc && (b.doc != a.doc || b.doc_id != a.doc_id), "opened no document", label, NULL);
	} else if (expect == EX_OK) {
		st_check(!b.doc || b.doc != a.doc || b.nhist <= a.nhist, "added a history step", label, NULL);
	}
	if (tool && !strcmp(name, "render") && ok) st_check(r.is_image && r.png_len > 8, "returned no PNG", label, NULL);
	llm_result_free(&r);
	snap_free(&a);
	snap_free(&b);
}

/* ---- schema enforcement: every numeric key refuses both sides of its range, every enum a
 * made-up name, every object an unknown key; refused calls name the key and change nothing ---- */

static void check_refused(const char *label, const char *name, bool tool, const char *base, const char *key, const char *bad) {
	/* the bad pair goes first: a parser keeping the first of two equal keys still sees it */
	char args[4096];
	const char *rest = base && base[0] == '{' ? base + 1 : "}";
	while (*rest == ' ') rest++;
	snprintf(args, sizeof args, "{\"%s\":%s%s%s", key, bad, *rest == '}' ? "" : ",", rest);
	Snap a, b;
	snap_take(&a, false);
	LlmResult r;
	bool ok = run_any(name, tool, args, &r);
	snap_take(&b, false);
	char what[200];
	snprintf(what, sizeof what, "accepted %s = %s", key, bad);
	st_check(!ok, what, label, NULL);
	if (!ok && strcmp(key, "__unknown_key__")) {
		snprintf(what, sizeof what, "refused %s without naming it", key);
		st_check(strstr(r.error, key) != NULL, what, label, r.error);
	}
	st_check(b.doc == a.doc && b.hist_id == a.hist_id, "a refused call changed the document", label, NULL);
	llm_result_free(&r);
}

static void check_schema_refusals(const char *name, bool tool, const char *schema, const char *base) {
	char err[200] = "";
	st_check(llm_schema_lint(schema, err, sizeof err), "schema lint", name, err);
	const JsonVal *sc = llm_schema_parsed(schema);
	const JsonVal *props = json_get(sc, "properties");
	check_refused(name, name, tool, base, "__unknown_key__", "1");
	for (int i = 0; props && i < props->count; i++) {
		const char *key = props->pairs[i].key;
		const JsonVal *p = props->pairs[i].val;
		const char *type = json_str(json_get(p, "type"), "");
		if (json_has(p, "enum")) {
			check_refused(name, name, tool, base, key, "\"no_such_choice\"");
		} else if ((!strcmp(type, "number") || !strcmp(type, "integer")) && json_has(p, "minimum") && json_has(p, "maximum")) {
			double lo = json_num(json_get(p, "minimum"), 0), hi = json_num(json_get(p, "maximum"), 0);
			double span = fmax(1.0, hi - lo);
			char v[64];
			snprintf(v, sizeof v, "%.17g", floor(lo - span));
			check_refused(name, name, tool, base, key, v);
			snprintf(v, sizeof v, "%.17g", ceil(hi + span));
			check_refused(name, name, tool, base, key, v);
		} else if (!strcmp(type, "boolean")) {
			check_refused(name, name, tool, base, key, "\"yes\"");
		}
	}
}

/* ---- coverage ---- */

static bool is_generated(const LlmOpSpec *op) { return op->apply_data != NULL; }

static const StCase *case_for(const char *name, bool tool) {
	for (int i = 0; i < ST_NCASES; i++)
		if (ST_CASES[i].tool == tool && !strcmp(ST_CASES[i].name, name)) return &ST_CASES[i];
	return NULL;
}

/* a menu entry runs id (directly or through the LLM alias the menu ids map by) */
static bool in_menu(const char *id) {
	for (int i = 0; i < g.nmenu; i++)
		if (!strcmp(g.menu[i].id, id) || !strcmp(llm_alias(g.menu[i].id), id)) return true;
	return cmd_find(id) != NULL;
}

static void check_coverage(void) {
	for (int k = 0; k < FILTER_KIND_COUNT; k++) {
		if (k == FILTER_GALLERY) continue;
		const FilterSpec *sp = filter_spec((FilterKind)k);
		char name[48];
		snprintf(name, sizeof name, "FilterKind %d", k);
		st_check(sp != NULL, "has no parameter table in filters_params.c", name, NULL);
		if (!sp) continue;
		st_check(in_menu(sp->id), "its table id is not in the menu", sp->id, NULL);
		st_check(llm_op_find(sp->id) != NULL, "has no LLM operation", sp->id, NULL);
	}
	for (int k = ADJ_NONE + 1; k < ADJ_KIND_COUNT; k++) {
		const AdjustSpec *sp = adjust_spec((AdjustKind)k);
		char name[48], id[96];
		snprintf(name, sizeof name, "AdjustKind %d", k);
		st_check(sp != NULL, "has no parameter table in adjust_params.c", name, NULL);
		if (!sp) continue;
		snprintf(id, sizeof id, "image.adjustments.%s", sp->key);
		st_check(in_menu(id), "is not in the menu", id, NULL);
		if (sp->nrows) st_check(llm_op_find(id) != NULL, "has no LLM operation", id, NULL);
		snprintf(id, sizeof id, "layer.adjustment.%s", sp->key);
		if (sp->nrows) st_check(llm_op_find(id) != NULL, "has no LLM operation", id, NULL);
		for (int i = 0; i < sp->nrows; i++)
			for (int j = 0; j < i; j++)
				if (!strcmp(sp->rows[i].key, sp->rows[j].key) && sp->rows[i].sel_from == sp->rows[j].sel_from && !sp->rows[i].cond && !sp->rows[j].cond)
					st_check(false, "two rows share a key", sp->key, sp->rows[i].key);
	}
	for (int i = 0; i < llm_op_count(); i++) {
		const LlmOpSpec *op = llm_op_at(i);
		if (!is_generated(op)) st_check(case_for(op->id, false) != NULL, "has no case in llm_selftest_cases.c", op->id, NULL);
	}
	for (int i = 0; i < llm_tool_count(); i++)
		st_check(case_for(llm_tool_name(i), true) != NULL, "has no case in llm_selftest_cases.c", llm_tool_name(i), NULL);
	for (int i = 0; i < ST_NCASES; i++) {
		const StCase *c = &ST_CASES[i];
		bool there = c->tool ? llm_tool_schema(c->name) != NULL : llm_op_find(c->name) != NULL;
		st_check(there, "the case names nothing that exists", c->name, NULL);
		st_check(c->expect == EX_PIXELS || (c->reason && c->reason[0]), "the case's expectation gives no reason", c->name, NULL);
	}
}

/* every "..." menu entry opens a dialog: an LLM needs its settings as an operation or a tool */
static bool by_tool(const char *id) {
	for (int i = 0; i < ST_NDIALOG_TOOLS; i++)
		if (!strcmp(ST_DIALOG_TOOLS[i].menu_id, id)) return llm_tool_schema(ST_DIALOG_TOOLS[i].tool) != NULL;
	return false;
}

static void check_dialog_commands(void) {
	st_check(g.nmenu > 100, "the gate was given no menu", "llm_selftest", NULL);
	for (int i = 0; i < g.nmenu; i++) {
		const LlmMenuItem *e = &g.menu[i];
		size_t len = e->label ? strlen(e->label) : 0;
		if (len < 4 || strcmp(e->label + len - 3, "...")) continue;
		bool debt = false;
		for (int k = 0; k < ST_NDIALOG_DEBT && !debt; k++) debt = !strcmp(ST_DIALOG_DEBT[k], e->id);
		bool covered = llm_op_find(llm_alias(e->id)) != NULL || by_tool(e->id);
		if (covered) st_check(!debt, "is reachable now: take it off ST_DIALOG_DEBT", e->id, NULL);
		else st_check(debt, "opens a dialog but has no LLM operation", e->id, e->label);
	}
	for (int k = 0; k < ST_NDIALOG_DEBT; k++) st_check(in_menu(ST_DIALOG_DEBT[k]), "the debt entry names no menu entry", ST_DIALOG_DEBT[k], NULL);
}

/* ---- the table parameters: each moves the output between its two ends ---- */

/* the three points a parameter is tried at: its two ends and one in between (an angle's two
 * ends are one direction; a divisor's both crush the image). The inner point is 3/8 of the way,
 * not the middle, so -360..360 and -90..90 do not land on a multiple of 90 degrees again. */
enum { AT_LO, AT_HI, AT_MID };

static int pick(int n, int at) { return at == AT_LO ? 0 : at == AT_HI ? n - 1 : n / 2; }
static double point(float lo, float hi, int at, bool integer) {
	if (at != AT_MID) return at == AT_LO ? lo : hi;
	double v = lo + (hi - lo) * 0.375;
	return integer ? floor(v + 0.5) : floor(v * 100.0 + 0.5) / 100.0;
}

static void filter_value(JsonBuf *b, const FilterParamDesc *d, int at) {
	switch (d->widget) {
	case FPW_ENUM: jbuf_str(b, d->names[pick(d->nnames, at)]); break;
	case FPW_CHECK: jbuf_bool(b, at == AT_HI); break;
	case FPW_KERNEL:
		jbuf_cstr(b, "[");
		for (int i = 0; i < 25; i++) { if (i) jbuf_cstr(b, ","); jbuf_int(b, at == AT_HI ? 1 : at == AT_MID ? (i == 12 ? 2 : 0) : i == 12); }
		jbuf_cstr(b, "]");
		break;
	default: jbuf_num(b, point(d->lo, d->hi, at, d->store == FPS_I32 || d->widget == FPW_SEED)); break;
	}
}

/* settings another parameter needs before its own effect shows (llm_selftest_cases.c) */
static void context_for(JsonBuf *b, const char *op, const char *key) {
	for (int i = 0; i < ST_NCONTEXT; i++)
		if (!strcmp(ST_CONTEXT[i].op, op) && !strcmp(ST_CONTEXT[i].key, key)) {
			jbuf_cstr(b, ST_CONTEXT[i].settings);
			jbuf_cstr(b, ",");
			return;
		}
}

/* the settings that make d apply (Lighting's light type) and d at one end */
static void filter_settings(const FilterSpec *sp, const FilterParamDesc *d, int at, JsonBuf *b) {
	jbuf_cstr(b, "{");
	context_for(b, sp->id, d->key);
	if (d->cond) {
		for (int i = 0; i < sp->nrows; i++) {
			const FilterParamDesc *c = &sp->rows[i];
			if (c->off != d->cond - 1 || c->store != FPS_I32) continue;
			int v = 0;
			while (v < 15 && !((1 << v) & d->cond_mask)) v++;
			jbuf_key(b, c->key);
			if (c->widget == FPW_ENUM && v < c->nnames) jbuf_str(b, c->names[v]);
			else if (c->widget == FPW_CHECK) jbuf_bool(b, v != 0);
			else jbuf_int(b, v);
			jbuf_cstr(b, ",");
			break;
		}
	}
	jbuf_key(b, d->key);
	filter_value(b, d, at);
	jbuf_cstr(b, "}");
}

/* the composite after running id with settings on the fixture, or false */
static bool output_of(const char *id, StFixture f, const char *settings, Snap *out, char *err, size_t cap) {
	fixture(f);
	LlmResult r;
	bool ok = run_op_text(id, settings, &r);
	if (!ok) snprintf(err, cap, "%s (settings %s)", r.error, settings);
	llm_result_free(&r);
	snap_take(out, ok);
	return ok;
}

/* the parameter moves the output: two of its three points give different composites */
static void check_moves(const char *id, const char *key, StFixture f, JsonBuf v[3]) {
	Snap o[3] = { 0 };
	char err[400] = "", label[160];
	snprintf(label, sizeof label, "%s %s", id, key);
	bool ok = true;
	for (int i = 0; i < 3 && ok; i++) ok = output_of(id, f, v[i].data, &o[i], err, sizeof err);
	g.checks++;
	bool moved = ok && (px_diff(&o[0], &o[1]) || px_diff(&o[0], &o[2]) || px_diff(&o[1], &o[2]));
	if (!moved && !exempt(id, key))
		st_fail("FAIL %s: %s", label, ok ? "the output is the same at its two ends and 3/8 of the way" : err);
	for (int i = 0; i < 3; i++) snap_free(&o[i]);
}

static void check_filters(void) {
	for (int k = 0; k < FILTER_KIND_COUNT; k++) {
		const FilterSpec *sp = k == FILTER_GALLERY ? NULL : filter_spec((FilterKind)k);
		if (!sp || !llm_op_find(sp->id)) continue;
		fixture(FX_RASTER);
		check_call(sp->id, sp->id, false, "{}", exempt(sp->id, "") ? EX_STEP : EX_PIXELS);
		fixture(FX_RASTER);
		check_schema_refusals(sp->id, false, llm_op_find(sp->id)->schema_json, "{}");
		for (int i = 0; i < sp->nrows; i++) {
			const FilterParamDesc *d = &sp->rows[i];
			if (d->widget == FPW_MAP) continue; /* the map is a file: its effect is test_filters' */
			JsonBuf v[3];
			for (int at = 0; at < 3; at++) { jbuf_init(&v[at]); filter_settings(sp, d, at, &v[at]); }
			check_moves(sp->id, d->key, FX_RASTER, v);
			for (int at = 0; at < 3; at++) jbuf_free(&v[at]);
		}
	}
}

static void adjust_value(JsonBuf *b, const AdjustParamDesc *d, int at) {
	static const char *const COLORS[] = { "#ff0000", "#0000ff", "#40c020" };
	static const char *const CURVES[] = { "[[0,0],[255,255]]", "[[0,255],[255,0]]", "[[0,64],[255,192]]" };
	switch (d->widget) {
	case APW_CHECK: jbuf_bool(b, at == AT_HI); break;
	case APW_COLOR: jbuf_str(b, COLORS[at]); break;
	case APW_ENUM: jbuf_str(b, d->name_fn ? d->name_fn(pick(d->nnames, at)) : d->names[pick(d->nnames, at)]); break;
	case APW_CURVE: jbuf_cstr(b, CURVES[at]); break;
	default: jbuf_num(b, point(d->lo, d->hi, at, false)); break;
	}
}

static void adjust_settings(const AdjustSpec *sp, const AdjustParamDesc *d, int sel, int at, const char *id, const char *key, JsonBuf *b) {
	jbuf_cstr(b, "{");
	context_for(b, id, key);
	if (d->cond)
		for (int i = 0; i < sp->nrows; i++)
			if (sp->rows[i].widget == APW_CHECK && sp->rows[i].off == d->cond - 1) {
				jbuf_key(b, sp->rows[i].key); jbuf_bool(b, d->cond_val); jbuf_cstr(b, ",");
				break;
			}
	if (sel >= 0) { jbuf_key(b, sp->sels[sel]); jbuf_cstr(b, "{"); }
	jbuf_key(b, d->key);
	adjust_value(b, d, at);
	if (sel >= 0) jbuf_cstr(b, "}");
	jbuf_cstr(b, "}");
}

static void check_adjustments(void) {
	for (int i = 0; i < adjust_spec_count(); i++) {
		const AdjustSpec *sp = adjust_spec_at(i);
		if (!sp->nrows) continue;
		char id[96], lid[96];
		snprintf(id, sizeof id, "image.adjustments.%s", sp->key);
		snprintf(lid, sizeof lid, "layer.adjustment.%s", sp->key);
		if (!llm_op_find(id)) continue;
		/* the defaults are the dialog's: often the identity, so only the step is required */
		fixture(FX_RASTER);
		check_call(id, id, false, "{}", EX_STEP);
		fixture(FX_RASTER);
		check_call(lid, lid, false, "{}", EX_STEP);
		fixture(FX_RASTER);
		check_schema_refusals(id, false, llm_op_find(id)->schema_json, "{}");
		for (int r = 0; r < sp->nrows; r++) {
			const AdjustParamDesc *d = &sp->rows[r];
			for (int sel = d->sel_from; sel <= (d->sel_from < 0 ? -1 : d->sel_to); sel++) {
				char key[96];
				snprintf(key, sizeof key, "%s%s%s", sel >= 0 ? sp->sels[sel] : "", sel >= 0 ? "." : "", d->key);
				JsonBuf v[3];
				for (int at = 0; at < 3; at++) { jbuf_init(&v[at]); adjust_settings(sp, d, sel, at, id, key, &v[at]); }
				check_moves(id, key, FX_RASTER, v);
				for (int at = 0; at < 3; at++) jbuf_free(&v[at]);
			}
		}
	}
}

/* ---- the hand-written operations and tools ---- */

static void check_cases(const Services *sv) {
	/* the files the path cases read: fx.png from a fixture */
	fixture(FX_RASTER);
	LlmResult r;
	g.have_png = run_tool_text("doc_save", "{\"path\":\"%TMP%/fx.png\"}", &r);
	st_check(g.have_png, "could not write the gate's fixture image", "doc_save", r.error);
	llm_result_free(&r);
	for (int i = 0; i < ST_NCASES; i++) {
		const StCase *c = &ST_CASES[i];
		StExpect e = c->expect;
		/* without the type rasterizer (tests/test_llm_api.c) text has no pixels */
		if (e == EX_PIXELS && c->fixture == FX_TEXT && !sv->rasterize_text) e = EX_STEP;
		fixture(c->fixture);
		check_call(c->name, c->name, c->tool, c->args, e);
		const char *schema = c->tool ? llm_tool_schema(c->name) : (llm_op_find(c->name) ? llm_op_find(c->name)->schema_json : NULL);
		if (!schema) continue;
		fixture(c->fixture == FX_NONE ? FX_RASTER : c->fixture);
		char base[4096];
		expand_tmp(c->args ? c->args : "{}", base, sizeof base);
		check_schema_refusals(c->name, c->tool, schema, base);
	}
}

/* ---- memory (docs/RULES.md 4.3) ---- */

/* What a command may not leave behind once its document is closed. Tiles and caches are left out: they
 * keep things on purpose, within a budget. */
static int64_t live_now(void) {
	static const MemTag T[] = { MEM_DOC, MEM_SCRATCH, MEM_STROKE, MEM_HISTORY, MEM_IO, MEM_MISC };
	int64_t sum = 0;
	for (size_t i = 0; i < sizeof T / sizeof T[0]; i++) { MemStats m; pc_mem_stats(T[i], &m); sum += m.live; }
	return sum;
}

/* Runs the same call on a new document again and again: memory that grows every time is a leak. One run
 * that does not grow ends it: each thread keeps a working buffer, which grows only in its first runs. */
enum { LEAK_RUNS = 13 };
static int64_t leak_of(const char *name, StFixture f, const char *args, void **inject) {
	enum { RUNS = LEAK_RUNS };
	int64_t least = INT64_MAX, before = 0;
	for (int run = 0; run < RUNS; run++) {
		fixture(f);
		LlmResult r;
		run_op_text(name, args, &r);
		llm_result_free(&r);
		if (inject) inject[run] = xmalloc(64);
		fixture(FX_NONE);
		int64_t now = live_now();
		for (int k = 0; k < 40 && run && now > before; k++) { plat_sleep(5); now = live_now(); } /* the background still frees */
		if (run && now - before < least) least = now - before;
		if (least <= 0) break;
		before = now;
	}
	return least;
}

static void check_leak(const char *name, StFixture f, const char *args) {
	int64_t least = leak_of(name, f, args, NULL);
	char d[80];
	snprintf(d, sizeof d, "%lld bytes more after every run", (long long)least);
	st_check(least <= 0, "leaks memory", name, d);
}

static void check_leaks(void) {
	void *left[LEAK_RUNS] = { 0 }; /* the check must see a leak made on purpose */
	st_check(leak_of("edit.fill", FX_RASTER, "{}", left) >= 64, "the leak check does not see a leak", "memory", NULL);
	for (int i = 0; i < LEAK_RUNS; i++) xfree(left[i]);
	for (int i = 0; i < ST_NCASES; i++)
		if (!ST_CASES[i].tool) check_leak(ST_CASES[i].name, ST_CASES[i].fixture, ST_CASES[i].args);
	for (int k = 0; k < FILTER_KIND_COUNT; k++) {
		const FilterSpec *sp = k == FILTER_GALLERY ? NULL : filter_spec((FilterKind)k);
		if (sp && llm_op_find(sp->id)) check_leak(sp->id, FX_RASTER, "{}");
	}
	for (int i = 0; i < adjust_spec_count(); i++) {
		char id[96];
		snprintf(id, sizeof id, "image.adjustments.%s", adjust_spec_at(i)->key);
		if (llm_op_find(id)) check_leak(id, FX_RASTER, "{}");
	}
	const char *first;
	int faults = pc_mem_faults(&first);
	st_check(faults == 0, "a memory block was damaged or freed twice", "memory", first);
}

static void check_exemptions_used(void) {
	for (int i = 0; i < ST_NEXEMPT && i < 256; i++)
		if (!g.used_exempt[i]) {
			char label[160];
			snprintf(label, sizeof label, "%s %s", ST_EXEMPT[i].op, ST_EXEMPT[i].key);
			st_check(false, "exemption no longer needed: take it off ST_EXEMPT", label, ST_EXEMPT[i].reason);
		}
}

int llm_selftest(Services sv, const LlmMenuItem *menu, int nmenu, char *report, size_t cap) {
	memset(&g, 0, sizeof g);
	g.menu = menu;
	g.nmenu = nmenu;
	g.report = report;
	g.cap = cap;
	if (cap) report[0] = 0;
	wchar_t wt[300];
	if (plat_temp_dir(L"cphoto-llm-selftest", wt, 300)) {
		plat_utf16_to_utf8(wt, g.tmp, sizeof g.tmp);
		for (char *p = g.tmp; *p; p++) if (*p == '\\') *p = '/';
	}
	g.s = xcalloc(1, sizeof *g.s);
	session_init(g.s, sv);
	check_coverage();
	check_dialog_commands();
	check_cases(&sv);
	check_filters();
	check_adjustments();
	check_exemptions_used();
	check_leaks();
	if (g.s->doc) session_close_document(g.s);
	xfree(g.s);
	g.s = NULL;
	llm_schema_cache_free();
	char line[200];
	int n = snprintf(line, sizeof line, "llm-selftest: %d checks, %d operations, %d tools, %d failures\n",
		g.checks, llm_op_count(), llm_tool_count(), g.fails);
	if (n > 0 && g.len + (size_t)n + 1 < g.cap) { memcpy(g.report + g.len, line, (size_t)n + 1); g.len += (size_t)n; }
	return g.fails;
}
