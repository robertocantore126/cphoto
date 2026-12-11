/* Filter and adjustment operations, generated (L5): one operation per filter spec
 * (filters_params.c) and two per adjustment spec (adjust_params.c: bake into the pixels, or a
 * new adjustment layer). The schema an LLM sees, the validation and the dialog's controls all
 * come from the same table rows, so they cannot drift apart. */
#define PC_MEM_TAG MEM_MISC
#include "llm.h"
#include "filters_params.h"
#include "adjust_params.h"
#include "plat.h"
#include <stdio.h>
#include <string.h>

/* ---- process-lifetime storage for the generated table ---- */

#define MAX_GEN_OPS 192
static LlmOpSpec g_ops[MAX_GEN_OPS];
static char g_ids[MAX_GEN_OPS][96], g_desc[MAX_GEN_OPS][112];
static int g_nops;
static bool g_built;
static char g_pool[192 * 1024];
static size_t g_pool_used;

static const char *pool_keep(const JsonBuf *b) {
	size_t n = b->len + 1;
	if (g_pool_used + n > sizeof g_pool) return "{\"type\":\"object\",\"properties\":{}}";
	char *p = g_pool + g_pool_used;
	memcpy(p, b->data ? b->data : "", b->len);
	p[b->len] = 0;
	g_pool_used += n;
	return p;
}

static void put_num(JsonBuf *b, double v) {
	char t[48];
	snprintf(t, sizeof t, "%.6g", v);
	jbuf_cstr(b, t);
}

/* {"type":..,"minimum":..,"maximum":..} plus default and description */
static void put_range(JsonBuf *b, const char *type, double lo, double hi, double def, const char *desc) {
	jbuf_cstr(b, "{\"type\":"); jbuf_str(b, type);
	jbuf_cstr(b, ",\"minimum\":"); put_num(b, lo);
	jbuf_cstr(b, ",\"maximum\":"); put_num(b, hi);
	jbuf_cstr(b, ",\"default\":"); put_num(b, def);
	if (desc && desc[0]) { jbuf_cstr(b, ",\"description\":"); jbuf_str(b, desc); }
	jbuf_cstr(b, "}");
}

static void put_enum(JsonBuf *b, const char *const *names, const char *(*fn)(int), int n, int def, const char *desc) {
	jbuf_cstr(b, "{\"type\":\"string\",\"enum\":[");
	for (int i = 0; i < n; i++) {
		if (i) jbuf_cstr(b, ",");
		jbuf_str(b, names ? names[i] : fn(i));
	}
	jbuf_cstr(b, "],\"default\":");
	jbuf_str(b, names ? names[iclamp(def, 0, n - 1)] : fn(iclamp(def, 0, n - 1)));
	if (desc && desc[0]) { jbuf_cstr(b, ",\"description\":"); jbuf_str(b, desc); }
	jbuf_cstr(b, "}");
}

static void label_text(const char *label, const char *suffix, char *out, size_t cap) {
	snprintf(out, cap, "%s", label ? label : "");
	size_t n = strlen(out);
	if (n && out[n - 1] == ':') out[--n] = 0;
	if (suffix && suffix[0]) snprintf(out + n, cap - n, " (%s)", suffix);
}

static int enum_index(const char *const *names, const char *(*fn)(int), int n, const char *s) {
	for (int i = 0; s && i < n; i++)
		if (!strcmp(names ? names[i] : fn(i), s)) return i;
	return -1;
}

static bool can_filter(Session *s) {
	if (!s || !s->doc) return false;
	const Layer *l = doc_active(s->doc);
	if (!l || !l->visible || !doc_layer_ancestors_visible(s->doc, s->doc->active)) return false;
	if (l->kind == LAYER_SMART) return doc_layer_can(s->doc, s->doc->active, LOCK_ACT_STYLE, false);
	return doc_layer_can(s->doc, s->doc->active, LOCK_ACT_PAINT, session_paints_mask(s, l));
}

static bool can_adjust_pixels(Session *s) {
	if (!s || !s->doc) return false;
	const Layer *l = doc_active(s->doc);
	return l && l->kind == LAYER_RASTER && doc_layer_can(s->doc, s->doc->active, LOCK_ACT_PAINT, false);
}

static bool has_doc(Session *s) { return s && s->doc; }

/* ---- filters ---- */

static const FilterParamDesc *filter_row(const FilterSpec *sp, const char *key) {
	for (int i = 0; i < sp->nrows; i++)
		if (!strcmp(sp->rows[i].key, key)) return &sp->rows[i];
	return NULL;
}

/* "only when light_type is Spot or Point": the row a condition depends on, said in words */
static void cond_text(const FilterSpec *sp, const FilterParamDesc *d, char *out, size_t cap) {
	out[0] = 0;
	if (!d->cond) return;
	const FilterParamDesc *c = NULL;
	for (int i = 0; i < sp->nrows && !c; i++)
		if (sp->rows[i].off == d->cond - 1 && sp->rows[i].store == FPS_I32) c = &sp->rows[i];
	if (!c) return;
	size_t n = (size_t)snprintf(out, cap, "only when %s is ", c->key);
	bool first = true;
	for (int v = 0; v < 16 && n < cap; v++) {
		if (!((1 << v) & d->cond_mask)) continue;
		const char *name = c->widget == FPW_ENUM && v < c->nnames ? c->names[v] : (v ? "true" : "false");
		n += (size_t)snprintf(out + n, cap - n, "%s%s", first ? "" : " or ", name);
		first = false;
	}
}

static const char *filter_schema(const FilterSpec *sp) {
	FilterExParams def;
	filter_ex_defaults(sp->kind, &def);
	JsonBuf b; jbuf_init(&b);
	jbuf_cstr(&b, "{\"type\":\"object\",\"additionalProperties\":false,\"properties\":{");
	for (int i = 0; i < sp->nrows; i++) {
		const FilterParamDesc *d = &sp->rows[i];
		char desc[200], cond[120];
		label_text(d->label, d->suffix, desc, sizeof desc);
		cond_text(sp, d, cond, sizeof cond);
		if (cond[0]) { size_t n = strlen(desc); snprintf(desc + n, sizeof desc - n, "; %s", cond); }
		if (d->pin_stride) { size_t n = strlen(desc); snprintf(desc + n, sizeof desc - n, "; first pin"); }
		if (i) jbuf_cstr(&b, ",");
		jbuf_key(&b, d->key);
		float v = filter_param_get(&def, d, 0);
		switch (d->widget) {
		case FPW_NUMBER: put_range(&b, d->store == FPS_I32 ? "integer" : "number", d->lo, d->hi, v, desc); break;
		case FPW_ENUM: put_enum(&b, d->names, NULL, d->nnames, (int)lroundf(v), desc); break;
		case FPW_CHECK:
			jbuf_cstr(&b, "{\"type\":\"boolean\",\"default\":"); jbuf_bool(&b, v != 0.0f);
			jbuf_cstr(&b, ",\"description\":"); jbuf_str(&b, desc); jbuf_cstr(&b, "}");
			break;
		case FPW_SEED: put_range(&b, "integer", d->lo, d->hi, (double)def.base.seed, "random seed"); break;
		case FPW_KERNEL:
			jbuf_cstr(&b, "{\"type\":\"array\",\"minItems\":25,\"maxItems\":25,\"items\":");
			put_range(&b, "number", d->lo, d->hi, 0, NULL);
			jbuf_cstr(&b, ",\"description\":\"5 x 5 convolution weights, row by row\"}");
			break;
		case FPW_MAP:
			jbuf_cstr(&b, "{\"type\":\"string\",\"maxLength\":1024,\"description\":\"path of the displacement map image; without it the layer displaces itself\"}");
			break;
		default: jbuf_cstr(&b, "{}"); break;
		}
	}
	jbuf_cstr(&b, "}}");
	const char *kept = pool_keep(&b);
	jbuf_free(&b);
	return kept;
}

static bool load_map(const char *path, FilterExParams *p, float **owned, char *err, size_t cap) {
	wchar_t w[520];
	plat_utf8_to_utf16(path, w, 520);
	int mw = 0, mh = 0;
	uint8_t *raw = NULL;
	if (!plat_image_decode(w, &mw, &mh, &raw) || !raw) { snprintf(err, cap, "cannot read the displacement map '%s'", path); return false; }
	size_t n = (size_t)mw * (size_t)mh * 4;
	float *m = xmalloc_try(n * sizeof(float));
	if (!m) { xfree(raw); snprintf(err, cap, "not enough memory for the displacement map"); return false; }
	for (size_t i = 0; i < n; i++) m[i] = raw[i] / 255.0f;
	xfree(raw);
	p->map_rgba = m; p->map_w = mw; p->map_h = mh;
	*owned = m;
	return true;
}

/* settings (already checked against the schema) into p; false with err when they don't fit */
bool llm_filter_params_from_json(Session *s, FilterKind k, const JsonVal *a, FilterExParams *p, float **owned_map, char *err, size_t cap) {
	const FilterSpec *sp = filter_spec(k);
	filter_ex_defaults(k, p);
	if (s) { memcpy(p->fg, s->fg, sizeof p->fg); memcpy(p->bg, s->bg, sizeof p->bg); }
	*owned_map = NULL;
	if (!sp || !a || a->type != JSON_OBJECT) return true;
	for (int i = 0; i < a->count; i++) {
		const char *key = a->pairs[i].key;
		const JsonVal *v = a->pairs[i].val;
		const FilterParamDesc *d = filter_row(sp, key);
		if (!d) { snprintf(err, cap, "unknown key '%s'", key); return false; }
		switch (d->widget) {
		case FPW_NUMBER: filter_param_set(p, d, 0, (float)v->num); break;
		case FPW_CHECK: filter_param_set(p, d, 0, v->b ? 1.0f : 0.0f); break;
		case FPW_ENUM: filter_param_set(p, d, 0, (float)enum_index(d->names, NULL, d->nnames, v->str)); break;
		case FPW_SEED: p->base.seed = (unsigned)v->num; break;
		case FPW_KERNEL:
			for (int j = 0; j < 25 && j < v->count; j++) p->kernel[j] = (float)json_num(json_at(v, j), 0.0);
			break;
		case FPW_MAP:
			if (!load_map(v->str, p, owned_map, err, cap)) return false;
			break;
		default: break;
		}
	}
	for (int i = 0; i < a->count; i++) {
		const FilterParamDesc *d = filter_row(sp, a->pairs[i].key);
		if (d && !filter_param_active(p, d)) {
			char cond[120];
			cond_text(sp, d, cond, sizeof cond);
			snprintf(err, cap, "'%s' applies %s", d->key, cond);
			xfree(*owned_map); *owned_map = NULL;
			return false;
		}
	}
	return true;
}

static bool apply_filter_op(Session *s, const void *data, const JsonVal *a, char *err, size_t cap) {
	const FilterSpec *sp = data;
	FilterExParams p;
	float *map = NULL;
	if (!llm_filter_params_from_json(s, sp->kind, a, &p, &map, err, cap)) return false;
	bool ok = engine_filter_apply(s, &p, true, err, cap);
	xfree(map);
	return ok;
}

/* ---- adjustments ---- */

typedef struct { const AdjustSpec *spec; bool layer; } AdjOp;
static AdjOp g_adj_ops[64];
static int g_nadj;

static bool row_in(const AdjustSpec *sp, const AdjustParamDesc *d, int sel, bool top) {
	return top ? (d->sel_from < 0 || (sp->flat_sel >= 0 && adjust_param_has_sel(d, sp->flat_sel)))
		: (d->sel_from >= 0 && adjust_param_has_sel(d, sel));
}

/* one schema property for d at sel (-1: a row without a sel), its range merged with the other
 * rows of the same key a condition picks between (Hue/Saturation's Colorize) */
static void adj_prop(JsonBuf *b, const AdjustSpec *sp, const AdjustParamDesc *d0, int sel, bool top) {
	Adjust def = adjust_default(sp->kind);
	char desc[200];
	label_text(d0->label, d0->suffix, desc, sizeof desc);
	int at = d0->sel_from < 0 ? 0 : sel;
	switch (d0->widget) {
	case APW_NUMBER: {
		float lo = d0->lo, hi = d0->hi;
		for (int i = 0; i < sp->nrows; i++) {
			const AdjustParamDesc *d = &sp->rows[i];
			if (d == d0 || strcmp(d->key, d0->key) || d->widget != APW_NUMBER || !row_in(sp, d, sel, top)) continue;
			lo = fminf(lo, d->lo); hi = fmaxf(hi, d->hi);
			size_t n = strlen(desc);
			snprintf(desc + n, sizeof desc - n, "; %g..%g, %g..%g when colorize", d0->lo, d0->hi, d->lo, d->hi);
		}
		put_range(b, "number", lo, hi, adjust_param_get(&def, d0, at), desc);
		break;
	}
	case APW_CHECK:
		jbuf_cstr(b, "{\"type\":\"boolean\",\"default\":"); jbuf_bool(b, adjust_param_get(&def, d0, at) != 0.0f);
		jbuf_cstr(b, ",\"description\":"); jbuf_str(b, desc); jbuf_cstr(b, "}");
		break;
	case APW_COLOR:
		jbuf_cstr(b, "{\"type\":[\"string\",\"array\"],\"maxLength\":9,\"minItems\":3,\"maxItems\":3,\"items\":");
		put_range(b, "number", 0, 255, 0, NULL);
		jbuf_cstr(b, ",\"description\":\"a colour: '#rrggbb' or [r, g, b] in 0..255\"}");
		break;
	case APW_ENUM:
		put_enum(b, d0->names, d0->name_fn, d0->nnames, (int)adjust_param_get(&def, d0, at), desc);
		break;
	case APW_CURVE:
		jbuf_cstr(b, "{\"type\":\"array\",\"minItems\":2,\"maxItems\":16,\"items\":{\"type\":\"array\",\"minItems\":2,\"maxItems\":2,\"items\":");
		put_range(b, "number", 0, 255, 0, NULL);
		jbuf_cstr(b, "},\"description\":\"the curve's points [input, output] in 0..255; the identity is [[0,0],[255,255]]\"}");
		break;
	default: jbuf_cstr(b, "{}"); break;
	}
}

/* the properties of sel (top: the top level) without repeating a key */
static void adj_props(JsonBuf *b, const AdjustSpec *sp, int sel, bool top) {
	bool any = false;
	for (int i = 0; i < sp->nrows; i++) {
		const AdjustParamDesc *d = &sp->rows[i];
		if (!row_in(sp, d, sel, top)) continue;
		bool dup = false;
		for (int j = 0; j < i && !dup; j++) dup = row_in(sp, &sp->rows[j], sel, top) && !strcmp(sp->rows[j].key, d->key);
		if (dup) continue;
		if (any) jbuf_cstr(b, ",");
		any = true;
		jbuf_key(b, d->key);
		adj_prop(b, sp, d, top ? sp->flat_sel : sel, top);
	}
}

static const char *adjust_schema(const AdjustSpec *sp) {
	JsonBuf b; jbuf_init(&b);
	jbuf_cstr(&b, "{\"type\":\"object\",\"additionalProperties\":false,\"properties\":{");
	size_t before = b.len;
	adj_props(&b, sp, -1, true);
	bool any = b.len > before;
	for (int s = 0; s < sp->nsels; s++) {
		if (any) jbuf_cstr(&b, ",");
		any = true;
		jbuf_key(&b, sp->sels[s]);
		char d[96];
		snprintf(d, sizeof d, "the %s values of %s", sp->sels[s], sp->label);
		jbuf_cstr(&b, "{\"type\":\"object\",\"additionalProperties\":false,\"description\":");
		jbuf_str(&b, d);
		jbuf_cstr(&b, ",\"properties\":{");
		adj_props(&b, sp, s, false);
		jbuf_cstr(&b, "}}");
	}
	jbuf_cstr(&b, "}}");
	const char *kept = pool_keep(&b);
	jbuf_free(&b);
	return kept;
}

/* the row for key that applies to a's current settings: sel -1 looks at the top level (rows
 * without a sel, then the flat sel's), sel >= 0 at that sel's rows */
static const AdjustParamDesc *adj_row(const AdjustSpec *sp, const Adjust *a, const char *key, int sel, int *at, char *err, size_t cap) {
	const AdjustParamDesc *any = NULL;
	for (int i = 0; i < sp->nrows; i++) {
		const AdjustParamDesc *d = &sp->rows[i];
		if (strcmp(d->key, key) || !row_in(sp, d, sel, sel < 0)) continue;
		any = d;
		if (adjust_param_active(a, d)) {
			*at = d->sel_from < 0 ? 0 : sel < 0 ? sp->flat_sel : sel;
			return d;
		}
	}
	if (any) snprintf(err, cap, "'%s' does not apply with the current settings", key);
	else snprintf(err, cap, "unknown key '%s'", key);
	return NULL;
}

static bool adj_set(const AdjustSpec *sp, Adjust *a, const char *key, int sel, const JsonVal *v, const char *path, char *err, size_t cap) {
	int at = 0;
	const AdjustParamDesc *d = adj_row(sp, a, key, sel, &at, err, cap);
	if (!d) return false;
	switch (d->widget) {
	case APW_NUMBER:
		/* the table's ends are floats: 0.1 in JSON is a hair below 0.1f, so compare as floats */
		if ((float)v->num < d->lo || (float)v->num > d->hi) {
			snprintf(err, cap, "'%s%s' = %g is out of range %g..%g with the current settings", path, key, v->num, d->lo, d->hi);
			return false;
		}
		adjust_param_set(a, d, at, (float)v->num);
		break;
	case APW_CHECK: adjust_param_set(a, d, at, v->b ? 1.0f : 0.0f); break;
	case APW_ENUM: adjust_param_set(a, d, at, (float)enum_index(d->names, d->name_fn, d->nnames, v->str)); break;
	case APW_COLOR: {
		float c[4];
		if (!llm_parse_color(v, c)) { snprintf(err, cap, "'%s%s' is not a colour ('#rrggbb' or [r, g, b])", path, key); return false; }
		memcpy(adjust_param_ptr(a, d, at), c, 3 * sizeof(float));
		break;
	}
	case APW_CURVE: {
		CurveChannel *cc = adjust_param_ptr(a, d, at);
		cc->n = v->count;
		for (int i = 0; i < v->count; i++) {
			const JsonVal *pt = json_at(v, i);
			cc->p[i].input = (float)json_num(json_at(pt, 0), 0) / 255.0f;
			cc->p[i].output = (float)json_num(json_at(pt, 1), 0) / 255.0f;
			for (int j = 0; j < i; j++)
				if (fabsf(cc->p[j].input - cc->p[i].input) < 1e-6f) {
					snprintf(err, cap, "'%s%s' has two points at input %g", path, key, json_num(json_at(pt, 0), 0));
					return false;
				}
		}
		break;
	}
	default: break;
	}
	return true;
}

/* settings into a (defaults first). Booleans and choices go first so the ranges that depend
 * on them (Colorize) are known when the numbers are checked. */
bool llm_adjust_from_json(AdjustKind k, const JsonVal *s, Adjust *a, char *err, size_t cap) {
	const AdjustSpec *sp = adjust_spec(k);
	*a = adjust_default(k);
	if (!sp || !s || s->type != JSON_OBJECT) return true;
	for (int pass = 0; pass < 2; pass++) {
		for (int i = 0; i < s->count; i++) {
			const char *key = s->pairs[i].key;
			const JsonVal *v = s->pairs[i].val;
			int sel = -1;
			for (int j = 0; j < sp->nsels && sel < 0; j++)
				if (!strcmp(sp->sels[j], key)) sel = j;
			if (sel >= 0) {
				if (pass == 0) continue;
				char path[64];
				snprintf(path, sizeof path, "%s.", key);
				for (int j = 0; j < v->count; j++)
					if (!adj_set(sp, a, v->pairs[j].key, sel, v->pairs[j].val, path, err, cap)) return false;
				continue;
			}
			bool early = v->type == JSON_BOOL || v->type == JSON_STR;
			if (early != (pass == 0)) continue;
			if (!adj_set(sp, a, key, -1, v, "", err, cap)) return false;
		}
		/* ticking Colorize raises Saturation to 25 as the panel does (app_props.c), or the
		 * colour would have no saturation; a saturation given in the settings still wins */
		if (pass == 0 && k == ADJ_HUE_SATURATION && a->hs_colorize && a->saturation < 25.0f) a->saturation = 25.0f;
	}
	if (k == ADJ_LEVELS)
		for (int c = 0; c < 4; c++)
			if (a->levels[c].in_black * 255.0f > a->levels[c].in_white * 255.0f - 2.0f + 1e-3f) {
				snprintf(err, cap, "levels: input_black must stay at least 2 below input_white (%s)", sp->sels[c]);
				return false;
			}
	return true;
}

static bool apply_adjust_op(Session *s, const void *data, const JsonVal *j, char *err, size_t cap) {
	const AdjOp *op = data;
	Adjust a;
	if (!llm_adjust_from_json(op->spec->kind, j, &a, err, cap)) return false;
	if (op->layer) {
		if (!s->doc) { snprintf(err, cap, "no open document"); return false; }
		layer_new_adjustment_with(s, &a);
		return true;
	}
	return engine_adjust_pixels(s, &a, op->spec->label, err, cap);
}

/* ---- the table ---- */

static void add_op(const char *id, const char *desc, const char *schema, bool (*enabled)(Session *),
	const void *data, bool (*apply)(Session *, const void *, const JsonVal *, char *, size_t)) {
	if (g_nops >= MAX_GEN_OPS) return;
	snprintf(g_ids[g_nops], sizeof g_ids[0], "%s", id);
	snprintf(g_desc[g_nops], sizeof g_desc[0], "%s", desc);
	g_ops[g_nops] = (LlmOpSpec){ g_ids[g_nops], g_desc[g_nops], schema, enabled, NULL, data, apply };
	g_nops++;
}

static void build(void) {
	if (g_built) return;
	g_built = true;
	for (int k = 0; k < FILTER_KIND_COUNT; k++) {
		const FilterSpec *sp = filter_spec((FilterKind)k);
		if (!sp) continue;
		add_op(sp->id, filter_ex_name(sp->kind), filter_schema(sp), can_filter, sp, apply_filter_op);
	}
	for (int i = 0; i < adjust_spec_count(); i++) {
		const AdjustSpec *sp = adjust_spec_at(i);
		if (!sp->nrows) continue; /* Invert, Desaturate, Equalize: plain commands */
		const char *schema = adjust_schema(sp);
		char id[96], desc[112];
		for (int layer = 0; layer < 2 && g_nadj < (int)(sizeof g_adj_ops / sizeof g_adj_ops[0]); layer++) {
			g_adj_ops[g_nadj] = (AdjOp){ sp, layer != 0 };
			snprintf(id, sizeof id, layer ? "layer.adjustment.%s" : "image.adjustments.%s", sp->key);
			snprintf(desc, sizeof desc, layer ? "New %s adjustment layer" : "%s, baked into the active pixel layer", sp->label);
			add_op(id, desc, schema, layer ? has_doc : can_adjust_pixels, &g_adj_ops[g_nadj], apply_adjust_op);
			g_nadj++;
		}
	}
}

const LlmOpSpec *llm_ops2_table(int *out_count) {
	build();
	if (out_count) *out_count = g_nops;
	return g_ops;
}
