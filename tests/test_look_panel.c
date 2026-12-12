/* Gate tests for LightCraft Edit-panel parity (docs/PLAN-EDIT-PANEL-PARITY.md §8):
 * Gate 1: Structure (sections, subgroups, flyouts, row order)
 * Gate 2: Value formatting (ControlSpec::format) and per-row track styles
 * Gate 5: Honesty (every live slider affects pixels, section eye disables effect keeping values,
 *         section reset, and Vignette Paint Overlay style). */
#include "adjust.h"
#include "adjust_look_map.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static int g_pass, g_fail;
#define CHECK(cond, msg) do { \
	if (cond) { g_pass++; } \
	else { g_fail++; printf("FAIL: %s\n", msg); } \
} while (0)

static void test_structure_gate(void) {
	static const char *exp_secs[LOOK_SEC_COUNT] = {
		"Light", "Color", "Effects", "Detail", "Optics", "Lens Blur", "Channel Mixer", "Calibration"
	};
	for (int s = 0; s < LOOK_SEC_COUNT; s++)
		CHECK(strcmp(look_section_title(s), exp_secs[s]) == 0, "section title order");

	char tree[8192];
	size_t len = look_panel_dump_tree(tree, sizeof tree);
	CHECK(len > 500 && len < sizeof tree, "dump tree non-empty");
	CHECK(strstr(tree, "[Light]\n") != NULL, "has [Light]");
	CHECK(strstr(tree, "[Calibration]\n") != NULL, "has [Calibration]");
	CHECK(strstr(tree, "  flyout Curve (flyout.curve)\n") != NULL, "has Curve flyout");
	CHECK(strstr(tree, "  flyout Color Mixer (flyout.mixer)\n") != NULL, "has Color Mixer flyout");
	CHECK(strstr(tree, "  flyout Color Grading (flyout.grading)\n") != NULL, "has Color Grading flyout");
	CHECK(strstr(tree, "  sub Vignette (sub.vignette)\n") != NULL, "has Vignette subgroup");
	CHECK(strstr(tree, "  sub Grain (sub.grain)\n") != NULL, "has Grain subgroup");
	CHECK(strstr(tree, "  sub Red Primary (sub.redPrimary)\n") != NULL, "has Red Primary subgroup");
	CHECK(strstr(tree, "  sub Blue Primary (sub.bluePrimary)\n") != NULL, "has Blue Primary subgroup");
}

static void test_format_and_tracks_gate(void) {
	char b[64];
	look_format_value(b, sizeof b, -100.0f, -100.0f, 0, "");     CHECK(strcmp(b, "-100") == 0, "fmt -100");
	look_format_value(b, sizeof b, -11.0f, -100.0f, 0, "");      CHECK(strcmp(b, "-11") == 0, "fmt -11");
	look_format_value(b, sizeof b, -0.04f, -100.0f, 0, "");      CHECK(strcmp(b, "0") == 0, "fmt -0.04 -> 0 (never -0)");
	look_format_value(b, sizeof b, 0.0f, -100.0f, 0, "");        CHECK(strcmp(b, "0") == 0, "fmt 0");
	look_format_value(b, sizeof b, 100.0f, -100.0f, 0, "");      CHECK(strcmp(b, "+100") == 0, "fmt +100 signed");
	look_format_value(b, sizeof b, 100.0f, 0.0f, 0, "%");        CHECK(strcmp(b, "100%") == 0, "fmt 100% unsigned");
	look_format_value(b, sizeof b, 0.5f, -5.0f, 2, " EV");       CHECK(strcmp(b, "+0.50 EV") == 0, "fmt +0.50 EV");
	look_format_value(b, sizeof b, -0.001f, -5.0f, 2, " EV");    CHECK(strcmp(b, "0.00 EV") == 0, "fmt -0.001 -> 0.00 EV");
	look_format_value(b, sizeof b, 1.0f, 0.5f, 1, "");           CHECK(strcmp(b, "1.0") == 0, "fmt 1.0");
	look_format_value(b, sizeof b, 180.0f, 0.0f, 0, "\xC2\xB0"); CHECK(strcmp(b, "180\xC2\xB0") == 0, "fmt 180 deg");

	int n = 0;
	const LookRowSpec *rows = look_panel_rows(&n);
	bool saw_temp = false, saw_tint = false, saw_vib = false, saw_cal_r = false;
	for (int i = 0; i < n; i++) {
		if (strcmp(rows[i].id, "wb.tempRel") == 0) { CHECK(rows[i].track == TRACK_TEMP, "temp track"); saw_temp = true; }
		if (strcmp(rows[i].id, "wb.tint") == 0) { CHECK(rows[i].track == TRACK_TINT, "tint track"); saw_tint = true; }
		if (strcmp(rows[i].id, "color.vibrance") == 0) {
			CHECK(rows[i].track == TRACK_GRADIENT && rows[i].col_lo == 0x7a7a7au && rows[i].col_hi == 0xd8406au, "vibrance gradient");
			saw_vib = true;
		}
		if (strcmp(rows[i].id, "calibration.redHue") == 0) {
			CHECK(rows[i].track == TRACK_GRADIENT && rows[i].col_lo == 0xe0306au && rows[i].col_hi == 0xe08a30u, "cal red hue gradient");
			saw_cal_r = true;
		}
	}
	CHECK(saw_temp && saw_tint && saw_vib && saw_cal_r, "found key track rows");
}

static float max_diff(const float *a, const float *b, int n) {
	float m = 0.0f;
	for (int i = 0; i < n; i++) {
		float d = fabsf(a[i] - b[i]);
		if (d > m) m = d;
	}
	return m;
}

static void test_honesty_and_section_eye(void) {
	float base[24] = {
		0.75f, 0.30f, 0.20f, 1.0f,
		0.20f, 0.65f, 0.35f, 1.0f,
		0.25f, 0.35f, 0.80f, 1.0f,
		0.55f, 0.50f, 0.45f, 1.0f,
		0.12f, 0.10f, 0.14f, 1.0f,
		0.88f, 0.86f, 0.84f, 1.0f,
	};
	int n = 0;
	const LookRowSpec *rows = look_panel_rows(&n);
	int live_checked = 0;
	for (int i = 0; i < n; i++) {
		const LookRowSpec *r = &rows[i];
		if (r->kind != LR_SLIDER || r->field_off < 0) continue;
		if (r->dep == LDEP_VIG_AMT || r->dep == LDEP_GRAIN_AMT) continue; /* tested spatially */
		if (strcmp(r->id, "vignette.amount") == 0 || strcmp(r->id, "grain.amount") == 0) continue;
		Adjust a = { 0 };
		a.kind = ADJ_PHOTO_LOOK;
		adj_look_init_defaults(&a);
		float *fp = (float *)((char *)&a + r->field_off);
		*fp = (r->hi > 10.0f) ? 60.0f : 1.5f;
		float out[24];
		memcpy(out, base, sizeof base);
		adj_look_buf(out, 6, &a, 1.0f, NULL);
		CHECK(max_diff(base, out, 24) > 1e-3f, r->id);
		live_checked++;
	}
	CHECK(live_checked >= 18, "all live point sliders verified");

	/* Section eye toggle disables effect while keeping stored values */
	Adjust a = { 0 };
	a.kind = ADJ_PHOTO_LOOK;
	adj_look_init_defaults(&a);
	a.look_exposure = 1.5f;
	a.look_cal_r_hue = 50.0f;
	a.look_off = (1 << LOOK_SEC_LIGHT) | (1 << LOOK_SEC_CALIBRATION);
	CHECK(adj_look_is_identity(&a), "all modified sections eye-off -> identity");
	CHECK(a.look_exposure == 1.5f && a.look_cal_r_hue == 50.0f, "eye-off preserves stored values");

	float out[24];
	memcpy(out, base, sizeof base);
	adj_look_buf(out, 6, &a, 1.0f, NULL);
	CHECK(max_diff(base, out, 24) < 1e-6f, "eye-off produces unchanged pixels");

	/* Reset section clears only target section */
	look_reset_section(&a, LOOK_SEC_LIGHT);
	CHECK(a.look_exposure == 0.0f && a.look_cal_r_hue == 50.0f, "reset Light keeps Calibration");
	CHECK((a.look_off & (1 << LOOK_SEC_LIGHT)) == 0, "reset Light clears eye-off bit");

	/* Vignette style: Highlight Priority vs Paint Overlay differ on bright corner pixel */
	Adjust v0 = { 0 }, v2 = { 0 };
	v0.kind = v2.kind = ADJ_PHOTO_LOOK;
	adj_look_init_defaults(&v0); adj_look_init_defaults(&v2);
	v0.look_vig_amount = v2.look_vig_amount = -80.0f;
	v0.look_vig_hi = v2.look_vig_hi = 80.0f;
	v0.look_vig_style = 0; v2.look_vig_style = 2;
	float p0[4] = { 0.9f, 0.9f, 0.9f, 1.0f }, p2[4] = { 0.9f, 0.9f, 0.9f, 1.0f };
	adj_look_spatial_tile(p0, 0, 0, 1, 1, 100, 100, &v0, 1.0f, NULL);
	adj_look_spatial_tile(p2, 0, 0, 1, 1, 100, 100, &v2, 1.0f, NULL);
	CHECK(max_diff(p0, p2, 4) > 0.05f, "Vignette Paint Overlay differs from Highlight Priority");
}

int main(void) {
	test_structure_gate();
	test_format_and_tracks_gate();
	test_honesty_and_section_eye();
	printf("test_look_panel: %d passed, %d failed\n", g_pass, g_fail);
	return g_fail ? 1 : 0;
}
