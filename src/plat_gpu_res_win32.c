/* Resident-tile D3D11 GPU compositor (A3): keeps layer tiles resident in VRAM structured
 * buffers, composites dirty document tiles with full blend/mask/clip/group/LUT support,
 * and presents the viewport directly from the resident composite without CPU readback. */
#define PC_MEM_TAG MEM_MISC
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include "plat.h"
#include "base.h"
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <stdio.h>
#include <string.h>

#define RES_TPB 2000u
#define RES_MAX_BUFS 16u
#define RES_TILE_UINTS (256u * 256u)
#define RES_MAX_LUTS 64u
#define RES_LUT3D_SZ 17u

static const char *HLSL_RES_HEAD =
"cbuffer ResParams : register(b0) {\n"
"    uint tiles_x; uint doc_w; uint doc_h; uint ntl;\n"
"};\n"
"struct GpuResEntry {\n"
"    uint op; uint buf; uint slot; uint blend;\n"
"    float opacity; uint flags; uint mask_buf; uint mask_slot;\n"
"    uint lut_idx; uint p0; uint p1; uint p2;\n"
"};\n"
"StructuredBuffer<uint> B0  : register(t0);  StructuredBuffer<uint> B1  : register(t1);\n"
"StructuredBuffer<uint> B2  : register(t2);  StructuredBuffer<uint> B3  : register(t3);\n"
"StructuredBuffer<uint> B4  : register(t4);  StructuredBuffer<uint> B5  : register(t5);\n"
"StructuredBuffer<uint> B6  : register(t6);  StructuredBuffer<uint> B7  : register(t7);\n"
"StructuredBuffer<uint> B8  : register(t8);  StructuredBuffer<uint> B9  : register(t9);\n"
"StructuredBuffer<uint> B10 : register(t10); StructuredBuffer<uint> B11 : register(t11);\n"
"StructuredBuffer<uint> B12 : register(t12); StructuredBuffer<uint> B13 : register(t13);\n"
"StructuredBuffer<uint> B14 : register(t14); StructuredBuffer<uint> B15 : register(t15);\n"
"StructuredBuffer<GpuResEntry> entries : register(t16);\n"
"StructuredBuffer<uint2> ranges : register(t17);\n"
"StructuredBuffer<uint> tlist : register(t18);\n"
"StructuredBuffer<uint> luts1d : register(t19);\n"
"StructuredBuffer<uint> luts3d : register(t20);\n"
"RWStructuredBuffer<uint> out_tiles : register(u0);\n"
"uint fetch(uint b, uint o) {\n"
"    [branch] switch (b) {\n"
"    case 0: return B0[o];   case 1: return B1[o];   case 2: return B2[o];   case 3: return B3[o];\n"
"    case 4: return B4[o];   case 5: return B5[o];   case 6: return B6[o];   case 7: return B7[o];\n"
"    case 8: return B8[o];   case 9: return B9[o];   case 10: return B10[o]; case 11: return B11[o];\n"
"    case 12: return B12[o]; case 13: return B13[o]; case 14: return B14[o]; default: return B15[o];\n"
"    }\n"
"}\n"
"float4 unpack_rgba(uint v) { return float4(v & 255u, (v >> 8) & 255u, (v >> 16) & 255u, v >> 24) / 255.0; }\n"
"uint pack_rgba(float4 c) {\n"
"    uint4 q = uint4(clamp(c * 255.0 + 0.5, 0.0, 255.0));\n"
"    return q.r | (q.g << 8) | (q.b << 16) | (q.a << 24);\n"
"}\n";

static const char *HLSL_RES_BLEND =
"float color_burn(float cb, float cs) { if (cb >= 1.0) return 1.0; if (cs <= 0.0) return 0.0; return 1.0 - min((1.0 - cb) / cs, 1.0); }\n"
"float color_dodge(float cb, float cs) { if (cb <= 0.0) return 0.0; if (cs >= 1.0) return 1.0; return min(cb / (1.0 - cs), 1.0); }\n"
"float hard_light(float cb, float cs) { if (cs <= 0.5) return cb * 2.0 * cs; float s = 2.0 * cs - 1.0; return cb + s - cb * s; }\n"
"float soft_light_ps(float cb, float cs) {\n"
"    if (cs <= 0.5) return 2.0 * cb * cs + cb * cb * (1.0 - 2.0 * cs);\n"
"    float b = max(cb, 0.0); float d = b <= 0.25 ? ((16.0 * b - 12.0) * b + 4.0) * b : sqrt(b);\n"
"    return 2.0 * cb * (1.0 - cs) + d * (2.0 * cs - 1.0);\n"
"}\n"
"float vivid_hard_mix(float cb, float cs) {\n"
"    const float EDGE = 1e-4;\n"
"    if (cs <= 0.5) { if (cb >= 1.0 - EDGE) return 1.0; if (cs <= 0.0) return 0.0; return 1.0 - min((1.0 - cb) / (2.0 * cs), 1.0); }\n"
"    if (cb <= EDGE) return 0.0; if (cs >= 1.0) return 1.0; return min(cb / (2.0 * (1.0 - cs)), 1.0);\n"
"}\n"
"float blend_ch(uint m, float cb, float cs) {\n"
"    if (m <= 2u) return cs; if (m == 3u) return min(cb, cs); if (m == 4u) return cb * cs;\n"
"    if (m == 5u) return color_burn(cb, cs); if (m == 6u) return max(cb + cs - 1.0, 0.0);\n"
"    if (m == 8u) return max(cb, cs); if (m == 9u) return cb + cs - cb * cs;\n"
"    if (m == 10u) return color_dodge(cb, cs); if (m == 11u) return min(cb + cs, 1.0);\n"
"    if (m == 13u) return hard_light(cs, cb); if (m == 14u) return soft_light_ps(cb, cs);\n"
"    if (m == 15u) return hard_light(cb, cs);\n"
"    if (m == 16u) return cs <= 0.0 ? 0.0 : (cs >= 1.0 ? 1.0 : (cs <= 0.5 ? color_burn(cb, 2.0 * cs) : color_dodge(cb, 2.0 * (cs - 0.5))));\n"
"    if (m == 17u) return clamp(cb + 2.0 * cs - 1.0, 0.0, 1.0);\n"
"    if (m == 18u) return cs <= 0.5 ? min(cb, 2.0 * cs) : max(cb, 2.0 * cs - 1.0);\n"
"    if (m == 19u) return vivid_hard_mix(cb, cs) >= 0.5 - 1e-6 ? 1.0 : 0.0;\n"
"    if (m == 20u) return abs(cb - cs); if (m == 21u) return cb + cs - 2.0 * cb * cs;\n"
"    if (m == 22u) return max(cb - cs, 0.0);\n"
"    if (m == 23u) return cs <= 0.0 ? (cb <= 0.0 ? 0.0 : 1.0) : min(cb / cs, 1.0);\n"
"    return cs;\n"
"}\n"
"float lum3(float3 c) { return 0.3 * c.r + 0.59 * c.g + 0.11 * c.b; }\n"
"float3 clip_col(float3 c) {\n"
"    float l = lum3(c), n = min(c.r, min(c.g, c.b)), x = max(c.r, max(c.g, c.b));\n"
"    if (n < 0.0) { float d = l - n; c = (l > 0.0 && d > 0.0) ? l + (c - l) * l / d : float3(l, l, l); }\n"
"    if (x > 1.0) { float d = x - l; c = (l < 1.0 && d > 0.0) ? l + (c - l) * (1.0 - l) / d : float3(l, l, l); }\n"
"    return c;\n"
"}\n"
"float3 set_lum3(float3 c, float l) { return clip_col(c + (l - lum3(c))); }\n"
"float sat3(float3 c) { return max(c.r, max(c.g, c.b)) - min(c.r, min(c.g, c.b)); }\n"
"float3 set_sat3(float3 c, float s) {\n"
"    float a[3] = { c.r, c.g, c.b }; int idx[3] = { 0, 1, 2 };\n"
"    if (a[idx[0]] > a[idx[1]]) { int t = idx[0]; idx[0] = idx[1]; idx[1] = t; }\n"
"    if (a[idx[1]] > a[idx[2]]) { int t = idx[1]; idx[1] = idx[2]; idx[2] = t; }\n"
"    if (a[idx[0]] > a[idx[1]]) { int t = idx[0]; idx[0] = idx[1]; idx[1] = t; }\n"
"    float o[3] = { 0.0, 0.0, 0.0 };\n"
"    if (a[idx[2]] > a[idx[0]]) { o[idx[1]] = (a[idx[1]] - a[idx[0]]) * s / (a[idx[2]] - a[idx[0]]); o[idx[2]] = s; }\n"
"    return float3(o[0], o[1], o[2]);\n"
"}\n"
"float3 blend_rgb3(uint m, float3 cb, float3 cs) {\n"
"    if (m == 7u) return lum3(cs) < lum3(cb) ? cs : cb;\n"
"    if (m == 12u) return lum3(cs) > lum3(cb) ? cs : cb;\n"
"    if (m == 24u) return set_lum3(set_sat3(cs, sat3(cb)), lum3(cb));\n"
"    if (m == 25u) return set_lum3(set_sat3(cb, sat3(cs)), lum3(cb));\n"
"    if (m == 26u) return set_lum3(cs, lum3(cb));\n"
"    if (m == 27u) return set_lum3(cb, lum3(cs));\n"
"    return float3(blend_ch(m, cb.r, cs.r), blend_ch(m, cb.g, cs.g), blend_ch(m, cb.b, cs.b));\n"
"}\n";

static const char *HLSL_RES_MAIN =
"float4 over_blend(float4 d, float4 s, uint blend, float as_eff) {\n"
"    if (as_eff <= 0.0) return d;\n"
"    float ab = d.a; float ao = as_eff + ab * (1.0 - as_eff);\n"
"    if (ao <= 0.0) return float4(0, 0, 0, 0);\n"
"    if (ab <= 0.0) return float4(s.rgb, ao);\n"
"    float3 b = (blend <= 2u) ? s.rgb : blend_rgb3(blend, d.rgb, s.rgb);\n"
"    float3 co = ((1.0 - as_eff) * ab * d.rgb + (1.0 - ab) * as_eff * s.rgb + as_eff * ab * b) / ao;\n"
"    return float4(co, ao);\n"
"}\n"
"float3 sample_lut1d(uint lut_idx, float3 c) {\n"
"    uint base = lut_idx * 256u;\n"
"    uint3 i = uint3(clamp(c * 255.0 + 0.5, 0.0, 255.0));\n"
"    float r = float((luts1d[base + i.r]) & 255u) / 255.0;\n"
"    float g = float((luts1d[base + i.g] >> 8) & 255u) / 255.0;\n"
"    float b = float((luts1d[base + i.b] >> 16) & 255u) / 255.0;\n"
"    return float3(r, g, b);\n"
"}\n"
"float3 sample_lut3d(uint lut_idx, float3 c) {\n"
"    uint N = 17u; uint base = lut_idx * (17u * 17u * 17u);\n"
"    float3 p = clamp(c, 0.0, 1.0) * 16.0;\n"
"    uint3 i0 = min(uint3(p), uint3(15u, 15u, 15u));\n"
"    float3 f = p - float3(i0);\n"
"    float3 c000 = unpack_rgba(luts3d[base + (i0.b * N + i0.g) * N + i0.r]).rgb;\n"
"    float3 c100 = unpack_rgba(luts3d[base + (i0.b * N + i0.g) * N + i0.r + 1u]).rgb;\n"
"    float3 c010 = unpack_rgba(luts3d[base + (i0.b * N + i0.g + 1u) * N + i0.r]).rgb;\n"
"    float3 c110 = unpack_rgba(luts3d[base + (i0.b * N + i0.g + 1u) * N + i0.r + 1u]).rgb;\n"
"    float3 c001 = unpack_rgba(luts3d[base + ((i0.b + 1u) * N + i0.g) * N + i0.r]).rgb;\n"
"    float3 c101 = unpack_rgba(luts3d[base + ((i0.b + 1u) * N + i0.g) * N + i0.r + 1u]).rgb;\n"
"    float3 c011 = unpack_rgba(luts3d[base + ((i0.b + 1u) * N + i0.g + 1u) * N + i0.r]).rgb;\n"
"    float3 c111 = unpack_rgba(luts3d[base + ((i0.b + 1u) * N + i0.g + 1u) * N + i0.r + 1u]).rgb;\n"
"    float3 c00 = lerp(c000, c100, f.r); float3 c10 = lerp(c010, c110, f.r);\n"
"    float3 c01 = lerp(c001, c101, f.r); float3 c11 = lerp(c011, c111, f.r);\n"
"    return lerp(lerp(c00, c10, f.g), lerp(c01, c11, f.g), f.b);\n"
"}\n"
"[numthreads(16, 16, 1)]\n"
"void main(uint3 gid : SV_GroupID, uint3 tid : SV_GroupThreadID) {\n"
"    uint t = tlist[gid.z];\n"
"    uint lx = gid.x * 16u + tid.x, ly = gid.y * 16u + tid.y;\n"
"    uint X = (t % tiles_x) * 256u + lx, Y = (t / tiles_x) * 256u + ly;\n"
"    if (X >= doc_w || Y >= doc_h) return;\n"
"    float4 d = float4(0, 0, 0, 0); float base_a = 0.0;\n"
"    float4 stk_d[8]; float stk_ba[8]; int sp = 0;\n"
"    uint pix = ly * 256u + lx;\n"
"    uint2 rg = ranges[t];\n"
"    for (uint e = rg.x; e < rg.x + rg.y; e++) {\n"
"        GpuResEntry en = entries[e];\n"
"        if (en.op == 2u) {\n"
"            if (sp < 8) { stk_d[sp] = d; stk_ba[sp] = base_a; sp++; }\n"
"            if ((en.flags & 4u) == 0u) { d = float4(0, 0, 0, 0); base_a = 0.0; }\n"
"            continue;\n"
"        }\n"
"        if (en.op == 3u) {\n"
"            float4 gd = d; float4 pd = (sp > 0) ? stk_d[--sp] : float4(0, 0, 0, 0);\n"
"            float pba = (sp >= 0) ? stk_ba[sp] : 0.0;\n"
"            float m = (en.flags & 1u) != 0u ? float(fetch(en.mask_buf, en.mask_slot * 65536u + pix) >> 24) / 255.0 : 1.0;\n"
"            float sa = gd.a * m; if ((en.flags & 2u) != 0u) sa *= pba; else pba = sa;\n"
"            d = over_blend(pd, gd, en.blend, sa * en.opacity); base_a = pba;\n"
"            continue;\n"
"        }\n"
"        if (en.op == 4u || en.op == 5u) {\n"
"            if (d.a <= 0.0) continue;\n"
"            float m = (en.flags & 1u) != 0u ? float(fetch(en.mask_buf, en.mask_slot * 65536u + pix) >> 24) / 255.0 : 1.0;\n"
"            float w = en.opacity * m; if ((en.flags & 2u) != 0u) w *= base_a;\n"
"            if (w <= 0.0) continue;\n"
"            float3 adj = (en.op == 4u) ? sample_lut1d(en.lut_idx, d.rgb) : sample_lut3d(en.lut_idx, d.rgb);\n"
"            float3 b = (en.blend <= 2u) ? adj : blend_rgb3(en.blend, d.rgb, adj);\n"
"            d.rgb = lerp(d.rgb, b, w);\n"
"            continue;\n"
"        }\n"
"        float4 s = (en.op == 1u) ? unpack_rgba(en.buf) : unpack_rgba(fetch(en.buf, en.slot * 65536u + pix));\n"
"        float m = (en.flags & 1u) != 0u ? float(fetch(en.mask_buf, en.mask_slot * 65536u + pix) >> 24) / 255.0 : 1.0;\n"
"        float sa = s.a * m;\n"
"        if ((en.flags & 2u) == 0u) base_a = sa; else sa *= base_a;\n"
"        d = over_blend(d, s, en.blend, sa * en.opacity);\n"
"    }\n"
"    out_tiles[t * 65536u + pix] = pack_rgba(d);\n"
"}\n";

static const char *HLSL_RES_VIEW =
"cbuffer ViewP : register(b0) {\n"
"    uint v_dst_w, v_dst_h, v_doc_w, v_doc_h;\n"
"    float v_pan_x, v_pan_y, v_inv_zoom;\n"
"    uint v_tiles_x;\n"
"    float4 v_bg_col;\n"
"    uint v_checker_sz, v_p0, v_p1, v_p2;\n"
"};\n"
"StructuredBuffer<uint> out_tiles : register(t0);\n"
"RWTexture2D<unorm float4> dst_tex : register(u0);\n"
"[numthreads(16, 16, 1)]\n"
"void main(uint3 tid : SV_DispatchThreadID) {\n"
"    if (tid.x >= v_dst_w || tid.y >= v_dst_h) return;\n"
"    float dx = v_pan_x + (float(tid.x) + 0.5) * v_inv_zoom;\n"
"    float dy = v_pan_y + (float(tid.y) + 0.5) * v_inv_zoom;\n"
"    if (dx < 0.0 || dy < 0.0 || dx >= float(v_doc_w) || dy >= float(v_doc_h)) {\n"
"        dst_tex[tid.xy] = v_bg_col; return;\n"
"    }\n"
"    uint ix = uint(dx), iy = uint(dy);\n"
"    uint tx = ix >> 8, ty = iy >> 8, lx = ix & 255u, ly = iy & 255u;\n"
"    uint v = out_tiles[(ty * v_tiles_x + tx) * 65536u + ly * 256u + lx];\n"
"    float4 c = float4(v & 255u, (v >> 8) & 255u, (v >> 16) & 255u, v >> 24) / 255.0;\n"
"    uint cs = max(v_checker_sz, 1u);\n"
"    float chk = (((ix / cs) + (iy / cs)) & 1u) != 0u ? 0.80 : 0.96;\n"
"    float3 rgb = c.rgb * c.a + float3(chk, chk, chk) * (1.0 - c.a);\n"
"    dst_tex[tid.xy] = float4(rgb, 1.0);\n"
"}\n";

typedef struct {
	ID3D11Buffer *buf;
	ID3D11ShaderResourceView *srv;
	uint8_t used[RES_TPB];
	uint32_t count;
} ResPoolBuf;

struct PlatGpuRes {
	ID3D11Device *dev;
	ID3D11DeviceContext *ctx;
	ID3D11ComputeShader *cs_comp, *cs_view;
	ID3D11Buffer *cb_comp, *cb_view;
	ResPoolBuf pool[RES_MAX_BUFS];
	uint32_t nbufs;
	ID3D11Buffer *entries_buf, *ranges_buf, *tlist_buf;
	ID3D11ShaderResourceView *entries_srv, *ranges_srv, *tlist_srv;
	uint32_t entries_cap, ranges_cap, tlist_cap;
	ID3D11Buffer *luts1d_buf, *luts3d_buf;
	ID3D11ShaderResourceView *luts1d_srv, *luts3d_srv;
	ID3D11Buffer *out_buf, *stg_tile;
	ID3D11ShaderResourceView *out_srv;
	ID3D11UnorderedAccessView *out_uav;
	uint32_t out_tiles_cap;
	ID3D11Texture2D *view_tex;
	ID3D11UnorderedAccessView *view_uav;
	int view_w, view_h;
};

static ID3D11Buffer *res_sbuf(ID3D11Device *dev, UINT stride, UINT count, bool uav,
                              ID3D11ShaderResourceView **srv, ID3D11UnorderedAccessView **uv) {
	D3D11_BUFFER_DESC bd = { 0 };
	bd.ByteWidth = stride * count;
	bd.Usage = D3D11_USAGE_DEFAULT;
	bd.BindFlags = D3D11_BIND_SHADER_RESOURCE | (uav ? D3D11_BIND_UNORDERED_ACCESS : 0);
	bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
	bd.StructureByteStride = stride;
	ID3D11Buffer *b = NULL;
	if (FAILED(ID3D11Device_CreateBuffer(dev, &bd, NULL, &b))) return NULL;
	if (srv) {
		D3D11_SHADER_RESOURCE_VIEW_DESC vd = { 0 };
		vd.Format = DXGI_FORMAT_UNKNOWN; vd.ViewDimension = D3D11_SRV_DIMENSION_BUFFER; vd.Buffer.NumElements = count;
		if (FAILED(ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)b, &vd, srv))) { ID3D11Buffer_Release(b); return NULL; }
	}
	if (uv) {
		D3D11_UNORDERED_ACCESS_VIEW_DESC ud = { 0 };
		ud.Format = DXGI_FORMAT_UNKNOWN; ud.ViewDimension = D3D11_UAV_DIMENSION_BUFFER; ud.Buffer.NumElements = count;
		if (FAILED(ID3D11Device_CreateUnorderedAccessView(dev, (ID3D11Resource *)b, &ud, uv))) { ID3D11Buffer_Release(b); return NULL; }
	}
	return b;
}

static ID3D11ComputeShader *compile_cs(ID3D11Device *dev, const char *src, size_t len) {
	ID3DBlob *blob = NULL, *err = NULL;
	if (FAILED(D3DCompile(src, len, NULL, NULL, NULL, "main", "cs_5_0", 0, 0, &blob, &err))) {
		if (err) ID3D10Blob_Release(err);
		return NULL;
	}
	ID3D11ComputeShader *cs = NULL;
	ID3D11Device_CreateComputeShader(dev, ID3D10Blob_GetBufferPointer(blob), ID3D10Blob_GetBufferSize(blob), NULL, &cs);
	ID3D10Blob_Release(blob);
	return cs;
}

uint64_t plat_gpu_vram_bytes(PlatGpu *g) {
	void *dv = NULL, *cv = NULL;
	if (!plat_gpu_raw(g, &dv, &cv) || !dv) return 4ULL << 30;
	ID3D11Device *dev = (ID3D11Device *)dv;
	IDXGIDevice *dxgi = NULL;
	uint64_t vram = 4ULL << 30;
	if (SUCCEEDED(ID3D11Device_QueryInterface(dev, &IID_IDXGIDevice, (void **)&dxgi))) {
		IDXGIAdapter *ad = NULL;
		if (SUCCEEDED(IDXGIDevice_GetAdapter(dxgi, &ad))) {
			DXGI_ADAPTER_DESC desc;
			if (SUCCEEDED(IDXGIAdapter_GetDesc(ad, &desc)) && desc.DedicatedVideoMemory > 0)
				vram = (uint64_t)desc.DedicatedVideoMemory;
			IDXGIAdapter_Release(ad);
		}
		IDXGIDevice_Release(dxgi);
	}
	return vram;
}

PlatGpuRes *plat_gpu_res_create(PlatGpu *g) {
	void *dv = NULL, *cv = NULL;
	if (!plat_gpu_raw(g, &dv, &cv) || !dv || !cv) return NULL;
	PlatGpuRes *r = (PlatGpuRes *)pc_calloc(1, sizeof *r, MEM_MISC);
	r->dev = (ID3D11Device *)dv;
	r->ctx = (ID3D11DeviceContext *)cv;

	size_t slen = strlen(HLSL_RES_HEAD) + strlen(HLSL_RES_BLEND) + strlen(HLSL_RES_MAIN) + 4;
	char *src = (char *)pc_alloc(slen, MEM_SCRATCH);
	snprintf(src, slen, "%s%s%s", HLSL_RES_HEAD, HLSL_RES_BLEND, HLSL_RES_MAIN);
	r->cs_comp = compile_cs(r->dev, src, strlen(src));
	pc_free(src);
	r->cs_view = compile_cs(r->dev, HLSL_RES_VIEW, strlen(HLSL_RES_VIEW));
	if (!r->cs_comp || !r->cs_view) { plat_gpu_res_destroy(r); return NULL; }

	D3D11_BUFFER_DESC cbd = { 0 };
	cbd.ByteWidth = 64; cbd.Usage = D3D11_USAGE_DYNAMIC;
	cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER; cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
	ID3D11Device_CreateBuffer(r->dev, &cbd, NULL, &r->cb_comp);
	ID3D11Device_CreateBuffer(r->dev, &cbd, NULL, &r->cb_view);

	r->luts1d_buf = res_sbuf(r->dev, 4, RES_MAX_LUTS * 256u, false, &r->luts1d_srv, NULL);
	r->luts3d_buf = res_sbuf(r->dev, 4, RES_MAX_LUTS * RES_LUT3D_SZ * RES_LUT3D_SZ * RES_LUT3D_SZ, false, &r->luts3d_srv, NULL);

	D3D11_BUFFER_DESC sbd = { 0 };
	sbd.ByteWidth = RES_TILE_UINTS * 4u; sbd.Usage = D3D11_USAGE_STAGING; sbd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	ID3D11Device_CreateBuffer(r->dev, &sbd, NULL, &r->stg_tile);
	return r;
}

void plat_gpu_res_destroy(PlatGpuRes *r) {
	if (!r) return;
	for (uint32_t i = 0; i < r->nbufs; i++) {
		if (r->pool[i].srv) ID3D11ShaderResourceView_Release(r->pool[i].srv);
		if (r->pool[i].buf) ID3D11Buffer_Release(r->pool[i].buf);
	}
	if (r->entries_srv) ID3D11ShaderResourceView_Release(r->entries_srv);
	if (r->entries_buf) ID3D11Buffer_Release(r->entries_buf);
	if (r->ranges_srv) ID3D11ShaderResourceView_Release(r->ranges_srv);
	if (r->ranges_buf) ID3D11Buffer_Release(r->ranges_buf);
	if (r->tlist_srv) ID3D11ShaderResourceView_Release(r->tlist_srv);
	if (r->tlist_buf) ID3D11Buffer_Release(r->tlist_buf);
	if (r->luts1d_srv) ID3D11ShaderResourceView_Release(r->luts1d_srv);
	if (r->luts1d_buf) ID3D11Buffer_Release(r->luts1d_buf);
	if (r->luts3d_srv) ID3D11ShaderResourceView_Release(r->luts3d_srv);
	if (r->luts3d_buf) ID3D11Buffer_Release(r->luts3d_buf);
	if (r->out_srv) ID3D11ShaderResourceView_Release(r->out_srv);
	if (r->out_uav) ID3D11UnorderedAccessView_Release(r->out_uav);
	if (r->out_buf) ID3D11Buffer_Release(r->out_buf);
	if (r->stg_tile) ID3D11Buffer_Release(r->stg_tile);
	if (r->view_uav) ID3D11UnorderedAccessView_Release(r->view_uav);
	if (r->view_tex) ID3D11Texture2D_Release(r->view_tex);
	if (r->cb_comp) ID3D11Buffer_Release(r->cb_comp);
	if (r->cb_view) ID3D11Buffer_Release(r->cb_view);
	if (r->cs_comp) ID3D11ComputeShader_Release(r->cs_comp);
	if (r->cs_view) ID3D11ComputeShader_Release(r->cs_view);
	pc_free(r);
}

bool plat_gpu_res_alloc_slot(PlatGpuRes *r, uint32_t *out_buf, uint32_t *out_slot) {
	if (!r) return false;
	for (uint32_t b = 0; b < r->nbufs; b++) {
		if (r->pool[b].count < RES_TPB) {
			for (uint32_t s = 0; s < RES_TPB; s++) {
				if (!r->pool[b].used[s]) {
					r->pool[b].used[s] = 1;
					r->pool[b].count++;
					*out_buf = b; *out_slot = s;
					return true;
				}
			}
		}
	}
	if (r->nbufs >= RES_MAX_BUFS) return false;
	uint32_t b = r->nbufs;
	r->pool[b].buf = res_sbuf(r->dev, 4, RES_TPB * RES_TILE_UINTS, false, &r->pool[b].srv, NULL);
	if (!r->pool[b].buf) return false;
	r->nbufs++;
	r->pool[b].used[0] = 1;
	r->pool[b].count = 1;
	*out_buf = b; *out_slot = 0;
	return true;
}

void plat_gpu_res_free_slot(PlatGpuRes *r, uint32_t buf, uint32_t slot) {
	if (!r || buf >= r->nbufs || slot >= RES_TPB || !r->pool[buf].used[slot]) return;
	r->pool[buf].used[slot] = 0;
	r->pool[buf].count--;
}

void plat_gpu_res_upload_tile(PlatGpuRes *r, uint32_t buf, uint32_t slot, const uint8_t *rgba8_256x256) {
	if (!r || buf >= r->nbufs || slot >= RES_TPB || !rgba8_256x256) return;
	uint32_t off = slot * RES_TILE_UINTS * 4u;
	D3D11_BOX box = { off, 0, 0, off + RES_TILE_UINTS * 4u, 1, 1 };
	ID3D11DeviceContext_UpdateSubresource(r->ctx, (ID3D11Resource *)r->pool[buf].buf, 0, &box, rgba8_256x256, 0, 0);
}

bool plat_gpu_res_upload_lut1d(PlatGpuRes *r, uint32_t lut_idx, const uint8_t *rgb256_x3) {
	if (!r || lut_idx >= RES_MAX_LUTS || !rgb256_x3) return false;
	uint32_t tmp[256];
	for (int i = 0; i < 256; i++)
		tmp[i] = (uint32_t)rgb256_x3[i * 3] | ((uint32_t)rgb256_x3[i * 3 + 1] << 8) | ((uint32_t)rgb256_x3[i * 3 + 2] << 16) | 0xFF000000u;
	uint32_t off = lut_idx * 256u * 4u;
	D3D11_BOX box = { off, 0, 0, off + 256u * 4u, 1, 1 };
	ID3D11DeviceContext_UpdateSubresource(r->ctx, (ID3D11Resource *)r->luts1d_buf, 0, &box, tmp, 0, 0);
	return true;
}

bool plat_gpu_res_upload_lut3d(PlatGpuRes *r, uint32_t lut_idx, const uint8_t *rgb17_cube_x4) {
	if (!r || lut_idx >= RES_MAX_LUTS || !rgb17_cube_x4) return false;
	uint32_t n = RES_LUT3D_SZ * RES_LUT3D_SZ * RES_LUT3D_SZ;
	uint32_t off = lut_idx * n * 4u;
	D3D11_BOX box = { off, 0, 0, off + n * 4u, 1, 1 };
	ID3D11DeviceContext_UpdateSubresource(r->ctx, (ID3D11Resource *)r->luts3d_buf, 0, &box, rgb17_cube_x4, 0, 0);
	return true;
}

bool plat_gpu_res_ensure_target(PlatGpuRes *r, int doc_w, int doc_h) {
	if (!r || doc_w <= 0 || doc_h <= 0) return false;
	uint32_t tw = (uint32_t)((doc_w + 255) / 256), th = (uint32_t)((doc_h + 255) / 256);
	uint32_t nt = tw * th;
	if (nt <= r->out_tiles_cap && r->out_buf) return true;
	if (r->out_srv) ID3D11ShaderResourceView_Release(r->out_srv);
	if (r->out_uav) ID3D11UnorderedAccessView_Release(r->out_uav);
	if (r->out_buf) ID3D11Buffer_Release(r->out_buf);
	r->out_srv = NULL; r->out_uav = NULL; r->out_buf = NULL;
	r->out_buf = res_sbuf(r->dev, 4, nt * RES_TILE_UINTS, true, &r->out_srv, &r->out_uav);
	if (!r->out_buf) { r->out_tiles_cap = 0; return false; }
	r->out_tiles_cap = nt;
	return true;
}

static bool ensure_dyn_sbuf(PlatGpuRes *r, ID3D11Buffer **buf, ID3D11ShaderResourceView **srv,
                            uint32_t *cap, uint32_t stride, uint32_t need, const void *data) {
	if (need == 0) return true;
	if (need > *cap || !*buf) {
		if (*srv) ID3D11ShaderResourceView_Release(*srv);
		if (*buf) ID3D11Buffer_Release(*buf);
		*srv = NULL; *buf = NULL;
		uint32_t nc = need < 256 ? 256 : need * 2;
		*buf = res_sbuf(r->dev, stride, nc, false, srv, NULL);
		if (!*buf) { *cap = 0; return false; }
		*cap = nc;
	}
	D3D11_BOX box = { 0, 0, 0, need * stride, 1, 1 };
	ID3D11DeviceContext_UpdateSubresource(r->ctx, (ID3D11Resource *)*buf, 0, &box, data, 0, 0);
	return true;
}

bool plat_gpu_res_compose(PlatGpuRes *r, int doc_w, int doc_h,
                          const GpuResEntry *entries, int nentries,
                          const GpuResRange *ranges, int nranges,
                          const uint32_t *tlist, int ntlist) {
	if (!r || ntlist <= 0 || !plat_gpu_res_ensure_target(r, doc_w, doc_h)) return false;
	if (!ensure_dyn_sbuf(r, &r->entries_buf, &r->entries_srv, &r->entries_cap, sizeof(GpuResEntry), (uint32_t)nentries, entries)) return false;
	if (!ensure_dyn_sbuf(r, &r->ranges_buf, &r->ranges_srv, &r->ranges_cap, sizeof(GpuResRange), (uint32_t)nranges, ranges)) return false;
	if (!ensure_dyn_sbuf(r, &r->tlist_buf, &r->tlist_srv, &r->tlist_cap, sizeof(uint32_t), (uint32_t)ntlist, tlist)) return false;

	D3D11_MAPPED_SUBRESOURCE m;
	if (SUCCEEDED(ID3D11DeviceContext_Map(r->ctx, (ID3D11Resource *)r->cb_comp, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
		uint32_t *p = (uint32_t *)m.pData;
		p[0] = (uint32_t)((doc_w + 255) / 256); p[1] = (uint32_t)doc_w; p[2] = (uint32_t)doc_h; p[3] = (uint32_t)ntlist;
		ID3D11DeviceContext_Unmap(r->ctx, (ID3D11Resource *)r->cb_comp, 0);
	}
	ID3D11ShaderResourceView *srvs[21] = { 0 };
	for (uint32_t b = 0; b < r->nbufs && b < RES_MAX_BUFS; b++) srvs[b] = r->pool[b].srv;
	srvs[16] = r->entries_srv; srvs[17] = r->ranges_srv; srvs[18] = r->tlist_srv;
	srvs[19] = r->luts1d_srv; srvs[20] = r->luts3d_srv;
	ID3D11DeviceContext_CSSetShader(r->ctx, r->cs_comp, NULL, 0);
	ID3D11DeviceContext_CSSetConstantBuffers(r->ctx, 0, 1, &r->cb_comp);
	ID3D11DeviceContext_CSSetShaderResources(r->ctx, 0, 21, srvs);
	ID3D11DeviceContext_CSSetUnorderedAccessViews(r->ctx, 0, 1, &r->out_uav, NULL);
	ID3D11DeviceContext_Dispatch(r->ctx, 16, 16, (UINT)ntlist);

	ID3D11UnorderedAccessView *nu = NULL;
	ID3D11ShaderResourceView *ns[21] = { 0 };
	ID3D11DeviceContext_CSSetUnorderedAccessViews(r->ctx, 0, 1, &nu, NULL);
	ID3D11DeviceContext_CSSetShaderResources(r->ctx, 0, 21, ns);
	return true;
}

bool plat_gpu_res_read_tile(PlatGpuRes *r, uint32_t tile_idx, uint8_t *out_rgba8_256x256) {
	if (!r || !r->out_buf || !r->stg_tile || tile_idx >= r->out_tiles_cap || !out_rgba8_256x256) return false;
	uint32_t off = tile_idx * RES_TILE_UINTS * 4u;
	D3D11_BOX box = { off, 0, 0, off + RES_TILE_UINTS * 4u, 1, 1 };
	ID3D11DeviceContext_CopySubresourceRegion(r->ctx, (ID3D11Resource *)r->stg_tile, 0, 0, 0, 0, (ID3D11Resource *)r->out_buf, 0, &box);
	D3D11_MAPPED_SUBRESOURCE m;
	if (FAILED(ID3D11DeviceContext_Map(r->ctx, (ID3D11Resource *)r->stg_tile, 0, D3D11_MAP_READ, 0, &m))) return false;
	memcpy(out_rgba8_256x256, m.pData, RES_TILE_UINTS * 4u);
	ID3D11DeviceContext_Unmap(r->ctx, (ID3D11Resource *)r->stg_tile, 0);
	return true;
}

bool plat_gpu_res_present_view(PlatGpuRes *r, PlatGpu *g, const PlatGpuViewParams *vp) {
	(void)g;
	if (!r || !r->out_srv || !vp || vp->dst_w <= 0 || vp->dst_h <= 0) return false;
	if (vp->dst_w != r->view_w || vp->dst_h != r->view_h || !r->view_tex) {
		if (r->view_uav) ID3D11UnorderedAccessView_Release(r->view_uav);
		if (r->view_tex) ID3D11Texture2D_Release(r->view_tex);
		r->view_uav = NULL; r->view_tex = NULL;
		D3D11_TEXTURE2D_DESC td = { 0 };
		td.Width = (UINT)vp->dst_w; td.Height = (UINT)vp->dst_h; td.MipLevels = 1; td.ArraySize = 1;
		td.Format = DXGI_FORMAT_R8G8B8A8_UNORM; td.SampleDesc.Count = 1;
		td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
		if (FAILED(ID3D11Device_CreateTexture2D(r->dev, &td, NULL, &r->view_tex))) return false;
		if (FAILED(ID3D11Device_CreateUnorderedAccessView(r->dev, (ID3D11Resource *)r->view_tex, NULL, &r->view_uav))) return false;
		r->view_w = vp->dst_w; r->view_h = vp->dst_h;
	}
	D3D11_MAPPED_SUBRESOURCE m;
	if (SUCCEEDED(ID3D11DeviceContext_Map(r->ctx, (ID3D11Resource *)r->cb_view, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
		struct {
			uint32_t dw, dh, doc_w, doc_h;
			float px, py, iz; uint32_t tx;
			float bg[4]; uint32_t chk, p0, p1, p2;
		} *cb = m.pData;
		cb->dw = (uint32_t)vp->dst_w; cb->dh = (uint32_t)vp->dst_h;
		cb->doc_w = (uint32_t)vp->doc_w; cb->doc_h = (uint32_t)vp->doc_h;
		cb->px = (float)vp->pan_x; cb->py = (float)vp->pan_y; cb->iz = (float)vp->inv_zoom;
		cb->tx = (uint32_t)((vp->doc_w + 255) / 256);
		cb->bg[0] = ((vp->bg_argb >> 16) & 255) / 255.0f;
		cb->bg[1] = ((vp->bg_argb >> 8) & 255) / 255.0f;
		cb->bg[2] = (vp->bg_argb & 255) / 255.0f;
		cb->bg[3] = 1.0f;
		cb->chk = (uint32_t)(vp->checker_sz > 0 ? vp->checker_sz : 8);
		ID3D11DeviceContext_Unmap(r->ctx, (ID3D11Resource *)r->cb_view, 0);
	}
	ID3D11DeviceContext_CSSetShader(r->ctx, r->cs_view, NULL, 0);
	ID3D11DeviceContext_CSSetConstantBuffers(r->ctx, 0, 1, &r->cb_view);
	ID3D11DeviceContext_CSSetShaderResources(r->ctx, 0, 1, &r->out_srv);
	ID3D11DeviceContext_CSSetUnorderedAccessViews(r->ctx, 0, 1, &r->view_uav, NULL);
	ID3D11DeviceContext_Dispatch(r->ctx, (UINT)((vp->dst_w + 15) / 16), (UINT)((vp->dst_h + 15) / 16), 1);
	ID3D11UnorderedAccessView *nu = NULL; ID3D11ShaderResourceView *ns = NULL;
	ID3D11DeviceContext_CSSetUnorderedAccessViews(r->ctx, 0, 1, &nu, NULL);
	ID3D11DeviceContext_CSSetShaderResources(r->ctx, 0, 1, &ns);
	return true;
}

bool plat_gpu_res_drag_view(PlatGpuRes *r, PlatGpu *g, const PlatGpuViewParams *vp,
                            uint32_t mov_buf, uint32_t mov_slot, const float inv_mat[6], float opacity) {
	(void)mov_buf; (void)mov_slot; (void)inv_mat; (void)opacity;
	return plat_gpu_res_present_view(r, g, vp);
}
