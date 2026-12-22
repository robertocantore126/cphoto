/* Resident-tile D3D11 GPU compositor (A3): keeps layer tiles resident in VRAM structured
 * buffers, composites dirty document tiles with full blend/mask/clip/group/LUT support,
 * and presents the viewport directly from the resident composite without CPU readback. */
#define PC_MEM_TAG MEM_MISC
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include "plat.h"
#include "base.h"
#include "trace/trace.h"
#include "plat_gpu_res_hlsl.h"
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <stdio.h>
#include <string.h>

#define RES_TPB 2560u
#define RES_MAX_BUFS 16u
#define RES_TILE_UINTS (256u * 256u)
#define RES_MAX_LUTS 1024u /* = CG_LUT_SLOTS in compose_gpu.c */
#define RES_LUT3D_SZ 33u

static const char *HLSL_RES_HEAD =
"cbuffer ResParams : register(b0) {\n"
"    uint tiles_x; uint doc_w; uint doc_h; uint step;\n"
"    float tf_m0; float tf_m1; float tf_m2; float tf_m3;\n"
"    float tf_m4; float tf_m5; float tf_m6; float tf_m7;\n"
"    float tf_m8; float tf_front; float tf_p0; float tf_p1;\n"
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
"StructuredBuffer<uint> tf_tex : register(t21);\n"
"RWStructuredBuffer<uint> out_tiles : register(u0);\n"
"uint fetch(uint b, uint o) {\n"
"    [branch] switch (b) {\n"
"    case 0: return B0[o];   case 1: return B1[o];   case 2: return B2[o];   case 3: return B3[o];\n"
"    case 4: return B4[o];   case 5: return B5[o];   case 6: return B6[o];   case 7: return B7[o];\n"
"    case 8: return B8[o];   case 9: return B9[o];   case 10: return B10[o]; case 11: return B11[o];\n"
"    case 12: return B12[o]; case 13: return B13[o]; case 14: return B14[o]; default: return B15[o];\n"
"    }\n"
"}\n"
"float fetch_g8(uint b, uint ps, uint pix) {\n"
"    uint v = fetch(b, (ps >> 2) * 65536u + (ps & 3u) * 16384u + (pix >> 2));\n"
"    return float((v >> ((pix & 3u) * 8u)) & 255u) / 255.0;\n"
"}\n"
"float4 unpack_rgba(uint v) { return float4(v & 255u, (v >> 8) & 255u, (v >> 16) & 255u, v >> 24) / 255.0; }\n"
"uint pack_rgba(float4 c) {\n"
"    uint4 q = uint4(clamp(c * 255.0 + 0.5, 0.0, 255.0));\n"
"    return q.r | (q.g << 8) | (q.b << 16) | (q.a << 24);\n"
"}\n"
"float4 fetch_shifted(uint q00, uint q10, uint q01, uint q11, uint lx, uint ly, uint p2) {\n"
"    uint px = lx + (p2 & 255u), py = ly + ((p2 >> 8) & 255u);\n"
"    uint qi = ((py >> 8) << 1) | (px >> 8);\n"
"    uint r = (qi == 0u) ? q00 : ((qi == 1u) ? q10 : ((qi == 2u) ? q01 : q11));\n"
"    if (r == 0xFFFFFFFFu) return float4(0, 0, 0, 0);\n"
"    return unpack_rgba(fetch(r >> 16, (r & 0xFFFFu) * 65536u + (py & 255u) * 256u + (px & 255u))); }\n"
"float4 fetch_mip(uint b, uint s, uint p0, uint lx, uint ly) { uint l = p0 & 7u, sub = p0 >> 8, d = 256u >> l; return unpack_rgba(fetch(b, s * 65536u + sub * d * d + (ly >> l) * d + (lx >> l))); }\n";

static const char *HLSL_RES_MAIN =
"float dissolve_noise(uint x, uint y) {\n"
"    uint h = (x * 0x9E3779B1u) ^ (y * 0x85EBCA77u);\n"
"    h ^= h >> 15; h *= 0x2C1B3C6Du; h ^= h >> 12;\n"
"    return float(h & 0xFFFFu) / 65535.0;\n"
"}\n"
"float4 over_blend(float4 d, float4 s, uint blend, float as_eff, uint X, uint Y, bool atop) {\n"
"    if (as_eff <= 0.0) return d;\n"
"    [branch] if (blend >= 38u) {\n"
"        if (atop) {\n"
"            if (blend == 38u) return float4(comp_color_erase(d, s, as_eff).rgb, d.a);\n"
"            if (blend == 41u) return float4(lerp(d.rgb, s.rgb, as_eff), d.a);\n"
"            return d;\n"
"        }\n"
"        if (blend == 38u) return comp_color_erase(d, s, as_eff);\n"
"        if (blend == 39u) return float4(d.rgb, d.a * (1.0 - as_eff));\n"
"        if (blend == 40u) { float ao = as_eff + (1.0 - as_eff) * d.a; return ao <= 0.0 ? float4(0,0,0,0) : float4(lerp(s.rgb, d.rgb, d.a / ao), ao); }\n"
"        if (blend == 41u) { float ao = min(d.a, 1.0 - as_eff) + as_eff; return ao <= 0.0 ? d : float4(lerp(d.rgb, s.rgb, as_eff / ao), ao); }\n"
"        return float4(d.rgb, max(d.a - as_eff, 0.0));\n"
"    }\n"
"    [branch] if (blend == 2u) { as_eff = dissolve_noise(X, Y) < as_eff ? 1.0 : 0.0; if (as_eff <= 0.0) return d; }\n"
"    float ab = d.a;\n"
"    float3 b = s.rgb;\n"
"    [branch] if (blend > 2u && (atop || ab > 0.0)) b = blend_rgb3(blend, d.rgb, s.rgb);\n"
"    if (atop) return float4(lerp(d.rgb, b, as_eff), ab);\n"
"    float ao = as_eff + ab * (1.0 - as_eff);\n"
"    if (ao <= 0.0) return float4(0, 0, 0, 0);\n"
"    if (ab <= 0.0) return float4(s.rgb, ao);\n"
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
"    uint N = 33u; uint base = lut_idx * (33u * 33u * 33u);\n"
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
"[numthreads(16, 16, 1)]\n"
"void main(uint3 gid : SV_GroupID, uint3 tid : SV_GroupThreadID) {\n"
"    uint t = tlist[gid.z];\n"
"    uint st = max(step, 1u);\n"
"    uint lx = (gid.x * 16u + tid.x) * st, ly = (gid.y * 16u + tid.y) * st;\n"
"    if (lx >= 256u || ly >= 256u) return;\n"
"    uint X = (t % tiles_x) * 256u + lx, Y = (t / tiles_x) * 256u + ly;\n"
"    if (X >= doc_w || Y >= doc_h) return;\n"
/* base_a < 0 means "no clipping base loaded" (compose_ref.h base_loaded == false): a layer clipped
 * there composes unclipped. Flags: bit0 mask, bit1 clipped, bit2 pass-through group, bit3 solid
 * (buf holds packed RGBA), bit4 effect plane (never becomes the clipping base). */
"    float4 d = float4(0, 0, 0, 0); float base_a = -1.0;\n"
"    float4 stk_d[9]; float stk_ba[9]; int stk_ko[9]; int sp = 0, cur_ko = -1;\n"
"    float4 isrc = float4(0, 0, 0, 0); float ishape = 0.0;\n"
"    uint4 bif_s = uint4(0xFFFF0000u, 0xFFFF0000u, 0xFFFF0000u, 0xFFFF0000u), bif_d = bif_s;\n"
"    uint pix = ly * 256u + lx;\n"
"    uint2 rg = ranges[gid.z];\n"
"    for (uint e = rg.x; e < rg.x + rg.y; e++) {\n"
"        GpuResEntry en = entries[e];\n"
"        if (en.op == 10u) { bif_s = uint4(en.buf, en.blend, en.mask_slot, en.p0); bif_d = uint4(en.slot, en.mask_buf, en.lut_idx, en.p1); continue; }\n"
"        float m = (en.flags & 1u) != 0u ? ((en.flags & 32u) != 0u ? fetch_g8(en.mask_buf, en.mask_slot, pix)\n"
"            : float(fetch(en.mask_buf, en.mask_slot * 65536u + pix) >> 24) / 255.0) : 1.0;\n"
"        bool clipped = (en.flags & 2u) != 0u && base_a >= 0.0;\n"
"        if (en.op == 2u) {\n"
"            if (sp < 9) { stk_d[sp] = d; stk_ba[sp] = base_a; stk_ko[sp] = cur_ko; if ((en.flags & 4u) == 0u) cur_ko = sp; sp++; }\n"
"            if ((en.flags & 4u) == 0u) d = float4(0, 0, 0, 0);\n"
"            base_a = -1.0;\n"
"            continue;\n"
"        }\n"
"        if (en.op == 11u) { float ga = d.a * m; if (sp > 0) { sp--; d = stk_d[sp]; cur_ko = stk_ko[sp]; } base_a = ga; continue; }\n"
"        if (en.op == 4u || en.op == 5u || en.op == 6u) {\n"
"            if ((en.flags & 2u) == 0u) base_a = -1.0;\n"
"            if (d.a <= 0.0) continue;\n"
"            float w = en.opacity * m; if (clipped) w *= base_a;\n"
"            if (w <= 0.0) continue;\n"
"            float3 adj;\n"
"            if (en.op == 6u) {\n"
"                float3 q = floor(clamp(d.rgb, 0.0, 1.0) * 255.0 + 0.5);\n"
"                float v = (30.0 * q.r + 59.0 * q.g + 11.0 * q.b > 100.0 * float(en.p0) - 50.0) ? 1.0 : 0.0;\n"
"                adj = float3(v, v, v);\n"
"            } else {\n"
"                adj = (en.op == 4u) ? sample_lut1d(en.lut_idx, d.rgb) : sample_lut3d(en.lut_idx, d.rgb);\n"
"            }\n"
"            d = over_blend(d, float4(adj, 1.0), en.blend, w, X, Y, true);\n"
"            continue;\n"
"        }\n"
"        float4 b_dst = d; float4 b_src = float4(0, 0, 0, 0); float b_as = 0.0; bool to_isrc = false;\n"
"        if (en.op == 3u) {\n"
"            float4 gd = d; float4 pd = float4(0, 0, 0, 0); float pba = -1.0;\n"
"            if (sp > 0) { sp--; pd = stk_d[sp]; pba = stk_ba[sp]; cur_ko = stk_ko[sp]; }\n"
"            bool gclip = (en.flags & 2u) != 0u && pba >= 0.0;\n"
"            if ((en.flags & 4u) != 0u) {\n"
"                float mw = en.opacity * m * (gclip ? pba : 1.0);\n"
"                if (mw > 0.0) {\n"
"                    float na = pd.a + (gd.a - pd.a) * mw;\n"
"                    d = na <= 0.0 ? float4(0, 0, 0, 0)\n"
"                        : float4(saturate((pd.rgb * pd.a + (gd.rgb * gd.a - pd.rgb * pd.a) * mw) / na), na);\n"
"                } else d = pd;\n"
"                base_a = ((en.flags & 2u) != 0u) ? pba : -1.0;\n"
"                continue;\n"
"            }\n"
"            b_dst = pd; b_src = gd; b_as = gd.a * m;\n"
"            if ((en.flags & 2u) == 0u) base_a = b_as; else { base_a = pba; if (gclip) b_as *= pba; }\n"
"            b_as *= en.opacity;\n"
"        } else if (en.op == 9u) {\n"
"            b_src = isrc; b_as = isrc.a * min(ishape, 1.0) * m;\n"
"            if ((en.flags & 2u) == 0u) base_a = ishape * m; else if (clipped) b_as *= base_a;\n"
"            b_as *= en.opacity;\n"
"        } else {\n"
"            float4 s = ((en.flags & 8u) != 0u) ? unpack_rgba(en.buf)\n"
"                : ((en.flags & 512u) != 0u) ? fetch_tf(en.buf, en.slot, en.p0, en.p1, en.p2, X, Y)\n"
"                : ((en.flags & 128u) != 0u) ? fetch_shifted(en.buf, en.slot, en.p0, en.p1, lx, ly, en.p2)\n"
"                : ((en.flags & 4096u) != 0u) ? fetch_mip(en.buf, en.slot, en.p0, lx, ly)\n"
"                : ((en.flags & 64u) != 0u) ? float4(unpack_rgba(en.p2).rgb, fetch_g8(en.buf, en.slot, pix))\n"
"                : unpack_rgba(fetch(en.buf, en.slot * 65536u + pix));\n"
"            if (en.op == 7u) {\n"
"                ishape = s.a;\n"
"                isrc = float4(s.rgb, ishape > 0.5 / 255.0 ? asfloat(en.p0) : 0.0);\n"
"                continue;\n"
"            }\n"
"            if (en.op == 8u) {\n"
"                if (en.p1 != 0u) s.a = ishape > 0.5 / 255.0 ? 1.0 : 0.0;\n"
"                b_dst = isrc; b_src = s; b_as = s.a * en.opacity; to_isrc = true;\n"
"            } else {\n"
"                float sa = s.a * m;\n"
"                if ((en.flags & 16u) != 0u) { if (clipped) sa *= base_a; }\n"
"                else if ((en.flags & 2u) == 0u) base_a = sa; else if (clipped) sa *= base_a;\n"
"                b_src = s; b_as = sa * en.opacity;\n"
"            }\n"
"        }\n"
"        if ((en.flags & 3072u) != 0u) { d = ko_apply(d, ((en.flags & 2048u) != 0u) ? float4(0,0,0,0) : (cur_ko >= 0 ? stk_d[cur_ko] : float4(0,0,0,0)), b_as); continue; }\n"
"        [branch] if ((en.flags & 256u) != 0u && b_as > 0.0) b_as *= bif_eval(b_src.rgb, b_dst.rgb, bif_s, bif_d);\n"
"        float4 res_px = over_blend(b_dst, b_src, en.blend, b_as, X, Y, false);\n"
"        if (to_isrc) isrc = res_px; else d = res_px;\n"
"    }\n"
"    uint packed = pack_rgba(d);\n"
"    [branch] if (st == 1u) {\n"
"        out_tiles[t * 65536u + pix] = packed;\n"
"    } else {\n"
"        uint y1 = min(ly + st, 256u), x1 = min(lx + st, 256u), tbase = t * 65536u;\n"
"        for (uint yy = ly; yy < y1; yy++)\n"
"            for (uint xx = lx; xx < x1; xx++)\n"
"                out_tiles[tbase + yy * 256u + xx] = packed;\n"
"    }\n"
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
"RWTexture2D<float4> dst_tex : register(u0);\n" /* the presenter's R32G32B32A32_FLOAT view texture */
"float4 sample_pm(uint ix, uint iy) {\n"
"    uint tx = ix >> 8, ty = iy >> 8, lx = ix & 255u, ly = iy & 255u;\n"
"    uint v = out_tiles[(ty * v_tiles_x + tx) * 65536u + ly * 256u + lx];\n"
"    float4 c = float4(v & 255u, (v >> 8) & 255u, (v >> 16) & 255u, v >> 24) / 255.0;\n"
"    return float4(c.rgb * c.a, c.a);\n"
"}\n"
"[numthreads(16, 16, 1)]\n"
"void main(uint3 tid : SV_DispatchThreadID) {\n"
"    if (tid.x >= v_dst_w || tid.y >= v_dst_h) return;\n"
"    float dx = v_pan_x + (float(tid.x) + 0.5) * v_inv_zoom;\n"
"    float dy = v_pan_y + (float(tid.y) + 0.5) * v_inv_zoom;\n"
"    if (dx < 0.0 || dy < 0.0 || dx >= float(v_doc_w) || dy >= float(v_doc_h)) {\n"
"        dst_tex[tid.xy] = v_bg_col; return;\n"
"    }\n"
"    float4 pm;\n"
"    [branch] if (v_inv_zoom > 1.0) {\n"
"        uint st = max(v_p0, 1u); float fs = float(st);\n"
"        float gx = max(dx - 0.5 * fs, 0.0) / fs, gy = max(dy - 0.5 * fs, 0.0) / fs;\n"
"        uint x0 = min((uint)gx * st, v_doc_w - 1u), y0 = min((uint)gy * st, v_doc_h - 1u);\n"
"        uint x1 = min(x0 + st, v_doc_w - 1u), y1 = min(y0 + st, v_doc_h - 1u);\n"
"        float tx = frac(gx), ty = frac(gy);\n"
"        float4 p00 = sample_pm(x0, y0), p10 = sample_pm(x1, y0);\n"
"        float4 p01 = sample_pm(x0, y1), p11 = sample_pm(x1, y1);\n"
"        pm = lerp(lerp(p00, p10, tx), lerp(p01, p11, tx), ty);\n"
"    } else {\n"
"        pm = sample_pm(min((uint)dx, v_doc_w - 1u), min((uint)dy, v_doc_h - 1u));\n"
"    }\n"
"    uint cs = max(v_checker_sz, 1u);\n"
"    float chk = (((tid.x / cs) + (tid.y / cs)) & 1u) != 0u ? 0.80 : 0.96;\n"
"    float3 rgb = pm.rgb + float3(chk, chk, chk) * (1.0 - pm.a);\n"
"    dst_tex[tid.xy] = float4(rgb, 1.0);\n"
"}\n";

typedef struct {
	ID3D11Buffer *buf; ID3D11ShaderResourceView *srv;
	uint8_t used[RES_TPB], g8_mask[RES_TPB];
	uint32_t count, cap, next_hint, gray_partial;
} ResPoolBuf;

static const uint32_t POOL_CAPS[RES_MAX_BUFS] = {
	256, 512, 1024, 2560, 2560, 2560, 2560, 2560,
	2560, 2560, 2560, 2560, 2560, 2560, 2560, 2560
};

struct PlatGpuRes {
	PlatGpu *gpu;
	ID3D11Device *dev;
	ID3D11DeviceContext *ctx;
	ID3D11ComputeShader *cs_comp, *cs_view;
	ID3D11Buffer *cb_comp, *cb_view;
	ResPoolBuf pool[RES_MAX_BUFS];
	uint32_t nbufs, max_slots_vram;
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
	ID3D11Buffer *upload_buf; uint32_t upload_off, upload_ring;
	bool up_batch; uint8_t *up_ptr; int up_n;
	struct { uint32_t buf, dst_off, ring_off, bytes; } up_ops[512];
	ID3D11Buffer *tf_buf; ID3D11ShaderResourceView *tf_srv; uint32_t tf_cap;
	float tf_inv[9], tf_front;
};

static ID3D11Buffer *res_sbuf_ex(ID3D11Device *dev, UINT stride, UINT count, bool uav, bool dyn,
                                 ID3D11ShaderResourceView **srv, ID3D11UnorderedAccessView **uv) {
	if (stride == 0 || count == 0 || (uint64_t)stride * (uint64_t)count > (2ULL << 30)) return NULL;
	D3D11_BUFFER_DESC bd = { 0 };
	bd.ByteWidth = stride * count;
	bd.Usage = dyn ? D3D11_USAGE_DYNAMIC : D3D11_USAGE_DEFAULT;
	bd.BindFlags = D3D11_BIND_SHADER_RESOURCE | (uav ? D3D11_BIND_UNORDERED_ACCESS : 0);
	bd.CPUAccessFlags = dyn ? D3D11_CPU_ACCESS_WRITE : 0;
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
		if (FAILED(ID3D11Device_CreateUnorderedAccessView(dev, (ID3D11Resource *)b, &ud, uv))) { if (srv && *srv) { ID3D11ShaderResourceView_Release(*srv); *srv = NULL; } ID3D11Buffer_Release(b); return NULL; }
	}
	return b;
}

static ID3D11Buffer *res_sbuf(ID3D11Device *dev, UINT stride, UINT count, bool uav,
                              ID3D11ShaderResourceView **srv, ID3D11UnorderedAccessView **uv) { return res_sbuf_ex(dev, stride, count, uav, false, srv, uv); }
static ID3D11Buffer *res_dyn_sbuf(ID3D11Device *dev, UINT stride, UINT count, ID3D11ShaderResourceView **srv) { return res_sbuf_ex(dev, stride, count, false, true, srv, NULL); }

/* D3DCompile of the compositor takes ~3.6 s: compile once per process and keep the bytecode
 * (*cache), so later instances only create the shader object. */
static ID3D11ComputeShader *compile_cs(ID3D11Device *dev, const char *src, size_t len, ID3DBlob **cache) {
	if (!*cache) {
		void *cached = NULL; size_t cached_len = 0; ID3DBlob *blob = NULL, *err = NULL;
		if (plat_gpu_dxbc_load(src, len, "main", "cs_5_0", &cached, &cached_len)) {
			if (SUCCEEDED(D3DCreateBlob(cached_len, &blob))) memcpy(ID3D10Blob_GetBufferPointer(blob), cached, cached_len);
			xfree(cached);
		}
		if (!blob) {
			if (FAILED(D3DCompile(src, len, NULL, NULL, NULL, "main", "cs_5_0", 0, 0, &blob, &err))) {
				if (err) { fprintf(stderr, "plat_gpu_res: shader compile failed: %s\n", (const char *)ID3D10Blob_GetBufferPointer(err)); ID3D10Blob_Release(err); }
				return NULL;
			}
			plat_gpu_dxbc_save(src, len, "main", "cs_5_0", ID3D10Blob_GetBufferPointer(blob), ID3D10Blob_GetBufferSize(blob));
		}
		*cache = blob;
	}
	ID3D11ComputeShader *cs = NULL;
	ID3D11Device_CreateComputeShader(dev, ID3D10Blob_GetBufferPointer(*cache), ID3D10Blob_GetBufferSize(*cache), NULL, &cs);
	return cs;
}
PlatGpuRes *plat_gpu_res_create(PlatGpu *g) {
	void *dv = NULL, *cv = NULL;
	if (!plat_gpu_raw(g, &dv, &cv) || !dv || !cv) return NULL;
	PlatGpuRes *r = (PlatGpuRes *)pc_calloc(1, sizeof *r, MEM_MISC);
	r->gpu = g; r->dev = (ID3D11Device *)dv; r->ctx = (ID3D11DeviceContext *)cv;
	uint64_t vb = plat_gpu_vram_bytes(g), pm = plat_physical_memory();
	uint64_t cap_b = (vb * 50ULL) / 100ULL;
	if (pm > 0 && ((pm * 15ULL) / 100ULL) < cap_b) cap_b = (pm * 15ULL) / 100ULL;
	uint64_t ms = cap_b / ((uint64_t)RES_TILE_UINTS * 4ULL);
	uint32_t hard = plat_gpu_res_max_slots();
	r->max_slots_vram = ms < 1024ULL ? 1024u : (ms > hard ? hard : (uint32_t)ms);

	size_t slen = strlen(HLSL_RES_HEAD) + strlen(HLSL_RES_TF_FN) + strlen(HLSL_RES_BLEND) + strlen(HLSL_RES_MAIN) + 4;
	char *src = (char *)pc_alloc(slen, MEM_SCRATCH);
	snprintf(src, slen, "%s%s%s%s", HLSL_RES_HEAD, HLSL_RES_TF_FN, HLSL_RES_BLEND, HLSL_RES_MAIN);
	static ID3DBlob *s_comp_blob, *s_view_blob;
	r->cs_comp = compile_cs(r->dev, src, strlen(src), &s_comp_blob);
	pc_free(src);
	r->cs_view = compile_cs(r->dev, HLSL_RES_VIEW, strlen(HLSL_RES_VIEW), &s_view_blob);
	if (!r->cs_comp || !r->cs_view) { plat_gpu_res_destroy(r); return NULL; }

	D3D11_BUFFER_DESC cbd = { 0 };
	cbd.ByteWidth = 64; cbd.Usage = D3D11_USAGE_DYNAMIC;
	cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER; cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
	ID3D11Device_CreateBuffer(r->dev, &cbd, NULL, &r->cb_comp);
	ID3D11Device_CreateBuffer(r->dev, &cbd, NULL, &r->cb_view);

	r->luts1d_buf = res_sbuf(r->dev, 4, RES_MAX_LUTS * 256u, false, &r->luts1d_srv, NULL);
	r->upload_ring = CPHOTO_SW(CPHOTO_OLD_UPLOAD_RING) ? (16u << 20) : (32u << 20);
	D3D11_BUFFER_DESC ubd = { r->upload_ring, D3D11_USAGE_DYNAMIC, D3D11_BIND_SHADER_RESOURCE, D3D11_CPU_ACCESS_WRITE, 0, 0 };
	if (FAILED(ID3D11Device_CreateBuffer(r->dev, &ubd, NULL, &r->upload_buf)) && r->upload_ring > (16u << 20)) {
		r->upload_ring = 16u << 20; ubd.ByteWidth = r->upload_ring;
		ID3D11Device_CreateBuffer(r->dev, &ubd, NULL, &r->upload_buf);
	}

	D3D11_BUFFER_DESC sbd = { 0 };
	sbd.ByteWidth = RES_TILE_UINTS * 4u; sbd.Usage = D3D11_USAGE_STAGING; sbd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	ID3D11Device_CreateBuffer(r->dev, &sbd, NULL, &r->stg_tile);
	return r;
}

void plat_gpu_res_destroy(PlatGpuRes *r) {
	if (!r) return;
	plat_gpu_res_upload_end(r);
	/* Unbind compute resources before releasing so D3D11 frees the pools immediately. */
	plat_gpu_lock(r->gpu);
	if (r->ctx) {
		ID3D11ShaderResourceView *null_srv[24] = { 0 };
		ID3D11UnorderedAccessView *null_uav[2] = { 0 };
		ID3D11Buffer *null_cb[1] = { 0 };
		ID3D11DeviceContext_CSSetShaderResources(r->ctx, 0, 24, null_srv);
		ID3D11DeviceContext_CSSetUnorderedAccessViews(r->ctx, 0, 2, null_uav, NULL);
		ID3D11DeviceContext_CSSetConstantBuffers(r->ctx, 0, 1, null_cb);
		ID3D11DeviceContext_CSSetShader(r->ctx, NULL, NULL, 0);
	}
	for (uint32_t i = 0; i < r->nbufs; i++) {
		if (r->pool[i].srv) ID3D11ShaderResourceView_Release(r->pool[i].srv);
		if (r->pool[i].buf) ID3D11Buffer_Release(r->pool[i].buf);
	}
	if (r->entries_srv) ID3D11ShaderResourceView_Release(r->entries_srv); if (r->entries_buf) ID3D11Buffer_Release(r->entries_buf);
	if (r->ranges_srv) ID3D11ShaderResourceView_Release(r->ranges_srv); if (r->ranges_buf) ID3D11Buffer_Release(r->ranges_buf);
	if (r->tlist_srv) ID3D11ShaderResourceView_Release(r->tlist_srv); if (r->tlist_buf) ID3D11Buffer_Release(r->tlist_buf);
	if (r->luts1d_srv) ID3D11ShaderResourceView_Release(r->luts1d_srv); if (r->luts1d_buf) ID3D11Buffer_Release(r->luts1d_buf);
	if (r->luts3d_srv) ID3D11ShaderResourceView_Release(r->luts3d_srv); if (r->luts3d_buf) ID3D11Buffer_Release(r->luts3d_buf);
	if (r->out_srv) ID3D11ShaderResourceView_Release(r->out_srv); if (r->out_uav) ID3D11UnorderedAccessView_Release(r->out_uav);
	if (r->out_buf) ID3D11Buffer_Release(r->out_buf); if (r->stg_tile) ID3D11Buffer_Release(r->stg_tile);
	if (r->view_uav) ID3D11UnorderedAccessView_Release(r->view_uav); if (r->view_tex) ID3D11Texture2D_Release(r->view_tex);
	if (r->cb_comp) ID3D11Buffer_Release(r->cb_comp); if (r->cb_view) ID3D11Buffer_Release(r->cb_view);
	if (r->cs_comp) ID3D11ComputeShader_Release(r->cs_comp); if (r->cs_view) ID3D11ComputeShader_Release(r->cs_view);
	if (r->tf_srv) ID3D11ShaderResourceView_Release(r->tf_srv);
	if (r->tf_buf) ID3D11Buffer_Release(r->tf_buf);
	if (r->upload_buf) ID3D11Buffer_Release(r->upload_buf); if (r->ctx) ID3D11DeviceContext_Flush(r->ctx);
	plat_gpu_unlock(r->gpu);
	pc_free(r);
}

bool plat_gpu_res_alloc_slot(PlatGpuRes *r, uint32_t *out_buf, uint32_t *out_slot) {
	if (!r) return false;
	uint32_t have = 0, used = plat_gpu_res_used_slots(r); /* made, and in use */
	for (uint32_t b = 0; b < r->nbufs; b++) have += r->pool[b].cap;
	uint32_t may = plat_gpu_slots_allowed(r->gpu, have, RES_TILE_UINTS * 4u);
	if ((r->max_slots_vram > 0 && used >= r->max_slots_vram) || used >= may) return false; /* the caller gives up old ones */
	for (uint32_t b = 0; b < r->nbufs; b++) {
		uint32_t cap = r->pool[b].cap;
		if (r->pool[b].count < cap) {
			uint32_t h = r->pool[b].next_hint;
			for (uint32_t k = 0; k < cap; k++) {
				uint32_t s = (h + k) % cap;
				if (!r->pool[b].used[s]) {
					r->pool[b].used[s] = 1; r->pool[b].count++; r->pool[b].next_hint = (s + 1) % cap;
					*out_buf = b; *out_slot = s; return true;
				}
			}
		}
	}
	if (r->nbufs >= RES_MAX_BUFS) return false;
	uint32_t b = r->nbufs, cap = POOL_CAPS[b];
	if (b > 0 && have + cap > may) return false;
	r->pool[b].buf = res_sbuf(r->dev, 4, cap * RES_TILE_UINTS, false, &r->pool[b].srv, NULL);
	if (!r->pool[b].buf) return false;
	r->nbufs++; r->pool[b].cap = cap; r->pool[b].used[0] = 1; r->pool[b].count = 1; r->pool[b].next_hint = 1 % cap;
	*out_buf = b; *out_slot = 0; return true;
}

void plat_gpu_res_free_slot(PlatGpuRes *r, uint32_t buf, uint32_t slot) {
	if (!r || buf >= r->nbufs || slot >= r->pool[buf].cap || !r->pool[buf].used[slot]) return;
	if (r->pool[buf].used[slot] == 2 && r->pool[buf].g8_mask[slot] != 0x0Fu && r->pool[buf].gray_partial > 0) r->pool[buf].gray_partial--;
	r->pool[buf].used[slot] = 0; r->pool[buf].g8_mask[slot] = 0; r->pool[buf].count--;
	while (r->nbufs > 1 && r->pool[r->nbufs - 1].count == 0) {
		uint32_t last = r->nbufs - 1; ID3D11ShaderResourceView *ns = NULL;
		plat_gpu_lock(r->gpu);
		ID3D11DeviceContext_CSSetShaderResources(r->ctx, last, 1, &ns);
		if (r->pool[last].srv) { ID3D11ShaderResourceView_Release(r->pool[last].srv); r->pool[last].srv = NULL; }
		if (r->pool[last].buf) { ID3D11Buffer_Release(r->pool[last].buf); r->pool[last].buf = NULL; }
		plat_gpu_unlock(r->gpu);
		r->pool[last].cap = 0; r->pool[last].gray_partial = 0; r->nbufs--;
	}
}

bool plat_gpu_res_alloc_gray_slot(PlatGpuRes *r, uint32_t *out_buf, uint32_t *out_packed_slot) {
	if (!r) return false;
	for (uint32_t b = 0; b < r->nbufs; b++) if (r->pool[b].gray_partial > 0) {
		uint32_t cap = r->pool[b].cap;
		for (uint32_t s = 0; s < cap; s++) if (r->pool[b].used[s] == 2 && r->pool[b].g8_mask[s] != 0x0Fu) {
			for (uint32_t sub = 0; sub < 4u; sub++) if (!(r->pool[b].g8_mask[s] & (1u << sub))) {
				r->pool[b].g8_mask[s] |= (uint8_t)(1u << sub);
				if (r->pool[b].g8_mask[s] == 0x0Fu) r->pool[b].gray_partial--;
				*out_buf = b; *out_packed_slot = (s << 2) | sub; return true;
			}
		}
	}
	uint32_t b = 0, s = 0;
	if (!plat_gpu_res_alloc_slot(r, &b, &s)) return false;
	r->pool[b].used[s] = 2; r->pool[b].g8_mask[s] = 1u; r->pool[b].gray_partial++;
	*out_buf = b; *out_packed_slot = (s << 2); return true;
}

void plat_gpu_res_free_gray_slot(PlatGpuRes *r, uint32_t buf, uint32_t packed_slot) {
	uint32_t s = packed_slot >> 2, sub = packed_slot & 3u;
	if (!r || buf >= r->nbufs || s >= r->pool[buf].cap || r->pool[buf].used[s] != 2) return;
	bool was_full = r->pool[buf].g8_mask[s] == 0x0Fu;
	r->pool[buf].g8_mask[s] &= (uint8_t)~(1u << sub);
	if (r->pool[buf].g8_mask[s] == 0) { if (!was_full && r->pool[buf].gray_partial > 0) r->pool[buf].gray_partial--; plat_gpu_res_free_slot(r, buf, s); }
	else if (was_full) r->pool[buf].gray_partial++;
}

uint32_t plat_gpu_res_used_slots(const PlatGpuRes *r) {
	uint32_t sum = 0;
	for (uint32_t b = 0; r && b < r->nbufs; b++) sum += r->pool[b].count;
	return sum;
}

uint32_t plat_gpu_res_max_slots(void) {
	uint32_t sum = 0;
	for (uint32_t b = 0; b < RES_MAX_BUFS; b++) sum += POOL_CAPS[b];
	return sum;
}

static void upload_flush(PlatGpuRes *r) {
	if (!r || !r->up_ptr) return;
	PC_ZONE_BEGIN("gpu.upload", CAT_UI); plat_gpu_lock(r->gpu);
	ID3D11DeviceContext_Unmap(r->ctx, (ID3D11Resource *)r->upload_buf, 0);
	int ts = plat_gpu_timer_begin(r->gpu, GPU_TIMER_UPLOAD);
	for (int i = 0; i < r->up_n; i++) {
		D3D11_BOX sbox = { r->up_ops[i].ring_off, 0, 0, r->up_ops[i].ring_off + r->up_ops[i].bytes, 1, 1 };
		ID3D11DeviceContext_CopySubresourceRegion(r->ctx, (ID3D11Resource *)r->pool[r->up_ops[i].buf].buf, 0, r->up_ops[i].dst_off, 0, 0, (ID3D11Resource *)r->upload_buf, 0, &sbox);
	}
	plat_gpu_timer_end(r->gpu, ts); plat_gpu_unlock(r->gpu); PC_ZONE_END();
	r->up_ptr = NULL; r->up_n = 0;
}
void plat_gpu_res_upload_begin(PlatGpuRes *r) { if (r) { upload_flush(r); r->up_batch = true; } }
void plat_gpu_res_upload_end(PlatGpuRes *r) { if (r) { upload_flush(r); r->up_batch = false; } }

static void upload_pool_bytes(PlatGpuRes *r, uint32_t buf, uint32_t off, uint32_t bytes, const void *src) {
	PC_ZONE_BEGIN("gpu.upload_pool", CAT_GPU);
	const uint32_t RING = r->upload_ring ? r->upload_ring : (16u << 20);
	if (r->up_batch && r->upload_buf && bytes <= RING) {
		if (r->up_ptr && (r->upload_off + bytes > RING || r->up_n >= 512)) upload_flush(r);
		if (!r->up_ptr) {
			D3D11_MAP mode = (r->upload_off + bytes > RING) ? (r->upload_off = 0, D3D11_MAP_WRITE_DISCARD) : D3D11_MAP_WRITE_NO_OVERWRITE;
			D3D11_MAPPED_SUBRESOURCE ms;
			plat_gpu_lock(r->gpu);
			HRESULT hr = ID3D11DeviceContext_Map(r->ctx, (ID3D11Resource *)r->upload_buf, 0, mode, 0, &ms);
			plat_gpu_unlock(r->gpu);
			if (SUCCEEDED(hr)) r->up_ptr = (uint8_t *)ms.pData;
		}
		if (r->up_ptr) {
			memcpy(r->up_ptr + r->upload_off, src, bytes);
			r->up_ops[r->up_n].buf = buf; r->up_ops[r->up_n].dst_off = off;
			r->up_ops[r->up_n].ring_off = r->upload_off; r->up_ops[r->up_n].bytes = bytes;
			r->up_n++; r->upload_off += bytes; PC_ZONE_END(); return;
		}
	}
	plat_gpu_lock(r->gpu);
	if (r->upload_buf && bytes <= RING) {
		D3D11_MAP mode = (r->upload_off + bytes > RING) ? (r->upload_off = 0, D3D11_MAP_WRITE_DISCARD) : D3D11_MAP_WRITE_NO_OVERWRITE;
		D3D11_MAPPED_SUBRESOURCE ms;
		if (SUCCEEDED(ID3D11DeviceContext_Map(r->ctx, (ID3D11Resource *)r->upload_buf, 0, mode, 0, &ms))) {
			memcpy((uint8_t *)ms.pData + r->upload_off, src, bytes);
			ID3D11DeviceContext_Unmap(r->ctx, (ID3D11Resource *)r->upload_buf, 0);
			D3D11_BOX sbox = { r->upload_off, 0, 0, r->upload_off + bytes, 1, 1 };
			int ts = plat_gpu_timer_begin(r->gpu, GPU_TIMER_UPLOAD);
			ID3D11DeviceContext_CopySubresourceRegion(r->ctx, (ID3D11Resource *)r->pool[buf].buf, 0, off, 0, 0, (ID3D11Resource *)r->upload_buf, 0, &sbox);
			plat_gpu_timer_end(r->gpu, ts); r->upload_off += bytes; plat_gpu_unlock(r->gpu); PC_ZONE_END(); return;
		}
	}
	D3D11_BOX box = { off, 0, 0, off + bytes, 1, 1 };
	int ts = plat_gpu_timer_begin(r->gpu, GPU_TIMER_UPLOAD);
	ID3D11DeviceContext_UpdateSubresource(r->ctx, (ID3D11Resource *)r->pool[buf].buf, 0, &box, src, 0, 0);
	plat_gpu_timer_end(r->gpu, ts); plat_gpu_unlock(r->gpu); PC_ZONE_END();
}

void plat_gpu_res_upload_tile(PlatGpuRes *r, uint32_t buf, uint32_t slot, const uint8_t *rgba8_256x256) {
	if (!r || buf >= r->nbufs || slot >= r->pool[buf].cap || !rgba8_256x256) return;
	upload_pool_bytes(r, buf, slot * RES_TILE_UINTS * 4u, RES_TILE_UINTS * 4u, rgba8_256x256);
}

void plat_gpu_res_upload_gray_tile(PlatGpuRes *r, uint32_t buf, uint32_t packed_slot, const uint8_t *g8_256x256) {
	uint32_t s = packed_slot >> 2, sub = packed_slot & 3u;
	if (!r || buf >= r->nbufs || s >= r->pool[buf].cap || !g8_256x256) return;
	upload_pool_bytes(r, buf, s * RES_TILE_UINTS * 4u + sub * RES_TILE_UINTS, RES_TILE_UINTS, g8_256x256);
}
void plat_gpu_res_upload_subtile(PlatGpuRes *r, uint32_t buf, uint32_t slot, uint32_t off, uint32_t n, const uint8_t *d) { if (r && buf < r->nbufs && slot < r->pool[buf].cap && d) upload_pool_bytes(r, buf, slot * RES_TILE_UINTS * 4u + off, n, d); }
bool plat_gpu_res_upload_lut1d(PlatGpuRes *r, uint32_t lut_idx, const uint8_t *rgb256_x3) {
	if (!r || lut_idx >= RES_MAX_LUTS || !rgb256_x3) return false;
	uint32_t tmp[256], off = lut_idx * 256u * 4u;
	for (int i = 0; i < 256; i++)
		tmp[i] = (uint32_t)rgb256_x3[i * 3] | ((uint32_t)rgb256_x3[i * 3 + 1] << 8) | ((uint32_t)rgb256_x3[i * 3 + 2] << 16) | 0xFF000000u;
	D3D11_BOX box = { off, 0, 0, off + 256u * 4u, 1, 1 };
	plat_gpu_lock(r->gpu); ID3D11DeviceContext_UpdateSubresource(r->ctx, (ID3D11Resource *)r->luts1d_buf, 0, &box, tmp, 0, 0); plat_gpu_unlock(r->gpu);
	return true;
}
bool plat_gpu_res_upload_lut3d(PlatGpuRes *r, uint32_t lut_idx, const uint8_t *rgb17_cube_x4) {
	if (!r || lut_idx >= RES_MAX_LUTS || !rgb17_cube_x4) return false;
	uint32_t n = RES_LUT3D_SZ * RES_LUT3D_SZ * RES_LUT3D_SZ, off = lut_idx * n * 4u;
	plat_gpu_lock(r->gpu);
	if (!r->luts3d_buf) r->luts3d_buf = res_sbuf(r->dev, 4, RES_MAX_LUTS * n, false, &r->luts3d_srv, NULL);
	if (!r->luts3d_buf) { plat_gpu_unlock(r->gpu); return false; }
	D3D11_BOX box = { off, 0, 0, off + n * 4u, 1, 1 };
	ID3D11DeviceContext_UpdateSubresource(r->ctx, (ID3D11Resource *)r->luts3d_buf, 0, &box, rgb17_cube_x4, 0, 0);
	plat_gpu_unlock(r->gpu); return true;
}
bool plat_gpu_res_ensure_target(PlatGpuRes *r, int doc_w, int doc_h) {
	if (!r || doc_w <= 0 || doc_h <= 0) return false;
	uint64_t nt64 = (uint64_t)((doc_w + 255) / 256) * (uint64_t)((doc_h + 255) / 256);
	if (nt64 == 0 || nt64 * (uint64_t)RES_TILE_UINTS * 4ULL > (2ULL << 30)) return false;
	uint32_t nt = (uint32_t)nt64;
	if (nt <= r->out_tiles_cap && r->out_buf) return true;
	if (r->out_srv) ID3D11ShaderResourceView_Release(r->out_srv);
	if (r->out_uav) ID3D11UnorderedAccessView_Release(r->out_uav);
	if (r->out_buf) ID3D11Buffer_Release(r->out_buf);
	r->out_srv = NULL; r->out_uav = NULL; r->out_buf = res_sbuf(r->dev, 4, nt * RES_TILE_UINTS, true, &r->out_srv, &r->out_uav);
	if (!r->out_buf) { r->out_tiles_cap = 0; return false; }
	r->out_tiles_cap = nt; return true;
}
void plat_gpu_res_clear_target(PlatGpuRes *r) {
	if (!r || !r->out_uav) return;
	UINT z[4] = { 0, 0, 0, 0 };
	plat_gpu_lock(r->gpu); ID3D11DeviceContext_ClearUnorderedAccessViewUint(r->ctx, r->out_uav, z); plat_gpu_unlock(r->gpu);
}
void plat_gpu_res_upload_out_tile(PlatGpuRes *r, uint32_t tile_idx, const uint8_t *rgba8_256x256) {
	if (!r || !r->out_buf || tile_idx >= r->out_tiles_cap || !rgba8_256x256) return;
	uint32_t off = tile_idx * RES_TILE_UINTS * 4u;
	D3D11_BOX box = { off, 0, 0, off + RES_TILE_UINTS * 4u, 1, 1 };
	plat_gpu_lock(r->gpu); ID3D11DeviceContext_UpdateSubresource(r->ctx, (ID3D11Resource *)r->out_buf, 0, &box, rgba8_256x256, 0, 0); plat_gpu_unlock(r->gpu);
}
bool plat_gpu_res_copy_out_to_pool(PlatGpuRes *r, uint32_t tile_idx, uint32_t dst_buf, uint32_t dst_slot) {
	if (!r || !r->out_buf || tile_idx >= r->out_tiles_cap || dst_buf >= r->nbufs || !r->pool[dst_buf].buf || dst_slot >= r->pool[dst_buf].cap) return false;
	uint32_t tb = RES_TILE_UINTS * 4u, soff = tile_idx * tb, doff = dst_slot * tb;
	D3D11_BOX box = { soff, 0, 0, soff + tb, 1, 1 };
	plat_gpu_lock(r->gpu); ID3D11DeviceContext_CopySubresourceRegion(r->ctx, (ID3D11Resource *)r->pool[dst_buf].buf, 0, doff, 0, 0, (ID3D11Resource *)r->out_buf, 0, &box); plat_gpu_unlock(r->gpu);
	return true;
}

static bool ensure_dyn_sbuf(PlatGpuRes *r, ID3D11Buffer **buf, ID3D11ShaderResourceView **srv,
                            uint32_t *cap, uint32_t stride, uint32_t need, const void *data) {
	uint32_t req = need > 0 ? need : 1u;
	if (req > *cap || !*buf) {
		if (*srv) ID3D11ShaderResourceView_Release(*srv);
		if (*buf) ID3D11Buffer_Release(*buf);
		*srv = NULL; *buf = NULL;
		uint32_t nc = req < 256 ? 256 : req * 2;
		*buf = res_dyn_sbuf(r->dev, stride, nc, srv);
		if (!*buf) { *cap = 0; return false; }
		*cap = nc;
	}
	if (need == 0) return true;
	D3D11_MAPPED_SUBRESOURCE m;
	if (FAILED(ID3D11DeviceContext_Map(r->ctx, (ID3D11Resource *)*buf, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return false;
	memcpy(m.pData, data, (size_t)need * stride);
	ID3D11DeviceContext_Unmap(r->ctx, (ID3D11Resource *)*buf, 0);
	return true;
}

bool plat_gpu_res_compose_step(PlatGpuRes *r, int doc_w, int doc_h,
                               const GpuResEntry *entries, int nentries,
                               const GpuResRange *ranges, int nranges,
                               const uint32_t *tlist, int ntlist, int step) {
	if (!r || ntlist <= 0) return false;
	if (step != 1 && step != 2 && step != 4 && step != 8 && step != 16 && step != 32 && step != 64) step = 1;
	plat_gpu_lock(r->gpu);
	if (!plat_gpu_res_ensure_target(r, doc_w, doc_h) ||
		!ensure_dyn_sbuf(r, &r->entries_buf, &r->entries_srv, &r->entries_cap, sizeof(GpuResEntry), (uint32_t)nentries, entries) ||
		!ensure_dyn_sbuf(r, &r->ranges_buf, &r->ranges_srv, &r->ranges_cap, sizeof(GpuResRange), (uint32_t)nranges, ranges) ||
		!ensure_dyn_sbuf(r, &r->tlist_buf, &r->tlist_srv, &r->tlist_cap, sizeof(uint32_t), (uint32_t)ntlist, tlist)) {
		plat_gpu_unlock(r->gpu);
		return false;
	}

	D3D11_MAPPED_SUBRESOURCE m;
	if (SUCCEEDED(ID3D11DeviceContext_Map(r->ctx, (ID3D11Resource *)r->cb_comp, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
		uint32_t *p = (uint32_t *)m.pData;
		p[0] = (uint32_t)((doc_w + 255) / 256); p[1] = (uint32_t)doc_w; p[2] = (uint32_t)doc_h; p[3] = (uint32_t)step;
		float *fp = (float *)(p + 4);
		memcpy(fp, r->tf_inv, 9 * sizeof(float)); fp[9] = r->tf_front; fp[10] = fp[11] = 0.0f;
		ID3D11DeviceContext_Unmap(r->ctx, (ID3D11Resource *)r->cb_comp, 0);
	}
	ID3D11ShaderResourceView *srvs[22] = { 0 };
	for (uint32_t b = 0; b < r->nbufs && b < RES_MAX_BUFS; b++) srvs[b] = r->pool[b].srv;
	srvs[16] = r->entries_srv; srvs[17] = r->ranges_srv; srvs[18] = r->tlist_srv;
	srvs[19] = r->luts1d_srv; srvs[20] = r->luts3d_srv; srvs[21] = r->tf_srv;
	ID3D11DeviceContext_CSSetShader(r->ctx, r->cs_comp, NULL, 0);
	ID3D11DeviceContext_CSSetConstantBuffers(r->ctx, 0, 1, &r->cb_comp);
	ID3D11DeviceContext_CSSetShaderResources(r->ctx, 0, 22, srvs);
	ID3D11DeviceContext_CSSetUnorderedAccessViews(r->ctx, 0, 1, &r->out_uav, NULL);
	UINT gxy = step >= 16 ? 1u : (UINT)(16 / step);
	int ts = plat_gpu_timer_begin(r->gpu, GPU_TIMER_COMPOSE);
	ID3D11DeviceContext_Dispatch(r->ctx, gxy, gxy, (UINT)ntlist);
	plat_gpu_timer_end(r->gpu, ts);

	ID3D11UnorderedAccessView *nu = NULL;
	ID3D11ShaderResourceView *ns[22] = { 0 };
	ID3D11DeviceContext_CSSetUnorderedAccessViews(r->ctx, 0, 1, &nu, NULL);
	ID3D11DeviceContext_CSSetShaderResources(r->ctx, 0, 22, ns);
	plat_gpu_unlock(r->gpu);
	return true;
}

bool plat_gpu_res_compose(PlatGpuRes *r, int doc_w, int doc_h,
                          const GpuResEntry *entries, int nentries,
                          const GpuResRange *ranges, int nranges,
                          const uint32_t *tlist, int ntlist) {
	return plat_gpu_res_compose_step(r, doc_w, doc_h, entries, nentries, ranges, nranges, tlist, ntlist, 1);
}

bool plat_gpu_res_read_tile(PlatGpuRes *r, uint32_t tile_idx, uint8_t *out_rgba8_256x256) {
	if (!r || !r->out_buf || !r->stg_tile || tile_idx >= r->out_tiles_cap || !out_rgba8_256x256) return false;
	plat_gpu_lock(r->gpu);
	uint32_t off = tile_idx * RES_TILE_UINTS * 4u;
	D3D11_BOX box = { off, 0, 0, off + RES_TILE_UINTS * 4u, 1, 1 };
	ID3D11DeviceContext_CopySubresourceRegion(r->ctx, (ID3D11Resource *)r->stg_tile, 0, 0, 0, 0, (ID3D11Resource *)r->out_buf, 0, &box);
	D3D11_MAPPED_SUBRESOURCE m;
	bool ok = false;
	if (SUCCEEDED(ID3D11DeviceContext_Map(r->ctx, (ID3D11Resource *)r->stg_tile, 0, D3D11_MAP_READ, 0, &m))) {
		memcpy(out_rgba8_256x256, m.pData, RES_TILE_UINTS * 4u);
		ID3D11DeviceContext_Unmap(r->ctx, (ID3D11Resource *)r->stg_tile, 0);
		ok = true;
	}
	plat_gpu_unlock(r->gpu);
	return ok;
}

/* Writes the view into the texture the presenter shows (plat_gpu_view_srv of g). It used to write a
 * texture of its own that nothing displayed: with the route on, the canvas came out empty. */
bool plat_gpu_res_present_view(PlatGpuRes *r, PlatGpu *g, const PlatGpuViewParams *vp) {
	if (!r || !g || !r->out_srv || !vp || vp->dst_w <= 0 || vp->dst_h <= 0) return false;
	ID3D11UnorderedAccessView *target = (ID3D11UnorderedAccessView *)plat_gpu_view_target_begin(g, vp->dst_w, vp->dst_h);
	if (!target) return false;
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
		cb->p0 = (uint32_t)(vp->mip_shift > 0 ? vp->mip_shift : 1);
		cb->p1 = cb->p2 = 0;
		ID3D11DeviceContext_Unmap(r->ctx, (ID3D11Resource *)r->cb_view, 0);
	}
	ID3D11DeviceContext_CSSetShader(r->ctx, r->cs_view, NULL, 0);
	ID3D11DeviceContext_CSSetConstantBuffers(r->ctx, 0, 1, &r->cb_view);
	ID3D11DeviceContext_CSSetShaderResources(r->ctx, 0, 1, &r->out_srv);
	ID3D11DeviceContext_CSSetUnorderedAccessViews(r->ctx, 0, 1, &target, NULL);
	int ts = plat_gpu_timer_begin(r->gpu, GPU_TIMER_PRESENT);
	ID3D11DeviceContext_Dispatch(r->ctx, (UINT)((vp->dst_w + 15) / 16), (UINT)((vp->dst_h + 15) / 16), 1);
	plat_gpu_timer_end(r->gpu, ts);
	ID3D11UnorderedAccessView *nu = NULL; ID3D11ShaderResourceView *ns = NULL;
	ID3D11DeviceContext_CSSetUnorderedAccessViews(r->ctx, 0, 1, &nu, NULL);
	ID3D11DeviceContext_CSSetShaderResources(r->ctx, 0, 1, &ns);
	plat_gpu_view_target_end(g);
	return true;
}

bool plat_gpu_res_drag_view(PlatGpuRes *r, PlatGpu *g, const PlatGpuViewParams *vp,
                            uint32_t mov_buf, uint32_t mov_slot, const float inv_mat[6], float opacity) { (void)mov_buf; (void)mov_slot; (void)inv_mat; (void)opacity; return plat_gpu_res_present_view(r, g, vp); }
void plat_gpu_res_d3d_handles(PlatGpuRes *r, void **dev, void **ctx, void **out_buf, void **out_uav, void **luts3d_srv, uint32_t *out_cap, PlatGpu **gpu) {
	if (!r) return; *dev = r->dev; *ctx = r->ctx; *out_buf = r->out_buf; *out_uav = r->out_uav; *luts3d_srv = r->luts3d_srv; *out_cap = r->out_tiles_cap; *gpu = r->gpu;
}

bool plat_gpu_res_upload_tf(PlatGpuRes *r, const uint32_t *rgba, size_t count_uints) {
	if (!r || !rgba || count_uints == 0 || count_uints > (256u << 20)) return false;
	plat_gpu_lock(r->gpu);
	if (r->tf_cap < (uint32_t)count_uints) {
		if (r->tf_srv) { ID3D11ShaderResourceView_Release(r->tf_srv); r->tf_srv = NULL; }
		if (r->tf_buf) { ID3D11Buffer_Release(r->tf_buf); r->tf_buf = NULL; }
		r->tf_buf = res_sbuf(r->dev, 4, (uint32_t)count_uints, false, &r->tf_srv, NULL);
		r->tf_cap = r->tf_buf ? (uint32_t)count_uints : 0;
	}
	bool ok = r->tf_buf != NULL;
	if (ok) { D3D11_BOX bx = { 0, 0, 0, (UINT)(count_uints * 4u), 1, 1 }; ID3D11DeviceContext_UpdateSubresource(r->ctx, (ID3D11Resource *)r->tf_buf, 0, &bx, rgba, 0, 0); }
	plat_gpu_unlock(r->gpu); return ok;
}
void plat_gpu_res_set_tf(PlatGpuRes *r, const float inv_m[9], float front) { if (r && inv_m) { memcpy(r->tf_inv, inv_m, 9 * sizeof(float)); r->tf_front = front; } }
void plat_gpu_res_clear_tf(PlatGpuRes *r) {
	if (!r) return; plat_gpu_lock(r->gpu);
	if (r->tf_srv) { ID3D11ShaderResourceView_Release(r->tf_srv); r->tf_srv = NULL; }
	if (r->tf_buf) { ID3D11Buffer_Release(r->tf_buf); r->tf_buf = NULL; }
	r->tf_cap = 0; plat_gpu_unlock(r->gpu);
}
