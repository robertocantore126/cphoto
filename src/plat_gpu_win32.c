/* D3D11 GPU tile compositor (E5): compiles an HLSL compute shader once and composites
 * RGBA float layer stacks on the GPU (hardware adapter, falling back to WARP). */
#define PC_MEM_TAG MEM_MISC
#include "plat.h"
#include "base.h"
#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <string.h>

static const char *HLSL_COMPOSE =
"cbuffer Params : register(b0) {\n"
"    uint npix;\n"
"    uint blend;\n"
"    float opacity;\n"
"    uint flags;\n" /* bit 0: has_mask, bit 1: clipped */
"};\n"
"StructuredBuffer<float4> src_buf : register(t0);\n"
"StructuredBuffer<float> mask_buf : register(t1);\n"
"RWStructuredBuffer<float4> dst_buf : register(u0);\n"
"RWStructuredBuffer<float> base_a_buf : register(u1);\n"
"\n"
"float color_burn(float cb, float cs) {\n"
"    if (cb >= 1.0) return 1.0;\n"
"    if (cs <= 0.0) return 0.0;\n"
"    return 1.0 - min((1.0 - cb) / cs, 1.0);\n"
"}\n"
"float color_dodge(float cb, float cs) {\n"
"    if (cb <= 0.0) return 0.0;\n"
"    if (cs >= 1.0) return 1.0;\n"
"    return min(cb / (1.0 - cs), 1.0);\n"
"}\n"
"float hard_light(float cb, float cs) {\n"
"    if (cs <= 0.5) return cb * 2.0 * cs;\n"
"    float s = 2.0 * cs - 1.0;\n"
"    return cb + s - cb * s;\n"
"}\n"
"float soft_light_ps(float cb, float cs) {\n"
"    if (cs <= 0.5) return 2.0 * cb * cs + cb * cb * (1.0 - 2.0 * cs);\n"
"    float b = max(cb, 0.0);\n"
"    float d = b <= 0.25 ? ((16.0 * b - 12.0) * b + 4.0) * b : sqrt(b);\n"
"    return 2.0 * cb * (1.0 - cs) + d * (2.0 * cs - 1.0);\n"
"}\n"
"float vivid_hard_mix(float cb, float cs) {\n"
"    const float EDGE = 1e-4;\n"
"    if (cs <= 0.5) {\n"
"        if (cb >= 1.0 - EDGE) return 1.0;\n"
"        if (cs <= 0.0) return 0.0;\n"
"        return 1.0 - min((1.0 - cb) / (2.0 * cs), 1.0);\n"
"    }\n"
"    if (cb <= EDGE) return 0.0;\n"
"    if (cs >= 1.0) return 1.0;\n"
"    return min(cb / (2.0 * (1.0 - cs)), 1.0);\n"
"}\n"
"float blend_ch(uint m, float cb, float cs) {\n"
"    if (m <= 2) return cs;\n"
"    if (m == 3) return min(cb, cs);\n"
"    if (m == 4) return cb * cs;\n"
"    if (m == 5) return color_burn(cb, cs);\n"
"    if (m == 6) return max(cb + cs - 1.0, 0.0);\n"
"    if (m == 8) return max(cb, cs);\n"
"    if (m == 9) return cb + cs - cb * cs;\n"
"    if (m == 10) return color_dodge(cb, cs);\n"
"    if (m == 11) return min(cb + cs, 1.0);\n"
"    if (m == 13) return hard_light(cs, cb);\n"
"    if (m == 14) return soft_light_ps(cb, cs);\n"
"    if (m == 15) return hard_light(cb, cs);\n"
"    if (m == 16) return cs <= 0.0 ? 0.0 : (cs >= 1.0 ? 1.0 : (cs <= 0.5 ? color_burn(cb, 2.0 * cs) : color_dodge(cb, 2.0 * (cs - 0.5))));\n"
"    if (m == 17) return clamp(cb + 2.0 * cs - 1.0, 0.0, 1.0);\n"
"    if (m == 18) return cs <= 0.5 ? min(cb, 2.0 * cs) : max(cb, 2.0 * cs - 1.0);\n"
"    if (m == 19) return vivid_hard_mix(cb, cs) >= 0.5 - 1e-6 ? 1.0 : 0.0;\n"
"    if (m == 20) return abs(cb - cs);\n"
"    if (m == 21) return cb + cs - 2.0 * cb * cs;\n"
"    if (m == 22) return max(cb - cs, 0.0);\n"
"    if (m == 23) return cs <= 0.0 ? (cb <= 0.0 ? 0.0 : 1.0) : min(cb / cs, 1.0);\n"
"    return cs;\n"
"}\n"
"float lum3(float3 c) { return 0.3 * c.r + 0.59 * c.g + 0.11 * c.b; }\n"
"float3 clip_col(float3 c) {\n"
"    float l = lum3(c);\n"
"    float n = min(c.r, min(c.g, c.b));\n"
"    float x = max(c.r, max(c.g, c.b));\n"
"    if (n < 0.0) { float d = l - n; c = (l > 0.0 && d > 0.0) ? l + (c - l) * l / d : float3(l, l, l); }\n"
"    if (x > 1.0) { float d = x - l; c = (l < 1.0 && d > 0.0) ? l + (c - l) * (1.0 - l) / d : float3(l, l, l); }\n"
"    return c;\n"
"}\n"
"float3 set_lum3(float3 c, float l) { return clip_col(c + (l - lum3(c))); }\n"
"float sat3(float3 c) { return max(c.r, max(c.g, c.b)) - min(c.r, min(c.g, c.b)); }\n"
"float3 set_sat3(float3 c, float s) {\n"
"    float a[3] = { c.r, c.g, c.b };\n"
"    int idx[3] = { 0, 1, 2 };\n"
"    if (a[idx[0]] > a[idx[1]]) { int t = idx[0]; idx[0] = idx[1]; idx[1] = t; }\n"
"    if (a[idx[1]] > a[idx[2]]) { int t = idx[1]; idx[1] = idx[2]; idx[2] = t; }\n"
"    if (a[idx[0]] > a[idx[1]]) { int t = idx[0]; idx[0] = idx[1]; idx[1] = t; }\n"
"    float o[3] = { 0.0, 0.0, 0.0 };\n"
"    if (a[idx[2]] > a[idx[0]]) {\n"
"        o[idx[1]] = (a[idx[1]] - a[idx[0]]) * s / (a[idx[2]] - a[idx[0]]);\n"
"        o[idx[2]] = s;\n"
"    }\n"
"    return float3(o[0], o[1], o[2]);\n"
"}\n"
"float3 blend_rgb3(uint m, float3 cb, float3 cs) {\n"
"    if (m == 7) return lum3(cs) < lum3(cb) ? cs : cb;\n"
"    if (m == 12) return lum3(cs) > lum3(cb) ? cs : cb;\n"
"    if (m == 24) return set_lum3(set_sat3(cs, sat3(cb)), lum3(cb));\n"
"    if (m == 25) return set_lum3(set_sat3(cb, sat3(cs)), lum3(cb));\n"
"    if (m == 26) return set_lum3(cs, lum3(cb));\n"
"    if (m == 27) return set_lum3(cb, lum3(cs));\n"
"    return float3(blend_ch(m, cb.r, cs.r), blend_ch(m, cb.g, cs.g), blend_ch(m, cb.b, cs.b));\n"
"}\n"
"[numthreads(64, 1, 1)]\n"
"void CSMain(uint3 tid : SV_DispatchThreadID) {\n"
"    uint i = tid.x;\n"
"    if (i >= npix) return;\n"
"    if ((flags & 4u) != 0u) { dst_buf[i] = float4(0, 0, 0, 0); base_a_buf[i] = 0.0; }\n"
"    float4 s = src_buf[i];\n"
"    float mval = (flags & 1u) != 0u ? mask_buf[i] : 1.0;\n"
"    float sa = s.a * mval;\n"
"    if ((flags & 2u) == 0u) base_a_buf[i] = sa;\n"
"    else sa *= base_a_buf[i];\n"
"    float as_eff = sa * opacity;\n"
"    if (as_eff <= 0.0) return;\n"
"    float4 d = dst_buf[i];\n"
"    float ab = d.a;\n"
"    float ao = as_eff + ab * (1.0 - as_eff);\n"
"    if (ao <= 0.0) { dst_buf[i] = float4(0, 0, 0, 0); return; }\n"
"    if (ab <= 0.0) { dst_buf[i] = float4(s.rgb, ao); return; }\n"
"    float3 b = (blend <= 2u) ? s.rgb : blend_rgb3(blend, d.rgb, s.rgb);\n"
"    float3 co = ((1.0 - as_eff) * ab * d.rgb + (1.0 - ab) * as_eff * s.rgb + as_eff * ab * b) / ao;\n"
"    dst_buf[i] = float4(co, ao);\n"
"}\n";

typedef struct { uint32_t npix, blend; float opacity; uint32_t flags; } GpuParams;

#define GPU_ATLAS_SLOTS 256
typedef struct {
	uint64_t key;
	uint32_t npix, stride, last_use;
	ID3D11Buffer *buf;
	ID3D11ShaderResourceView *srv;
} GpuAtlasSlot;

struct PlatGpu {
	CRITICAL_SECTION lock;
	ID3D11Device *dev;
	ID3D11DeviceContext *ctx;
	ID3D11ComputeShader *cs;
	ID3D11Buffer *cb;
	ID3D11Buffer *src, *mask, *dst, *base_a, *staging;
	ID3D11ShaderResourceView *srv_src, *srv_mask;
	ID3D11UnorderedAccessView *uav_dst, *uav_base_a;
	uint32_t cap_pix;
	GpuAtlasSlot atlas[GPU_ATLAS_SLOTS];
	uint32_t atlas_clock;
};

static void release_atlas(PlatGpu *g) {
	for (int i = 0; i < GPU_ATLAS_SLOTS; i++) {
		GpuAtlasSlot *s = &g->atlas[i];
		if (s->srv) { ID3D11ShaderResourceView_Release(s->srv); s->srv = NULL; }
		if (s->buf) { ID3D11Buffer_Release(s->buf); s->buf = NULL; }
		s->key = 0;
		s->npix = 0;
	}
}

static ID3D11ShaderResourceView *atlas_acquire(PlatGpu *g, uint64_t key, uint32_t npix, uint32_t stride, const void *data) {
	int victim = 0;
	uint32_t oldest = UINT32_MAX;
	for (int i = 0; i < GPU_ATLAS_SLOTS; i++) {
		GpuAtlasSlot *s = &g->atlas[i];
		if (s->key == key && s->npix == npix && s->stride == stride && s->srv) {
			s->last_use = ++g->atlas_clock;
			return s->srv;
		}
		if (s->key == 0 && oldest != 0) { victim = i; oldest = 0; }
		else if (s->key != 0 && s->last_use < oldest) { victim = i; oldest = s->last_use; }
	}
	GpuAtlasSlot *s = &g->atlas[victim];
	if (!s->buf || s->npix != npix || s->stride != stride) {
		if (s->srv) { ID3D11ShaderResourceView_Release(s->srv); s->srv = NULL; }
		if (s->buf) { ID3D11Buffer_Release(s->buf); s->buf = NULL; }
		s->key = 0;
		D3D11_BUFFER_DESC bd = { 0 };
		bd.Usage = D3D11_USAGE_DEFAULT;
		bd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
		bd.ByteWidth = npix * stride;
		bd.StructureByteStride = stride;
		if (FAILED(ID3D11Device_CreateBuffer(g->dev, &bd, NULL, &s->buf))) return NULL;
		D3D11_SHADER_RESOURCE_VIEW_DESC srvd = { 0 };
		srvd.Format = DXGI_FORMAT_UNKNOWN;
		srvd.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
		srvd.Buffer.NumElements = npix;
		if (FAILED(ID3D11Device_CreateShaderResourceView(g->dev, (ID3D11Resource *)s->buf, &srvd, &s->srv))) {
			ID3D11Buffer_Release(s->buf);
			s->buf = NULL;
			return NULL;
		}
		s->npix = npix;
		s->stride = stride;
	}
	D3D11_BOX box = { 0, 0, 0, npix * stride, 1, 1 };
	ID3D11DeviceContext_UpdateSubresource(g->ctx, (ID3D11Resource *)s->buf, 0, &box, data, 0, 0);
	s->key = key;
	s->last_use = ++g->atlas_clock;
	return s->srv;
}

static void release_buffers(PlatGpu *g) {
	if (g->srv_src) { ID3D11ShaderResourceView_Release(g->srv_src); g->srv_src = NULL; }
	if (g->srv_mask) { ID3D11ShaderResourceView_Release(g->srv_mask); g->srv_mask = NULL; }
	if (g->uav_dst) { ID3D11UnorderedAccessView_Release(g->uav_dst); g->uav_dst = NULL; }
	if (g->uav_base_a) { ID3D11UnorderedAccessView_Release(g->uav_base_a); g->uav_base_a = NULL; }
	if (g->src) { ID3D11Buffer_Release(g->src); g->src = NULL; }
	if (g->mask) { ID3D11Buffer_Release(g->mask); g->mask = NULL; }
	if (g->dst) { ID3D11Buffer_Release(g->dst); g->dst = NULL; }
	if (g->base_a) { ID3D11Buffer_Release(g->base_a); g->base_a = NULL; }
	if (g->staging) { ID3D11Buffer_Release(g->staging); g->staging = NULL; }
	g->cap_pix = 0;
}

static bool ensure_buffers(PlatGpu *g, uint32_t npix) {
	if (g->cap_pix >= npix) return true;
	release_buffers(g);
	D3D11_BUFFER_DESC bd = { 0 };
	bd.Usage = D3D11_USAGE_DEFAULT;
	bd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
	bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
	bd.ByteWidth = npix * 16;
	bd.StructureByteStride = 16;
	if (FAILED(ID3D11Device_CreateBuffer(g->dev, &bd, NULL, &g->src))) goto fail;
	bd.ByteWidth = npix * 4;
	bd.StructureByteStride = 4;
	if (FAILED(ID3D11Device_CreateBuffer(g->dev, &bd, NULL, &g->mask))) goto fail;
	bd.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
	bd.ByteWidth = npix * 16;
	bd.StructureByteStride = 16;
	if (FAILED(ID3D11Device_CreateBuffer(g->dev, &bd, NULL, &g->dst))) goto fail;
	bd.ByteWidth = npix * 4;
	bd.StructureByteStride = 4;
	if (FAILED(ID3D11Device_CreateBuffer(g->dev, &bd, NULL, &g->base_a))) goto fail;
	D3D11_BUFFER_DESC sd = { npix * 16, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0, 0 };
	if (FAILED(ID3D11Device_CreateBuffer(g->dev, &sd, NULL, &g->staging))) goto fail;
	D3D11_SHADER_RESOURCE_VIEW_DESC srvd = { 0 };
	srvd.Format = DXGI_FORMAT_UNKNOWN;
	srvd.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
	srvd.Buffer.NumElements = npix;
	if (FAILED(ID3D11Device_CreateShaderResourceView(g->dev, (ID3D11Resource *)g->src, &srvd, &g->srv_src))) goto fail;
	if (FAILED(ID3D11Device_CreateShaderResourceView(g->dev, (ID3D11Resource *)g->mask, &srvd, &g->srv_mask))) goto fail;
	D3D11_UNORDERED_ACCESS_VIEW_DESC uavd = { 0 };
	uavd.Format = DXGI_FORMAT_UNKNOWN;
	uavd.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
	uavd.Buffer.NumElements = npix;
	if (FAILED(ID3D11Device_CreateUnorderedAccessView(g->dev, (ID3D11Resource *)g->dst, &uavd, &g->uav_dst))) goto fail;
	if (FAILED(ID3D11Device_CreateUnorderedAccessView(g->dev, (ID3D11Resource *)g->base_a, &uavd, &g->uav_base_a))) goto fail;
	g->cap_pix = npix;
	return true;
fail:
	release_buffers(g);
	return false;
}

PlatGpu *plat_gpu_create(void) {
	PlatGpu *g = xcalloc(1, sizeof *g);
	InitializeCriticalSection(&g->lock);
	D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
	HRESULT hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, &fl, 1,
		D3D11_SDK_VERSION, &g->dev, NULL, &g->ctx);
	if (FAILED(hr)) {
		hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_WARP, NULL, 0, &fl, 1,
			D3D11_SDK_VERSION, &g->dev, NULL, &g->ctx);
	}
	if (FAILED(hr)) { plat_gpu_destroy(g); return NULL; }
	ID3DBlob *blob = NULL, *err = NULL;
	hr = D3DCompile(HLSL_COMPOSE, strlen(HLSL_COMPOSE), "compose.hlsl", NULL, NULL,
		"CSMain", "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &blob, &err);
	if (FAILED(hr) || !blob) {
		if (err) { OutputDebugStringA((const char *)ID3D10Blob_GetBufferPointer(err)); ID3D10Blob_Release(err); }
		if (blob) ID3D10Blob_Release(blob);
		plat_gpu_destroy(g);
		return NULL;
	}
	if (err) ID3D10Blob_Release(err);
	hr = ID3D11Device_CreateComputeShader(g->dev, ID3D10Blob_GetBufferPointer(blob),
		ID3D10Blob_GetBufferSize(blob), NULL, &g->cs);
	ID3D10Blob_Release(blob);
	if (FAILED(hr)) { plat_gpu_destroy(g); return NULL; }
	D3D11_BUFFER_DESC cbd = { sizeof(GpuParams), D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0 };
	if (FAILED(ID3D11Device_CreateBuffer(g->dev, &cbd, NULL, &g->cb))) { plat_gpu_destroy(g); return NULL; }
	return g;
}

void plat_gpu_destroy(PlatGpu *g) {
	if (!g) return;
	release_atlas(g);
	release_buffers(g);
	if (g->cb) ID3D11Buffer_Release(g->cb);
	if (g->cs) ID3D11ComputeShader_Release(g->cs);
	if (g->ctx) ID3D11DeviceContext_Release(g->ctx);
	if (g->dev) ID3D11Device_Release(g->dev);
	DeleteCriticalSection(&g->lock);
	xfree(g);
}

bool plat_gpu_compose_tile(PlatGpu *g, int w, int h, const PlatGpuLayer *layers, int nlayers, float *out_rgba) {
	if (!g || !g->cs || w <= 0 || h <= 0 || !out_rgba || nlayers < 0) return false;
	if ((size_t)w > (size_t)UINT32_MAX / (size_t)h) return false;
	uint32_t npix = (uint32_t)w * (uint32_t)h;
	if (nlayers == 0) { memset(out_rgba, 0, (size_t)npix * 16); return true; }
	EnterCriticalSection(&g->lock);
	bool ok = ensure_buffers(g, npix);
	if (ok) {
		UINT zero[4] = { 0, 0, 0, 0 };
		float zero_f[4] = { 0, 0, 0, 0 };
		ID3D11DeviceContext_ClearUnorderedAccessViewFloat(g->ctx, g->uav_dst, zero_f);
		ID3D11DeviceContext_ClearUnorderedAccessViewUint(g->ctx, g->uav_base_a, zero);
		ID3D11DeviceContext_CSSetShader(g->ctx, g->cs, NULL, 0);
		ID3D11UnorderedAccessView *uavs[2] = { g->uav_dst, g->uav_base_a };
		ID3D11DeviceContext_CSSetUnorderedAccessViews(g->ctx, 0, 2, uavs, NULL);
		ID3D11DeviceContext_CSSetConstantBuffers(g->ctx, 0, 1, &g->cb);
		D3D11_BOX box = { 0, 0, 0, npix * 16, 1, 1 };
		D3D11_BOX mbox = { 0, 0, 0, npix * 4, 1, 1 };
		for (int i = 0; i < nlayers; i++) {
			const PlatGpuLayer *l = &layers[i];
			if (!l->rgba) continue;
			ID3D11ShaderResourceView *src_srv = l->rgba_key ? atlas_acquire(g, l->rgba_key, npix, 16, l->rgba) : NULL;
			if (!src_srv) {
				ID3D11DeviceContext_UpdateSubresource(g->ctx, (ID3D11Resource *)g->src, 0, &box, l->rgba, 0, 0);
				src_srv = g->srv_src;
			}
			ID3D11ShaderResourceView *msk_srv = g->srv_mask;
			if (l->mask) {
				msk_srv = l->mask_key ? atlas_acquire(g, l->mask_key, npix, 4, l->mask) : NULL;
				if (!msk_srv) {
					ID3D11DeviceContext_UpdateSubresource(g->ctx, (ID3D11Resource *)g->mask, 0, &mbox, l->mask, 0, 0);
					msk_srv = g->srv_mask;
				}
			}
			ID3D11ShaderResourceView *srvs[2] = { src_srv, msk_srv };
			ID3D11DeviceContext_CSSetShaderResources(g->ctx, 0, 2, srvs);
			GpuParams p = {
				npix, (uint32_t)l->blend, l->opacity * l->fill_opacity,
				(l->mask ? 1u : 0u) | (l->clipped ? 2u : 0u) | (i == 0 ? 4u : 0u)
			};
			ID3D11DeviceContext_UpdateSubresource(g->ctx, (ID3D11Resource *)g->cb, 0, NULL, &p, 0, 0);
			ID3D11DeviceContext_Dispatch(g->ctx, (npix + 63u) / 64u, 1, 1);
		}
		ID3D11ShaderResourceView *null_srvs[2] = { NULL, NULL };
		ID3D11UnorderedAccessView *null_uavs[2] = { NULL, NULL };
		ID3D11DeviceContext_CSSetShaderResources(g->ctx, 0, 2, null_srvs);
		ID3D11DeviceContext_CSSetUnorderedAccessViews(g->ctx, 0, 2, null_uavs, NULL);
		ID3D11DeviceContext_CopySubresourceRegion(g->ctx, (ID3D11Resource *)g->staging, 0, 0, 0, 0,
			(ID3D11Resource *)g->dst, 0, &box);
		D3D11_MAPPED_SUBRESOURCE map;
		if (SUCCEEDED(ID3D11DeviceContext_Map(g->ctx, (ID3D11Resource *)g->staging, 0, D3D11_MAP_READ, 0, &map))) {
			memcpy(out_rgba, map.pData, (size_t)npix * 16);
			ID3D11DeviceContext_Unmap(g->ctx, (ID3D11Resource *)g->staging, 0);
		} else {
			ok = false;
		}
	}
	LeaveCriticalSection(&g->lock);
	return ok;
}
