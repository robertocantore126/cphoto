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

static const char *HLSL_VIEW_CS =
"cbuffer ViewParams : register(b1) {\n"
"    uint v_dst_w, v_dst_h, v_doc_w, v_doc_h;\n"
"    float v_pan_x, v_pan_y, v_inv_zoom;\n"
"    uint v_nlayers;\n"
"    float4 v_bg_col;\n"
"    uint v_checker_sz, v_mip_shift, v_pad1, v_pad2;\n"
"};\n"
"struct GpuViewLayer {\n"
"    int ox, oy;\n"
"    uint blend;\n"
"    float opacity;\n"
"    uint flags;\n"
"    int tx0, ty0, tw, th;\n"
"    uint rgba_off;\n"
"    uint mask_off;\n"
"    uint pad;\n"
"};\n"
"StructuredBuffer<GpuViewLayer> vlayers : register(t2);\n"
"StructuredBuffer<int> vslots : register(t3);\n"
"Texture2DArray<float4> rgba_atlas : register(t4);\n"
"Texture2DArray<float> mask_atlas : register(t5);\n"
"RWTexture2D<float4> view_out : register(u2);\n"
"[numthreads(8, 8, 1)]\n"
"void CSViewMain(uint3 tid : SV_DispatchThreadID) {\n"
"    if (tid.x >= v_dst_w || tid.y >= v_dst_h) return;\n"
"    int dx = (int)floor(((float)tid.x + 0.5 - v_pan_x) * v_inv_zoom);\n"
"    int dy = (int)floor(((float)tid.y + 0.5 - v_pan_y) * v_inv_zoom);\n"
"    if (dx < 0 || dy < 0 || dx >= (int)v_doc_w || dy >= (int)v_doc_h) {\n"
"        view_out[tid.xy] = v_bg_col;\n"
"        return;\n"
"    }\n"
"    int dx_base = dx;\n"
"    int dy_base = dy;\n"
"    float4 d = float4(0, 0, 0, 0);\n"
"    float base_a = 0.0;\n"
"    for (uint li = 0u; li < v_nlayers; li++) {\n"
"        GpuViewLayer L = vlayers[li];\n"
"        int lx = (dx_base - L.ox) >> v_mip_shift;\n"
"        int ly = (dy_base - L.oy) >> v_mip_shift;\n"
"        int tx = lx >> 8;\n"
"        int ty = ly >> 8;\n"
"        float sa = 0.0;\n"
"        float3 srgb = float3(0, 0, 0);\n"
"        if (tx >= L.tx0 && tx < L.tx0 + L.tw && ty >= L.ty0 && ty < L.ty0 + L.th) {\n"
"            uint gi = (uint)((ty - L.ty0) * L.tw + (tx - L.tx0));\n"
"            int rslot = vslots[L.rgba_off + gi];\n"
"            if (rslot >= 0) {\n"
"                float4 s = rgba_atlas.Load(int4(lx & 255, ly & 255, rslot, 0));\n"
"                srgb = s.rgb;\n"
"                sa = s.a;\n"
"                if ((L.flags & 1u) != 0u) {\n"
"                    int mslot = vslots[L.mask_off + gi];\n"
"                    if (mslot >= 0) sa *= mask_atlas.Load(int4(lx & 255, ly & 255, mslot, 0));\n"
"                }\n"
"            }\n"
"        }\n"
"        if ((L.flags & 2u) == 0u) base_a = sa;\n"
"        else sa *= base_a;\n"
"        float as_eff = sa * L.opacity;\n"
"        if (as_eff <= 0.0) continue;\n"
"        float ab = d.a;\n"
"        float ao = as_eff + ab * (1.0 - as_eff);\n"
"        if (ao <= 0.0) { d = float4(0, 0, 0, 0); continue; }\n"
"        if (ab <= 0.0) { d = float4(srgb, ao); continue; }\n"
"        float3 b = (L.blend <= 2u) ? srgb : blend_rgb3(L.blend, d.rgb, srgb);\n"
"        float3 co = ((1.0 - as_eff) * ab * d.rgb + (1.0 - ab) * as_eff * srgb + as_eff * ab * b) / ao;\n"
"        d = float4(co, ao);\n"
"    }\n"
"    if (v_checker_sz == 0u) { view_out[tid.xy] = d; return; }\n"
"    uint cx = ((uint)dx / v_checker_sz) & 1u;\n"
"    uint cy = ((uint)dy / v_checker_sz) & 1u;\n"
"    float chk = (cx ^ cy) != 0u ? (204.0 / 255.0) : 1.0;\n"
"    float3 out_rgb = d.rgb * d.a + chk * (1.0 - d.a);\n"
"    view_out[tid.xy] = float4(out_rgb, 1.0);\n"
"}\n";

typedef struct { uint32_t npix, blend; float opacity; uint32_t flags; } GpuParams;
typedef struct {
	uint32_t dst_w, dst_h, doc_w, doc_h;
	float pan_x, pan_y, inv_zoom;
	uint32_t nlayers;
	float bg_col[4];
	uint32_t checker_sz, mip_shift, pad1, pad2;
} GpuViewParamsCB;
typedef struct {
	int32_t ox, oy;
	uint32_t blend;
	float opacity;
	uint32_t flags;
	int32_t tx0, ty0, tw, th;
	uint32_t rgba_off, mask_off, pad;
} GpuViewLayerCB;

#define GPU_TEX_SLOTS 512
typedef struct {
	uint64_t key;
	uint32_t last_use;
	uint32_t last_frame;
} GpuTexSlot;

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
	ID3D11ComputeShader *cs_view;
	ID3D11Buffer *cb;
	ID3D11Buffer *view_cb;
	ID3D11Buffer *src, *mask, *dst, *base_a, *staging;
	ID3D11ShaderResourceView *srv_src, *srv_mask;
	ID3D11UnorderedAccessView *uav_dst, *uav_base_a;
	uint32_t cap_pix;
	GpuAtlasSlot atlas[GPU_ATLAS_SLOTS];
	uint32_t atlas_clock;
	/* Texture2DArray tile atlas + zero-readback view target */
	ID3D11Texture2D *tex_rgba, *tex_mask, *view_tex, *view_staging;
	ID3D11ShaderResourceView *srv_tex_rgba, *srv_tex_mask, *srv_view;
	ID3D11UnorderedAccessView *uav_view;
	ID3D11Buffer *vlayers_buf, *vslots_buf;
	ID3D11ShaderResourceView *srv_vlayers, *srv_vslots;
	uint32_t cap_vlayers, cap_vslots;
	int view_w, view_h;
	GpuTexSlot rgba_slots[GPU_TEX_SLOTS];
	GpuTexSlot mask_slots[GPU_TEX_SLOTS];
	uint32_t tex_clock;
	uint32_t frame_id;
	uint16_t *f16_scratch; /* 256*256*4 fp16 staging buffer */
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

static void release_view_res(PlatGpu *g) {
	if (g->srv_view) { ID3D11ShaderResourceView_Release(g->srv_view); g->srv_view = NULL; }
	if (g->uav_view) { ID3D11UnorderedAccessView_Release(g->uav_view); g->uav_view = NULL; }
	if (g->view_tex) { ID3D11Texture2D_Release(g->view_tex); g->view_tex = NULL; }
	if (g->view_staging) { ID3D11Texture2D_Release(g->view_staging); g->view_staging = NULL; }
	if (g->srv_tex_rgba) { ID3D11ShaderResourceView_Release(g->srv_tex_rgba); g->srv_tex_rgba = NULL; }
	if (g->srv_tex_mask) { ID3D11ShaderResourceView_Release(g->srv_tex_mask); g->srv_tex_mask = NULL; }
	if (g->tex_rgba) { ID3D11Texture2D_Release(g->tex_rgba); g->tex_rgba = NULL; }
	if (g->tex_mask) { ID3D11Texture2D_Release(g->tex_mask); g->tex_mask = NULL; }
	if (g->srv_vlayers) { ID3D11ShaderResourceView_Release(g->srv_vlayers); g->srv_vlayers = NULL; }
	if (g->srv_vslots) { ID3D11ShaderResourceView_Release(g->srv_vslots); g->srv_vslots = NULL; }
	if (g->vlayers_buf) { ID3D11Buffer_Release(g->vlayers_buf); g->vlayers_buf = NULL; }
	if (g->vslots_buf) { ID3D11Buffer_Release(g->vslots_buf); g->vslots_buf = NULL; }
	if (g->f16_scratch) { xfree(g->f16_scratch); g->f16_scratch = NULL; }
	g->view_w = g->view_h = 0;
	g->cap_vlayers = g->cap_vslots = 0;
}

static ID3D11ComputeShader *compile_cs_cached(ID3D11Device *dev, const char *src, size_t len, const char *name, const char *entry) {
	void *cached = NULL; size_t cached_len = 0; ID3D11ComputeShader *cs = NULL;
	if (plat_gpu_dxbc_load(src, len, entry, "cs_5_0", &cached, &cached_len)) {
		ID3D11Device_CreateComputeShader(dev, cached, cached_len, NULL, &cs);
		xfree(cached);
		if (cs) return cs;
	}
	ID3DBlob *blob = NULL, *err = NULL;
	HRESULT hr = D3DCompile(src, len, name, NULL, NULL, entry, "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &blob, &err);
	if (err) ID3D10Blob_Release(err);
	if (SUCCEEDED(hr) && blob) {
		plat_gpu_dxbc_save(src, len, entry, "cs_5_0", ID3D10Blob_GetBufferPointer(blob), ID3D10Blob_GetBufferSize(blob));
		ID3D11Device_CreateComputeShader(dev, ID3D10Blob_GetBufferPointer(blob), ID3D10Blob_GetBufferSize(blob), NULL, &cs);
	}
	if (blob) ID3D10Blob_Release(blob);
	return cs;
}

static bool init_shaders(PlatGpu *g) {
	g->cs = compile_cs_cached(g->dev, HLSL_COMPOSE, strlen(HLSL_COMPOSE), "compose.hlsl", "CSMain");
	if (!g->cs) return false;
	size_t n1 = strlen(HLSL_COMPOSE), n2 = strlen(HLSL_VIEW_CS);
	char *src = xmalloc(n1 + n2 + 1);
	memcpy(src, HLSL_COMPOSE, n1); memcpy(src + n1, HLSL_VIEW_CS, n2 + 1);
	g->cs_view = compile_cs_cached(g->dev, src, n1 + n2, "view.hlsl", "CSViewMain");
	xfree(src);
	D3D11_BUFFER_DESC cbd = { sizeof(GpuParams), D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0 };
	if (FAILED(ID3D11Device_CreateBuffer(g->dev, &cbd, NULL, &g->cb))) return false;
	cbd.ByteWidth = sizeof(GpuViewParamsCB);
	return SUCCEEDED(ID3D11Device_CreateBuffer(g->dev, &cbd, NULL, &g->view_cb));
}

PlatGpu *plat_gpu_create_on_device(void *d3d11_device, void *d3d11_context) {
	if (!d3d11_device || !d3d11_context) return NULL;
	PlatGpu *g = xcalloc(1, sizeof *g);
	InitializeCriticalSection(&g->lock);
	g->dev = (ID3D11Device *)d3d11_device;
	g->ctx = (ID3D11DeviceContext *)d3d11_context;
	ID3D11Device_AddRef(g->dev);
	ID3D11DeviceContext_AddRef(g->ctx);
	if (!init_shaders(g)) { plat_gpu_destroy(g); return NULL; }
	return g;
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
	if (FAILED(hr) || !init_shaders(g)) { plat_gpu_destroy(g); return NULL; }
	return g;
}

void plat_gpu_destroy(PlatGpu *g) {
	if (!g) return;
	release_view_res(g);
	release_atlas(g);
	release_buffers(g);
	if (g->view_cb) ID3D11Buffer_Release(g->view_cb);
	if (g->cb) ID3D11Buffer_Release(g->cb);
	if (g->cs_view) ID3D11ComputeShader_Release(g->cs_view);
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

static uint16_t f32_to_f16(float f) {
	uint32_t x;
	memcpy(&x, &f, 4);
	uint32_t sign = (x >> 16) & 0x8000u;
	int exp = (int)((x >> 23) & 0xFFu) - 127 + 15;
	uint32_t mant = x & 0x7FFFFFu;
	if (exp <= 0) return (uint16_t)sign;
	if (exp >= 31) return (uint16_t)(sign | 0x7C00u);
	return (uint16_t)(sign | ((uint32_t)exp << 10) | (mant >> 13));
}

static bool ensure_tex_atlas(PlatGpu *g) {
	if (g->tex_rgba && g->srv_tex_rgba && g->tex_mask && g->srv_tex_mask && g->f16_scratch) return true;
	D3D11_TEXTURE2D_DESC td = { TILE_SIZE, TILE_SIZE, 1, GPU_TEX_SLOTS, DXGI_FORMAT_R16G16B16A16_FLOAT, { 1, 0 }, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0 };
	if (!g->tex_rgba && FAILED(ID3D11Device_CreateTexture2D(g->dev, &td, NULL, &g->tex_rgba))) goto fail;
	D3D11_SHADER_RESOURCE_VIEW_DESC srvd = { 0 };
	srvd.Format = td.Format;
	srvd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
	srvd.Texture2DArray.MipLevels = 1;
	srvd.Texture2DArray.ArraySize = GPU_TEX_SLOTS;
	if (!g->srv_tex_rgba && FAILED(ID3D11Device_CreateShaderResourceView(g->dev, (ID3D11Resource *)g->tex_rgba, &srvd, &g->srv_tex_rgba))) goto fail;
	td.Format = DXGI_FORMAT_R16_FLOAT;
	if (!g->tex_mask && FAILED(ID3D11Device_CreateTexture2D(g->dev, &td, NULL, &g->tex_mask))) goto fail;
	srvd.Format = td.Format;
	if (!g->srv_tex_mask && FAILED(ID3D11Device_CreateShaderResourceView(g->dev, (ID3D11Resource *)g->tex_mask, &srvd, &g->srv_tex_mask))) goto fail;
	if (!g->f16_scratch) g->f16_scratch = xmalloc((size_t)TILE_SIZE * TILE_SIZE * 4 * sizeof(uint16_t));
	return true;
fail:
	if (g->srv_tex_mask) { ID3D11ShaderResourceView_Release(g->srv_tex_mask); g->srv_tex_mask = NULL; }
	if (g->tex_mask) { ID3D11Texture2D_Release(g->tex_mask); g->tex_mask = NULL; }
	if (g->srv_tex_rgba) { ID3D11ShaderResourceView_Release(g->srv_tex_rgba); g->srv_tex_rgba = NULL; }
	if (g->tex_rgba) { ID3D11Texture2D_Release(g->tex_rgba); g->tex_rgba = NULL; }
	return false;
}

static int32_t tex_atlas_find(GpuTexSlot *slots, uint32_t *clock, uint32_t frame_id, uint64_t key) {
	if (key == 0) return -1;
	for (int i = 0; i < GPU_TEX_SLOTS; i++) {
		if (slots[i].key == key) {
			slots[i].last_use = ++(*clock);
			slots[i].last_frame = frame_id;
			return i;
		}
	}
	return -1;
}

static int32_t tex_atlas_alloc(GpuTexSlot *slots, uint32_t *clock, uint32_t frame_id, uint64_t key) {
	int victim = -1;
	uint32_t oldest = UINT32_MAX;
	for (int i = 0; i < GPU_TEX_SLOTS; i++) {
		if (slots[i].key == key) {
			slots[i].last_use = ++(*clock);
			slots[i].last_frame = frame_id;
			return i;
		}
		if (slots[i].key == 0 && oldest != 0) { victim = i; oldest = 0; }
		else if (slots[i].key != 0 && slots[i].last_frame != frame_id && slots[i].last_use < oldest) {
			victim = i; oldest = slots[i].last_use;
		}
	}
	if (victim < 0) return -2; /* atlas full for this frame */
	slots[victim].key = key;
	slots[victim].last_use = ++(*clock);
	slots[victim].last_frame = frame_id;
	return victim;
}

void plat_gpu_begin_frame(PlatGpu *g) {
	if (!g) return;
	EnterCriticalSection(&g->lock);
	g->frame_id++;
	if (g->frame_id == 0) g->frame_id = 1;
	LeaveCriticalSection(&g->lock);
}

static int32_t atlas_upload_common(PlatGpu *g, GpuTexSlot *slots, bool is_mask, uint64_t key, const float *data) {
	if (!g || key == 0 || !data) return -1;
	EnterCriticalSection(&g->lock);
	if (!ensure_tex_atlas(g)) { LeaveCriticalSection(&g->lock); return -1; }
	int32_t slot = tex_atlas_find(slots, &g->tex_clock, g->frame_id, key);
	if (slot >= 0) { LeaveCriticalSection(&g->lock); return slot; }
	slot = tex_atlas_alloc(slots, &g->tex_clock, g->frame_id, key);
	if (slot < 0) { LeaveCriticalSection(&g->lock); return slot; }
	int ch = is_mask ? 1 : 4;
	ID3D11Texture2D *tex = is_mask ? g->tex_mask : g->tex_rgba;
	size_t n = (size_t)TILE_SIZE * TILE_SIZE * (size_t)ch;
	for (size_t i = 0; i < n; i++) g->f16_scratch[i] = f32_to_f16(data[i]);
	ID3D11DeviceContext_UpdateSubresource(g->ctx, (ID3D11Resource *)tex, (UINT)slot, NULL,
		g->f16_scratch, (UINT)(TILE_SIZE * ch * sizeof(uint16_t)), 0);
	LeaveCriticalSection(&g->lock);
	return slot;
}

static int32_t atlas_find_common(PlatGpu *g, GpuTexSlot *slots, uint64_t key) {
	if (!g || key == 0) return -1;
	EnterCriticalSection(&g->lock);
	int32_t s = tex_atlas_find(slots, &g->tex_clock, g->frame_id, key);
	LeaveCriticalSection(&g->lock);
	return s;
}

int32_t plat_gpu_atlas_find_rgba(PlatGpu *g, uint64_t key) { return atlas_find_common(g, g->rgba_slots, key); }
int32_t plat_gpu_atlas_upload_rgba(PlatGpu *g, uint64_t key, const float *rgba_256x256) {
	return atlas_upload_common(g, g->rgba_slots, false, key, rgba_256x256);
}
int32_t plat_gpu_atlas_find_mask(PlatGpu *g, uint64_t key) { return atlas_find_common(g, g->mask_slots, key); }
int32_t plat_gpu_atlas_upload_mask(PlatGpu *g, uint64_t key, const float *mask_256x256) {
	return atlas_upload_common(g, g->mask_slots, true, key, mask_256x256);
}

static bool ensure_view_target(PlatGpu *g, int w, int h) {
	if (g->view_tex && g->view_w == w && g->view_h == h) return true;
	if (g->srv_view) { ID3D11ShaderResourceView_Release(g->srv_view); g->srv_view = NULL; }
	if (g->uav_view) { ID3D11UnorderedAccessView_Release(g->uav_view); g->uav_view = NULL; }
	if (g->view_tex) { ID3D11Texture2D_Release(g->view_tex); g->view_tex = NULL; }
	if (g->view_staging) { ID3D11Texture2D_Release(g->view_staging); g->view_staging = NULL; }
	D3D11_TEXTURE2D_DESC td = { (UINT)w, (UINT)h, 1, 1, DXGI_FORMAT_R32G32B32A32_FLOAT, { 1, 0 }, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS, 0, 0 };
	if (FAILED(ID3D11Device_CreateTexture2D(g->dev, &td, NULL, &g->view_tex)) ||
		FAILED(ID3D11Device_CreateShaderResourceView(g->dev, (ID3D11Resource *)g->view_tex, NULL, &g->srv_view)) ||
		FAILED(ID3D11Device_CreateUnorderedAccessView(g->dev, (ID3D11Resource *)g->view_tex, NULL, &g->uav_view))) {
		if (g->uav_view) { ID3D11UnorderedAccessView_Release(g->uav_view); g->uav_view = NULL; }
		if (g->srv_view) { ID3D11ShaderResourceView_Release(g->srv_view); g->srv_view = NULL; }
		if (g->view_tex) { ID3D11Texture2D_Release(g->view_tex); g->view_tex = NULL; }
		g->view_w = g->view_h = 0;
		return false;
	}
	g->view_w = w;
	g->view_h = h;
	return true;
}

static bool ensure_view_buffers(PlatGpu *g, uint32_t nl, uint32_t ns) {
	if (nl < 1) nl = 1;
	if (ns < 1) ns = 1;
	if (g->cap_vlayers < nl) {
		if (g->srv_vlayers) { ID3D11ShaderResourceView_Release(g->srv_vlayers); g->srv_vlayers = NULL; }
		if (g->vlayers_buf) { ID3D11Buffer_Release(g->vlayers_buf); g->vlayers_buf = NULL; }
		D3D11_BUFFER_DESC bd = { nl * sizeof(GpuViewLayerCB), D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE,
			0, D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, sizeof(GpuViewLayerCB) };
		if (FAILED(ID3D11Device_CreateBuffer(g->dev, &bd, NULL, &g->vlayers_buf))) return false;
		D3D11_SHADER_RESOURCE_VIEW_DESC srvd = { 0 };
		srvd.Format = DXGI_FORMAT_UNKNOWN;
		srvd.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
		srvd.Buffer.NumElements = nl;
		if (FAILED(ID3D11Device_CreateShaderResourceView(g->dev, (ID3D11Resource *)g->vlayers_buf, &srvd, &g->srv_vlayers))) return false;
		g->cap_vlayers = nl;
	}
	if (g->cap_vslots < ns) {
		if (g->srv_vslots) { ID3D11ShaderResourceView_Release(g->srv_vslots); g->srv_vslots = NULL; }
		if (g->vslots_buf) { ID3D11Buffer_Release(g->vslots_buf); g->vslots_buf = NULL; }
		D3D11_BUFFER_DESC bd = { ns * sizeof(int32_t), D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE,
			0, D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, sizeof(int32_t) };
		if (FAILED(ID3D11Device_CreateBuffer(g->dev, &bd, NULL, &g->vslots_buf))) return false;
		D3D11_SHADER_RESOURCE_VIEW_DESC srvd = { 0 };
		srvd.Format = DXGI_FORMAT_UNKNOWN;
		srvd.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
		srvd.Buffer.NumElements = ns;
		if (FAILED(ID3D11Device_CreateShaderResourceView(g->dev, (ID3D11Resource *)g->vslots_buf, &srvd, &g->srv_vslots))) return false;
		g->cap_vslots = ns;
	}
	return true;
}

bool plat_gpu_render_view(PlatGpu *g, const PlatGpuViewParams *vp,
                          const PlatGpuViewLayer *layers, int nlayers) {
	if (!g || !g->cs_view || !vp || vp->dst_w <= 0 || vp->dst_h <= 0 || nlayers < 0) return false;
	EnterCriticalSection(&g->lock);
	if (!ensure_tex_atlas(g) || !ensure_view_target(g, vp->dst_w, vp->dst_h)) {
		LeaveCriticalSection(&g->lock);
		return false;
	}
	uint32_t total_slots = 0;
	for (int i = 0; i < nlayers; i++) {
		int cnt = layers[i].tw * layers[i].th;
		if (cnt > 0) total_slots += (uint32_t)cnt * (layers[i].mask_slots ? 2u : 1u);
	}
	if (!ensure_view_buffers(g, (uint32_t)nlayers, total_slots)) {
		LeaveCriticalSection(&g->lock);
		return false;
	}
	if (nlayers > 0) {
		GpuViewLayerCB *cb_layers = xcalloc((size_t)nlayers, sizeof *cb_layers);
		int32_t *slot_data = xmalloc((size_t)(total_slots ? total_slots : 1) * sizeof(int32_t));
		uint32_t off = 0;
		for (int i = 0; i < nlayers; i++) {
			const PlatGpuViewLayer *l = &layers[i];
			int cnt = l->tw * l->th;
			cb_layers[i].ox = l->ox; cb_layers[i].oy = l->oy;
			cb_layers[i].blend = (uint32_t)l->blend;
			cb_layers[i].opacity = l->opacity * l->fill_opacity;
			cb_layers[i].flags = (l->mask_slots ? 1u : 0u) | (l->clipped ? 2u : 0u);
			cb_layers[i].tx0 = l->tx0; cb_layers[i].ty0 = l->ty0;
			cb_layers[i].tw = l->tw; cb_layers[i].th = l->th;
			cb_layers[i].rgba_off = off;
			if (cnt > 0 && l->rgba_slots) { memcpy(slot_data + off, l->rgba_slots, (size_t)cnt * 4); off += (uint32_t)cnt; }
			cb_layers[i].mask_off = off;
			if (cnt > 0 && l->mask_slots) { memcpy(slot_data + off, l->mask_slots, (size_t)cnt * 4); off += (uint32_t)cnt; }
		}
		D3D11_BOX lbox = { 0, 0, 0, (UINT)nlayers * sizeof(GpuViewLayerCB), 1, 1 };
		ID3D11DeviceContext_UpdateSubresource(g->ctx, (ID3D11Resource *)g->vlayers_buf, 0, &lbox, cb_layers, 0, 0);
		if (off > 0) {
			D3D11_BOX sbox = { 0, 0, 0, off * sizeof(int32_t), 1, 1 };
			ID3D11DeviceContext_UpdateSubresource(g->ctx, (ID3D11Resource *)g->vslots_buf, 0, &sbox, slot_data, 0, 0);
		}
		xfree(slot_data);
		xfree(cb_layers);
	}
	GpuViewParamsCB vcb = {
		(uint32_t)vp->dst_w, (uint32_t)vp->dst_h, (uint32_t)vp->doc_w, (uint32_t)vp->doc_h,
		(float)vp->pan_x, (float)vp->pan_y, (float)vp->inv_zoom, (uint32_t)nlayers,
		{ ((vp->bg_argb >> 16) & 0xFF) / 255.0f, ((vp->bg_argb >> 8) & 0xFF) / 255.0f,
		  (vp->bg_argb & 0xFF) / 255.0f, 1.0f },
		(uint32_t)vp->checker_sz, (uint32_t)vp->mip_shift, 0, 0
	};
	ID3D11DeviceContext_UpdateSubresource(g->ctx, (ID3D11Resource *)g->view_cb, 0, NULL, &vcb, 0, 0);
	ID3D11ShaderResourceView *srvs[4] = { g->srv_vlayers, g->srv_vslots, g->srv_tex_rgba, g->srv_tex_mask };
	ID3D11DeviceContext_CSSetShader(g->ctx, g->cs_view, NULL, 0);
	ID3D11DeviceContext_CSSetConstantBuffers(g->ctx, 1, 1, &g->view_cb);
	ID3D11DeviceContext_CSSetShaderResources(g->ctx, 2, 4, srvs);
	ID3D11DeviceContext_CSSetUnorderedAccessViews(g->ctx, 2, 1, &g->uav_view, NULL);
	ID3D11DeviceContext_Dispatch(g->ctx, ((uint32_t)vp->dst_w + 7u) / 8u, ((uint32_t)vp->dst_h + 7u) / 8u, 1);
	ID3D11ShaderResourceView *null_srvs[4] = { NULL, NULL, NULL, NULL };
	ID3D11UnorderedAccessView *null_uav = NULL;
	ID3D11DeviceContext_CSSetShaderResources(g->ctx, 2, 4, null_srvs);
	ID3D11DeviceContext_CSSetUnorderedAccessViews(g->ctx, 2, 1, &null_uav, NULL);
	LeaveCriticalSection(&g->lock);
	return true;
}
void *plat_gpu_view_srv(PlatGpu *g) { return g ? (void *)g->srv_view : NULL; }
void *plat_gpu_view_target_begin(PlatGpu *g, int w, int h) { if (!g) return NULL; EnterCriticalSection(&g->lock); if (ensure_view_target(g, w, h)) return (void *)g->uav_view; LeaveCriticalSection(&g->lock); return NULL; } /* presenter's view texture as UAV, lock held */
void plat_gpu_view_target_end(PlatGpu *g) { if (g) LeaveCriticalSection(&g->lock); }
void plat_gpu_lock(PlatGpu *g) { if (g) EnterCriticalSection(&g->lock); }
void plat_gpu_unlock(PlatGpu *g) { if (g) LeaveCriticalSection(&g->lock); }
bool plat_gpu_read_view_rgba(PlatGpu *g, int w, int h, float *out_rgba) {
	if (!g || !g->view_tex || !out_rgba || w != g->view_w || h != g->view_h) return false;
	EnterCriticalSection(&g->lock);
	if (!g->view_staging) {
		D3D11_TEXTURE2D_DESC td = { (UINT)w, (UINT)h, 1, 1, DXGI_FORMAT_R32G32B32A32_FLOAT,
			{ 1, 0 }, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0 };
		if (FAILED(ID3D11Device_CreateTexture2D(g->dev, &td, NULL, &g->view_staging))) {
			LeaveCriticalSection(&g->lock);
			return false;
		}
	}
	ID3D11DeviceContext_CopyResource(g->ctx, (ID3D11Resource *)g->view_staging, (ID3D11Resource *)g->view_tex);
	D3D11_MAPPED_SUBRESOURCE map;
	bool ok = false;
	if (SUCCEEDED(ID3D11DeviceContext_Map(g->ctx, (ID3D11Resource *)g->view_staging, 0, D3D11_MAP_READ, 0, &map))) {
		for (int y = 0; y < h; y++)
			memcpy(out_rgba + (size_t)y * w * 4, (const uint8_t *)map.pData + (size_t)y * map.RowPitch, (size_t)w * 16);
		ID3D11DeviceContext_Unmap(g->ctx, (ID3D11Resource *)g->view_staging, 0);
		ok = true;
	}
	LeaveCriticalSection(&g->lock);
	return ok;
}

bool plat_gpu_raw(PlatGpu *g, void **out_dev, void **out_ctx) {
	if (!g || !g->dev || !g->ctx) return false;
	if (out_dev) *out_dev = (void *)g->dev;
	if (out_ctx) *out_ctx = (void *)g->ctx;
	return true;
}
