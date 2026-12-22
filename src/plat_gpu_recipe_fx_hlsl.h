/* HLSL compute shaders for extended GPU recipe filters (Step 8). */
#ifndef PLAT_GPU_RECIPE_FX_HLSL_H
#define PLAT_GPU_RECIPE_FX_HLSL_H

static const char *HLSL_REC_MOTION_BLUR =
"cbuffer P : register(b0) { uint w, h, steps, pad0; int lx0, ly0, lx1, ly1; float dx, dy, p0, p1; };\n"
"StructuredBuffer<float4> src : register(t0);\n"
"RWStructuredBuffer<float4> dst : register(u0);\n"
"float4 sample_pm(float fx, float fy) {\n"
"    float sx = fx - 0.5, sy = fy - 0.5;\n"
"    int x0 = int(floor(sx)), y0 = int(floor(sy));\n"
"    float tx = sx - float(x0), ty = sy - float(y0);\n"
"    int xa = clamp(x0, lx0, lx1), xb = clamp(x0 + 1, lx0, lx1);\n"
"    int ya = clamp(y0, ly0, ly1), yb = clamp(y0 + 1, ly0, ly1);\n"
"    float4 p00 = src[uint(ya) * w + uint(xa)], p10 = src[uint(ya) * w + uint(xb)];\n"
"    float4 p01 = src[uint(yb) * w + uint(xa)], p11 = src[uint(yb) * w + uint(xb)];\n"
"    float a00 = p00.a * (1.0 - tx) * (1.0 - ty), a10 = p10.a * tx * (1.0 - ty);\n"
"    float a01 = p01.a * (1.0 - tx) * ty, a11 = p11.a * tx * ty;\n"
"    return float4(p00.rgb * a00 + p10.rgb * a10 + p01.rgb * a01 + p11.rgb * a11, a00 + a10 + a01 + a11);\n"
"}\n"
"[numthreads(16, 16, 1)]\n"
"void main(uint3 id : SV_DispatchThreadID) {\n"
"    if (id.x >= w || id.y >= h) return;\n"
"    float4 acc = float4(0, 0, 0, 0);\n"
"    uint n = max(steps, 1u);\n"
"    float inv_nm1 = n > 1u ? 1.0 / float(n - 1u) : 0.0;\n"
"    for (uint i = 0u; i < n; i++) {\n"
"        float t = (float(i) * inv_nm1 - 0.5) * 2.0;\n"
"        acc += sample_pm(float(id.x) + 0.5 + dx * t, float(id.y) + 0.5 + dy * t);\n"
"    }\n"
"    float inv = 1.0 / float(n); float a = acc.a * inv;\n"
"    dst[id.y * w + id.x] = a > 1e-6 ? float4((acc.rgb * inv) / a, a) : float4(0, 0, 0, 0);\n"
"}\n";

static const char *HLSL_REC_UNSHARP =
"cbuffer P : register(b0) { uint w, h, p0, p1; float amount, thresh, f0, f1; };\n"
"StructuredBuffer<float4> blur_buf : register(t0);\n"
"RWStructuredBuffer<float4> orig_buf : register(u0);\n"
"[numthreads(16, 16, 1)]\n"
"void main(uint3 id : SV_DispatchThreadID) {\n"
"    if (id.x >= w || id.y >= h) return;\n"
"    uint i = id.y * w + id.x;\n"
"    float4 o = orig_buf[i]; float4 b = blur_buf[i];\n"
"    float3 d = o.rgb - b.rgb;\n"
"    float3 r = float3(\n"
"        (abs(d.r) + 1e-6 >= thresh) ? clamp(o.r + amount * d.r, 0.0, 1.0) : o.r,\n"
"        (abs(d.g) + 1e-6 >= thresh) ? clamp(o.g + amount * d.g, 0.0, 1.0) : o.g,\n"
"        (abs(d.b) + 1e-6 >= thresh) ? clamp(o.b + amount * d.b, 0.0, 1.0) : o.b);\n"
"    orig_buf[i] = float4(r, o.a);\n"
"}\n";

#endif
