/* D3D11 compute shader for Photo Look spatial passes (Detail: bilateral luminance/color NR,
 * hot-pixel removal, unsharp mask; Optical Vignette; Effects: post-crop vignette + film grain).
 * Reads pre-look tiles from a persistent GPU buffer (pre_buf), grades with the 3D LUT into
 * groupshared memory, runs the spatial filters, mixes with the ungraded backdrop, and writes
 * the final tiles into PlatGpuRes's out_buf. Matches adjust_look_spatial.c. */
#define PC_MEM_TAG MEM_MISC
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include "plat.h"
#include "base.h"
#include "trace/trace.h"
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <string.h>

#define LOOK_TILE_UINTS (256u * 256u)

extern void plat_gpu_res_d3d_handles(PlatGpuRes *r, void **dev, void **ctx, void **out_buf,
                                     void **out_uav, void **luts3d_srv, uint32_t *out_cap, PlatGpu **gpu);

static const char *HLSL_LOOK_SPATIAL =
"cbuffer LookParams : register(b0) {\n"
"    uint tiles_x, doc_w, doc_h, step;\n"
"    uint lut_idx, has_lut, sh_step, flags;\n"
"    float opt_vig, opt_vmid, nr_lum, nr_keep;\n"
"    float inv_2sig_l2, inv_2sig_c2, nr_kcol, sh_amt;\n"
"    float sh_det, sh_msk, vig, vig_lo;\n"
"    float inv_feath, vig_p, vig_inv_p, vig_vhi;\n"
"    uint vig_style, g_step, halo_r, pad0;\n"
"    float g_w0, g_w1, mix_str, pad1;\n"
"    uint v_shift, v_vx0, v_vy0, v_vw;\n"
"    uint v_vh, pad2, pad3, pad4;\n"
"};\n"
"StructuredBuffer<uint> pre_tiles : register(t0);\n"
"StructuredBuffer<uint> luts3d    : register(t1);\n"
"StructuredBuffer<uint2> tlist    : register(t2);\n"
"StructuredBuffer<uint> vtable    : register(t3);\n"
"RWStructuredBuffer<uint> out_tiles : register(u0);\n"
"float4 unpack_rgba(uint v) { return float4(v & 255u, (v >> 8) & 255u, (v >> 16) & 255u, v >> 24) / 255.0; }\n"
"uint pack_rgba(float4 c) {\n"
"    uint4 q = uint4(clamp(c * 255.0 + 0.5, 0.0, 255.0));\n"
"    return q.r | (q.g << 8) | (q.b << 16) | (q.a << 24);\n"
"}\n"
"float smooth01(float x) { x = saturate(x); return x * x * (3.0 - 2.0 * x); }\n"
"float luma(float3 c) { return 0.299 * c.r + 0.587 * c.g + 0.114 * c.b; }\n"
"float grain_hash(uint x, uint y) {\n"
"    uint h = x * 374761393u + y * 668265263u + 1442695041u;\n"
"    h = (h ^ (h >> 13)) * 1274126177u;\n"
"    h ^= (h >> 16);\n"
"    return float(h & 0xFFFFu) * (1.0 / 32767.5) - 1.0;\n"
"}\n"
"float3 sample_lut3d(uint idx, float3 c) {\n"
"    uint N = 33u; uint base = idx * (33u * 33u * 33u);\n"
"    float3 p = clamp(c, 0.0, 1.0) * 32.0;\n"
"    uint3 i0 = min(uint3(p), uint3(31u, 31u, 31u));\n"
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
"float4 fetch_pre(uint dx, uint dy) {\n"
"    uint sx = dx >> v_shift, sy = dy >> v_shift;\n"
"    uint vx = sx >> 8, vy = sy >> 8;\n"
"    if (vx < v_vx0 || vy < v_vy0 || vx >= v_vx0 + v_vw || vy >= v_vy0 + v_vh) return float4(0, 0, 0, 0);\n"
"    uint slot = vtable[(vy - v_vy0) * v_vw + (vx - v_vx0)];\n"
"    if (slot == 0xFFFFFFFFu) return float4(0, 0, 0, 0);\n"
"    return unpack_rgba(pre_tiles[slot * 65536u + (sy & 255u) * 256u + (sx & 255u)]);\n"
"}\n"
"float4 grade_pixel(float4 p, uint dx, uint dy) {\n"
"    if (p.a <= 0.0) return float4(0, 0, 0, 0);\n"
"    float3 c = (has_lut != 0u) ? sample_lut3d(lut_idx, p.rgb) : p.rgb;\n"
"    if ((flags & 32u) != 0u) {\n"
"        float hw = 0.5 * float(doc_w), hh = 0.5 * float(doc_h);\n"
"        float nx = (float(dx) + 0.5 - hw) / hw, ny = (float(dy) + 0.5 - hh) / hh;\n"
"        float vf = smooth01((sqrt(nx * nx + ny * ny) - (opt_vmid - 0.35)) / 0.70);\n"
"        c = saturate(c * max(0.0, 1.0 + opt_vig * vf * 0.75));\n"
"    }\n"
"    return float4(c, p.a);\n"
"}\n"
"groupshared float4 s_px[22][22];\n"
"[numthreads(16, 16, 1)]\n"
"void main(uint3 gid : SV_GroupID, uint3 tid : SV_GroupThreadID) {\n"
"    uint t = tlist[gid.z].x, out_s = tlist[gid.z].y;\n"
"    uint st = max(step, 1u);\n"
"    int R = int(min(halo_r, 3u));\n"
"    uint sw = uint(16 + 2 * R);\n"
"    uint lw = (doc_w + st - 1u) / st, lh = (doc_h + st - 1u) / st;\n"
"    int glx = int(((t % tiles_x) * 256u) / st + gid.x * 16u);\n"
"    int gly = int(((t / tiles_x) * 256u) / st + gid.y * 16u);\n"
"    uint total_s = sw * sw;\n"
"    for (uint idx = tid.y * 16u + tid.x; idx < total_s; idx += 256u) {\n"
"        uint sy = idx / sw, sx = idx - sy * sw;\n"
"        int cx = clamp(glx + int(sx) - R, 0, int(lw) - 1);\n"
"        int cy = clamp(gly + int(sy) - R, 0, int(lh) - 1);\n"
"        uint ddx = uint(cx) * st, ddy = uint(cy) * st;\n"
"        s_px[sy][sx] = grade_pixel(fetch_pre(ddx, ddy), ddx, ddy);\n"
"    }\n"
"    GroupMemoryBarrierWithGroupSync();\n"
"    uint lx = (gid.x * 16u + tid.x) * st, ly = (gid.y * 16u + tid.y) * st;\n"
"    if (lx >= 256u || ly >= 256u) return;\n"
"    uint X = (t % tiles_x) * 256u + lx, Y = (t / tiles_x) * 256u + ly;\n"
"    if (X >= doc_w || Y >= doc_h) return;\n"
"    float4 orig = fetch_pre(X, Y);\n"
"    float4 out_c = orig;\n"
"    if (orig.a > 0.0) {\n"
"        int sx = int(tid.x) + R, sy = int(tid.y) + R;\n"
"        float4 p = s_px[sy][sx];\n"
"        float3 c = p.rgb;\n"
"        [branch] if ((flags & 1u) != 0u) {\n"
"            float L0 = luma(p.rgb);\n"
"            float3 sum = float3(0,0,0), csum = float3(0,0,0), avg = float3(0,0,0);\n"
"            float wsum = 0.0, cwsum = 0.0;\n"
"            bool do_l = (flags & 2u) != 0u, do_c = (flags & 4u) != 0u, do_o = (flags & 8u) != 0u;\n"
"            for (int dy = -1; dy <= 1; dy++) {\n"
"                for (int dx = -1; dx <= 1; dx++) {\n"
"                    float4 nb = s_px[sy + dy][sx + dx];\n"
"                    if (nb.a <= 0.0) nb = p;\n"
"                    float Ln = luma(nb.rgb);\n"
"                    if (do_o) avg += nb.rgb * (1.0 / 9.0);\n"
"                    if (do_l) { float dl = Ln - L0; float wl = exp(-(dl * dl) * inv_2sig_l2); sum += nb.rgb * wl; wsum += wl; }\n"
"                    if (do_c) { float3 e = (nb.rgb - Ln) - (p.rgb - L0); float wc = exp(-dot(e, e) * inv_2sig_c2); csum += nb.rgb * wc; cwsum += wc; }\n"
"                }\n"
"            }\n"
"            if (do_o && abs(L0 - luma(avg)) > 0.28) c = avg;\n"
"            if (do_l) { float3 bl = sum / wsum; c = saturate(c + (luma(bl) - L0) * nr_lum * nr_keep); }\n"
"            if (do_c) { float3 m = csum / cwsum; float Lm = luma(m), Lc = luma(c); c = saturate(Lc + ((c - Lc) * (1.0 - nr_kcol) + (m - Lm) * nr_kcol)); }\n"
"        }\n"
"        [branch] if ((flags & 16u) != 0u) {\n"
"            float L0 = luma(p.rgb);\n"
"            int ks = int(sh_step);\n"
"            float4 n0, n1, n2, n3;\n"
"            if (ks <= R) {\n"
"                n0 = s_px[sy][sx - ks]; n1 = s_px[sy][sx + ks]; n2 = s_px[sy - ks][sx]; n3 = s_px[sy + ks][sx];\n"
"            } else {\n"
"                int lx0 = int(X / st), ly0 = int(Y / st);\n"
"                uint x_l = uint(clamp(lx0 - ks, 0, int(lw) - 1)) * st, x_r = uint(clamp(lx0 + ks, 0, int(lw) - 1)) * st;\n"
"                uint y_u = uint(clamp(ly0 - ks, 0, int(lh) - 1)) * st, y_d = uint(clamp(ly0 + ks, 0, int(lh) - 1)) * st;\n"
"                n0 = grade_pixel(fetch_pre(x_l, Y), x_l, Y); n1 = grade_pixel(fetch_pre(x_r, Y), x_r, Y);\n"
"                n2 = grade_pixel(fetch_pre(X, y_u), X, y_u); n3 = grade_pixel(fetch_pre(X, y_d), X, y_d);\n"
"            }\n"
"            float blurL = 0.25 * ((n0.a > 0.0 ? luma(n0.rgb) : L0) + (n1.a > 0.0 ? luma(n1.rgb) : L0) +\n"
"                                  (n2.a > 0.0 ? luma(n2.rgb) : L0) + (n3.a > 0.0 ? luma(n3.rgb) : L0));\n"
"            float diff = L0 - blurL;\n"
"            if (abs(diff) > sh_msk) c = saturate(c + diff * sh_amt * sh_det);\n"
"        }\n"
"        [branch] if ((flags & 64u) != 0u) {\n"
"            float nx = (float(X) + 0.5) * (2.0 / float(max(doc_w, 1u))) - 1.0;\n"
"            float ny = (float(Y) + 0.5) * (2.0 / float(max(doc_h, 1u))) - 1.0;\n"
"            float rad = ((flags & 128u) != 0u) ? sqrt(nx * nx + ny * ny)\n"
"                : pow(pow(abs(nx), vig_p) + pow(abs(ny), vig_p), vig_inv_p);\n"
"            float vf = smooth01((rad - vig_lo) * inv_feath);\n"
"            if (vig < 0.0) {\n"
"                float L = luma(c);\n"
"                float prot = (vig_style == 2u) ? 1.0 : (1.0 - vig_vhi * smooth01((L - 0.5) * 2.0));\n"
"                float mul = (vig_style == 2u) ? (1.0 - saturate(-vig * vf)) : max(0.0, 1.0 + vig * vf * prot);\n"
"                c *= mul;\n"
"            } else {\n"
"                float kv = vig * vf;\n"
"                c = saturate(c + (1.0 - c) * kv);\n"
"            }\n"
"        }\n"
"        [branch] if ((flags & 256u) != 0u) {\n"
"            uint gx = X / g_step, gy = Y / g_step;\n"
"            float gn = grain_hash(gx, gy) * g_w0 + grain_hash(X, Y) * g_w1;\n"
"            float L = luma(c);\n"
"            c = saturate(c + gn * (1.0 - abs(L * 2.0 - 1.0) * 0.45));\n"
"        }\n"
"        out_c = float4(orig.rgb + (c - orig.rgb) * mix_str, orig.a);\n"
"    }\n"
"    uint packed = pack_rgba(out_c);\n"
"    uint px = (X / st) & 255u, py = (Y / st) & 255u;\n"
"    out_tiles[out_s * 65536u + py * 256u + px] = packed;\n"
"}\n";

struct PlatGpuLook {
	ID3D11Device *dev;
	ID3D11ComputeShader *cs;
	ID3D11Buffer *cb, *pre_buf, *tlist_buf, *vtable_buf;
	ID3D11ShaderResourceView *pre_srv, *tlist_srv, *vtable_srv;
	uint32_t pre_cap, tlist_cap, vtable_cap;
};

static ID3DBlob *g_look_blob;

static ID3D11Buffer *look_sbuf(ID3D11Device *dev, UINT stride, UINT count, bool dyn, ID3D11ShaderResourceView **srv) {
	D3D11_BUFFER_DESC bd = { 0 };
	bd.ByteWidth = stride * count;
	bd.Usage = dyn ? D3D11_USAGE_DYNAMIC : D3D11_USAGE_DEFAULT;
	bd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
	bd.CPUAccessFlags = dyn ? D3D11_CPU_ACCESS_WRITE : 0;
	bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
	bd.StructureByteStride = stride;
	ID3D11Buffer *b = NULL;
	if (FAILED(ID3D11Device_CreateBuffer(dev, &bd, NULL, &b))) return NULL;
	D3D11_SHADER_RESOURCE_VIEW_DESC vd = { 0 };
	vd.Format = DXGI_FORMAT_UNKNOWN; vd.ViewDimension = D3D11_SRV_DIMENSION_BUFFER; vd.Buffer.NumElements = count;
	if (FAILED(ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)b, &vd, srv))) { ID3D11Buffer_Release(b); return NULL; }
	return b;
}

PlatGpuLook *plat_gpu_look_create(PlatGpuRes *res) {
	void *vdev = NULL, *vctx = NULL, *vob = NULL, *vou = NULL, *vl3 = NULL;
	uint32_t ocap = 0; PlatGpu *gpu = NULL;
	plat_gpu_res_d3d_handles(res, &vdev, &vctx, &vob, &vou, &vl3, &ocap, &gpu);
	if (!vdev || !gpu) return NULL;
	ID3D11Device *dev = (ID3D11Device *)vdev;
	plat_gpu_lock(gpu);
	if (!g_look_blob) {
		size_t len = strlen(HLSL_LOOK_SPATIAL), clen = 0;
		void *cached = NULL;
		if (plat_gpu_dxbc_load(HLSL_LOOK_SPATIAL, len, "main", "cs_5_0", &cached, &clen)) {
			if (SUCCEEDED(D3DCreateBlob(clen, &g_look_blob))) memcpy(ID3D10Blob_GetBufferPointer(g_look_blob), cached, clen);
			pc_free(cached);
		}
	}
	if (!g_look_blob) { /* ~0.6 s, once per version of the shader */
		size_t len = strlen(HLSL_LOOK_SPATIAL);
		ID3DBlob *err = NULL;
		HRESULT hr = D3DCompile(HLSL_LOOK_SPATIAL, len, NULL, NULL, NULL, "main", "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &g_look_blob, &err);
		if (err) ID3D10Blob_Release(err);
		if (FAILED(hr) || !g_look_blob) { plat_gpu_unlock(gpu); return NULL; }
		plat_gpu_dxbc_save(HLSL_LOOK_SPATIAL, len, "main", "cs_5_0", ID3D10Blob_GetBufferPointer(g_look_blob), ID3D10Blob_GetBufferSize(g_look_blob));
	}
	ID3D11ComputeShader *cs = NULL;
	if (FAILED(ID3D11Device_CreateComputeShader(dev, ID3D10Blob_GetBufferPointer(g_look_blob),
	                                            ID3D10Blob_GetBufferSize(g_look_blob), NULL, &cs))) {
		plat_gpu_unlock(gpu); return NULL;
	}
	D3D11_BUFFER_DESC cbd = { sizeof(GpuLookParams), D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0 };
	ID3D11Buffer *cb = NULL;
	if (FAILED(ID3D11Device_CreateBuffer(dev, &cbd, NULL, &cb))) {
		ID3D11ComputeShader_Release(cs); plat_gpu_unlock(gpu); return NULL;
	}
	plat_gpu_unlock(gpu);
	PlatGpuLook *lk = (PlatGpuLook *)pc_calloc(1, sizeof *lk, MEM_CACHE);
	lk->dev = dev; lk->cs = cs; lk->cb = cb;
	return lk;
}

void plat_gpu_look_destroy(PlatGpuLook *lk) {
	if (!lk) return;
	if (lk->pre_srv) ID3D11ShaderResourceView_Release(lk->pre_srv);
	if (lk->pre_buf) ID3D11Buffer_Release(lk->pre_buf);
	if (lk->tlist_srv) ID3D11ShaderResourceView_Release(lk->tlist_srv);
	if (lk->tlist_buf) ID3D11Buffer_Release(lk->tlist_buf);
	if (lk->vtable_srv) ID3D11ShaderResourceView_Release(lk->vtable_srv);
	if (lk->vtable_buf) ID3D11Buffer_Release(lk->vtable_buf);
	if (lk->cb) ID3D11Buffer_Release(lk->cb);
	if (lk->cs) ID3D11ComputeShader_Release(lk->cs);
	pc_free(lk);
}

bool plat_gpu_look_copy_pre(PlatGpuLook *lk, PlatGpuRes *res, const PlatGpuLookPart *parts, int n) {
	if (!lk || !res || !parts || n <= 0) return false;
	void *vdev = NULL, *vctx = NULL, *vob = NULL, *vou = NULL, *vl3 = NULL;
	uint32_t ocap = 0; PlatGpu *gpu = NULL;
	plat_gpu_res_d3d_handles(res, &vdev, &vctx, &vob, &vou, &vl3, &ocap, &gpu);
	if (!vob || !vctx || !gpu || ocap == 0) return false;
	ID3D11DeviceContext *ctx = (ID3D11DeviceContext *)vctx;
	ID3D11Resource *out_res = (ID3D11Resource *)vob;
	plat_gpu_lock(gpu);
	if (lk->pre_cap < ocap || !lk->pre_buf) {
		ID3D11ShaderResourceView *nsrv = NULL;
		ID3D11Buffer *nbuf = look_sbuf(lk->dev, 4, ocap * LOOK_TILE_UINTS, false, &nsrv);
		if (!nbuf) { plat_gpu_unlock(gpu); return false; }
		if (lk->pre_buf && lk->pre_cap > 0) {
			D3D11_BOX box = { 0, 0, 0, lk->pre_cap * LOOK_TILE_UINTS * 4u, 1, 1 };
			ID3D11DeviceContext_CopySubresourceRegion(ctx, (ID3D11Resource *)nbuf, 0, 0, 0, 0, (ID3D11Resource *)lk->pre_buf, 0, &box);
		}
		if (lk->pre_srv) ID3D11ShaderResourceView_Release(lk->pre_srv);
		if (lk->pre_buf) ID3D11Buffer_Release(lk->pre_buf);
		lk->pre_buf = nbuf; lk->pre_srv = nsrv; lk->pre_cap = ocap;
	}
	if (!lk->pre_buf) { plat_gpu_unlock(gpu); return false; }
	uint32_t tb = LOOK_TILE_UINTS * 4u;
	for (int i = 0; i < n; i++) {
		const PlatGpuLookPart *p = &parts[i];
		if (p->slot >= ocap) continue;
		bool whole = p->size == 256; /* one run of memory, a smaller part is one per row */
		uint32_t len = whole ? tb : (uint32_t)p->size * 4u;
		for (int y = 0; y < (whole ? 1 : p->size); y++) {
			uint32_t off = p->slot * tb + ((uint32_t)(p->y + y) * 256u + (uint32_t)p->x) * 4u;
			D3D11_BOX box = { off, 0, 0, off + len, 1, 1 };
			ID3D11DeviceContext_CopySubresourceRegion(ctx, (ID3D11Resource *)lk->pre_buf, 0, off, 0, 0, out_res, 0, &box);
		}
	}
	plat_gpu_unlock(gpu);
	return true;
}

bool plat_gpu_look_dispatch(PlatGpuLook *lk, PlatGpuRes *res, const GpuLookParams *p,
                            const uint32_t *tlist, const uint32_t *out_slots, int ntlist,
                            const uint32_t *vtable, int nvtable) {
	if (!lk || !res || !p || !tlist || !out_slots || ntlist <= 0 || !vtable || nvtable <= 0 || !lk->pre_srv) return false;
	void *vdev = NULL, *vctx = NULL, *vob = NULL, *vou = NULL, *vl3 = NULL;
	uint32_t ocap = 0; PlatGpu *gpu = NULL;
	plat_gpu_res_d3d_handles(res, &vdev, &vctx, &vob, &vou, &vl3, &ocap, &gpu);
	if (!vctx || !vou || !gpu) return false;
	ID3D11DeviceContext *ctx = (ID3D11DeviceContext *)vctx;
	ID3D11UnorderedAccessView *out_uav = (ID3D11UnorderedAccessView *)vou;
	plat_gpu_lock(gpu);
	if ((uint32_t)ntlist > lk->tlist_cap || !lk->tlist_buf) {
		if (lk->tlist_srv) { ID3D11ShaderResourceView_Release(lk->tlist_srv); lk->tlist_srv = NULL; }
		if (lk->tlist_buf) { ID3D11Buffer_Release(lk->tlist_buf); lk->tlist_buf = NULL; }
		uint32_t nc = (uint32_t)ntlist < 256u ? 256u : (uint32_t)ntlist * 2u;
		lk->tlist_buf = look_sbuf(lk->dev, sizeof(uint32_t) * 2u, nc, true, &lk->tlist_srv);
		lk->tlist_cap = lk->tlist_buf ? nc : 0;
	}
	if ((uint32_t)nvtable > lk->vtable_cap || !lk->vtable_buf) {
		if (lk->vtable_srv) { ID3D11ShaderResourceView_Release(lk->vtable_srv); lk->vtable_srv = NULL; }
		if (lk->vtable_buf) { ID3D11Buffer_Release(lk->vtable_buf); lk->vtable_buf = NULL; }
		uint32_t nc = (uint32_t)nvtable < 256u ? 256u : (uint32_t)nvtable * 2u;
		lk->vtable_buf = look_sbuf(lk->dev, sizeof(uint32_t), nc, true, &lk->vtable_srv);
		lk->vtable_cap = lk->vtable_buf ? nc : 0;
	}
	if (!lk->tlist_buf || !lk->vtable_buf) { plat_gpu_unlock(gpu); return false; }
	D3D11_MAPPED_SUBRESOURCE m;
	if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)lk->tlist_buf, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
		uint32_t *dst = (uint32_t *)m.pData;
		for (int i = 0; i < ntlist; i++) { dst[i * 2] = tlist[i]; dst[i * 2 + 1] = out_slots[i]; }
		ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)lk->tlist_buf, 0);
	}
	if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)lk->vtable_buf, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
		memcpy(m.pData, vtable, (size_t)nvtable * sizeof(uint32_t));
		ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)lk->vtable_buf, 0);
	}
	if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)lk->cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
		memcpy(m.pData, p, sizeof *p);
		ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)lk->cb, 0);
	}
	ID3D11ShaderResourceView *srvs[4] = { lk->pre_srv, (ID3D11ShaderResourceView *)vl3, lk->tlist_srv, lk->vtable_srv };
	ID3D11DeviceContext_CSSetShader(ctx, lk->cs, NULL, 0);
	ID3D11DeviceContext_CSSetConstantBuffers(ctx, 0, 1, &lk->cb);
	ID3D11DeviceContext_CSSetShaderResources(ctx, 0, 4, srvs);
	ID3D11DeviceContext_CSSetUnorderedAccessViews(ctx, 0, 1, &out_uav, NULL);
	uint32_t st = p->step > 0 ? p->step : 1u;
	UINT gxy = st >= 16u ? 1u : (UINT)(16u / st);
	int ts = plat_gpu_timer_begin(gpu, GPU_TIMER_COMPOSE);
	ID3D11DeviceContext_Dispatch(ctx, gxy, gxy, (UINT)ntlist);
	plat_gpu_timer_end(gpu, ts);
	ID3D11UnorderedAccessView *nu = NULL;
	ID3D11ShaderResourceView *ns[4] = { 0 };
	ID3D11DeviceContext_CSSetUnorderedAccessViews(ctx, 0, 1, &nu, NULL);
	ID3D11DeviceContext_CSSetShaderResources(ctx, 0, 4, ns);
	plat_gpu_unlock(gpu);
	return true;
}
