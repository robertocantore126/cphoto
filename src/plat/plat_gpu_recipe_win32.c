/* Multiresolution D3D11 GPU compute evaluator for LayerRecipe chains.
 * Operates on float4 view-space grids (with halo for blur or back-projected grid for transform)
 * and copies the final packed 256x256 RGBA8 view tile straight into PlatGpuRes's pool VRAM
 * with zero CPU readback. */
#define PC_MEM_TAG MEM_MISC
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include "plat.h"
#include "base.h"
#include "trace/trace.h"
#include "plat_gpu_res_hlsl.h"
#include "plat_gpu_recipe_fx_hlsl.h"
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <math.h>
#include <string.h>

#define REC_NBUFS 5 /* 0..3 stack buffers, 4 = scratch for separable blur */
#define REC_MAX_R 128 /* a blur reaches this many samples to one side, at most */
#define REC_MAX_TAPS (2 * REC_MAX_R + 1)
#define REC_TILE_UINTS (256u * 256u)

extern void plat_gpu_res_recipe_handles(PlatGpuRes *r, void **dev, void **ctx,
                                        void **luts1d_srv, void **luts3d_srv, PlatGpu **gpu);
extern void *plat_gpu_res_pool_buf(PlatGpuRes *r, uint32_t buf);

static const char *HLSL_REC_UNPACK =
"cbuffer P : register(b0) { uint w, h, p0, p1; };\n"
"StructuredBuffer<uint> src : register(t0);\n"
"RWStructuredBuffer<float4> dst : register(u0);\n"
"[numthreads(16, 16, 1)]\n"
"void main(uint3 id : SV_DispatchThreadID) {\n"
"    if (id.x >= w || id.y >= h) return;\n"
"    uint v = src[id.y * w + id.x];\n"
"    dst[id.y * w + id.x] = float4(v & 255u, (v >> 8) & 255u, (v >> 16) & 255u, v >> 24) / 255.0;\n"
"}\n";

static const char *HLSL_REC_PACK =
"cbuffer P : register(b0) { uint w, h, cx, cy; uint d, e0, e1, e2; };\n" /* d: side of the blocks the samples lie in */
"StructuredBuffer<float4> src : register(t0);\n"
"RWStructuredBuffer<uint> dst : register(u0);\n"
"[numthreads(16, 16, 1)]\n"
"void main(uint3 id : SV_DispatchThreadID) {\n"
"    if (id.x >= 256u || id.y >= 256u) return;\n"
"    uint sx = min(cx + id.x, w - 1u), sy = min(cy + id.y, h - 1u);\n"
"    float4 c = src[sy * w + sx];\n"
"    uint4 q = uint4(clamp(c * 255.0 + 0.5, 0.0, 255.0));\n"
"    dst[((id.y / d) * (256u / d) + id.x / d) * d * d + (id.y % d) * d + id.x % d] = q.r | (q.g << 8) | (q.b << 16) | (q.a << 24);\n"
"}\n";

static const char *HLSL_REC_POINT_HEAD =
"cbuffer P : register(b0) {\n"
"    uint w, h, kind, lut_idx;\n"
"    int ox, oy, ax0, ay0;\n"
"    int ax1, ay1, blend, flags;\n"
"    float step_f, opacity, p0, p1;\n"
"    float4 col;\n"
"};\n"
"StructuredBuffer<uint> luts1d : register(t0);\n"
"StructuredBuffer<uint> luts3d : register(t1);\n"
"RWStructuredBuffer<float4> buf : register(u0);\n"
"float4 unpack_rgba(uint v) { return float4(v & 255u, (v >> 8) & 255u, (v >> 16) & 255u, v >> 24) / 255.0; }\n";

static const char *HLSL_REC_POINT_MAIN =
"float3 sample_lut1d(uint idx, float3 c) {\n"
"    uint base = idx * 256u;\n"
"    uint3 i = uint3(clamp(c * 255.0 + 0.5, 0.0, 255.0));\n"
"    return float3(float(luts1d[base + i.r] & 255u), float((luts1d[base + i.g] >> 8) & 255u),\n"
"                  float((luts1d[base + i.b] >> 16) & 255u)) / 255.0;\n"
"}\n"
"float3 sample_lut3d(uint idx, float3 c) {\n"
"    uint N = 33u; uint base = idx * (33u * 33u * 33u);\n"
"    float3 p = clamp(c, 0.0, 1.0) * 32.0;\n"
"    uint3 i0 = min(uint3(p), uint3(31u, 31u, 31u)); float3 f = p - float3(i0);\n"
"    float3 c000 = unpack_rgba(luts3d[base + (i0.b * N + i0.g) * N + i0.r]).rgb;\n"
"    float3 c100 = unpack_rgba(luts3d[base + (i0.b * N + i0.g) * N + i0.r + 1u]).rgb;\n"
"    float3 c010 = unpack_rgba(luts3d[base + (i0.b * N + i0.g + 1u) * N + i0.r]).rgb;\n"
"    float3 c110 = unpack_rgba(luts3d[base + (i0.b * N + i0.g + 1u) * N + i0.r + 1u]).rgb;\n"
"    float3 c001 = unpack_rgba(luts3d[base + ((i0.b + 1u) * N + i0.g) * N + i0.r]).rgb;\n"
"    float3 c101 = unpack_rgba(luts3d[base + ((i0.b + 1u) * N + i0.g) * N + i0.r + 1u]).rgb;\n"
"    float3 c011 = unpack_rgba(luts3d[base + ((i0.b + 1u) * N + i0.g + 1u) * N + i0.r]).rgb;\n"
"    float3 c111 = unpack_rgba(luts3d[base + ((i0.b + 1u) * N + i0.g + 1u) * N + i0.r + 1u]).rgb;\n"
"    float3 c00 = lerp(c000, c100, f.r), c10 = lerp(c010, c110, f.r);\n"
"    float3 c01 = lerp(c001, c101, f.r), c11 = lerp(c011, c111, f.r);\n"
"    return lerp(lerp(c00, c10, f.g), lerp(c01, c11, f.g), f.b);\n"
"}\n"
"[numthreads(16, 16, 1)]\n"
"void main(uint3 id : SV_DispatchThreadID) {\n"
"    if (id.x >= w || id.y >= h) return;\n"
"    int lx = ox + int(float(id.x) * step_f);\n"
"    int ly = oy + int(float(id.y) * step_f);\n"
"    if (lx < ax0 || lx >= ax1 || ly < ay0 || ly >= ay1) return;\n"
"    uint idx = id.y * w + id.x;\n"
"    float4 d = buf[idx];\n"
"    if (kind == 0u) {\n"
"        if (d.a > 0.0) d.rgb = 1.0 - d.rgb;\n"
"    } else if (kind == 1u) {\n"
"        if (d.a > 0.0) d.rgb = sample_lut1d(lut_idx, d.rgb);\n"
"    } else if (kind == 2u) {\n"
"        if (d.a > 0.0) d.rgb = sample_lut3d(lut_idx, d.rgb);\n"
"    } else if (kind == 3u) {\n"
"        if (d.a > 0.0) { float y = 0.299 * d.r + 0.587 * d.g + 0.114 * d.b; d.rgb = (y >= p0) ? 1.0 : 0.0; }\n"
"    } else if (kind == 4u) {\n"
"        float as_eff = col.a * opacity;\n"
"        if (as_eff > 0.0) {\n"
"            bool pa = (flags & 1) != 0;\n"
"            if (pa) {\n"
"                if (d.a > 0.0) {\n"
"                    float3 b = (blend > 2) ? blend_rgb3(uint(blend), d.rgb, col.rgb) : col.rgb;\n"
"                    d.rgb = lerp(d.rgb, b, as_eff);\n"
"                }\n"
"            } else {\n"
"                float ab = d.a;\n"
"                float3 b = (blend > 2 && ab > 0.0) ? blend_rgb3(uint(blend), d.rgb, col.rgb) : col.rgb;\n"
"                float ao = as_eff + ab * (1.0 - as_eff);\n"
"                if (ao <= 0.0) d = float4(0, 0, 0, 0);\n"
"                else if (ab <= 0.0) d = float4(col.rgb, ao);\n"
"                else d = float4(((1.0 - as_eff) * ab * d.rgb + (1.0 - ab) * as_eff * col.rgb + as_eff * ab * b) / ao, ao);\n"
"            }\n"
"        }\n"
"    }\n"
"    buf[idx] = d;\n"
"}\n";

static const char *HLSL_REC_BLUR =
"cbuffer P : register(b0) { uint w, h, rad, horiz; int lx0, ly0, lx1, ly1; };\n"
"StructuredBuffer<float4> src : register(t0);\n"
"StructuredBuffer<float> kern : register(t1);\n"
"RWStructuredBuffer<float4> dst : register(u0);\n"
"[numthreads(16, 16, 1)]\n"
"void main(uint3 id : SV_DispatchThreadID) {\n"
"    if (id.x >= w || id.y >= h) return;\n"
"    int r = int(rad);\n"
"    float3 acc = float3(0, 0, 0);\n"
"    if (horiz != 0u) {\n"
"        uint row = id.y * w;\n"
"        for (int i = -r; i <= r; i++) {\n"
"            int xx = clamp(int(id.x) + i, lx0, lx1);\n"
"            acc += src[row + uint(xx)].rgb * kern[uint(i + r)];\n"
"        }\n"
"    } else {\n"
"        for (int i = -r; i <= r; i++) {\n"
"            int yy = clamp(int(id.y) + i, ly0, ly1);\n"
"            acc += src[uint(yy) * w + id.x].rgb * kern[uint(i + r)];\n"
"        }\n"
"    }\n"
"    dst[id.y * w + id.x] = float4(acc, src[id.y * w + id.x].a);\n"
"}\n";

static const char *HLSL_REC_XFORM =
"cbuffer P : register(b0) {\n"
"    uint sw, sh, dw, dh;\n"
"    float src_ox, src_oy, src_step, dst_step;\n"
"    float dst_ox, dst_oy, front, interp_f;\n"
"    float sx0, sy0, sx1, sy1;\n"
"    float m0, m1, m2, m3;\n"
"    float m4, m5, m6, m7;\n"
"    float m8, p0, p1, p2;\n"
"};\n"
"StructuredBuffer<float4> src : register(t0);\n"
"RWStructuredBuffer<float4> dst : register(u0);\n"
"[numthreads(16, 16, 1)]\n"
"void main(uint3 id : SV_DispatchThreadID) {\n"
"    if (id.x >= dw || id.y >= dh) return;\n"
"    float dx = dst_ox + float(id.x) * dst_step + 0.5;\n"
"    float dy = dst_oy + float(id.y) * dst_step + 0.5;\n"
"    float hw = m6 * dx + m7 * dy + m8;\n"
"    if (front * hw <= 1e-9) { dst[id.y * dw + id.x] = float4(0, 0, 0, 0); return; }\n"
"    float u = (m0 * dx + m1 * dy + m2) / hw;\n"
"    float v = (m3 * dx + m4 * dy + m5) / hw;\n"
"    if (u < sx0 || u >= sx1 || v < sy0 || v >= sy1) { dst[id.y * dw + id.x] = float4(0, 0, 0, 0); return; }\n"
"    float fx = (u - 0.5 - src_ox) / src_step;\n"
"    float fy = (v - 0.5 - src_oy) / src_step;\n"
"    if (interp_f < 0.5) {\n"
"        int ix = int(floor(fx + 0.5)), iy = int(floor(fy + 0.5));\n"
"        dst[id.y * dw + id.x] = (ix >= 0 && iy >= 0 && ix < int(sw) && iy < int(sh)) ? src[uint(iy) * sw + uint(ix)] : float4(0, 0, 0, 0);\n"
"        return;\n"
"    }\n"
"    int x0 = int(floor(fx)), y0 = int(floor(fy));\n"
"    float ax = fx - float(x0), ay = fy - float(y0), omx = 1.0 - ax, omy = 1.0 - ay;\n"
"    float4 acc = float4(0, 0, 0, 0);\n"
"    [unroll] for (int j = 0; j < 2; j++) {\n"
"        int yy = y0 + j; if (yy < 0 || yy >= int(sh)) continue; float wy = (j == 0) ? omy : ay;\n"
"        [unroll] for (int i = 0; i < 2; i++) {\n"
"            int xx = x0 + i; if (xx < 0 || xx >= int(sw)) continue;\n"
"            float4 c = src[uint(yy) * sw + uint(xx)];\n"
"            float wgt = ((i == 0) ? omx : ax) * wy * c.a;\n"
"            acc.rgb += c.rgb * wgt; acc.a += wgt;\n"
"        }\n"
"    }\n"
"    dst[id.y * dw + id.x] = (acc.a <= 1e-6) ? float4(0, 0, 0, 0) : float4(acc.rgb / acc.a, acc.a);\n"
"}\n";

typedef struct {
	ID3D11Buffer *buf;
	ID3D11ShaderResourceView *srv;
	ID3D11UnorderedAccessView *uav;
	uint32_t cap;
} RecBuf;

struct PlatGpuRecipe {
	PlatGpuRes *res;
	PlatGpu *gpu;
	ID3D11Device *dev;
	ID3D11DeviceContext *ctx;
	ID3D11ShaderResourceView *luts1d_srv;
	ID3D11ShaderResourceView *luts3d_srv;
	ID3D11ComputeShader *cs_unpack, *cs_pack, *cs_point, *cs_blur, *cs_xform, *cs_motion, *cs_unsharp, *cs_surface, *cs_radial, *cs_distort, *cs_liquify, *cs_camraw;
	ID3D11Buffer *cb;
	ID3D11Buffer *up_buf, *kern_buf, *out_tile_buf;
	ID3D11ShaderResourceView *up_srv, *kern_srv;
	ID3D11UnorderedAccessView *out_tile_uav;
	uint32_t up_cap;
	RecBuf bufs[REC_NBUFS];
};

static ID3D11ComputeShader *compile_cs(ID3D11Device *dev, const char *src, size_t len) {
	void *bc = NULL; size_t blen = 0;
	if (!plat_gpu_dxbc_load(src, len, "main", "cs_5_0", &bc, &blen)) {
		ID3DBlob *blob = NULL, *err = NULL;
		HRESULT hr = D3DCompile(src, len, NULL, NULL, NULL, "main", "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &blob, &err);
		if (err) ID3D10Blob_Release(err);
		if (FAILED(hr) || !blob) return NULL;
		blen = ID3D10Blob_GetBufferSize(blob);
		bc = pc_alloc(blen, MEM_MISC);
		memcpy(bc, ID3D10Blob_GetBufferPointer(blob), blen);
		ID3D10Blob_Release(blob);
		plat_gpu_dxbc_save(src, len, "main", "cs_5_0", bc, blen);
	}
	ID3D11ComputeShader *cs = NULL;
	ID3D11Device_CreateComputeShader(dev, bc, blen, NULL, &cs);
	pc_free(bc);
	return cs;
}

static bool ensure_f4_buf(PlatGpuRecipe *gr, RecBuf *rb, uint32_t need) {
	if (rb->cap >= need && rb->buf) return true;
	if (rb->uav) { ID3D11UnorderedAccessView_Release(rb->uav); rb->uav = NULL; }
	if (rb->srv) { ID3D11ShaderResourceView_Release(rb->srv); rb->srv = NULL; }
	if (rb->buf) { ID3D11Buffer_Release(rb->buf); rb->buf = NULL; }
	rb->cap = 0;
	uint32_t cap = need < 65536u ? 65536u : need;
	D3D11_BUFFER_DESC bd = { cap * 16u, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS,
	                         0, D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, 16u };
	if (FAILED(ID3D11Device_CreateBuffer(gr->dev, &bd, NULL, &rb->buf))) return false;
	D3D11_SHADER_RESOURCE_VIEW_DESC sd = { DXGI_FORMAT_UNKNOWN, D3D11_SRV_DIMENSION_BUFFER, { .Buffer = { 0, cap } } };
	D3D11_UNORDERED_ACCESS_VIEW_DESC ud = { DXGI_FORMAT_UNKNOWN, D3D11_UAV_DIMENSION_BUFFER, { .Buffer = { 0, cap, 0 } } };
	if (FAILED(ID3D11Device_CreateShaderResourceView(gr->dev, (ID3D11Resource *)rb->buf, &sd, &rb->srv)) ||
	    FAILED(ID3D11Device_CreateUnorderedAccessView(gr->dev, (ID3D11Resource *)rb->buf, &ud, &rb->uav))) return false;
	rb->cap = cap;
	return true;
}

static bool ensure_u32_upload(PlatGpuRecipe *gr, uint32_t need) {
	if (gr->up_cap >= need && gr->up_buf) return true;
	if (gr->up_srv) { ID3D11ShaderResourceView_Release(gr->up_srv); gr->up_srv = NULL; }
	if (gr->up_buf) { ID3D11Buffer_Release(gr->up_buf); gr->up_buf = NULL; }
	gr->up_cap = 0;
	uint32_t cap = need < 65536u ? 65536u : need;
	D3D11_BUFFER_DESC bd = { cap * 4u, D3D11_USAGE_DYNAMIC, D3D11_BIND_SHADER_RESOURCE,
	                         D3D11_CPU_ACCESS_WRITE, D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, 4u };
	if (FAILED(ID3D11Device_CreateBuffer(gr->dev, &bd, NULL, &gr->up_buf))) return false;
	D3D11_SHADER_RESOURCE_VIEW_DESC sd = { DXGI_FORMAT_UNKNOWN, D3D11_SRV_DIMENSION_BUFFER, { .Buffer = { 0, cap } } };
	if (FAILED(ID3D11Device_CreateShaderResourceView(gr->dev, (ID3D11Resource *)gr->up_buf, &sd, &gr->up_srv))) return false;
	gr->up_cap = cap;
	return true;
}

static bool put(PlatGpuRecipe *gr, ID3D11Buffer *b, const void *data, size_t n) {
	D3D11_MAPPED_SUBRESOURCE m;
	if (FAILED(ID3D11DeviceContext_Map(gr->ctx, (ID3D11Resource *)b, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return false;
	memcpy(m.pData, data, n);
	ID3D11DeviceContext_Unmap(gr->ctx, (ID3D11Resource *)b, 0);
	return true;
}

static void unbind_cs(ID3D11DeviceContext *ctx) {
	ID3D11UnorderedAccessView *nu = NULL;
	ID3D11ShaderResourceView *ns[2] = { NULL, NULL };
	ID3D11DeviceContext_CSSetUnorderedAccessViews(ctx, 0, 1, &nu, NULL);
	ID3D11DeviceContext_CSSetShaderResources(ctx, 0, 2, ns);
}

PlatGpuRecipe *plat_gpu_recipe_create(PlatGpuRes *res) {
	if (!res) return NULL;
	PlatGpuRecipe *gr = (PlatGpuRecipe *)pc_calloc(1, sizeof *gr, MEM_MISC);
	gr->res = res;
	void *dev = NULL, *ctx = NULL, *l1 = NULL, *l3 = NULL;
	plat_gpu_res_recipe_handles(res, &dev, &ctx, &l1, &l3, &gr->gpu);
	gr->dev = (ID3D11Device *)dev; gr->ctx = (ID3D11DeviceContext *)ctx;
	gr->luts1d_srv = (ID3D11ShaderResourceView *)l1; gr->luts3d_srv = (ID3D11ShaderResourceView *)l3;
	if (!gr->dev || !gr->ctx) { pc_free(gr); return NULL; }
	size_t l_head = strlen(HLSL_REC_POINT_HEAD), l_blend = strlen(HLSL_RES_BLEND), l_main = strlen(HLSL_REC_POINT_MAIN);
	char *pt_src = (char *)pc_alloc(l_head + l_blend + l_main + 1, MEM_SCRATCH);
	memcpy(pt_src, HLSL_REC_POINT_HEAD, l_head);
	memcpy(pt_src + l_head, HLSL_RES_BLEND, l_blend);
	memcpy(pt_src + l_head + l_blend, HLSL_REC_POINT_MAIN, l_main + 1);
	plat_gpu_lock(gr->gpu);
	gr->cs_unpack = compile_cs(gr->dev, HLSL_REC_UNPACK, strlen(HLSL_REC_UNPACK));
	gr->cs_pack   = compile_cs(gr->dev, HLSL_REC_PACK, strlen(HLSL_REC_PACK));
	gr->cs_point  = compile_cs(gr->dev, pt_src, l_head + l_blend + l_main);
	gr->cs_blur   = compile_cs(gr->dev, HLSL_REC_BLUR, strlen(HLSL_REC_BLUR));
	gr->cs_xform  = compile_cs(gr->dev, HLSL_REC_XFORM, strlen(HLSL_REC_XFORM));
	gr->cs_motion = compile_cs(gr->dev, HLSL_REC_MOTION_BLUR, strlen(HLSL_REC_MOTION_BLUR));
	gr->cs_unsharp = compile_cs(gr->dev, HLSL_REC_UNSHARP, strlen(HLSL_REC_UNSHARP));
	gr->cs_surface = compile_cs(gr->dev, HLSL_REC_SURFACE_BLUR, strlen(HLSL_REC_SURFACE_BLUR));
	gr->cs_radial  = compile_cs(gr->dev, HLSL_REC_RADIAL_BLUR, strlen(HLSL_REC_RADIAL_BLUR));
	gr->cs_distort = compile_cs(gr->dev, HLSL_REC_DISTORT, strlen(HLSL_REC_DISTORT));
	gr->cs_liquify = compile_cs(gr->dev, HLSL_REC_LIQUIFY, strlen(HLSL_REC_LIQUIFY));
	gr->cs_camraw  = compile_cs(gr->dev, HLSL_REC_CAMERA_RAW, strlen(HLSL_REC_CAMERA_RAW));
	D3D11_BUFFER_DESC cbd = { 128u, D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0 };
	ID3D11Device_CreateBuffer(gr->dev, &cbd, NULL, &gr->cb);
	D3D11_BUFFER_DESC kbd = { REC_MAX_TAPS * 4u, D3D11_USAGE_DYNAMIC, D3D11_BIND_SHADER_RESOURCE,
	                          D3D11_CPU_ACCESS_WRITE, D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, 4u };
	if (SUCCEEDED(ID3D11Device_CreateBuffer(gr->dev, &kbd, NULL, &gr->kern_buf))) {
		D3D11_SHADER_RESOURCE_VIEW_DESC sd = { DXGI_FORMAT_UNKNOWN, D3D11_SRV_DIMENSION_BUFFER, { .Buffer = { 0, REC_MAX_TAPS } } };
		ID3D11Device_CreateShaderResourceView(gr->dev, (ID3D11Resource *)gr->kern_buf, &sd, &gr->kern_srv);
	}
	D3D11_BUFFER_DESC obd = { REC_TILE_UINTS * 4u, D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS,
	                          0, D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, 4u };
	if (SUCCEEDED(ID3D11Device_CreateBuffer(gr->dev, &obd, NULL, &gr->out_tile_buf))) {
		D3D11_UNORDERED_ACCESS_VIEW_DESC ud = { DXGI_FORMAT_UNKNOWN, D3D11_UAV_DIMENSION_BUFFER, { .Buffer = { 0, REC_TILE_UINTS, 0 } } };
		ID3D11Device_CreateUnorderedAccessView(gr->dev, (ID3D11Resource *)gr->out_tile_buf, &ud, &gr->out_tile_uav);
	}
	plat_gpu_unlock(gr->gpu);
	pc_free(pt_src);
	if (!gr->cs_unpack || !gr->cs_pack || !gr->cs_point || !gr->cs_blur || !gr->cs_xform ||
	    !gr->cb || !gr->kern_srv || !gr->out_tile_uav) {
		plat_gpu_recipe_destroy(gr); return NULL;
	}
	if (!gr->cs_motion || !gr->cs_unsharp || !gr->cs_surface || !gr->cs_radial || !gr->cs_distort || !gr->cs_liquify || !gr->cs_camraw)
		PC_LOG(PC_LOG_GPU, "recipe fx shader compile missing: m=%d u=%d s=%d r=%d d=%d l=%d c=%d",
		       !!gr->cs_motion, !!gr->cs_unsharp, !!gr->cs_surface, !!gr->cs_radial, !!gr->cs_distort, !!gr->cs_liquify, !!gr->cs_camraw);
	return gr;
}

void plat_gpu_recipe_destroy(PlatGpuRecipe *gr) {
	if (!gr) return;
	if (gr->gpu) plat_gpu_lock(gr->gpu);
	if (gr->cs_unpack) ID3D11ComputeShader_Release(gr->cs_unpack);
	if (gr->cs_pack)   ID3D11ComputeShader_Release(gr->cs_pack);
	if (gr->cs_point)  ID3D11ComputeShader_Release(gr->cs_point);
	if (gr->cs_blur)   ID3D11ComputeShader_Release(gr->cs_blur);
	if (gr->cs_xform)  ID3D11ComputeShader_Release(gr->cs_xform);
	if (gr->cs_motion) ID3D11ComputeShader_Release(gr->cs_motion);
	if (gr->cs_unsharp) ID3D11ComputeShader_Release(gr->cs_unsharp);
	if (gr->cs_surface) ID3D11ComputeShader_Release(gr->cs_surface);
	if (gr->cs_radial)  ID3D11ComputeShader_Release(gr->cs_radial);
	if (gr->cs_distort) ID3D11ComputeShader_Release(gr->cs_distort);
	if (gr->cs_liquify) ID3D11ComputeShader_Release(gr->cs_liquify);
	if (gr->cs_camraw)  ID3D11ComputeShader_Release(gr->cs_camraw);
	if (gr->cb)        ID3D11Buffer_Release(gr->cb);
	if (gr->up_srv)    ID3D11ShaderResourceView_Release(gr->up_srv);
	if (gr->up_buf)    ID3D11Buffer_Release(gr->up_buf);
	if (gr->kern_srv)  ID3D11ShaderResourceView_Release(gr->kern_srv);
	if (gr->kern_buf)  ID3D11Buffer_Release(gr->kern_buf);
	if (gr->out_tile_uav) ID3D11UnorderedAccessView_Release(gr->out_tile_uav);
	if (gr->out_tile_buf) ID3D11Buffer_Release(gr->out_tile_buf);
	for (int i = 0; i < REC_NBUFS; i++) {
		if (gr->bufs[i].uav) ID3D11UnorderedAccessView_Release(gr->bufs[i].uav);
		if (gr->bufs[i].srv) ID3D11ShaderResourceView_Release(gr->bufs[i].srv);
		if (gr->bufs[i].buf) ID3D11Buffer_Release(gr->bufs[i].buf);
	}
	if (gr->gpu) plat_gpu_unlock(gr->gpu);
	pc_free(gr);
}

bool plat_gpu_recipe_upload(PlatGpuRecipe *gr, int buf_idx, const uint8_t *rgba8, int w, int h) {
	if (!gr || buf_idx < 0 || buf_idx >= REC_NBUFS - 1 || !rgba8 || w <= 0 || h <= 0) return false;
	uint32_t n = (uint32_t)w * (uint32_t)h;
	plat_gpu_lock(gr->gpu);
	if (!ensure_u32_upload(gr, n) || !ensure_f4_buf(gr, &gr->bufs[buf_idx], n)) { plat_gpu_unlock(gr->gpu); return false; }
	const uint32_t cb[4] = { (uint32_t)w, (uint32_t)h, 0, 0 };
	if (!put(gr, gr->up_buf, rgba8, (size_t)n * 4u) || !put(gr, gr->cb, cb, sizeof cb)) { plat_gpu_unlock(gr->gpu); return false; }
	ID3D11DeviceContext_CSSetShader(gr->ctx, gr->cs_unpack, NULL, 0);
	ID3D11DeviceContext_CSSetConstantBuffers(gr->ctx, 0, 1, &gr->cb);
	ID3D11DeviceContext_CSSetShaderResources(gr->ctx, 0, 1, &gr->up_srv);
	ID3D11DeviceContext_CSSetUnorderedAccessViews(gr->ctx, 0, 1, &gr->bufs[buf_idx].uav, NULL);
	ID3D11DeviceContext_Dispatch(gr->ctx, (UINT)((w + 15) / 16), (UINT)((h + 15) / 16), 1);
	unbind_cs(gr->ctx);
	plat_gpu_unlock(gr->gpu);
	return true;
}

static void build_gauss_kernel(float sigma, int r, float *k) {
	float s = 0.0f;
	for (int i = -r; i <= r; i++) {
		k[i + r] = expf(-(float)(i * i) / (2.0f * sigma * sigma));
		s += k[i + r];
	}
	for (int i = 0; i <= 2 * r; i++) k[i] /= s;
}

bool plat_gpu_recipe_run_step(PlatGpuRecipe *gr, int buf_idx, int w, int h,
                              int ox_l, int oy_l, float step, const GpuRecipeStep *st) {
	if (!gr || !st || buf_idx < 0 || buf_idx >= REC_NBUFS - 1 || w <= 0 || h <= 0) return false;
	uint32_t n = (uint32_t)w * (uint32_t)h;
	plat_gpu_lock(gr->gpu);
	if (gr->bufs[buf_idx].cap < n) { plat_gpu_unlock(gr->gpu); return false; }
	UINT gx = (UINT)((w + 15) / 16), gy = (UINT)((h + 15) / 16);
	if (st->kind == GPU_RECIPE_SURFACE_BLUR) {
		if (!gr->cs_surface || !ensure_f4_buf(gr, &gr->bufs[REC_NBUFS - 1], n)) { plat_gpu_unlock(gr->gpu); return false; }
		uint32_t rad = (uint32_t)iclamp((int)lroundf(st->p[0]), 1, 24);
		float thr = (fmaxf(st->p[1], 1.0f) / 255.0f) * 2.5f;
		int lx0 = iclamp(st->ax0, 0, w - 1), ly0 = iclamp(st->ay0, 0, h - 1);
		int lx1 = iclamp(st->ax1, lx0, w - 1), ly1 = iclamp(st->ay1, ly0, h - 1);
		struct { uint32_t w, h, rad, p0; int lx0, ly0, lx1, ly1; float thr, f0, f1, f2; } cb = {
			(uint32_t)w, (uint32_t)h, rad, 0, lx0, ly0, lx1, ly1, thr, 0, 0, 0 };
		bool ok = put(gr, gr->cb, &cb, sizeof cb);
		if (ok) {
			ID3D11DeviceContext_CSSetShader(gr->ctx, gr->cs_surface, NULL, 0);
			ID3D11DeviceContext_CSSetConstantBuffers(gr->ctx, 0, 1, &gr->cb);
			ID3D11DeviceContext_CSSetShaderResources(gr->ctx, 0, 1, &gr->bufs[buf_idx].srv);
			ID3D11DeviceContext_CSSetUnorderedAccessViews(gr->ctx, 0, 1, &gr->bufs[REC_NBUFS - 1].uav, NULL);
			ID3D11DeviceContext_Dispatch(gr->ctx, gx, gy, 1);
			unbind_cs(gr->ctx);
			RecBuf tmp = gr->bufs[buf_idx]; gr->bufs[buf_idx] = gr->bufs[REC_NBUFS - 1]; gr->bufs[REC_NBUFS - 1] = tmp;
		}
		plat_gpu_unlock(gr->gpu);
		return ok;
	}
	if (st->kind == GPU_RECIPE_MOTION_BLUR) {
		if (!gr->cs_motion || !ensure_f4_buf(gr, &gr->bufs[REC_NBUFS - 1], n)) { plat_gpu_unlock(gr->gpu); return false; }
		float dist = st->p[1], rad = -st->p[0] * (3.14159265f / 180.0f), half = dist * 0.5f;
		uint32_t steps = (uint32_t)iclamp((int)ceilf(dist) * 2 + 1, 3, 255);
		int lx0 = iclamp(st->ax0, 0, w - 1), ly0 = iclamp(st->ay0, 0, h - 1);
		int lx1 = iclamp(st->ax1, lx0, w - 1), ly1 = iclamp(st->ay1, ly0, h - 1);
		struct { uint32_t w, h, steps, p0; int lx0, ly0, lx1, ly1; float dx, dy, f0, f1; } cb = {
			(uint32_t)w, (uint32_t)h, steps, 0, lx0, ly0, lx1, ly1,
			cosf(rad) * half, sinf(rad) * half, 0, 0 };
		bool ok = put(gr, gr->cb, &cb, sizeof cb);
		if (ok) {
			ID3D11DeviceContext_CSSetShader(gr->ctx, gr->cs_motion, NULL, 0);
			ID3D11DeviceContext_CSSetConstantBuffers(gr->ctx, 0, 1, &gr->cb);
			ID3D11DeviceContext_CSSetShaderResources(gr->ctx, 0, 1, &gr->bufs[buf_idx].srv);
			ID3D11DeviceContext_CSSetUnorderedAccessViews(gr->ctx, 0, 1, &gr->bufs[REC_NBUFS - 1].uav, NULL);
			ID3D11DeviceContext_Dispatch(gr->ctx, gx, gy, 1);
			unbind_cs(gr->ctx);
			RecBuf tmp = gr->bufs[buf_idx]; gr->bufs[buf_idx] = gr->bufs[REC_NBUFS - 1]; gr->bufs[REC_NBUFS - 1] = tmp;
		}
		plat_gpu_unlock(gr->gpu);
		return ok;
	}
	if (st->kind == GPU_RECIPE_BLUR || st->kind == GPU_RECIPE_BOX_BLUR || st->kind == GPU_RECIPE_UNSHARP_MASK) {
		int r = st->blur_r;
		bool unsharp = st->kind == GPU_RECIPE_UNSHARP_MASK;
		if (r < 1 || r > REC_MAX_R || !ensure_f4_buf(gr, &gr->bufs[REC_NBUFS - 1], n) || (unsharp && !gr->cs_unsharp)) { plat_gpu_unlock(gr->gpu); return false; }
		if (unsharp && !ensure_f4_buf(gr, &gr->bufs[3], n)) { plat_gpu_unlock(gr->gpu); return false; }
		float k[REC_MAX_TAPS];
		if (st->kind == GPU_RECIPE_BOX_BLUR) {
			float wv = 1.0f / (float)(2 * r + 1);
			for (int i = 0; i <= 2 * r; i++) k[i] = wv;
		} else build_gauss_kernel(st->p[0], r, k);
		bool ok = put(gr, gr->kern_buf, k, (size_t)(2 * r + 1) * sizeof(float));
		int ts = plat_gpu_timer_begin(gr->gpu, GPU_TIMER_COMPOSE);
		for (uint32_t pass = 0; pass < 2u && ok; pass++) {
			int lx0 = iclamp(st->ax0, 0, w - 1), ly0 = iclamp(st->ay0, 0, h - 1);
			int lx1 = iclamp(st->ax1, lx0, w - 1), ly1 = iclamp(st->ay1, ly0, h - 1);
			const int32_t cb[8] = { w, h, r, pass == 0u, lx0, ly0, lx1, ly1 };
			ok = put(gr, gr->cb, cb, sizeof cb);
			ID3D11ShaderResourceView *srvs[2] = { pass == 0u ? gr->bufs[buf_idx].srv : gr->bufs[REC_NBUFS - 1].srv, gr->kern_srv };
			ID3D11UnorderedAccessView *uav = pass == 0u ? gr->bufs[REC_NBUFS - 1].uav : (unsharp ? gr->bufs[3].uav : gr->bufs[buf_idx].uav);
			ID3D11DeviceContext_CSSetShader(gr->ctx, gr->cs_blur, NULL, 0);
			ID3D11DeviceContext_CSSetConstantBuffers(gr->ctx, 0, 1, &gr->cb);
			ID3D11DeviceContext_CSSetShaderResources(gr->ctx, 0, 2, srvs);
			ID3D11DeviceContext_CSSetUnorderedAccessViews(gr->ctx, 0, 1, &uav, NULL);
			ID3D11DeviceContext_Dispatch(gr->ctx, gx, gy, 1);
			unbind_cs(gr->ctx);
		}
		if (ok && unsharp) {
			const struct { uint32_t w, h, p0, p1; float amt, thr, f0, f1; } ucb = { (uint32_t)w, (uint32_t)h, 0, 0, st->p[1], st->p[2], 0, 0 };
			ok = put(gr, gr->cb, &ucb, sizeof ucb);
			if (ok) {
				ID3D11DeviceContext_CSSetShader(gr->ctx, gr->cs_unsharp, NULL, 0);
				ID3D11DeviceContext_CSSetConstantBuffers(gr->ctx, 0, 1, &gr->cb);
				ID3D11DeviceContext_CSSetShaderResources(gr->ctx, 0, 1, &gr->bufs[3].srv);
				ID3D11DeviceContext_CSSetUnorderedAccessViews(gr->ctx, 0, 1, &gr->bufs[buf_idx].uav, NULL);
				ID3D11DeviceContext_Dispatch(gr->ctx, gx, gy, 1);
				unbind_cs(gr->ctx);
			}
		}
		plat_gpu_timer_end(gr->gpu, ts);
		plat_gpu_unlock(gr->gpu);
		return ok;
	}
	struct { uint32_t w, h, kind, lut; int ox, oy, ax0, ay0, ax1, ay1, blend, flags; float step_f, op, p0, p1, col[4]; } cb = {
		(uint32_t)w, (uint32_t)h, (uint32_t)st->kind, st->lut_idx, ox_l, oy_l, st->ax0, st->ay0, st->ax1, st->ay1, st->blend, st->flags,
		step, st->opacity, st->p[0], st->p[1], { st->p[0], st->p[1], st->p[2], st->p[3] } };
	if (!put(gr, gr->cb, &cb, sizeof cb)) { plat_gpu_unlock(gr->gpu); return false; }
	ID3D11ShaderResourceView *srvs[2] = { gr->luts1d_srv, gr->luts3d_srv };
	ID3D11DeviceContext_CSSetShader(gr->ctx, gr->cs_point, NULL, 0);
	ID3D11DeviceContext_CSSetConstantBuffers(gr->ctx, 0, 1, &gr->cb);
	ID3D11DeviceContext_CSSetShaderResources(gr->ctx, 0, 2, srvs);
	ID3D11DeviceContext_CSSetUnorderedAccessViews(gr->ctx, 0, 1, &gr->bufs[buf_idx].uav, NULL);
	int ts = plat_gpu_timer_begin(gr->gpu, GPU_TIMER_COMPOSE);
	ID3D11DeviceContext_Dispatch(gr->ctx, gx, gy, 1);
	plat_gpu_timer_end(gr->gpu, ts);
	unbind_cs(gr->ctx);
	plat_gpu_unlock(gr->gpu);
	return true;
}

bool plat_gpu_recipe_run_transform(PlatGpuRecipe *gr, int src_idx, int sw, int sh,
                                   int src_ox, int src_oy, float src_step,
                                   int dst_idx, int dw, int dh,
                                   int dst_ox, int dst_oy, float dst_step,
                                   const GpuRecipeStep *st) {
	if (!gr || !st || src_idx < 0 || dst_idx < 0 || src_idx >= REC_NBUFS - 1 || dst_idx >= REC_NBUFS - 1 || src_idx == dst_idx) return false;
	if (sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return false;
	plat_gpu_lock(gr->gpu);
	if (st->kind == GPU_RECIPE_DISTORT) {
		if (!gr->cs_distort || gr->bufs[src_idx].cap < (uint32_t)sw * (uint32_t)sh || !ensure_f4_buf(gr, &gr->bufs[dst_idx], (uint32_t)dw * (uint32_t)dh)) {
			plat_gpu_unlock(gr->gpu); return false;
		}
		struct { uint32_t sw, sh, dw, dh; float sox, soy, sstep, dstep, dox, doy, bx0, by0, bw, bh, sk, amt, mode, qual, p0, p1, p2, p3, p4, edge_f; uint32_t seed, pad0, pad1, pad2; } cb = {
			(uint32_t)sw, (uint32_t)sh, (uint32_t)dw, (uint32_t)dh, (float)src_ox, (float)src_oy, src_step, dst_step,
			(float)dst_ox, (float)dst_oy, (float)st->sx0, (float)st->sy0, (float)(st->sx1 - st->sx0), (float)(st->sy1 - st->sy0),
			(float)st->flags, st->p[0], (float)st->blend, (float)st->blur_r, st->p[1], st->p[2], st->p[3], st->ex[0], st->ex[1], st->ex[2],
			st->lut_idx, 0, 0, 0 };
		if (!put(gr, gr->cb, &cb, sizeof cb)) { plat_gpu_unlock(gr->gpu); return false; }
		ID3D11DeviceContext_CSSetShader(gr->ctx, gr->cs_distort, NULL, 0);
		ID3D11DeviceContext_CSSetConstantBuffers(gr->ctx, 0, 1, &gr->cb);
		ID3D11DeviceContext_CSSetShaderResources(gr->ctx, 0, 1, &gr->bufs[src_idx].srv);
		ID3D11DeviceContext_CSSetUnorderedAccessViews(gr->ctx, 0, 1, &gr->bufs[dst_idx].uav, NULL);
		int ts = plat_gpu_timer_begin(gr->gpu, GPU_TIMER_COMPOSE);
		ID3D11DeviceContext_Dispatch(gr->ctx, (UINT)((dw + 15) / 16), (UINT)((dh + 15) / 16), 1);
		plat_gpu_timer_end(gr->gpu, ts);
		unbind_cs(gr->ctx);
		plat_gpu_unlock(gr->gpu);
		return true;
	}
	if (st->kind == GPU_RECIPE_RADIAL_BLUR) {
		if (!gr->cs_radial || gr->bufs[src_idx].cap < (uint32_t)sw * (uint32_t)sh || !ensure_f4_buf(gr, &gr->bufs[dst_idx], (uint32_t)dw * (uint32_t)dh)) {
			plat_gpu_unlock(gr->gpu); return false;
		}
		struct { uint32_t sw, sh, dw, dh; float sox, soy, sstep, dstep, dox, doy, cx, cy, amt, mode, max_n, p0; } cb = {
			(uint32_t)sw, (uint32_t)sh, (uint32_t)dw, (uint32_t)dh, (float)src_ox, (float)src_oy, src_step, dst_step,
			(float)dst_ox, (float)dst_oy, st->p[0], st->p[1], st->p[2], (float)st->blend, (float)st->flags, 0 };
		if (!put(gr, gr->cb, &cb, sizeof cb)) { plat_gpu_unlock(gr->gpu); return false; }
		ID3D11DeviceContext_CSSetShader(gr->ctx, gr->cs_radial, NULL, 0);
		ID3D11DeviceContext_CSSetConstantBuffers(gr->ctx, 0, 1, &gr->cb);
		ID3D11DeviceContext_CSSetShaderResources(gr->ctx, 0, 1, &gr->bufs[src_idx].srv);
		ID3D11DeviceContext_CSSetUnorderedAccessViews(gr->ctx, 0, 1, &gr->bufs[dst_idx].uav, NULL);
		int ts = plat_gpu_timer_begin(gr->gpu, GPU_TIMER_COMPOSE);
		ID3D11DeviceContext_Dispatch(gr->ctx, (UINT)((dw + 15) / 16), (UINT)((dh + 15) / 16), 1);
		plat_gpu_timer_end(gr->gpu, ts);
		unbind_cs(gr->ctx);
		plat_gpu_unlock(gr->gpu);
		return true;
	}
	if (gr->bufs[src_idx].cap < (uint32_t)sw * (uint32_t)sh || !ensure_f4_buf(gr, &gr->bufs[dst_idx], (uint32_t)dw * (uint32_t)dh)) {
		plat_gpu_unlock(gr->gpu); return false;
	}
	struct { uint32_t sw, sh, dw, dh; float sox, soy, sstep, dstep, dox, doy, front, interp, sx0, sy0, sx1, sy1, inv[9], p[3]; } cb = {
		(uint32_t)sw, (uint32_t)sh, (uint32_t)dw, (uint32_t)dh, (float)src_ox, (float)src_oy, src_step, dst_step, (float)dst_ox, (float)dst_oy,
		st->front, (float)st->flags, (float)st->sx0, (float)st->sy0, (float)st->sx1, (float)st->sy1, { 0 }, { 0 } };
	memcpy(cb.inv, st->inv_m, sizeof cb.inv);
	if (!put(gr, gr->cb, &cb, sizeof cb)) { plat_gpu_unlock(gr->gpu); return false; }
	ID3D11DeviceContext_CSSetShader(gr->ctx, gr->cs_xform, NULL, 0);
	ID3D11DeviceContext_CSSetConstantBuffers(gr->ctx, 0, 1, &gr->cb);
	ID3D11DeviceContext_CSSetShaderResources(gr->ctx, 0, 1, &gr->bufs[src_idx].srv);
	ID3D11DeviceContext_CSSetUnorderedAccessViews(gr->ctx, 0, 1, &gr->bufs[dst_idx].uav, NULL);
	int ts = plat_gpu_timer_begin(gr->gpu, GPU_TIMER_COMPOSE);
	ID3D11DeviceContext_Dispatch(gr->ctx, (UINT)((dw + 15) / 16), (UINT)((dh + 15) / 16), 1);
	plat_gpu_timer_end(gr->gpu, ts);
	unbind_cs(gr->ctx);
	plat_gpu_unlock(gr->gpu);
	return true;
}

bool plat_gpu_recipe_run_liquify(PlatGpuRecipe *gr, int src_idx, int sw, int sh,
                                 int src_ox, int src_oy, float src_step,
                                 int dst_idx, int dw, int dh,
                                 int dst_ox, int dst_oy, float dst_step,
                                 int dom_x0, int dom_y0, const float *disp, int gw, int gh, float cell) {
	if (!gr || !gr->cs_liquify || !disp || gw < 2 || gh < 2 || cell <= 0.0f) return false;
	if (src_idx < 0 || dst_idx < 0 || src_idx >= REC_NBUFS - 1 || dst_idx >= REC_NBUFS - 1 || src_idx == dst_idx) return false;
	uint32_t dcnt = (uint32_t)gw * (uint32_t)gh;
	plat_gpu_lock(gr->gpu);
	if (gr->bufs[src_idx].cap < (uint32_t)sw * (uint32_t)sh || !ensure_f4_buf(gr, &gr->bufs[dst_idx], (uint32_t)dw * (uint32_t)dh) || !ensure_u32_upload(gr, dcnt * 2u)) {
		plat_gpu_unlock(gr->gpu); return false;
	}
	struct { uint32_t sw, sh, dw, dh; float sox, soy, sstep, dstep, dox, doy, bx0, by0, gw, gh, inv_c, p0; } cb = {
		(uint32_t)sw, (uint32_t)sh, (uint32_t)dw, (uint32_t)dh, (float)src_ox, (float)src_oy, src_step, dst_step,
		(float)dst_ox, (float)dst_oy, (float)dom_x0, (float)dom_y0, (float)gw, (float)gh, 1.0f / cell, 0 };
	bool ok = put(gr, gr->up_buf, disp, (size_t)dcnt * 2u * sizeof(float)) && put(gr, gr->cb, &cb, sizeof cb);
	if (ok) {
		ID3D11ShaderResourceView *srvs[2] = { gr->bufs[src_idx].srv, gr->up_srv };
		ID3D11DeviceContext_CSSetShader(gr->ctx, gr->cs_liquify, NULL, 0);
		ID3D11DeviceContext_CSSetConstantBuffers(gr->ctx, 0, 1, &gr->cb);
		ID3D11DeviceContext_CSSetShaderResources(gr->ctx, 0, 2, srvs);
		ID3D11DeviceContext_CSSetUnorderedAccessViews(gr->ctx, 0, 1, &gr->bufs[dst_idx].uav, NULL);
		int ts = plat_gpu_timer_begin(gr->gpu, GPU_TIMER_COMPOSE);
		ID3D11DeviceContext_Dispatch(gr->ctx, (UINT)((dw + 15) / 16), (UINT)((dh + 15) / 16), 1);
		plat_gpu_timer_end(gr->gpu, ts);
		unbind_cs(gr->ctx);
	}
	plat_gpu_unlock(gr->gpu);
	return ok;
}

bool plat_gpu_recipe_run_camera_raw(PlatGpuRecipe *gr, int buf_idx, int w, int h, const float v[10]) {
	if (!gr || !gr->cs_camraw || !v || buf_idx < 0 || buf_idx >= REC_NBUFS - 1 || w <= 0 || h <= 0) return false;
	plat_gpu_lock(gr->gpu);
	if (gr->bufs[buf_idx].cap < (uint32_t)w * (uint32_t)h) { plat_gpu_unlock(gr->gpu); return false; }
	float wp = 1.0f - v[6] * 0.0025f, bp = -v[7] * 0.0025f;
	struct { uint32_t w, h, p0, p1; float exp_mul, wb_r, wb_g, wb_b, c_fac, wp, bp, ends, hi_s, sh_s, vib_s, sat_s; } cb = {
		(uint32_t)w, (uint32_t)h, 0, 0, powf(2.0f, v[2]), 1.0f + v[0] * 0.003f, 1.0f - v[1] * 0.002f, 1.0f - v[0] * 0.003f,
		1.0f + v[3] * 0.01f, wp, bp, 1.0f / fmaxf(wp - bp, 1e-3f), v[4] * 0.005f, v[5] * 0.005f, v[8] * 0.01f, v[9] * 0.01f };
	bool ok = put(gr, gr->cb, &cb, sizeof cb);
	if (ok) {
		ID3D11DeviceContext_CSSetShader(gr->ctx, gr->cs_camraw, NULL, 0);
		ID3D11DeviceContext_CSSetConstantBuffers(gr->ctx, 0, 1, &gr->cb);
		ID3D11DeviceContext_CSSetUnorderedAccessViews(gr->ctx, 0, 1, &gr->bufs[buf_idx].uav, NULL);
		int ts = plat_gpu_timer_begin(gr->gpu, GPU_TIMER_COMPOSE);
		ID3D11DeviceContext_Dispatch(gr->ctx, (UINT)((w + 15) / 16), (UINT)((h + 15) / 16), 1);
		plat_gpu_timer_end(gr->gpu, ts);
		unbind_cs(gr->ctx);
	}
	plat_gpu_unlock(gr->gpu);
	return ok;
}

bool plat_gpu_recipe_store_slot(PlatGpuRecipe *gr, int buf_idx, int w, int h,
                                int crop_x, int crop_y, int block, uint32_t dst_buf, uint32_t dst_slot) {
	if (!gr || buf_idx < 0 || buf_idx >= REC_NBUFS - 1 || w <= 0 || h <= 0) return false;
	ID3D11Buffer *pbuf = (ID3D11Buffer *)plat_gpu_res_pool_buf(gr->res, dst_buf);
	if (!pbuf) return false;
	plat_gpu_lock(gr->gpu);
	const uint32_t cb[8] = { (uint32_t)w, (uint32_t)h, (uint32_t)crop_x, (uint32_t)crop_y, (uint32_t)block, 0, 0, 0 };
	if (block <= 0 || !put(gr, gr->cb, cb, sizeof cb)) { plat_gpu_unlock(gr->gpu); return false; }
	ID3D11DeviceContext_CSSetShader(gr->ctx, gr->cs_pack, NULL, 0);
	ID3D11DeviceContext_CSSetConstantBuffers(gr->ctx, 0, 1, &gr->cb);
	ID3D11DeviceContext_CSSetShaderResources(gr->ctx, 0, 1, &gr->bufs[buf_idx].srv);
	ID3D11DeviceContext_CSSetUnorderedAccessViews(gr->ctx, 0, 1, &gr->out_tile_uav, NULL);
	ID3D11DeviceContext_Dispatch(gr->ctx, 16u, 16u, 1u);
	unbind_cs(gr->ctx);
	uint32_t tb = REC_TILE_UINTS * 4u;
	D3D11_BOX sbox = { 0, 0, 0, tb, 1, 1 };
	ID3D11DeviceContext_CopySubresourceRegion(gr->ctx, (ID3D11Resource *)pbuf, 0, dst_slot * tb, 0, 0,
	                                          (ID3D11Resource *)gr->out_tile_buf, 0, &sbox);
	plat_gpu_unlock(gr->gpu);
	return true;
}
