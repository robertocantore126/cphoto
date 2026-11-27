#include "filters.h"
#include "trace/trace.h"
#include <stdio.h>
#include <stdlib.h>

typedef struct {
	float temp, tint, exposure, contrast, highlights, shadows, whites, blacks, vibrance, saturation;
} CameraRawParams;

void filter_camera_raw_rgba(const float *in, float *out, int w, int h, const CameraRawParams *p);
void filter_lens_correction_rgba(const float *in, float *out, int w, int h, float distort, float vignette);
void filter_stylize_wind_rgba(const float *in, float *out, int w, int h, int strength, bool from_right);
void filter_hsb_hsl_rgba(const float *in, float *out, int w, int h, bool to_hsl);
void raw_demosaic_rggb16_to_rgba8(const uint16_t *bayer, int w, int h, float white_level, uint8_t *out_rgba8);

static int g_fail = 0;
static void check(bool ok, const char *msg) {
	if (!ok) { printf("  FAIL: %s\n", msg); g_fail++; }
	else printf("  %-58s ok\n", msg);
}

int main(void) {
	trace_init();
	float in[16] = { 0.4f, 0.5f, 0.6f, 1.0f, 0.4f, 0.5f, 0.6f, 1.0f, 0.4f, 0.5f, 0.6f, 1.0f, 0.4f, 0.5f, 0.6f, 1.0f };
	float out[16] = { 0 };
	CameraRawParams cr = { .exposure = 1.0f };
	filter_camera_raw_rgba(in, out, 2, 2, &cr);
	check(out[0] > in[0], "F4: Camera Raw +1 EV brightens");

	filter_lens_correction_rgba(in, out, 2, 2, 0.0f, 0.0f);
	check(out[0] == in[0], "F4: Lens Correction identity preserves pixels");

	filter_stylize_wind_rgba(in, out, 2, 2, 2, false);
	check(out[3] == 1.0f, "F4: Wind preserves alpha");

	filter_hsb_hsl_rgba(in, out, 2, 2, true);
	check(out[2] > 0.4f && out[2] < 0.6f, "F4: HSB/HSL computes lightness");

	/* Synthetic RGGB Bayer sensor (uniform mid-grey) */
	uint16_t bayer[16];
	for (int i = 0; i < 16; i++) bayer[i] = 2048;
	uint8_t rgba[16 * 4];
	raw_demosaic_rggb16_to_rgba8(bayer, 4, 4, 4095.0f, rgba);
	check(rgba[0] > 170 && rgba[0] == rgba[1] && rgba[1] == rgba[2], "F4: RGGB demosaic neutral grey to 8-bit sRGB");

	printf("test_filters_f4: %s\n", g_fail ? "FAILED" : "OK");
	return g_fail ? 1 : 0;
}
