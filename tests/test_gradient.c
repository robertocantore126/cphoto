/* Tests for the interactive gradient engine: stops, midpoints, Oklab/Linear/Classic, smoothness, 5 spatial modes. */
#include "engine.h"
#include "psd_fx.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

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
	CHECK(fabsf(op_gradient_t(&g, 150.0f, 150.0f, b) - 1.0f) < 1e-4f && fabsf(op_gradient_t(&g, 125.0f, 125.0f, b) - 0.5f) < 1e-4f,
		"Diamond vector has a corner at its end point");
	g.style = FX_GRAD_ANGLE;
	CHECK(fabsf(op_gradient_t(&g, 100.0f, 200.0f, b) - 0.25f) < 1e-4f, "Angle vector sweeps 0.25 at +90 deg");

	/* Laid out by angle and scale: a new gradient covers the object, and turning it into a vector
	 * (the canvas handles) moves nothing. */
	FxGradient n = { 0 };
	op_gradient_init_preset(&n, 0, fg, bg);
	Rect wide = rect_make(0, 0, 400, 200);
	n.style = FX_GRAD_DIAMOND;
	CHECK(n.scale == 1.0f && fx_effect_default(FX_GRADIENT_OVERLAY).grad.scale == 1.0f, "a new gradient starts at 100 %");
	CHECK(fabsf(op_gradient_t(&n, 200.0f, 50.0f, wide) - 0.5f) < 1e-4f && fabsf(op_gradient_t(&n, 200.0f, 0.0f, wide) - 1.0f) < 1e-4f,
		"  ...so its last colour lands on the object's edge");
	n.style = FX_GRAD_LINEAR;
	n.angle = 45.0f;
	CHECK(fabsf(op_gradient_t(&n, 299.5f, 99.5f, wide) - 0.75f) < 1e-3f, "Linear at 45 degrees spans the chord through the centre");
	float worst = 0.0f;
	for (int st = FX_GRAD_LINEAR; st <= FX_GRAD_DIAMOND; st++)
		for (int a = -150; a <= 180; a += 30) {
			FxGradient p = n;
			p.style = st; p.angle = (float)a; p.scale = 0.8f;
			FxGradient v = p;
			op_gradient_ensure_vec(&v, wide);
			for (int y = 10; y < 200; y += 36)
				for (int x = 10; x < 400; x += 36) {
					float e = fabsf(op_gradient_t(&p, (float)x, (float)y, wide) - op_gradient_t(&v, (float)x, (float)y, wide));
					if (st == FX_GRAD_ANGLE && e > 0.5f) e = 1.0f - e; /* the seam */
					if (e > worst) worst = e;
				}
		}
	printf("  layout vs vector, worst %.4f\n", worst);
	CHECK(worst < 0.01f, "  ...and as a vector every style and angle looks the same");

	/* The tool in a session: an unedited preset follows the colours, a fill layer takes the selection. */
	static Session s;
	session_init(&s, (Services){ 0 });
	session_new_document(&s, 200, 100, 0, "grad");
	cmd_run(&s, "layer.new");
	s.grad.non_destructive = false;
	session_set_tool(&s, TOOL_GRADIENT);
	float px[4];
	for (int k = 0; k < 2; k++) {
		float c[4] = { k ? 0.0f : 1.0f, k ? 1.0f : 0.0f, 0.0f, 1.0f };
		memcpy(s.fg, c, sizeof c);
		tool_down(&s, 0, 50, 1.0f, 0);
		tool_up(&s, 200, 50, 0);
		surface_read_rgba(&doc_active(s.doc)->pixels, 2, 50, px);
		CHECK(fabsf(px[0] - c[0]) < 0.03f && fabsf(px[1] - c[1]) < 0.03f,
			k ? "...and after the Foreground changes, the new colour" : "the tool paints the current Foreground");
	}
	session_set_tool(&s, TOOL_RECT_MARQUEE);
	tool_down(&s, 0, 0, 1.0f, 0);
	tool_move(&s, 100, 100, 1.0f, 0);
	tool_up(&s, 100, 100, 0);
	s.grad.non_destructive = true;
	session_set_tool(&s, TOOL_GRADIENT);
	tool_down(&s, 0, 50, 1.0f, 0);
	tool_up(&s, 200, 50, 0);
	const Layer *fl = doc_active(s.doc);
	float in = 0, out = 1;
	if (fl->has_mask) {
		surface_read_mask_region(&fl->mask, rect_make(50, 50, 51, 51), &in);
		surface_read_mask_region(&fl->mask, rect_make(150, 50, 151, 51), &out);
	}
	CHECK(fl->kind == LAYER_FILL && fl->has_mask && in > 0.99f && out < 0.01f, "a gradient fill layer takes the selection as its mask");

	printf("test_gradient: %s\n", g_fail ? "FAIL" : "OK");
	return g_fail ? 1 : 0;
}
