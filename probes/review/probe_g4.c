/* Review probe: G4 decision spike, redone. A resident-tile GPU compositor for the 4K x 4096 stress
 * document: every stored layer tile uploaded once to VRAM as RGBA8 (structured buffers of 2000 tiles,
 * 512 MB each); one compute shader composes any list of document tiles by walking each tile's
 * bottom-to-top layer entries with the GPU compositor's own blend functions (spliced in from
 * plat_gpu_win32.c HLSL_COMPOSE by splice_g4.py). Measures upload, a full composite, a composite
 * of the tiles one layer covers (hide), readback, and checks every tile against the CPU
 * compose_region. Scope: raster layers, opacity x fill, blend modes, visibility, ox = oy = 0;
 * anything else -> refuse. Usage: probe_g4 <doc.pcc> [budget_mb] */
#define COBJMACROS
#define PC_MEM_TAG MEM_SCRATCH
#include "engine.h"
#include "compose.h"
#include "job.h"
#include "plat.h"
#include "spill.h"
#include "trace/trace.h"
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi1_3.h>
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "dxguid.lib")
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TPB 2000 /* tiles per GPU buffer: 2000 * 65536 uints < 2^27 elements */
#define MAXB 16
#define TS 256

static const char *HLSL_HEAD =
"cbuffer P : register(b0) { uint tiles_x; uint doc_w; uint doc_h; uint ntl; };\n"
"StructuredBuffer<uint> B0 : register(t0); StructuredBuffer<uint> B1 : register(t1);\n"
"StructuredBuffer<uint> B2 : register(t2); StructuredBuffer<uint> B3 : register(t3);\n"
"StructuredBuffer<uint> B4 : register(t4); StructuredBuffer<uint> B5 : register(t5);\n"
"StructuredBuffer<uint> B6 : register(t6); StructuredBuffer<uint> B7 : register(t7);\n"
"StructuredBuffer<uint> B8 : register(t8); StructuredBuffer<uint> B9 : register(t9);\n"
"StructuredBuffer<uint> B10 : register(t10); StructuredBuffer<uint> B11 : register(t11);\n"
"StructuredBuffer<uint> B12 : register(t12); StructuredBuffer<uint> B13 : register(t13);\n"
"StructuredBuffer<uint> B14 : register(t14); StructuredBuffer<uint> B15 : register(t15);\n"
"StructuredBuffer<uint4> entries : register(t16);\n"
"StructuredBuffer<uint2> ranges : register(t17);\n"
"StructuredBuffer<uint> tlist : register(t18);\n"
"RWStructuredBuffer<float4> outb : register(u0);\n"
"uint fetch(uint b, uint o) {\n"
"    [branch] switch (b) {\n"
"    case 0: return B0[o]; case 1: return B1[o]; case 2: return B2[o]; case 3: return B3[o];\n"
"    case 4: return B4[o]; case 5: return B5[o]; case 6: return B6[o]; case 7: return B7[o];\n"
"    case 8: return B8[o]; case 9: return B9[o]; case 10: return B10[o]; case 11: return B11[o];\n"
"    case 12: return B12[o]; case 13: return B13[o]; case 14: return B14[o]; default: return B15[o];\n"
"    }\n"
"}\n";
static const char *HLSL_BLEND =
@@HELPERS@@;
static const char *HLSL_MAIN =
"[numthreads(16, 16, 1)]\n"
"void main(uint3 gid : SV_GroupID, uint3 tid : SV_GroupThreadID) {\n"
"    uint t = tlist[gid.z];\n"
"    uint lx = gid.x * 16 + tid.x, ly = gid.y * 16 + tid.y;\n"
"    uint X = (t % tiles_x) * 256 + lx, Y = (t / tiles_x) * 256 + ly;\n"
"    if (X >= doc_w || Y >= doc_h) return;\n"
"    float4 d = float4(0, 0, 0, 0);\n"
"    uint2 rg = ranges[t];\n"
"    for (uint e = rg.x; e < rg.x + rg.y; e++) {\n"
"        uint4 en = entries[e];\n"
"        uint v = fetch(en.x, en.y * 65536u + ly * 256u + lx);\n"
"        if ((v >> 24) == 0u) continue;\n"
"        float4 s = float4(v & 255u, (v >> 8) & 255u, (v >> 16) & 255u, v >> 24) / 255.0;\n"
"        float as_eff = s.a * asfloat(en.w);\n"
"        if (as_eff <= 0.0) continue;\n"
"        float ab = d.a;\n"
"        float ao = as_eff + ab * (1.0 - as_eff);\n"
"        if (ab <= 0.0) { d = float4(s.rgb, ao); continue; }\n"
"        float3 b = (en.z <= 2u) ? s.rgb : blend_rgb3(en.z, d.rgb, s.rgb);\n"
"        float3 co = ((1.0 - as_eff) * ab * d.rgb + (1.0 - ab) * as_eff * s.rgb + as_eff * ab * b) / ao;\n"
"        d = float4(co, ao);\n"
"    }\n"
"    outb[Y * doc_w + X] = d;\n"
"}\n";

static double now_ms(void) { return (double)plat_ticks() * 1000.0 / (double)plat_tick_freq(); }

typedef struct { uint32_t buf, slot, blend; float op; } Entry;

static ID3D11Device *g_dev;
static ID3D11DeviceContext *g_ctx;
static ID3D11Buffer *g_one_stg;

static void mem_line(const char *when) {
	PlatMemory pm;
	plat_process_memory(&pm);
	printf("  memory %-34s private %6.0f MB, working set %6.0f MB\n", when, pm.private_bytes / 1048576.0, pm.working_set / 1048576.0);
}

static ID3D11Buffer *make_sbuf(UINT stride, UINT count, const void *init, bool uav, ID3D11ShaderResourceView **srv, ID3D11UnorderedAccessView **uv) {
	D3D11_BUFFER_DESC bd = { 0 };
	bd.ByteWidth = stride * count;
	bd.Usage = D3D11_USAGE_DEFAULT;
	bd.BindFlags = D3D11_BIND_SHADER_RESOURCE | (uav ? D3D11_BIND_UNORDERED_ACCESS : 0);
	bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
	bd.StructureByteStride = stride;
	D3D11_SUBRESOURCE_DATA sd = { init, 0, 0 };
	ID3D11Buffer *b = NULL;
	if (FAILED(ID3D11Device_CreateBuffer(g_dev, &bd, init ? &sd : NULL, &b))) return NULL;
	if (srv) {
		D3D11_SHADER_RESOURCE_VIEW_DESC vd;
		memset(&vd, 0, sizeof vd);
		vd.Format = DXGI_FORMAT_UNKNOWN; vd.ViewDimension = D3D11_SRV_DIMENSION_BUFFER; vd.Buffer.NumElements = count;
		if (FAILED(ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)b, &vd, srv))) return NULL;
	}
	if (uv) {
		D3D11_UNORDERED_ACCESS_VIEW_DESC ud;
		memset(&ud, 0, sizeof ud);
		ud.Format = DXGI_FORMAT_UNKNOWN; ud.ViewDimension = D3D11_UAV_DIMENSION_BUFFER; ud.Buffer.NumElements = count;
		if (FAILED(ID3D11Device_CreateUnorderedAccessView(g_dev, (ID3D11Resource *)b, &ud, uv))) return NULL;
	}
	return b;
}

/* copy one element and map it: returns once everything queued before has run */
static void gpu_wait(ID3D11Buffer *outb) {
	D3D11_BOX box = { 0, 0, 0, 16, 1, 1 };
	ID3D11DeviceContext_CopySubresourceRegion(g_ctx, (ID3D11Resource *)g_one_stg, 0, 0, 0, 0, (ID3D11Resource *)outb, 0, &box);
	D3D11_MAPPED_SUBRESOURCE m;
	if (SUCCEEDED(ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)g_one_stg, 0, D3D11_MAP_READ, 0, &m)))
		ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)g_one_stg, 0);
}

typedef struct { const Document *d; int tw; float *bufs; } CpuJob;
static void cpu_tile(void *ctx, int i) {
	CpuJob *j = ctx;
	Rect r = rect_isect(rect_make((i % j->tw) * TS, (i / j->tw) * TS, (i % j->tw + 1) * TS, (i / j->tw + 1) * TS), rect_make(0, 0, j->d->w, j->d->h));
	compose_region(j->d, r, j->bufs + (size_t)i * TS * TS * 4);
}

int main(int argc, char **argv) {
	if (argc < 2) { printf("usage: probe_g4 <doc> [budget_mb]\n"); return 2; }
	trace_init();
	if (argc >= 3) spill_configure(L"E:\\cphoto-scratch", (int64_t)atoi(argv[2]) << 20);
	Session s;
	session_init(&s, (Services){ 0 });
	wchar_t path[512];
	MultiByteToWideChar(CP_UTF8, 0, argv[1], -1, path, 512);
	double t = now_ms();
	if (!session_open_path(&s, path)) { printf("open failed\n"); return 1; }
	const Document *d = s.doc;
	printf("%s: %dx%d, %d layers, open %.0f ms\n", argv[1], d->w, d->h, d->nlayers, now_ms() - t);
	int tw = (d->w + TS - 1) / TS, th = (d->h + TS - 1) / TS, nt = tw * th;

	int refused = 0;
	for (int i = 0; i < d->nlayers; i++) {
		const Layer *l = d->layers[i];
		if (!l->visible) continue;
		bool bad = l->kind != LAYER_RASTER || l->clipped || (l->has_mask && l->mask_enabled) || l->parent_id != 0 ||
			(l->fx && l->fx->on && l->fx->n > 0) || l->ox != 0 || l->oy != 0 || pf_bpp(l->pixels.fmt) != 4 ||
			l->pixels.def[3] > 0.0f || l->knockout;
		if (bad) refused++;
	}
	if (refused) { printf("  %d visible layers outside the spike's scope: refusing\n", refused); return 1; }

	D3D_FEATURE_LEVEL fl;
	if (FAILED(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, NULL, 0, D3D11_SDK_VERSION, &g_dev, &fl, &g_ctx))) {
		printf("no D3D11 device\n");
		return 1;
	}

	/* 1. upload every stored tile of every visible layer inside the document */
	int ntiles = 0;
	for (int i = 0; i < d->nlayers; i++) {
		const Surface *ps = &d->layers[i]->pixels;
		if (!d->layers[i]->visible) continue;
		for (int k = 0; k < ps->cap; k++) {
			const TileSlot *sl = &ps->slots[k];
			if (sl->t && sl->x >= 0 && sl->y >= 0 && sl->x < tw && sl->y < th) ntiles++;
		}
	}
	int nbuf = (ntiles + TPB - 1) / TPB;
	if (nbuf > MAXB) { printf("  %d tiles need %d buffers (> %d)\n", ntiles, nbuf, MAXB); return 1; }
	ID3D11Buffer *bufs[MAXB] = { 0 };
	ID3D11ShaderResourceView *srvs[19] = { 0 };
	for (int b = 0; b < nbuf; b++) {
		int cnt = imin(TPB, ntiles - b * TPB);
		bufs[b] = make_sbuf(4, (UINT)cnt * 65536u, NULL, false, &srvs[b], NULL);
		if (!bufs[b]) { printf("  VRAM allocation failed at buffer %d\n", b); return 1; }
	}
	for (int b = nbuf; b < MAXB; b++) srvs[b] = srvs[0];
	uint32_t *where = xmalloc((size_t)d->nlayers * nt * sizeof(uint32_t));
	memset(where, 0xFF, (size_t)d->nlayers * nt * sizeof(uint32_t));
	t = now_ms();
	int next = 0;
	for (int i = 0; i < d->nlayers; i++) {
		const Surface *ps = &d->layers[i]->pixels;
		if (!d->layers[i]->visible) continue;
		for (int k = 0; k < ps->cap; k++) {
			const TileSlot *sl = &ps->slots[k];
			if (!sl->t || sl->x < 0 || sl->y < 0 || sl->x >= tw || sl->y >= th) continue;
			int b = next / TPB, o = next % TPB;
			const uint8_t *px = tile_pin(sl->t);
			D3D11_BOX box = { (UINT)o * 65536u * 4u, 0, 0, (UINT)(o + 1) * 65536u * 4u, 1, 1 };
			ID3D11DeviceContext_UpdateSubresource(g_ctx, (ID3D11Resource *)bufs[b], 0, &box, px, 0, 0);
			tile_unpin(sl->t);
			where[(size_t)i * nt + sl->y * tw + sl->x] = (uint32_t)next;
			next++;
		}
	}
	ID3D11DeviceContext_Flush(g_ctx);
	mem_line("after upload (flushed)");
	printf("  uploaded %d tiles (%.2f GB) in %d buffers: %.0f ms\n", ntiles, ntiles * 262144.0 / 1073741824.0, nbuf, now_ms() - t);

	/* 2. entries per document tile, bottom to top */
	Entry *ent = xmalloc((size_t)ntiles * sizeof(Entry) + 16);
	uint32_t *rng = xmalloc((size_t)nt * 2 * sizeof(uint32_t));
	int ne = 0;
	for (int tt = 0; tt < nt; tt++) {
		rng[tt * 2] = (uint32_t)ne;
		for (int i = 0; i < d->nlayers; i++) {
			uint32_t g = where[(size_t)i * nt + tt];
			if (g == 0xFFFFFFFFu) continue;
			const Layer *l = d->layers[i];
			ent[ne].buf = g / TPB; ent[ne].slot = g % TPB; ent[ne].blend = (uint32_t)l->blend;
			ent[ne].op = l->opacity * l->fill_opacity;
			ne++;
		}
		rng[tt * 2 + 1] = (uint32_t)ne - rng[tt * 2];
	}
	ID3D11Buffer *eb = make_sbuf(16, (UINT)imax(ne, 1), ent, false, &srvs[16], NULL);
	ID3D11Buffer *rb = make_sbuf(8, (UINT)nt, rng, false, &srvs[17], NULL);
	uint32_t *tl = xmalloc((size_t)nt * sizeof(uint32_t));
	for (int i = 0; i < nt; i++) tl[i] = (uint32_t)i;
	ID3D11Buffer *tlb = make_sbuf(4, (UINT)nt, tl, false, &srvs[18], NULL);
	ID3D11UnorderedAccessView *ouv = NULL;
	ID3D11Buffer *ob = make_sbuf(16, (UINT)(d->w * d->h), NULL, true, NULL, &ouv);
	D3D11_BUFFER_DESC sd = { 16, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0, 0 };
	ID3D11Device_CreateBuffer(g_dev, &sd, NULL, &g_one_stg);
	struct { uint32_t tiles_x, doc_w, doc_h, ntl; } cbv = { (uint32_t)tw, (uint32_t)d->w, (uint32_t)d->h, (uint32_t)nt };
	D3D11_BUFFER_DESC cbd = { 16, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0 };
	D3D11_SUBRESOURCE_DATA cbi = { &cbv, 0, 0 };
	ID3D11Buffer *cb = NULL;
	ID3D11Device_CreateBuffer(g_dev, &cbd, &cbi, &cb);
	if (!eb || !rb || !tlb || !ob || !cb || !g_one_stg) { printf("  buffer creation failed\n"); return 1; }

	size_t hl = strlen(HLSL_HEAD) + strlen(HLSL_BLEND) + strlen(HLSL_MAIN) + 1;
	char *hlsl = xmalloc(hl);
	snprintf(hlsl, hl, "%s%s%s", HLSL_HEAD, HLSL_BLEND, HLSL_MAIN);
	ID3DBlob *code = NULL, *errs = NULL;
	if (FAILED(D3DCompile(hlsl, strlen(hlsl), "g4", NULL, NULL, "main", "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errs))) {
		printf("  shader: %s\n", errs ? (const char *)ID3D10Blob_GetBufferPointer(errs) : "?");
		return 1;
	}
	ID3D11ComputeShader *cs = NULL;
	ID3D11Device_CreateComputeShader(g_dev, ID3D10Blob_GetBufferPointer(code), ID3D10Blob_GetBufferSize(code), NULL, &cs);
	ID3D11DeviceContext_CSSetShader(g_ctx, cs, NULL, 0);
	ID3D11DeviceContext_CSSetConstantBuffers(g_ctx, 0, 1, &cb);
	ID3D11DeviceContext_CSSetShaderResources(g_ctx, 0, 19, srvs);
	ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx, 0, 1, &ouv, NULL);

	/* 3. full composite on the GPU (the result stays in VRAM, as a resident view would use it) */
	ID3D11DeviceContext_Dispatch(g_ctx, 16, 16, (UINT)nt);
	gpu_wait(ob);
	double best = 1e9;
	for (int k = 0; k < 5; k++) {
		t = now_ms();
		ID3D11DeviceContext_Dispatch(g_ctx, 16, 16, (UINT)nt);
		gpu_wait(ob);
		best = fmin(best, now_ms() - t);
	}
	mem_line("after the first composites");
	{
		IDXGIDevice3 *dx3 = NULL;
		if (SUCCEEDED(ID3D11Device_QueryInterface(g_dev, &IID_IDXGIDevice3, (void **)&dx3)) && dx3) {
			ID3D11DeviceContext_ClearState(g_ctx);
			ID3D11DeviceContext_Flush(g_ctx);
			IDXGIDevice3_Trim(dx3);
			IDXGIDevice3_Release(dx3);
			plat_sleep(500);
			mem_line("after IDXGIDevice3::Trim");
			ID3D11DeviceContext_CSSetShader(g_ctx, cs, NULL, 0);
			ID3D11DeviceContext_CSSetConstantBuffers(g_ctx, 0, 1, &cb);
			ID3D11DeviceContext_CSSetShaderResources(g_ctx, 0, 19, srvs);
			ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx, 0, 1, &ouv, NULL);
		}
	}
	printf("  GPU full composite, %d tiles, %d layer-tile entries: %.1f ms\n", nt, ne, best);

	/* 4. readback of the whole float composite (what a CPU-displayed path would add) */
	D3D11_BUFFER_DESC rbd = { (UINT)(d->w * d->h * 16), D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0, 0 };
	ID3D11Buffer *stg = NULL;
	ID3D11Device_CreateBuffer(g_dev, &rbd, NULL, &stg);
	t = now_ms();
	ID3D11DeviceContext_CopyResource(g_ctx, (ID3D11Resource *)stg, (ID3D11Resource *)ob);
	D3D11_MAPPED_SUBRESOURCE map;
	if (FAILED(ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)stg, 0, D3D11_MAP_READ, 0, &map))) { printf("  readback failed\n"); return 1; }
	printf("  readback of the float composite (%.0f MB): %.1f ms\n", d->w * (double)d->h * 16 / 1048576.0, now_ms() - t);
	const float *gpu = map.pData;

	/* 5. the CPU without caches, tile-parallel, and every tile compared */
	float *cpu = xmalloc((size_t)nt * TS * TS * 4 * sizeof(float));
	CpuJob cj = { d, tw, cpu };
	par_for(1, cpu_tile, &cj); /* start the pool */
	t = now_ms();
	par_for(nt, cpu_tile, &cj);
	printf("  CPU compose_region of every tile, %d threads, no caches: %.0f ms\n", par_threads(), now_ms() - t);
	double maxd = 0;
	long over = 0, total = 0;
	for (int tt = 0; tt < nt; tt++) {
		Rect r = rect_isect(rect_make((tt % tw) * TS, (tt / tw) * TS, (tt % tw + 1) * TS, (tt / tw + 1) * TS), rect_make(0, 0, d->w, d->h));
		int w = rect_w(r);
		const float *a0 = cpu + (size_t)tt * TS * TS * 4;
		for (int y = 0; y < rect_h(r); y++)
			for (int x = 0; x < w; x++) {
				const float *a = a0 + ((size_t)y * w + x) * 4, *g = gpu + ((size_t)(r.y0 + y) * d->w + r.x0 + x) * 4;
				for (int c = 0; c < 4; c++) { /* premultiplied: straight colour under alpha 0 is undefined */
					double av = c < 3 ? a[c] * a[3] : a[3], gv = c < 3 ? g[c] * g[3] : g[3];
					double df = fabs(av - gv);
					if (df > maxd) maxd = df;
					over += df > 1.0 / 255.0;
					total++;
				}
			}
	}
	ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)stg, 0);
	printf("  GPU vs CPU: max diff %.6f, %ld of %ld samples over 1/255\n", maxd, over, total);

	/* 6. hide a mid layer: zero its entries' opacity, compose only the tiles it covers */
	int mid = d->nlayers / 2;
	while (mid > 0 && !d->layers[mid]->visible) mid--;
	int ntl = 0;
	for (int tt = 0; tt < nt; tt++) if (where[(size_t)mid * nt + tt] != 0xFFFFFFFFu) tl[ntl++] = (uint32_t)tt;
	t = now_ms();
	for (int tt = 0; tt < nt; tt++) {
		uint32_t g = where[(size_t)mid * nt + tt];
		if (g == 0xFFFFFFFFu) continue;
		for (uint32_t e = rng[tt * 2]; e < rng[tt * 2] + rng[tt * 2 + 1]; e++)
			if (ent[e].buf == g / TPB && ent[e].slot == g % TPB) ent[e].op = 0.0f;
	}
	ID3D11DeviceContext_UpdateSubresource(g_ctx, (ID3D11Resource *)eb, 0, NULL, ent, 0, 0);
	ID3D11DeviceContext_UpdateSubresource(g_ctx, (ID3D11Resource *)tlb, 0, NULL, tl, 0, 0);
	ID3D11DeviceContext_Dispatch(g_ctx, 16, 16, (UINT)ntl);
	gpu_wait(ob);
	printf("  hide layer %d (%d tiles): entries upload + compose %.1f ms\n", mid, ntl, now_ms() - t);
	PlatMemory pm;
	plat_process_memory(&pm);
	printf("  process private %.0f MB\n", pm.private_bytes / 1048576.0);
	session_close_document(&s);
	return 0;
}
