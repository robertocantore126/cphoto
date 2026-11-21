/* D3D11 GPU compute operations (M6: G1 drag overlay, G2 display mips, G3 filters). */
#define PC_MEM_TAG MEM_MISC
#include "plat.h"
#include "base.h"
#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <string.h>

static ID3D11ComputeShader *compile_cs(ID3D11Device *dev, const char *hlsl, const char *entry) {
	ID3DBlob *blob = NULL, *err = NULL;
	HRESULT hr = D3DCompile(hlsl, strlen(hlsl), NULL, NULL, NULL, entry, "cs_5_0", 0, 0, &blob, &err);
	if (err) ID3D10Blob_Release(err);
	if (FAILED(hr) || !blob) return NULL;
	ID3D11ComputeShader *cs = NULL;
	hr = ID3D11Device_CreateComputeShader(dev, ID3D10Blob_GetBufferPointer(blob), ID3D10Blob_GetBufferSize(blob), NULL, &cs);
	ID3D10Blob_Release(blob);
	return SUCCEEDED(hr) ? cs : NULL;
}

static bool ensure_sbuf(ID3D11Device *dev, ID3D11Buffer **buf, ID3D11ShaderResourceView **srv,
	ID3D11UnorderedAccessView **uav, size_t *cap, size_t count, size_t stride, bool rw) {
	if (*buf && *cap >= count) return true;
	if (*srv) { ID3D11ShaderResourceView_Release(*srv); *srv = NULL; }
	if (uav && *uav) { ID3D11UnorderedAccessView_Release(*uav); *uav = NULL; }
	if (*buf) { ID3D11Buffer_Release(*buf); *buf = NULL; }
	size_t n = count < 64 ? 64 : count;
	D3D11_BUFFER_DESC bd = { 0 };
	bd.ByteWidth = (UINT)(n * stride);
	bd.Usage = D3D11_USAGE_DEFAULT;
	bd.BindFlags = rw ? (D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS) : D3D11_BIND_SHADER_RESOURCE;
	bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
	bd.StructureByteStride = (UINT)stride;
	if (FAILED(ID3D11Device_CreateBuffer(dev, &bd, NULL, buf))) return false;
	D3D11_SHADER_RESOURCE_VIEW_DESC sd = { 0 };
	sd.Format = DXGI_FORMAT_UNKNOWN;
	sd.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
	sd.Buffer.NumElements = (UINT)n;
	if (FAILED(ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)*buf, &sd, srv))) return false;
	if (rw && uav) {
		D3D11_UNORDERED_ACCESS_VIEW_DESC ud = { 0 };
		ud.Format = DXGI_FORMAT_UNKNOWN;
		ud.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
		ud.Buffer.NumElements = (UINT)n;
		if (FAILED(ID3D11Device_CreateUnorderedAccessView(dev, (ID3D11Resource *)*buf, &ud, uav))) return false;
	}
	*cap = n;
	return true;
}

static bool ensure_staging(ID3D11Device *dev, ID3D11Buffer **buf, size_t *cap, size_t bytes) {
	if (*buf && *cap >= bytes) return true;
	if (*buf) { ID3D11Buffer_Release(*buf); *buf = NULL; }
	D3D11_BUFFER_DESC bd = { 0 };
	bd.ByteWidth = (UINT)(bytes < 256 ? 256 : bytes);
	bd.Usage = D3D11_USAGE_STAGING;
	bd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	if (FAILED(ID3D11Device_CreateBuffer(dev, &bd, NULL, buf))) return false;
	*cap = bd.ByteWidth;
	return true;
}

static bool ensure_cb(ID3D11Device *dev, ID3D11Buffer **cb, size_t bytes) {
	if (*cb) return true;
	D3D11_BUFFER_DESC bd = { (UINT)((bytes + 15u) & ~15u), D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0 };
	return SUCCEEDED(ID3D11Device_CreateBuffer(dev, &bd, NULL, cb));
}

static void upload_sbuf(ID3D11DeviceContext *ctx, ID3D11Buffer *buf, const void *data, size_t bytes) {
	D3D11_BOX box = { 0, 0, 0, (UINT)bytes, 1, 1 };
	ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)buf, 0, &box, data, 0, 0);
}

static bool readback_sbuf(ID3D11DeviceContext *ctx, ID3D11Buffer *src, ID3D11Buffer *stg, void *out, size_t bytes) {
	D3D11_BOX box = { 0, 0, 0, (UINT)bytes, 1, 1 };
	ID3D11DeviceContext_CopySubresourceRegion(ctx, (ID3D11Resource *)stg, 0, 0, 0, 0, (ID3D11Resource *)src, 0, &box);
	D3D11_MAPPED_SUBRESOURCE map;
	if (FAILED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)stg, 0, D3D11_MAP_READ, 0, &map))) return false;
	memcpy(out, map.pData, bytes);
	ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)stg, 0);
	return true;
}

/* ---- G1: GPU drag overlay (BELOW + moved(offset/quad) + ABOVE) ---- */

static const char *HLSL_DRAG_OVERLAY =
"cbuffer DragCB : register(b0) {\n"
"    uint w, h, mov_w, mov_h;\n"
"    float m0, m1, m2, m3;\n"
"    float m4, m5, opacity;\n"
"    uint flags;\n" /* bit 0: has_below, bit 1: has_above, bit 2: has_mask, bit 3: bilinear */
"};\n"
"StructuredBuffer<float4> below_buf : register(t0);\n"
"StructuredBuffer<float4> moved_buf : register(t1);\n"
"StructuredBuffer<float>  mask_buf  : register(t2);\n"
"StructuredBuffer<float4> above_buf : register(t3);\n"
"RWStructuredBuffer<float4> out_buf : register(u0);\n"
"float4 over_op(float4 d, float4 s, float eff) {\n"
"    float sa = s.a * eff;\n"
"    if (sa <= 0.0) return d;\n"
"    float oa = sa + d.a * (1.0 - sa);\n"
"    float3 rgb = oa > 1e-7 ? (s.rgb * sa + d.rgb * d.a * (1.0 - sa)) / oa : float3(0, 0, 0);\n"
"    return float4(rgb, oa);\n"
"}\n"
"float4 sample_moved(int ix, int iy) {\n"
"    if (ix < 0 || iy < 0 || ix >= (int)mov_w || iy >= (int)mov_h) return float4(0, 0, 0, 0);\n"
"    return moved_buf[(uint)iy * mov_w + (uint)ix];\n"
"}\n"
"float sample_mask(int ix, int iy) {\n"
"    if ((flags & 4u) == 0u) return 1.0;\n"
"    if (ix < 0 || iy < 0 || ix >= (int)mov_w || iy >= (int)mov_h) return 0.0;\n"
"    return mask_buf[(uint)iy * mov_w + (uint)ix];\n"
"}\n"
"[numthreads(8, 8, 1)]\n"
"void main(uint3 dtid : SV_DispatchThreadID) {\n"
"    if (dtid.x >= w || dtid.y >= h) return;\n"
"    uint idx = dtid.y * w + dtid.x;\n"
"    float4 cur = (flags & 1u) != 0u ? below_buf[idx] : float4(0, 0, 0, 0);\n"
"    float u = m0 * (float)dtid.x + m1 * (float)dtid.y + m2;\n"
"    float v = m3 * (float)dtid.x + m4 * (float)dtid.y + m5;\n"
"    float4 mv = float4(0, 0, 0, 0);\n"
"    float mk = 1.0;\n"
"    if ((flags & 8u) != 0u) {\n"
"        int x0 = (int)floor(u), y0 = (int)floor(v);\n"
"        float fx = u - (float)x0, fy = v - (float)y0;\n"
"        float4 c00 = sample_moved(x0, y0), c10 = sample_moved(x0 + 1, y0);\n"
"        float4 c01 = sample_moved(x0, y0 + 1), c11 = sample_moved(x0 + 1, y0 + 1);\n"
"        float4 p00 = float4(c00.rgb * c00.a, c00.a), p10 = float4(c10.rgb * c10.a, c10.a);\n"
"        float4 p01 = float4(c01.rgb * c01.a, c01.a), p11 = float4(c11.rgb * c11.a, c11.a);\n"
"        float4 pm = lerp(lerp(p00, p10, fx), lerp(p01, p11, fx), fy);\n"
"        mv = pm.a > 1e-7 ? float4(pm.rgb / pm.a, pm.a) : float4(0, 0, 0, 0);\n"
"        if ((flags & 4u) != 0u) {\n"
"            float k00 = sample_mask(x0, y0), k10 = sample_mask(x0 + 1, y0);\n"
"            float k01 = sample_mask(x0, y0 + 1), k11 = sample_mask(x0 + 1, y0 + 1);\n"
"            mk = lerp(lerp(k00, k10, fx), lerp(k01, k11, fx), fy);\n"
"        }\n"
"    } else {\n"
"        int ix = (int)floor(u + 0.5), iy = (int)floor(v + 0.5);\n"
"        mv = sample_moved(ix, iy);\n"
"        mk = sample_mask(ix, iy);\n"
"    }\n"
"    cur = over_op(cur, mv, opacity * mk);\n"
"    if ((flags & 2u) != 0u) cur = over_op(cur, above_buf[idx], 1.0);\n"
"    out_buf[idx] = cur;\n"
"}\n";

typedef struct {
	uint32_t w, h, mov_w, mov_h;
	float m0, m1, m2, m3;
	float m4, m5, opacity;
	uint32_t flags;
} DragCB;

typedef struct {
	ID3D11Device *dev;
	ID3D11ComputeShader *cs_drag, *cs_mip;
	ID3D11Buffer *cb_drag, *cb_mip;
	ID3D11Buffer *b_below, *b_moved, *b_mask, *b_above, *b_out, *b_stg;
	ID3D11ShaderResourceView *s_below, *s_moved, *s_mask, *s_above, *s_out;
	ID3D11UnorderedAccessView *u_out;
	size_t c_below, c_moved, c_mask, c_above, c_out, c_stg;
	ID3D11Buffer *b_mip_in, *b_mip_out;
	ID3D11ShaderResourceView *s_mip_in, *s_mip_out;
	ID3D11UnorderedAccessView *u_mip_out;
	size_t c_mip_in, c_mip_out;
} GpuOpsState;

static GpuOpsState g_ops;
static PlatRw g_ops_lock;

static bool ops_ensure_dev(ID3D11Device *dev) {
	if (g_ops.dev == dev) return true;
	/* Device changed: reset cached shaders/buffers. */
	if (g_ops.cs_drag) ID3D11ComputeShader_Release(g_ops.cs_drag);
	if (g_ops.cs_mip) ID3D11ComputeShader_Release(g_ops.cs_mip);
	if (g_ops.cb_drag) ID3D11Buffer_Release(g_ops.cb_drag);
	if (g_ops.cb_mip) ID3D11Buffer_Release(g_ops.cb_mip);
	if (g_ops.s_mip_in) ID3D11ShaderResourceView_Release(g_ops.s_mip_in);
	if (g_ops.s_mip_out) ID3D11ShaderResourceView_Release(g_ops.s_mip_out);
	if (g_ops.u_mip_out) ID3D11UnorderedAccessView_Release(g_ops.u_mip_out);
	if (g_ops.b_mip_in) ID3D11Buffer_Release(g_ops.b_mip_in);
	if (g_ops.b_mip_out) ID3D11Buffer_Release(g_ops.b_mip_out);
	if (g_ops.s_below) ID3D11ShaderResourceView_Release(g_ops.s_below);
	if (g_ops.s_moved) ID3D11ShaderResourceView_Release(g_ops.s_moved);
	if (g_ops.s_mask) ID3D11ShaderResourceView_Release(g_ops.s_mask);
	if (g_ops.s_above) ID3D11ShaderResourceView_Release(g_ops.s_above);
	if (g_ops.s_out) ID3D11ShaderResourceView_Release(g_ops.s_out);
	if (g_ops.u_out) ID3D11UnorderedAccessView_Release(g_ops.u_out);
	if (g_ops.b_below) ID3D11Buffer_Release(g_ops.b_below);
	if (g_ops.b_moved) ID3D11Buffer_Release(g_ops.b_moved);
	if (g_ops.b_mask) ID3D11Buffer_Release(g_ops.b_mask);
	if (g_ops.b_above) ID3D11Buffer_Release(g_ops.b_above);
	if (g_ops.b_out) ID3D11Buffer_Release(g_ops.b_out);
	if (g_ops.b_stg) ID3D11Buffer_Release(g_ops.b_stg);
	memset(&g_ops, 0, sizeof g_ops);
	g_ops.dev = dev;
	return true;
}

bool plat_gpu_drag_compose(PlatGpu *g, const PlatGpuDragParams *dp,
	const float *below_rgba, const float *moved_rgba,
	const float *moved_mask, const float *above_rgba, float *out_rgba) {
	if (!cphoto_env_on("CPHOTO_GPU_DRAG") || !g || !dp || !moved_rgba || !out_rgba) return false;
	if (dp->w <= 0 || dp->h <= 0 || dp->mov_w <= 0 || dp->mov_h <= 0) return false;
	void *vdev = NULL, *vctx = NULL;
	if (!plat_gpu_raw(g, &vdev, &vctx)) return false;
	ID3D11Device *dev = vdev;
	ID3D11DeviceContext *ctx = vctx;
	plat_rw_exclusive(&g_ops_lock);
	ops_ensure_dev(dev);
	if (!g_ops.cs_drag) g_ops.cs_drag = compile_cs(dev, HLSL_DRAG_OVERLAY, "main");
	size_t npix = (size_t)dp->w * (size_t)dp->h;
	size_t mpix = (size_t)dp->mov_w * (size_t)dp->mov_h;
	bool ok = g_ops.cs_drag && ensure_cb(dev, &g_ops.cb_drag, sizeof(DragCB)) &&
		ensure_sbuf(dev, &g_ops.b_below, &g_ops.s_below, NULL, &g_ops.c_below, npix, 16, false) &&
		ensure_sbuf(dev, &g_ops.b_moved, &g_ops.s_moved, NULL, &g_ops.c_moved, mpix, 16, false) &&
		ensure_sbuf(dev, &g_ops.b_mask, &g_ops.s_mask, NULL, &g_ops.c_mask, mpix, 4, false) &&
		ensure_sbuf(dev, &g_ops.b_above, &g_ops.s_above, NULL, &g_ops.c_above, npix, 16, false) &&
		ensure_sbuf(dev, &g_ops.b_out, &g_ops.s_out, &g_ops.u_out, &g_ops.c_out, npix, 16, true) &&
		ensure_staging(dev, &g_ops.b_stg, &g_ops.c_stg, npix * 16);
	if (!ok) { plat_rw_exclusive_done(&g_ops_lock); return false; }
	if (below_rgba) upload_sbuf(ctx, g_ops.b_below, below_rgba, npix * 16);
	upload_sbuf(ctx, g_ops.b_moved, moved_rgba, mpix * 16);
	if (dp->has_mask && moved_mask) upload_sbuf(ctx, g_ops.b_mask, moved_mask, mpix * 4);
	if (dp->has_above && above_rgba) upload_sbuf(ctx, g_ops.b_above, above_rgba, npix * 16);
	DragCB cb = {
		(uint32_t)dp->w, (uint32_t)dp->h, (uint32_t)dp->mov_w, (uint32_t)dp->mov_h,
		dp->inv_mat[0], dp->inv_mat[1], dp->inv_mat[2], dp->inv_mat[3],
		dp->inv_mat[4], dp->inv_mat[5], dp->opacity,
		(below_rgba ? 1u : 0u) | ((dp->has_above && above_rgba) ? 2u : 0u) |
		((dp->has_mask && moved_mask) ? 4u : 0u) | (dp->bilinear ? 8u : 0u)
	};
	ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)g_ops.cb_drag, 0, NULL, &cb, 0, 0);
	ID3D11ShaderResourceView *srvs[4] = { g_ops.s_below, g_ops.s_moved, g_ops.s_mask, g_ops.s_above };
	ID3D11DeviceContext_CSSetShader(ctx, g_ops.cs_drag, NULL, 0);
	ID3D11DeviceContext_CSSetConstantBuffers(ctx, 0, 1, &g_ops.cb_drag);
	ID3D11DeviceContext_CSSetShaderResources(ctx, 0, 4, srvs);
	ID3D11DeviceContext_CSSetUnorderedAccessViews(ctx, 0, 1, &g_ops.u_out, NULL);
	ID3D11DeviceContext_Dispatch(ctx, ((uint32_t)dp->w + 7u) / 8u, ((uint32_t)dp->h + 7u) / 8u, 1);
	ID3D11ShaderResourceView *null_s[4] = { NULL, NULL, NULL, NULL };
	ID3D11UnorderedAccessView *null_u = NULL;
	ID3D11DeviceContext_CSSetShaderResources(ctx, 0, 4, null_s);
	ID3D11DeviceContext_CSSetUnorderedAccessViews(ctx, 0, 1, &null_u, NULL);
	ok = readback_sbuf(ctx, g_ops.b_out, g_ops.b_stg, out_rgba, npix * 16);
	plat_rw_exclusive_done(&g_ops_lock);
	return ok;
}

/* ---- G2: GPU display pyramid box filter matching CPU mip_rows rounding exactly ---- */

static const char *HLSL_MIP_BOX =
"cbuffer MipCB : register(b0) { uint sw, sh, dw, dh; };\n"
"StructuredBuffer<uint> src_u8 : register(t0);\n"
"RWStructuredBuffer<uint> dst_u8 : register(u0);\n"
"[numthreads(8, 8, 1)]\n"
"void main(uint3 dtid : SV_DispatchThreadID) {\n"
"    if (dtid.x >= dw || dtid.y >= dh) return;\n"
"    uint x0 = min(dtid.x * 2u, sw - 1u), x1 = min(dtid.x * 2u + 1u, sw - 1u);\n"
"    uint y0 = min(dtid.y * 2u, sh - 1u), y1 = min(dtid.y * 2u + 1u, sh - 1u);\n"
"    uint a = src_u8[y0 * sw + x0], b = src_u8[y0 * sw + x1];\n"
"    uint c = src_u8[y1 * sw + x0], d = src_u8[y1 * sw + x1];\n"
"    uint r = (((a & 255u) + (b & 255u) + (c & 255u) + (d & 255u) + 2u) >> 2);\n"
"    uint g = ((((a >> 8) & 255u) + ((b >> 8) & 255u) + ((c >> 8) & 255u) + ((d >> 8) & 255u) + 2u) >> 2);\n"
"    uint bl = ((((a >> 16) & 255u) + ((b >> 16) & 255u) + ((c >> 16) & 255u) + ((d >> 16) & 255u) + 2u) >> 2);\n"
"    uint al = ((((a >> 24) & 255u) + ((b >> 24) & 255u) + ((c >> 24) & 255u) + ((d >> 24) & 255u) + 2u) >> 2);\n"
"    dst_u8[dtid.y * dw + dtid.x] = r | (g << 8) | (bl << 16) | (al << 24);\n"
"}\n";

bool plat_gpu_mip_downsample(PlatGpu *g, const uint8_t *src_rgba8, int sw, int sh,
	uint8_t *dst_rgba8, int dw, int dh) {
	if (!cphoto_env_on("CPHOTO_GPU_MIPS") || !g || !src_rgba8 || !dst_rgba8 || sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0)
		return false;
	void *vdev = NULL, *vctx = NULL;
	if (!plat_gpu_raw(g, &vdev, &vctx)) return false;
	ID3D11Device *dev = vdev;
	ID3D11DeviceContext *ctx = vctx;
	plat_rw_exclusive(&g_ops_lock);
	ops_ensure_dev(dev);
	if (!g_ops.cs_mip) g_ops.cs_mip = compile_cs(dev, HLSL_MIP_BOX, "main");
	size_t sn = (size_t)sw * (size_t)sh;
	size_t dn = (size_t)dw * (size_t)dh;
	bool ok = g_ops.cs_mip && ensure_cb(dev, &g_ops.cb_mip, 16) &&
		ensure_sbuf(dev, &g_ops.b_mip_in, &g_ops.s_mip_in, NULL, &g_ops.c_mip_in, sn, 4, false) &&
		ensure_sbuf(dev, &g_ops.b_mip_out, &g_ops.s_mip_out, &g_ops.u_mip_out, &g_ops.c_mip_out, dn, 4, true) &&
		ensure_staging(dev, &g_ops.b_stg, &g_ops.c_stg, dn * 4);
	if (!ok) { plat_rw_exclusive_done(&g_ops_lock); return false; }
	upload_sbuf(ctx, g_ops.b_mip_in, src_rgba8, sn * 4);
	uint32_t cb[4] = { (uint32_t)sw, (uint32_t)sh, (uint32_t)dw, (uint32_t)dh };
	ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)g_ops.cb_mip, 0, NULL, cb, 0, 0);
	ID3D11DeviceContext_CSSetShader(ctx, g_ops.cs_mip, NULL, 0);
	ID3D11DeviceContext_CSSetConstantBuffers(ctx, 0, 1, &g_ops.cb_mip);
	ID3D11DeviceContext_CSSetShaderResources(ctx, 0, 1, &g_ops.s_mip_in);
	ID3D11DeviceContext_CSSetUnorderedAccessViews(ctx, 0, 1, &g_ops.u_mip_out, NULL);
	ID3D11DeviceContext_Dispatch(ctx, ((uint32_t)dw + 7u) / 8u, ((uint32_t)dh + 7u) / 8u, 1);
	ID3D11ShaderResourceView *null_s = NULL;
	ID3D11UnorderedAccessView *null_u = NULL;
	ID3D11DeviceContext_CSSetShaderResources(ctx, 0, 1, &null_s);
	ID3D11DeviceContext_CSSetUnorderedAccessViews(ctx, 0, 1, &null_u, NULL);
	ok = readback_sbuf(ctx, g_ops.b_mip_out, g_ops.b_stg, dst_rgba8, dn * 4);
	plat_rw_exclusive_done(&g_ops_lock);
	return ok;
}
