/* Tests for the interactive gradient engine: stops, midpoints, Oklab/Linear/Classic, smoothness, 5 spatial modes. */
#include "engine.h"
#include <math.h>
#include <stdio.h>

static int g_fail;
#define CHECK(cond, msg) do { \
	if (cond) printf("  %-62s ok\n", (msg)); \
	else { printf("  %-62s FAIL\n", (msg)); g_fail++; } \
} while (0)

int main(void) {
	printf("test_gradient: Photoshop-modeled gradient engine\n");

	FxGradient g = { 0 };
	float fg[4] = { 1.0f, 0.0f, 0.0f, 1.0f };
	float bg[4] = { 0.0f, 1.0f, 0.0f, 1.0f };
	op_gradient_init_preset(&g, 0, fg, bg);
	g.smoothness = 0.0f;

	/* Decoupled opacity stops + midpoint 13%-87% bias */
	g.na = 2;
	g.aat[0] = 0.0f; g.aalpha[0] = 1.0f;
	g.aat[1] = 1.0f; g.aalpha[1] = 0.0f;
	g.amid[0] = 0.20f;
	float c_mid[4];
	op_gradient_sample(&g, 0.20f, c_mid);
	CHECK(fabsf(c_mid[3] - 0.50f) < 0.02f, "opacity midpoint at 20% maps alpha to ~0.50");

	/* Interpolation methods: Oklab vs Linear vs Classic */
	g.cmid[0] = 0.50f;
	g.method = GRAD_METHOD_CLASSIC;
	float c_classic[4], c_lin[4], c_oklab[4];
	op_gradient_sample(&g, 0.5f, c_classic);
	g.method = GRAD_METHOD_LINEAR;
	op_gradient_sample(&g, 0.5f, c_lin);
	g.method = GRAD_METHOD_PERCEPTUAL;
	op_gradient_sample(&g, 0.5f, c_oklab);
	CHECK(fabsf(c_classic[0] - 0.5f) < 0.01f, "Classic sRGB midpoint is 0.5");
	CHECK(c_lin[0] > 0.65f && c_lin[1] > 0.65f, "Linear interpolation avoids muddy midtones");
	CHECK(fabsf(c_oklab[0] - c_classic[0]) > 0.05f, "Perceptual (Oklab) differs from Classic sRGB");

	/* Global smoothness curve */
	g.method = GRAD_METHOD_CLASSIC;
	g.smoothness = 1.0f;
	float c_sm[4];
	op_gradient_sample(&g, 0.25f, c_sm);
	CHECK(fabsf(c_sm[0] - 0.84375f) < 0.02f, "Smoothness 1.0 applies Hermite ease-in at t=0.25");

	/* Add & delete stops */
	float blue[3] = { 0.0f, 0.0f, 1.0f };
	int ni = op_gradient_add_color_stop(&g, 0.5f, blue);
	CHECK(g.nc == 3 && ni == 1, "add color stop inserts in sorted order");
	op_gradient_del_color_stop(&g, 1);
	CHECK(g.nc == 2, "delete color stop removes middle stop");
	op_gradient_del_color_stop(&g, 0);
	CHECK(g.nc == 2, "cannot delete below 2 color stops");

	/* Five spatial projection modes with explicit vector */
	g.has_vec = true;
	g.x0 = 100.0f; g.y0 = 100.0f; g.x1 = 200.0f; g.y1 = 100.0f;
	Rect b = rect_make(0, 0, 300, 300);

	g.style = FX_GRAD_LINEAR;
	CHECK(fabsf(op_gradient_t(&g, 150.0f, 100.0f, b) - 0.5f) < 1e-4f, "Linear vector t=0.5 at midpoint");
	g.style = FX_GRAD_RADIAL;
	CHECK(fabsf(op_gradient_t(&g, 100.0f, 150.0f, b) - 0.5f) < 1e-4f, "Radial vector t=0.5 at half radius");
	g.style = FX_GRAD_REFLECTED;
	CHECK(fabsf(op_gradient_t(&g, 50.0f, 100.0f, b) - 0.5f) < 1e-4f, "Reflected vector mirrors behind start");
	g.style = FX_GRAD_DIAMOND;
	CHECK(fabsf(op_gradient_t(&g, 150.0f, 150.0f, b) - 0.5f) < 1e-4f, "Diamond vector uses max-norm");
	g.style = FX_GRAD_ANGLE;
	CHECK(fabsf(op_gradient_t(&g, 100.0f, 200.0f, b) - 0.25f) < 1e-4f, "Angle vector sweeps 0.25 at +90 deg");

	printf("test_gradient: %s\n", g_fail ? "FAIL" : "OK");
	return g_fail ? 1 : 0;
}
