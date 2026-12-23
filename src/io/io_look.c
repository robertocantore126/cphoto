/* Photo Look's parameters in a .pcc layer record (format 22). Each group is written with its count, so
 * a parameter added later goes at the end of its table and older files still read, the new one
 * keeping its default. tests/test_look_tiles.c fails when a field of Adjust is in neither table. */
#define PC_MEM_TAG MEM_IO
#include "io_text.h"
#include <stddef.h>

typedef struct { uint16_t off, n; } FloatRun;
#define F(f) { (uint16_t)offsetof(Adjust, f), (uint16_t)(sizeof(((Adjust *)0)->f) / sizeof(float)) }
static const FloatRun FLOATS[] = {
	F(look_intensity), F(look_temp), F(look_tint), F(look_exposure), F(look_contrast),
	F(look_highlights), F(look_shadows), F(look_whites), F(look_blacks),
	F(look_tc_hi), F(look_tc_lights), F(look_tc_darks), F(look_tc_sh), F(look_fade),
	F(look_vibrance), F(look_saturation), F(look_mixer), F(look_grade), F(look_blending), F(look_balance),
	F(look_texture), F(look_clarity), F(look_dehaze),
	F(look_vig_amount), F(look_vig_mid), F(look_vig_round), F(look_vig_feather), F(look_vig_hi),
	F(look_grain_amount), F(look_grain_size), F(look_grain_rough),
	F(look_cal_sh_tint), F(look_cal_r_hue), F(look_cal_r_sat), F(look_cal_g_hue), F(look_cal_g_sat),
	F(look_cal_b_hue), F(look_cal_b_sat), F(look_tc_refine_sat),
	F(look_sharp_amt), F(look_sharp_rad), F(look_sharp_detail), F(look_sharp_mask),
	F(look_nr_lum), F(look_nr_detail), F(look_nr_contrast), F(look_nr_color), F(look_nr_color_detail), F(look_nr_color_smooth),
	F(look_opt_dist), F(look_opt_vig), F(look_opt_vig_mid),
	F(look_def_purple), F(look_def_purple_lo), F(look_def_purple_hi),
	F(look_def_green), F(look_def_green_lo), F(look_def_green_hi), F(look_ca_red), F(look_ca_blue),
	F(look_lb_amount), F(look_lb_boost), F(look_lb_trans), F(look_chmix),
};
#undef F

enum { MAX_FLOATS = 256, NINTS = 11 };

static int floats_n(void) {
	int n = 0;
	for (size_t i = 0; i < sizeof FLOATS / sizeof FLOATS[0]; i++) n += FLOATS[i].n;
	return n;
}

bool pcc_wr_look(FILE *f, const Adjust *a) {
	float v[MAX_FLOATS];
	int32_t nf = 0, ni = NINTS;
	if (floats_n() > MAX_FLOATS) return false;
	for (size_t i = 0; i < sizeof FLOATS / sizeof FLOATS[0]; i++) {
		memcpy(v + nf, (const char *)a + FLOATS[i].off, FLOATS[i].n * sizeof(float));
		nf += FLOATS[i].n;
	}
	const int32_t x[NINTS] = { a->look_preset, a->look_bw, a->look_vig_style, a->look_off, a->look_wb_mode, a->look_nr_outliers,
		a->look_opt_ca, a->look_opt_lens, a->look_lb_enabled, a->look_lb_focus, a->look_lb_shape };
	return fwrite(&nf, 4, 1, f) == 1 && fwrite(v, sizeof(float), (size_t)nf, f) == (size_t)nf &&
		fwrite(&ni, 4, 1, f) == 1 && fwrite(x, sizeof x, 1, f) == 1;
}

bool pcc_rd_look(FILE *f, Adjust *a) {
	int32_t nf = 0, ni = 0, x[64];
	float v[1024];
	if (fread(&nf, 4, 1, f) != 1 || nf < 0 || nf > 1024 || fread(v, sizeof(float), (size_t)nf, f) != (size_t)nf) return false;
	if (fread(&ni, 4, 1, f) != 1 || ni < 0 || ni > 64 || fread(x, 4, (size_t)ni, f) != (size_t)ni) return false;
	adj_look_init_defaults(a);
	int at = 0;
	for (size_t i = 0; i < sizeof FLOATS / sizeof FLOATS[0]; i++) {
		float *dst = (float *)((char *)a + FLOATS[i].off);
		for (int k = 0; k < FLOATS[i].n && at < nf; k++, at++) if (isfinite(v[at])) dst[k] = v[at];
	}
	for (int i = ni; i < NINTS; i++) x[i] = 0;
	a->look_preset = imax(x[0], 0); a->look_bw = x[1] != 0; a->look_vig_style = iclamp(x[2], 0, 2);
	a->look_off = x[3] & ((1 << LOOK_SEC_COUNT) - 1); a->look_wb_mode = iclamp(x[4], 0, 8); a->look_nr_outliers = x[5] != 0;
	a->look_opt_ca = x[6] != 0; a->look_opt_lens = x[7] != 0; a->look_lb_enabled = x[8] != 0;
	a->look_lb_focus = iclamp(x[9], 0, 3); a->look_lb_shape = iclamp(x[10], 0, 3);
	return true;
}

/* The stop count (0: the two end stops of the record above are the whole gradient), then for every stop
 * its colour, position and midpoint, then the smoothness and the interpolation method. */
bool pcc_wr_gradient_map(FILE *f, const Adjust *a) {
	int32_t n = a->grad_n >= 2 ? imin(a->grad_n, ADJ_GRAD_MAX_STOPS) : 0, method = a->grad_method;
	bool ok = fwrite(&n, 4, 1, f) == 1;
	for (int i = 0; ok && i < n; i++) {
		const float v[5] = { a->grad_stops[i][0], a->grad_stops[i][1], a->grad_stops[i][2], a->grad_pos[i], a->grad_mid[i] };
		ok = fwrite(v, sizeof v, 1, f) == 1;
	}
	return ok && (n == 0 || (fwrite(&a->grad_smooth, 4, 1, f) == 1 && fwrite(&method, 4, 1, f) == 1));
}

bool pcc_rd_gradient_map(FILE *f, Adjust *a) {
	int32_t n = 0, method = 0;
	if (fread(&n, 4, 1, f) != 1 || n < 0 || n == 1 || n > ADJ_GRAD_MAX_STOPS) return false;
	a->grad_n = 0;
	if (n == 0) return true;
	float smooth = 0.0f;
	for (int i = 0; i < n; i++) {
		float v[5];
		if (fread(v, sizeof v, 1, f) != 1) return false;
		for (int k = 0; k < 5; k++) if (!isfinite(v[k])) return false;
		memcpy(a->grad_stops[i], v, 3 * sizeof(float));
		a->grad_pos[i] = fclamp(v[3], 0.0f, 1.0f);
		a->grad_mid[i] = fclamp(v[4], 0.0f, 1.0f);
	}
	if (fread(&smooth, 4, 1, f) != 1 || fread(&method, 4, 1, f) != 1 || !isfinite(smooth)) return false;
	a->grad_smooth = fclamp(smooth, 0.0f, 1.0f);
	a->grad_method = iclamp(method, 0, 3);
	a->grad_n = n;
	adj_grad_bake(a);
	return true;
}
