/* 3D LUT (Color Lookup) presets, .cube/.3dl file parser, and Equalize helper (FX9). */
#define PC_MEM_TAG MEM_DOC
#include "adjust.h"
#include "plat.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BUILTIN_COUNT 8
#define BUILTIN_DIM 33
#define BUILTIN_LEN (BUILTIN_DIM * BUILTIN_DIM * BUILTIN_DIM * 3)
#define MAX_CUSTOM_LUTS 4
#define MAX_CUSTOM_DIM 65

typedef struct {
	int size;
	float *data;
	volatile bool ready;
} BuiltinLut;

typedef struct {
	char path[260];
	int size;
	float *data;
} CustomLut;

static BuiltinLut g_builtin[BUILTIN_COUNT];
static CustomLut g_custom[MAX_CUSTOM_LUTS];
static PlatRw g_lut_lock;

static float smoothstep01(float x) {
	x = fclamp(x, 0.0f, 1.0f);
	return x * x * (3.0f - 2.0f * x);
}

static float luma_rec601(const float c[3]) {
	return 0.299f * c[0] + 0.587f * c[1] + 0.114f * c[2];
}

int adj_lut_preset_count(void) { return BUILTIN_COUNT + 2; } /* 0=None, 1..8=built-in, 9=Custom */

const char *adj_lut_preset_name(int idx) {
	static const char *const NAMES[] = {
		"None",
		"Warm Filter",
		"Cool Filter",
		"Teal & Orange",
		"Bleach Bypass",
		"Faded Film",
		"Day for Night",
		"Mono High Contrast",
		"Cross Process",
		"Load 3D LUT File..."
	};
	return (idx >= 0 && idx < BUILTIN_COUNT + 2) ? NAMES[idx] : "None";
}

static void eval_builtin_look(int id, const float c[3], float out[3]) {
	float l = luma_rec601(c);
	switch (id) {
	case 0: /* warm */
		out[0] = c[0] * 0.92f + 0.08f; out[1] = c[1] * 0.97f + 0.02f; out[2] = c[2] * 0.85f;
		break;
	case 1: /* cool */
		out[0] = c[0] * 0.86f; out[1] = c[1] * 0.97f + 0.01f; out[2] = c[2] * 0.90f + 0.10f;
		break;
	case 2: { /* tealOrange */
		static const float teal[3] = { 0.0f, 0.5f, 0.55f };
		static const float orange[3] = { 1.0f, 0.62f, 0.3f };
		float t = smoothstep01(l);
		for (int k = 0; k < 3; k++) {
			float tint = teal[k] * (1.0f - t) + orange[k] * t;
			out[k] = c[k] * 0.75f + fminf(tint * l * 1.1f, 1.0f) * 0.25f + (smoothstep01(c[k]) - c[k]) * 0.3f;
		}
		break;
	}
	case 3: { /* bleachBypass */
		float s = smoothstep01(l);
		for (int k = 0; k < 3; k++) {
			float desat = c[k] * 0.45f + l * 0.55f;
			out[k] = desat * 0.5f + s * 0.5f;
		}
		break;
	}
	case 4: { /* fadedFilm */
		static const float tint[3] = { 1.0f, 0.96f, 0.88f };
		for (int k = 0; k < 3; k++)
			out[k] = (0.08f + (c[k] * 0.8f + l * 0.2f) * 0.84f) * tint[k] + 0.02f;
		break;
	}
	case 5: /* dayForNight */
		out[0] = l * 0.35f; out[1] = l * 0.45f + c[1] * 0.05f; out[2] = l * 0.65f + c[2] * 0.15f;
		break;
	case 6: { /* monoContrast */
		float m = smoothstep01(smoothstep01(l));
		out[0] = out[1] = out[2] = m;
		break;
	}
	default: /* crossProcess */
		out[0] = smoothstep01(c[0]) * 1.05f; out[1] = c[1] * 1.1f - 0.03f; out[2] = c[2] * 0.7f + 0.15f;
		break;
	}
}

static bool parse_cube_text(const char *txt, int *out_n, float **out_data) {
	int n3 = 0, n1 = 0, cap = 0, cnt = 0;
	float *rows = NULL;
	float dmin[3] = { 0, 0, 0 }, dmax[3] = { 1, 1, 1 };
	const char *p = txt;
	while (*p) {
		const char *eol = strchr(p, '\n');
		size_t len = eol ? (size_t)(eol - p) : strlen(p);
		char line[512];
		size_t copy = len < sizeof line - 1 ? len : sizeof line - 1;
		memcpy(line, p, copy);
		line[copy] = 0;
		p = eol ? eol + 1 : p + len;
		char *s = line;
		while (*s == ' ' || *s == '\t' || *s == '\r') s++;
		if (*s == '#' || *s == 0) continue;
		if (strncmp(s, "LUT_3D_SIZE", 11) == 0) { n3 = atoi(s + 11); continue; }
		if (strncmp(s, "LUT_1D_SIZE", 11) == 0) { n1 = atoi(s + 11); continue; }
		if (strncmp(s, "DOMAIN_MIN", 10) == 0) { sscanf(s + 10, "%f %f %f", &dmin[0], &dmin[1], &dmin[2]); continue; }
		if (strncmp(s, "DOMAIN_MAX", 10) == 0) { sscanf(s + 10, "%f %f %f", &dmax[0], &dmax[1], &dmax[2]); continue; }
		float a, b, c;
		if (sscanf(s, "%f %f %f", &a, &b, &c) == 3) {
			if (cnt + 3 > cap) {
				cap = cap ? cap * 2 : 1024 * 3;
				rows = xrealloc(rows, (size_t)cap * sizeof(float));
			}
			rows[cnt++] = a; rows[cnt++] = b; rows[cnt++] = c;
		}
	}
	if (n3 >= 2 && n3 <= MAX_CUSTOM_DIM && cnt == n3 * n3 * n3 * 3) {
		for (int i = 0; i < cnt; i++) {
			int ch = i % 3;
			float span = dmax[ch] - dmin[ch];
			float v = fabsf(span) > 1e-6f ? (rows[i] - dmin[ch]) / span : rows[i];
			rows[i] = fclamp(v, 0.0f, 1.0f);
		}
		*out_n = n3;
		*out_data = rows;
		return true;
	}
	if (n1 >= 2 && cnt == n1 * 3) {
		int n = BUILTIN_DIM;
		float *tab = xmalloc((size_t)n * n * n * 3 * sizeof(float));
		for (int b = 0; b < n; b++)
			for (int g = 0; g < n; g++)
				for (int r = 0; r < n; r++) {
					int idx[3] = { r, g, b };
					size_t off = (((size_t)b * n + g) * n + r) * 3;
					for (int k = 0; k < 3; k++) {
						float u = idx[k] / (float)(n - 1) * (float)(n1 - 1);
						int i0 = iclamp((int)u, 0, n1 - 1), i1 = imin(i0 + 1, n1 - 1);
						float f = u - (float)i0;
						tab[off + k] = fclamp(rows[i0 * 3 + k] * (1.0f - f) + rows[i1 * 3 + k] * f, 0.0f, 1.0f);
					}
				}
		xfree(rows);
		*out_n = n;
		*out_data = tab;
		return true;
	}
	xfree(rows);
	return false;
}

static bool parse_3dl_text(const char *txt, int *out_n, float **out_data) {
	int cap = 0, cnt = 0;
	float *vals = NULL;
	const char *p = txt;
	bool saw_shaper = false;
	while (*p) {
		const char *eol = strchr(p, '\n');
		size_t len = eol ? (size_t)(eol - p) : strlen(p);
		char line[512];
		size_t copy = len < sizeof line - 1 ? len : sizeof line - 1;
		memcpy(line, p, copy);
		line[copy] = 0;
		p = eol ? eol + 1 : p + len;
		char *s = line;
		while (*s == ' ' || *s == '\t' || *s == '\r') s++;
		if (*s == '#' || *s == 0) continue;
		if (!saw_shaper) {
			float t0, t1, t2, t3;
			if (sscanf(s, "%f %f %f %f", &t0, &t1, &t2, &t3) >= 4 || strncmp(s, "0 ", 2) == 0) {
				saw_shaper = true;
				continue;
			}
		}
		float a, b, c;
		if (sscanf(s, "%f %f %f", &a, &b, &c) == 3) {
			if (cnt + 3 > cap) {
				cap = cap ? cap * 2 : 1024 * 3;
				vals = xrealloc(vals, (size_t)cap * sizeof(float));
			}
			vals[cnt++] = a; vals[cnt++] = b; vals[cnt++] = c;
		}
	}
	int triples = cnt / 3, n = 0;
	for (int k = 2; k <= MAX_CUSTOM_DIM; k++) if (k * k * k == triples) { n = k; break; }
	if (n == 0 || cnt != triples * 3) { xfree(vals); return false; }
	float mx = 0.0f;
	for (int i = 0; i < cnt; i++) if (vals[i] > mx) mx = vals[i];
	float div = mx > 4096.0f ? 65535.0f : mx > 1024.0f ? 4095.0f : mx > 256.0f ? 1023.0f : mx > 1.5f ? 255.0f : 1.0f;
	float *tab = xmalloc((size_t)cnt * sizeof(float));
	for (int r = 0; r < n; r++)
		for (int g = 0; g < n; g++)
			for (int b = 0; b < n; b++) {
				size_t src = (((size_t)r * n + g) * n + b) * 3;
				size_t dst = (((size_t)b * n + g) * n + r) * 3;
				for (int k = 0; k < 3; k++) tab[dst + k] = fclamp(vals[src + k] / div, 0.0f, 1.0f);
			}
	xfree(vals);
	*out_n = n;
	*out_data = tab;
	return true;
}

static const float *find_custom_table(const char *path, int *out_size) {
	if (!path || !path[0]) return NULL;
	for (int i = 0; i < MAX_CUSTOM_LUTS; i++)
		if (g_custom[i].data && strcmp(g_custom[i].path, path) == 0) {
			*out_size = g_custom[i].size;
			return g_custom[i].data;
		}
	return NULL;
}

bool adj_lut_load_file(const char *path) {
	if (!path || !path[0]) return false;
	int dummy;
	plat_rw_shared(&g_lut_lock);
	bool found = find_custom_table(path, &dummy) != NULL;
	plat_rw_shared_done(&g_lut_lock);
	if (found) return true;
	FILE *f = fopen(path, "rb");
	if (!f) return false;
	fseek(f, 0, SEEK_END);
	long sz = ftell(f);
	fseek(f, 0, SEEK_SET);
	if (sz <= 0 || sz > 16 * 1024 * 1024) { fclose(f); return false; }
	char *buf = xmalloc((size_t)sz + 1);
	size_t rd = fread(buf, 1, (size_t)sz, f);
	fclose(f);
	buf[rd] = 0;
	int n = 0;
	float *tab = NULL;
	const char *dot = strrchr(path, '.');
	bool is_3dl = dot && (_stricmp(dot, ".3dl") == 0);
	bool ok = is_3dl ? parse_3dl_text(buf, &n, &tab) : parse_cube_text(buf, &n, &tab);
	xfree(buf);
	if (!ok) return false;
	plat_rw_exclusive(&g_lut_lock);
	if (find_custom_table(path, &dummy)) {
		plat_rw_exclusive_done(&g_lut_lock);
		xfree(tab);
		return true;
	}
	int slot = -1;
	for (int i = 0; i < MAX_CUSTOM_LUTS; i++) if (!g_custom[i].data) { slot = i; break; }
	if (slot < 0) { slot = 0; xfree(g_custom[0].data); }
	g_custom[slot].data = tab;
	g_custom[slot].size = n;
	memset(g_custom[slot].path, 0, sizeof g_custom[slot].path);
	snprintf(g_custom[slot].path, sizeof g_custom[slot].path, "%s", path);
	plat_rw_exclusive_done(&g_lut_lock);
	return true;
}

void adj_lut_prepare(const Adjust *a) {
	if (!a || a->kind != ADJ_COLOR_LOOKUP) return;
	if (a->lut_preset >= 1 && a->lut_preset <= BUILTIN_COUNT) {
		int idx = a->lut_preset - 1;
		BuiltinLut *bl = &g_builtin[idx];
		if (!bl->ready) {
			plat_rw_exclusive(&g_lut_lock);
			if (!bl->ready) {
				float *buf = xmalloc((size_t)BUILTIN_LEN * sizeof(float));
				int n = BUILTIN_DIM;
				for (int b = 0; b < n; b++)
					for (int g = 0; g < n; g++)
						for (int r = 0; r < n; r++) {
							float in[3] = { r / (float)(n - 1), g / (float)(n - 1), b / (float)(n - 1) };
							float out[3];
							eval_builtin_look(idx, in, out);
							size_t off = (((size_t)b * n + g) * n + r) * 3;
							for (int k = 0; k < 3; k++) buf[off + k] = fclamp(out[k], 0.0f, 1.0f);
						}
				bl->size = n;
				bl->data = buf;
				plat_barrier();
				bl->ready = true;
			}
			plat_rw_exclusive_done(&g_lut_lock);
		}
	} else if (a->lut_path[0]) {
		adj_lut_load_file(a->lut_path);
	}
}

static inline void lut_at(const float *t, int n, int r, int g, int b, float out[3]) {
	const float *p = t + (((size_t)b * n + g) * n + r) * 3;
	out[0] = p[0]; out[1] = p[1]; out[2] = p[2];
}

static void lut3d_sample(const float *t, int n, const float c[3], bool tetrahedral, float out[3]) {
	float sc = (float)(n - 1);
	float fr = fclamp(c[0], 0.0f, 1.0f) * sc;
	float fg = fclamp(c[1], 0.0f, 1.0f) * sc;
	float fb = fclamp(c[2], 0.0f, 1.0f) * sc;
	int r0 = iclamp((int)fr, 0, n - 1), r1 = imin(r0 + 1, n - 1);
	int g0 = iclamp((int)fg, 0, n - 1), g1 = imin(g0 + 1, n - 1);
	int b0 = iclamp((int)fb, 0, n - 1), b1 = imin(b0 + 1, n - 1);
	float dr = fr - (float)r0, dg = fg - (float)g0, db = fb - (float)b0;
	if (!tetrahedral) {
		float c000[3], c100[3], c010[3], c110[3], c001[3], c101[3], c011[3], c111[3];
		lut_at(t, n, r0, g0, b0, c000); lut_at(t, n, r1, g0, b0, c100);
		lut_at(t, n, r0, g1, b0, c010); lut_at(t, n, r1, g1, b0, c110);
		lut_at(t, n, r0, g0, b1, c001); lut_at(t, n, r1, g0, b1, c101);
		lut_at(t, n, r0, g1, b1, c011); lut_at(t, n, r1, g1, b1, c111);
		for (int k = 0; k < 3; k++) {
			float x00 = c000[k] + (c100[k] - c000[k]) * dr;
			float x10 = c010[k] + (c110[k] - c010[k]) * dr;
			float x01 = c001[k] + (c101[k] - c001[k]) * dr;
			float x11 = c011[k] + (c111[k] - c011[k]) * dr;
			float y0 = x00 + (x10 - x00) * dg;
			float y1 = x01 + (x11 - x01) * dg;
			out[k] = y0 + (y1 - y0) * db;
		}
		return;
	}
	float v0[3], v1[3], v2[3], v3[3], w0, w1, w2, w3;
	lut_at(t, n, r0, g0, b0, v0);
	lut_at(t, n, r1, g1, b1, v3);
	if (dr > dg) {
		if (dg > db) {
			w0 = 1.0f - dr; w1 = dr - dg; w2 = dg - db; w3 = db;
			lut_at(t, n, r1, g0, b0, v1); lut_at(t, n, r1, g1, b0, v2);
		} else if (dr > db) {
			w0 = 1.0f - dr; w1 = dr - db; w2 = db - dg; w3 = dg;
			lut_at(t, n, r1, g0, b0, v1); lut_at(t, n, r1, g0, b1, v2);
		} else {
			w0 = 1.0f - db; w1 = db - dr; w2 = dr - dg; w3 = dg;
			lut_at(t, n, r0, g0, b1, v1); lut_at(t, n, r1, g0, b1, v2);
		}
	} else {
		if (db > dg) {
			w0 = 1.0f - db; w1 = db - dg; w2 = dg - dr; w3 = dr;
			lut_at(t, n, r0, g0, b1, v1); lut_at(t, n, r0, g1, b1, v2);
		} else if (db > dr) {
			w0 = 1.0f - dg; w1 = dg - db; w2 = db - dr; w3 = dr;
			lut_at(t, n, r0, g1, b0, v1); lut_at(t, n, r0, g1, b1, v2);
		} else {
			w0 = 1.0f - dg; w1 = dg - dr; w2 = dr - db; w3 = db;
			lut_at(t, n, r0, g1, b0, v1); lut_at(t, n, r1, g1, b0, v2);
		}
	}
	for (int k = 0; k < 3; k++)
		out[k] = w0 * v0[k] + w1 * v1[k] + w2 * v2[k] + w3 * v3[k];
}

void adj_lut3d_px(const Adjust *a, float c[3], float dither) {
	float o[3] = { c[0], c[1], c[2] };
	int n = 0;
	const float *tab = NULL;
	if (a->lut_preset >= 1 && a->lut_preset <= BUILTIN_COUNT) {
		BuiltinLut *bl = &g_builtin[a->lut_preset - 1];
		if (bl->ready) {
			plat_barrier();
			tab = bl->data; n = bl->size;
			if (tab && n >= 2) lut3d_sample(tab, n, c, a->lut_tetrahedral, o);
		} else {
			eval_builtin_look(a->lut_preset - 1, c, o);
		}
	} else if (a->lut_path[0]) {
		plat_rw_shared(&g_lut_lock);
		tab = find_custom_table(a->lut_path, &n);
		if (tab && n >= 2) lut3d_sample(tab, n, c, a->lut_tetrahedral, o);
		plat_rw_shared_done(&g_lut_lock);
	}
	float st = fclamp(a->lut_strength, 0.0f, 1.0f);
	float dith = a->lut_dither ? dither : 0.0f;
	for (int k = 0; k < 3; k++) {
		float v = fclamp(o[k] + dith, 0.0f, 1.0f);
		c[k] += (v - c[k]) * st;
	}
}

void adj_lut3d_buf(float *rgba, int n, const Adjust *a, float mix, const float *coverage) {
	int sz = 0;
	const float *tab = NULL;
	bool locked = false, builtin_fb = false;
	if (a->lut_preset >= 1 && a->lut_preset <= BUILTIN_COUNT) {
		BuiltinLut *bl = &g_builtin[a->lut_preset - 1];
		if (bl->ready) { plat_barrier(); tab = bl->data; sz = bl->size; }
		else builtin_fb = true;
	} else if (a->lut_path[0]) {
		plat_rw_shared(&g_lut_lock);
		locked = true;
		tab = find_custom_table(a->lut_path, &sz);
	}
	float st = fclamp(a->lut_strength, 0.0f, 1.0f);
	bool tet = a->lut_tetrahedral;
	for (int i = 0; i < n; i++) {
		float *p = rgba + (size_t)i * 4;
		if (p[3] <= 0.0f) continue;
		float m = coverage ? mix * coverage[i] : mix;
		if (m <= 0.0f) continue;
		float o[3] = { p[0], p[1], p[2] };
		if (tab && sz >= 2) lut3d_sample(tab, sz, p, tet, o);
		else if (builtin_fb) eval_builtin_look(a->lut_preset - 1, p, o);
		float d = a->lut_dither ? (float)((((i & 3) * 5 + ((i >> 2) & 3) * 3) & 15) - 7.5f) / (16.0f * 255.0f) : 0.0f;
		for (int k = 0; k < 3; k++) {
			float v = p[k] + (fclamp(o[k] + d, 0.0f, 1.0f) - p[k]) * st;
			p[k] += (v - p[k]) * m;
		}
	}
	if (locked) plat_rw_shared_done(&g_lut_lock);
}

void adj_equalize_buf(float *rgba, int n, float mix, const float *coverage) {
	uint32_t hist[256] = { 0 };
	for (int i = 0; i < n; i++) {
		const float *p = rgba + (size_t)i * 4;
		if (p[3] <= 0.0f) continue;
		for (int k = 0; k < 3; k++) hist[(int)(fclamp(p[k], 0.0f, 1.0f) * 255.0f + 0.5f)]++;
	}
	uint64_t total = 0;
	for (int i = 0; i < 256; i++) total += hist[i];
	if (total == 0) return;
	uint64_t cdf = 0, cdf_min = 0;
	bool has_min = false;
	float lut[256];
	for (int i = 0; i < 256; i++) {
		cdf += hist[i];
		if (!has_min && hist[i] > 0) { cdf_min = cdf; has_min = true; }
		if (total <= cdf_min) lut[i] = i / 255.0f;
		else lut[i] = fclamp((float)(cdf - cdf_min) / (float)(total - cdf_min), 0.0f, 1.0f);
	}
	for (int i = 0; i < n; i++) {
		float *p = rgba + (size_t)i * 4;
		if (p[3] <= 0.0f) continue;
		float m = coverage ? mix * coverage[i] : mix;
		if (m <= 0.0f) continue;
		for (int k = 0; k < 3; k++) {
			float u = fclamp(p[k], 0.0f, 1.0f) * 255.0f;
			int i0 = (int)u, i1 = imin(i0 + 1, 255);
			float t = u - (float)i0;
			float v = lut[i0] * (1.0f - t) + lut[i1] * t;
			p[k] += (v - p[k]) * m;
		}
	}
}

/* ---- Gradient Map N-stop baking (EN5, PhotoCraft crates/io/src/gradient_bake.rs) ---- */

static float gm_lin(float c) {
	return c <= 0.04045f ? c / 12.92f : powf((c + 0.055f) / 1.055f, 2.4f);
}

static float gm_enc(float c) {
	c = fclamp(c, 0.0f, 1.0f);
	return c <= 0.0031308f ? 12.92f * c : 1.055f * powf(c, 1.0f / 2.4f) - 0.055f;
}

static void gm_to_oklab(const float rgb[3], float out[3]) {
	float r = gm_lin(rgb[0]), g = gm_lin(rgb[1]), b = gm_lin(rgb[2]);
	float l = cbrtf(fmaxf(0.41222146f * r + 0.53633255f * g + 0.051445995f * b, 0.0f));
	float m = cbrtf(fmaxf(0.2119035f * r + 0.6806995f * g + 0.10739696f * b, 0.0f));
	float s = cbrtf(fmaxf(0.08830246f * r + 0.28171885f * g + 0.6299787f * b, 0.0f));
	out[0] = 0.21045426f * l + 0.7936178f * m - 0.004072047f * s;
	out[1] = 1.9779985f * l - 2.4285922f * m + 0.4505937f * s;
	out[2] = 0.025904037f * l + 0.78277177f * m - 0.80867577f * s;
}

static void gm_from_oklab(const float p[3], float rgb[3]) {
	float l = p[0] + 0.39633778f * p[1] + 0.21580376f * p[2];
	float m = p[0] - 0.105561346f * p[1] - 0.06385417f * p[2];
	float s = p[0] - 0.08948418f * p[1] - 1.2914855f * p[2];
	l = l * l * l; m = m * m * m; s = s * s * s;
	rgb[0] = gm_enc(4.0767417f * l - 3.3077116f * m + 0.23096994f * s);
	rgb[1] = gm_enc(-1.268438f * l + 2.6097574f * m - 0.34131938f * s);
	rgb[2] = gm_enc(-0.0041960863f * l - 0.7034186f * m + 1.7076147f * s);
}

static void gm_into_space(int method, const float rgb[3], float out[3]) {
	float clamped[3] = {
		isfinite(rgb[0]) ? fclamp(rgb[0], 0.0f, 1.0f) : 0.0f,
		isfinite(rgb[1]) ? fclamp(rgb[1], 0.0f, 1.0f) : 0.0f,
		isfinite(rgb[2]) ? fclamp(rgb[2], 0.0f, 1.0f) : 0.0f
	};
	if (method == GRAD_M_LINEAR) {
		for (int c = 0; c < 3; c++) out[c] = gm_lin(clamped[c]);
	} else if (method == GRAD_M_PERCEPTUAL || method == GRAD_M_SMOOTH) {
		gm_to_oklab(clamped, out);
	} else {
		for (int c = 0; c < 3; c++) out[c] = clamped[c];
	}
}

static void gm_out_space(int method, const float p[3], float rgb[3]) {
	if (method == GRAD_M_LINEAR) {
		for (int c = 0; c < 3; c++) rgb[c] = gm_enc(p[c]);
	} else if (method == GRAD_M_PERCEPTUAL || method == GRAD_M_SMOOTH) {
		gm_from_oklab(p, rgb);
	} else {
		for (int c = 0; c < 3; c++) rgb[c] = fclamp(p[c], 0.0f, 1.0f);
	}
}

static float gm_smooth_ease(float u) {
	static const float E[17] = {
		0.0f, 0.0438f, 0.099f, 0.1644f, 0.2303f, 0.2988f, 0.3667f, 0.433f, 0.4974f,
		0.5642f, 0.6302f, 0.6985f, 0.7656f, 0.8333f, 0.8945f, 0.9517f, 1.0f
	};
	float x = fclamp(u, 0.0f, 1.0f) * 16.0f;
	int i = iclamp((int)floorf(x), 0, 15);
	return E[i] + (E[i + 1] - E[i]) * (x - (float)i);
}

static void gm_tangent(int n, const float *pos, const float (*pts)[3], int k, float m[3]) {
	int a = k == 0 ? 0 : k == n - 1 ? n - 2 : k - 1;
	int b = k == 0 ? 1 : k == n - 1 ? n - 1 : k + 1;
	float d = fmaxf(pos[b] - pos[a], 1e-6f);
	float half = (k == 0 || k == n - 1) ? 0.5f : 1.0f;
	for (int c = 0; c < 3; c++) m[c] = (pts[b][c] - pts[a][c]) / d * half;
}

static void gm_eval_space(int n, const float *pos, const float (*pts)[3], const float *mid,
		float smooth, float t, int method, float out[3]) {
	if (n < 1) { out[0] = out[1] = out[2] = 0.0f; return; }
	if (t <= pos[0] || n < 2) { memcpy(out, pts[0], 12); return; }
	if (t >= pos[n - 1]) { memcpy(out, pts[n - 1], 12); return; }
	int i = 0;
	for (int k = 0; k < n - 1; k++) {
		if (t >= pos[k] && t <= pos[k + 1]) { i = k; break; }
	}
	float h = fmaxf(pos[i + 1] - pos[i], 1e-6f);
	float u = fclamp((t - pos[i]) / h, 0.0f, 1.0f);
	float md = fclamp(isfinite(mid[i]) ? mid[i] : 0.5f, 0.05f, 0.95f);
	u = u <= md ? 0.5f * u / md : 0.5f + 0.5f * (u - md) / (1.0f - md);
	if (method == GRAD_M_SMOOTH) {
		float e = gm_smooth_ease(u);
		for (int c = 0; c < 3; c++) out[c] = pts[i][c] + (pts[i + 1][c] - pts[i][c]) * e;
		return;
	}
	float m0[3], m1[3];
	gm_tangent(n, pos, pts, i, m0);
	gm_tangent(n, pos, pts, i + 1, m1);
	float u2 = u * u, u3 = u2 * u;
	float h00 = 2.0f * u3 - 3.0f * u2 + 1.0f, h10 = u3 - 2.0f * u2 + u;
	float h01 = -2.0f * u3 + 3.0f * u2, h11 = u3 - u2;
	for (int c = 0; c < 3; c++) {
		float p0 = pts[i][c], p1 = pts[i + 1][c];
		float linear = p0 + (p1 - p0) * u;
		float spline = h00 * p0 + h10 * h * m0[c] + h01 * p1 + h11 * h * m1[c];
		float v = linear + (spline - linear) * smooth;
		float lo = fminf(p0, p1), hi = fmaxf(p0, p1);
		out[c] = isfinite(lo) && isfinite(hi) ? fclamp(v, lo, hi) : v;
	}
}

int adj_grad_bake_stops(int n, const float (*rgb)[3], const float *pos, const float *mid,
		float smooth, int method, float *out_pos, float (*out_rgb)[3]) {
	if (n < 2) return 0;
	if (n > ADJ_GRAD_MAX_STOPS) n = ADJ_GRAD_MAX_STOPS;
	float sp[ADJ_GRAD_MAX_STOPS], sm[ADJ_GRAD_MAX_STOPS];
	float sc[ADJ_GRAD_MAX_STOPS][3], pts[ADJ_GRAD_MAX_STOPS][3];
	int ord[ADJ_GRAD_MAX_STOPS];
	for (int i = 0; i < n; i++) ord[i] = i;
	for (int i = 1; i < n; i++) {
		int key = ord[i], j = i - 1;
		float pk = isfinite(pos[key]) ? fclamp(pos[key], 0.0f, 1.0f) : 0.0f;
		while (j >= 0 && (isfinite(pos[ord[j]]) ? fclamp(pos[ord[j]], 0.0f, 1.0f) : 0.0f) > pk) {
			ord[j + 1] = ord[j]; j--;
		}
		ord[j + 1] = key;
	}
	for (int i = 0; i < n; i++) {
		int idx = ord[i];
		sp[i] = isfinite(pos[idx]) ? fclamp(pos[idx], 0.0f, 1.0f) : 0.0f;
		sm[i] = (mid && isfinite(mid[idx])) ? fclamp(mid[idx], 0.05f, 0.95f) : 0.5f;
		for (int c = 0; c < 3; c++) sc[i][c] = isfinite(rgb[idx][c]) ? fclamp(rgb[idx][c], 0.0f, 1.0f) : 0.0f;
		gm_into_space(method, sc[i], pts[i]);
	}
	float smv = isfinite(smooth) ? fclamp(smooth, 0.0f, 1.0f) : 0.0f;
	for (int k = 0; k < ADJ_GRAD_BAKED_MAX; k++) {
		float t = (float)k / (float)(ADJ_GRAD_BAKED_MAX - 1);
		float space_v[3];
		gm_eval_space(n, sp, pts, sm, smv, t, method, space_v);
		out_pos[k] = t;
		gm_out_space(method, space_v, out_rgb[k]);
	}
	return ADJ_GRAD_BAKED_MAX;
}

void adj_grad_bake(Adjust *a) {
	if (!a || a->grad_n < 2) { if (a) a->grad_baked_n = 0; return; }
	int n = iclamp(a->grad_n, 2, ADJ_GRAD_MAX_STOPS);
	/* Keep source stops sorted ascending so UI / PSD order stays monotonic */
	for (int i = 1; i < n; i++) {
		float pk = fclamp(a->grad_pos[i], 0.0f, 1.0f), mk = a->grad_mid[i];
		float ck[3] = { a->grad_stops[i][0], a->grad_stops[i][1], a->grad_stops[i][2] };
		int j = i - 1;
		while (j >= 0 && a->grad_pos[j] > pk) {
			a->grad_pos[j + 1] = a->grad_pos[j];
			a->grad_mid[j + 1] = a->grad_mid[j];
			memcpy(a->grad_stops[j + 1], a->grad_stops[j], 12);
			j--;
		}
		a->grad_pos[j + 1] = pk;
		a->grad_mid[j + 1] = mk;
		memcpy(a->grad_stops[j + 1], ck, 12);
	}
	a->grad_n = n;
	a->grad_baked_n = adj_grad_bake_stops(n, a->grad_stops, a->grad_pos, a->grad_mid,
		a->grad_smooth, a->grad_method, a->grad_baked_pos, a->grad_baked_rgb);
	memcpy(a->grad_stop[0], a->grad_stops[0], 12);
	memcpy(a->grad_stop[1], a->grad_stops[n - 1], 12);
}

void adj_grad_eval(const Adjust *a, float t, float out[3]) {
	t = fclamp(t, 0.0f, 1.0f);
	if (a->grad_baked_n >= 2 && a->grad_n >= 2) {
		int nb = a->grad_baked_n;
		float idx = t * (float)(nb - 1);
		int i0 = iclamp((int)idx, 0, nb - 1), i1 = imin(i0 + 1, nb - 1);
		float f = idx - (float)i0;
		for (int c = 0; c < 3; c++)
			out[c] = a->grad_baked_rgb[i0][c] + (a->grad_baked_rgb[i1][c] - a->grad_baked_rgb[i0][c]) * f;
		return;
	}
	for (int c = 0; c < 3; c++)
		out[c] = a->grad_stop[0][c] + (a->grad_stop[1][c] - a->grad_stop[0][c]) * t;
}
