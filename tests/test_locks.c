/* Gate: unified lock rules (doc_layer_can / doc_layer_alpha_locked / doc_ptr_can) across all
 * layer kinds, lock flags, inheritance depths, mask targeting, and background transforms. */
#define PC_MEM_TAG MEM_MISC
#include "engine.h"
#include "doc_text.h"
#include "ops_vector.h"
#include "plat.h"
#include "trace/trace.h"
#include <stdio.h>
#include <string.h>

static int g_fail = 0, g_checks = 0;

static void check(bool ok, const char *what) {
	g_checks++;
	if (!ok) {
		printf("  FAIL %s\n", what);
		g_fail++;
	}
}

typedef struct {
	const char *name;
	LayerKind kind;
	bool is_bg;
	bool has_px;
} KindSpec;

static const KindSpec KINDS[] = {
	{ "bg",         LAYER_RASTER,     true,  true  },
	{ "raster",     LAYER_RASTER,     false, true  },
	{ "smart",      LAYER_SMART,      false, true  },
	{ "text",       LAYER_TEXT,       false, true  },
	{ "shape",      LAYER_SHAPE,      false, true  },
	{ "adjustment", LAYER_ADJUSTMENT, false, false },
	{ "group",      LAYER_GROUP,      false, true  }, /* has a raster child so eff.pixels inherits to child on transform */
};

static const char *LOCK_NAMES[] = { "none", "trans", "px", "pos", "all" };
static const char *LOC_NAMES[]  = { "direct", "parent", "grandparent" };
static const char *ACT_NAMES[]  = { "paint", "move", "transform", "style", "delete" };

static Locks make_lock(int lock_idx) {
	Locks k = { 0 };
	if (lock_idx == 1) k.transparent = true;
	else if (lock_idx == 2) k.pixels = true;
	else if (lock_idx == 3) k.position = true;
	else if (lock_idx == 4) k.all = true;
	return k;
}

/* What each action may do, written out as data (not as the rule's own logic, which would agree with
 * itself whatever it says). Rows follow KINDS, columns the lock (none, transparent, pixels,
 * position, all), each string the actions paint/move/transform/style/delete, 1 = allowed. A
 * group's lock reaches its raster child, so a pixel-locked group cannot transform. Painting a mask
 * is allowed under every lock but "all" (checked apart). */
static const char *EXPECT[7][5] = {
	/*               none     trans    pixels   pos      all   */
	/* bg     */ { "10110", "10110", "00010", "10110", "00000" },
	/* raster */ { "11111", "11111", "01011", "10011", "00000" },
	/* smart  */ { "01111", "01111", "01011", "00011", "00000" },
	/* text   */ { "01111", "01111", "01011", "00011", "00000" },
	/* shape  */ { "01111", "01111", "01011", "00011", "00000" },
	/* adjust */ { "01111", "01111", "01111", "00011", "00000" },
	/* group  */ { "01111", "01111", "01011", "00011", "00000" },
};

static bool expected_can(const KindSpec *ks, int lock_idx, LayerLockAction act, bool on_mask) {
	if (on_mask && act == LOCK_ACT_PAINT) return lock_idx != 4;
	return EXPECT[ks - KINDS][lock_idx][(int)act] == '1';
}

static void add_subject_layer(Document *d, const KindSpec *ks, uint64_t parent_id, int *out_idx) {
	Layer l;
	layer_init(&l, d, ks->name);
	l.kind = ks->kind;
	l.is_background = ks->is_bg;
	l.parent_id = parent_id;
	if (ks->kind == LAYER_GROUP) {
		/* Add an unlocked raster child underneath so group descendant checks have a real child */
		Layer ch;
		layer_init(&ch, d, "child_raster");
		ch.parent_id = l.id;
		doc_insert_layer(d, d->nlayers, &ch);
	}
	*out_idx = doc_insert_layer(d, d->nlayers, &l);
}

static void test_lock_matrix(void) {
	static const LayerLockAction ACTS[5] = {
		LOCK_ACT_PAINT, LOCK_ACT_MOVE, LOCK_ACT_TRANSFORM, LOCK_ACT_STYLE, LOCK_ACT_DELETE
	};
	for (size_t ki = 0; ki < sizeof KINDS / sizeof *KINDS; ki++) {
		const KindSpec *ks = &KINDS[ki];
		int nlocs = ks->is_bg ? 1 : 3;
		for (int loc = 0; loc < nlocs; loc++) {
			for (int lk = 0; lk < 5; lk++) {
				Document *d = doc_new(64, 64, MODE_RGB, SAMPLE_U8, NULL, "matrix");
				Layer gp, pr;
				layer_init(&gp, d, "GP"); gp.kind = LAYER_GROUP;
				int gp_i = doc_insert_layer(d, d->nlayers, &gp);
				layer_init(&pr, d, "PR"); pr.kind = LAYER_GROUP; pr.parent_id = gp.id;
				int pr_i = doc_insert_layer(d, d->nlayers, &pr);

				int subj_i = -1;
				add_subject_layer(d, ks, ks->is_bg ? 0 : pr.id, &subj_i);

				int lock_target = (loc == 0) ? subj_i : (loc == 1 ? pr_i : gp_i);
				doc_layer_mut(d, lock_target)->locks = make_lock(lk);

				Locks eff = make_lock(lk);
				bool exp_alpha = eff.all || eff.transparent;
				char msg[160];
				snprintf(msg, sizeof msg, "%s %s %s alpha_locked", ks->name, LOC_NAMES[loc], LOCK_NAMES[lk]);
				check(doc_layer_alpha_locked(d, subj_i) == exp_alpha, msg);

				for (int ai = 0; ai < 5; ai++) {
					for (int om = 0; om < 2; om++) {
						bool exp = expected_can(ks, lk, ACTS[ai], om != 0);
						bool got = doc_layer_can(d, subj_i, ACTS[ai], om != 0);
						snprintf(msg, sizeof msg, "%s %s %s act=%s mask=%d",
							ks->name, LOC_NAMES[loc], LOCK_NAMES[lk], ACT_NAMES[ai], om);
						check(got == exp, msg);
					}
				}
				doc_free(d);
			}
		}
	}
}

static void test_group_descendants_and_ptr(void) {
	Document *d = doc_new(64, 64, MODE_RGB, SAMPLE_U8, NULL, "grp");
	Layer g, r, a;
	layer_init(&g, d, "G"); g.kind = LAYER_GROUP;
	layer_init(&r, d, "R"); r.parent_id = g.id;
	layer_init(&a, d, "A"); a.kind = LAYER_ADJUSTMENT; a.parent_id = g.id;
	int ri = doc_insert_layer(d, d->nlayers, &r);
	int ai = doc_insert_layer(d, d->nlayers, &a);
	int gi = doc_insert_layer(d, d->nlayers, &g);

	/* Adjustment child with pixel lock does not block group transform; raster child with pixel lock does */
	doc_layer_mut(d, ai)->locks.pixels = true;
	check(doc_layer_can(d, gi, LOCK_ACT_TRANSFORM, false), "adj pixel lock allows group transform");
	check(doc_layer_can(d, gi, LOCK_ACT_MOVE, false), "adj pixel lock allows group move");
	doc_layer_mut(d, ri)->locks.pixels = true;
	check(!doc_layer_can(d, gi, LOCK_ACT_TRANSFORM, false), "raster child pixel lock blocks group transform");
	check(doc_layer_can(d, gi, LOCK_ACT_MOVE, false), "raster child pixel lock allows group move");
	check(doc_layer_can(d, gi, LOCK_ACT_DELETE, false), "raster child pixel lock allows group delete");

	doc_layer_mut(d, ri)->locks = (Locks){ .position = true };
	check(!doc_layer_can(d, gi, LOCK_ACT_MOVE, false), "child pos lock blocks group move");
	check(!doc_layer_can(d, gi, LOCK_ACT_TRANSFORM, false), "child pos lock blocks group transform");
	check(doc_layer_can(d, gi, LOCK_ACT_DELETE, false), "child pos lock allows group delete");
	check(doc_layer_can(d, gi, LOCK_ACT_STYLE, false), "child pos lock allows group style");

	doc_layer_mut(d, ri)->locks = (Locks){ .all = true };
	check(!doc_layer_can(d, gi, LOCK_ACT_DELETE, false), "child all lock blocks group delete");
	check(doc_layer_can(d, gi, LOCK_ACT_STYLE, false), "child all lock allows group style");

	/* An empty group (or adjustment-only group) is not blocked from transform by pixel lock */
	doc_layer_mut(d, ri)->locks = (Locks){ 0 };
	Layer eg;
	layer_init(&eg, d, "EmptyG"); eg.kind = LAYER_GROUP; eg.locks.pixels = true;
	int egi = doc_insert_layer(d, d->nlayers, &eg);
	check(doc_layer_can(d, egi, LOCK_ACT_TRANSFORM, false), "empty group allows transform under pixel lock");

	/* doc_ptr_can & doc_ptr_alpha_locked: stand-in Layer represents mask edit */
	doc_layer_mut(d, ri)->locks = (Locks){ 0 };
	doc_layer_mut(d, gi)->locks = (Locks){ .pixels = true, .transparent = true };
	const Layer *rp = d->layers[ri];
	Layer stand = *rp;
	check(!doc_ptr_can(d, rp, LOCK_ACT_PAINT), "doc_ptr_can pixels inherited lock blocks pixel paint");
	check(doc_ptr_can(d, &stand, LOCK_ACT_PAINT), "doc_ptr_can stand-in (mask) ignores inherited pixel lock");
	check(doc_ptr_alpha_locked(d, rp), "doc_ptr_alpha_locked honors inherited transparent lock");
	check(!doc_ptr_alpha_locked(d, &stand), "doc_ptr_alpha_locked stand-in (mask) ignores transparent lock");
	doc_layer_mut(d, gi)->locks.all = true;
	check(!doc_ptr_can(d, &stand, LOCK_ACT_PAINT), "doc_ptr_can stand-in (mask) blocked by inherited all lock");
	doc_free(d);
}

static void test_bg_transform_and_pick(void) {
	Session s;
	session_init(&s, (Services){ 0 });
	session_new_document(&s, 128, 128, 0, "bg_tf");
	cmd_run(&s, "layer.new");
	Layer *c = doc_layer_mut(s.doc, 1);
	float red[4] = { 1, 0, 0, 1 };
	surface_fill_rect(&c->pixels, rect_make(20, 20, 80, 80), red);
	session_invalidate_layer(&s, c);
	history_push(&s, "Paint");
	int gi = layer_new_group(&s, "LockGrp", BLEND_PASS_THROUGH, 1.0f, true);
	int ci = gi - 1;
	layer_select(&s, ci);

	/* layer_pick_at respects inherited group all lock */
	check(layer_pick_at(s.doc, 40, 40) == ci, "layer_pick_at hits unlocked child inside group");
	doc_layer_mut(s.doc, gi)->locks.all = true;
	/* the locked Background is clicked through too, so nothing is picked */
	check(layer_pick_at(s.doc, 40, 40) == -1, "layer_pick_at skips child inside all-locked group and the locked Background");
	doc_layer_mut(s.doc, gi)->locks.all = false;

	/* Background transform rejects finish if parent group becomes position- or all-locked in flight */
	double sr[4] = { 20, 20, 80, 80 };
	double q[4][2] = { { 25, 25 }, { 95, 20 }, { 90, 95 }, { 20, 90 } };
	TfBgWork *w1 = engine_transform_bg_prepare(&s, &ci, 1, sr, q, INTERP_BILINEAR, "BG TF PosLock");
	check(w1 != NULL, "engine_transform_bg_prepare succeeds before lock");
	if (w1) {
		engine_transform_bg_run(w1);
		doc_layer_mut(s.doc, gi)->locks.position = true;
		check(!engine_transform_bg_finish(&s, w1), "engine_transform_bg_finish rejects inherited group position lock");
		doc_layer_mut(s.doc, gi)->locks.position = false;
		engine_transform_bg_free(w1);
	}
	TfBgWork *w2 = engine_transform_bg_prepare(&s, &ci, 1, sr, q, INTERP_BILINEAR, "BG TF AllLock");
	check(w2 != NULL, "engine_transform_bg_prepare succeeds before all-lock");
	if (w2) {
		engine_transform_bg_run(w2);
		doc_layer_mut(s.doc, gi)->locks.all = true;
		check(!engine_transform_bg_finish(&s, w2), "engine_transform_bg_finish rejects inherited group all lock");
		doc_layer_mut(s.doc, gi)->locks.all = false;
		engine_transform_bg_free(w2);
	}

	/* Background from Layer sets position + transparent lock */
	cmd_run(&s, "layer.new.backgroundFromLayer");
	const Layer *bg = s.doc->layers[0];
	check(bg->is_background && bg->locks.position && bg->locks.transparent,
		"Background from Layer sets position and transparent locks");
	check(!doc_layer_can(s.doc, 0, LOCK_ACT_MOVE, false), "Background cannot move");
	check(doc_layer_can(s.doc, 0, LOCK_ACT_TRANSFORM, false), "Background can Free Transform");

	session_close_document(&s);
}

int main(void) {
	par_init();
	trace_init();
	printf("test_locks:\n");
	test_lock_matrix();
	test_group_descendants_and_ptr();
	test_bg_transform_and_pick();
	printf("test_locks: %s (%d checks, %d failed)\n", g_fail ? "FAILED" : "OK", g_checks, g_fail);
	return g_fail ? 1 : 0;
}
