#include "cms.h"
#include "trace/trace.h"
#include <stdio.h>
#include <stdlib.h>

static int g_fail = 0;
static void check(bool ok, const char *msg) {
	if (!ok) { printf("  FAIL: %s\n", msg); g_fail++; }
	else printf("  %-58s ok\n", msg);
}

int main(void) {
	trace_init();
	CmsProfile srgb, adobe;
	cms_profile_builtin(&srgb, CMS_SPACE_SRGB);
	cms_profile_builtin(&adobe, CMS_SPACE_ADOBE_RGB);

	CmsLut3D lut;
	cms_build_lut3d(&srgb, &adobe, CMS_INTENT_REL_COLORIMETRIC, true, &lut);
	check(!lut.is_identity, "F3: sRGB -> Adobe RGB LUT is non-identity");

	uint8_t px[4] = { 255, 0, 0, 255 }; /* pure sRGB red */
	cms_transform_rgba8(&lut, px, 1);
	/* In Adobe RGB, sRGB red has lower R (~219) and non-zero G (~0) */
	check(px[0] >= 210 && px[0] <= 230 && px[1] <= 10, "F3: sRGB pure red maps to Adobe RGB (~219,0,0)");

	uint8_t cmyk[4], rgb_back[4];
	uint8_t orig[4] = { 64, 180, 220, 255 };
	cms_rgb8_to_cmyk8(orig, cmyk, 1);
	cms_cmyk8_to_rgb8(cmyk, rgb_back, 1);
	check(abs((int)orig[0] - rgb_back[0]) <= 2 && abs((int)orig[1] - rgb_back[1]) <= 2 && abs((int)orig[2] - rgb_back[2]) <= 2,
		"F3: RGB <-> CMYK 8-bit round-trip within 2/255");

	uint8_t lab[4], lab_back[4];
	cms_rgb8_to_lab8(orig, lab, 1);
	cms_lab8_to_rgb8(lab, lab_back, 1);
	check(abs((int)orig[0] - lab_back[0]) <= 3 && abs((int)orig[1] - lab_back[1]) <= 3 && abs((int)orig[2] - lab_back[2]) <= 3,
		"F3: RGB <-> Lab 8-bit round-trip within 3/255");

	printf("test_cms: %s\n", g_fail ? "FAILED" : "OK");
	return g_fail ? 1 : 0;
}
