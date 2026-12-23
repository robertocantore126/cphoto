/* The canvas while layers are dragged: three pictures (compose_drag.h) laid over one another, the middle one through
 * the drag's transform. Each is there twice: sharp for the part in view, and small for everything, where the sharp one ends. A frame is one compute pass over the view, whatever the document holds. */
#define PC_MEM_TAG MEM_MISC
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include "plat.h"
#include "base.h"
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <string.h>

static const char *HLSL_DRAG_VIEW =
"cbuffer P : register(b0) {\n"
"    uint dst_w, dst_h, doc_w, doc_h;\n"
"    float pan_x, pan_y, inv_zoom; uint checker;\n"
"    float4 bg;\n"
"    float4 inv0, inv1, inv2;\n" /* document -> where the pixel was; inv2.w: the sign of its w in front */
"    float4 place[6];\n"         /* x0, y0, 1 / document width covered, 1 / height; width 0: no picture */
"};\n"
"Texture2D<float4> pic0 : register(t0);\n"
"Texture2D<float4> pic1 : register(t1);\n"
"Texture2D<float4> pic2 : register(t2);\n"
"Texture2D<float4> all0 : register(t3);\n"
"Texture2D<float4> all1 : register(t4);\n"
"Texture2D<float4> all2 : register(t5);\n"
"SamplerState smooth : register(s0);\n"
"SamplerState hard : register(s1);\n"
"RWTexture2D<float4> dst : register(u0);\n"
"float4 look(Texture2D<float4> t, float4 pl, Texture2D<float4> w, float4 pa, float2 d, bool soft) {\n"
"    float2 uv = (d - pl.xy) * pl.zw;\n"
"    if (pl.z > 0.0 && all(uv >= 0.0) && all(uv <= 1.0)) return soft ? t.SampleLevel(smooth, uv, 0) : t.SampleLevel(hard, uv, 0);\n"
"    uv = (d - pa.xy) * pa.zw;\n"
"    if (pa.z > 0.0 && all(uv >= 0.0) && all(uv <= 1.0)) return w.SampleLevel(smooth, uv, 0);\n"
"    return float4(0, 0, 0, 0);\n"
"}\n"
"[numthreads(16, 16, 1)]\n"
"void main(uint3 id : SV_DispatchThreadID) {\n"
"    if (id.x >= dst_w || id.y >= dst_h) return;\n"
"    float2 d = float2(pan_x, pan_y) + (float2(id.xy) + 0.5) * inv_zoom;\n"
"    if (d.x < 0.0 || d.y < 0.0 || d.x >= float(doc_w) || d.y >= float(doc_h)) { dst[id.xy] = bg; return; }\n"
"    bool soft = inv_zoom > 1.0;\n"
"    float4 c = look(pic0, place[0], all0, place[3], d, soft);\n"
"    float3 q = float3(dot(inv0.xyz, float3(d, 1.0)), dot(inv1.xyz, float3(d, 1.0)), dot(inv2.xyz, float3(d, 1.0)));\n"
"    if (q.z * inv2.w > 1e-6) { float4 m = look(pic1, place[1], all1, place[4], q.xy / q.z, soft || inv0.w != 0.0); c = m + c * (1.0 - m.a); }\n"
"    float4 o = look(pic2, place[2], all2, place[5], d, soft); c = o + c * (1.0 - o.a);\n"
"    uint cs = max(checker, 1u);\n"
"    float chk = (((id.x / cs) + (id.y / cs)) & 1u) != 0u ? 0.80 : 0.96;\n"
"    dst[id.xy] = float4(c.rgb + chk * (1.0 - c.a), 1.0);\n"
"}\n";

typedef struct {
	uint32_t dst_w, dst_h, doc_w, doc_h;
	float pan_x, pan_y, inv_zoom; uint32_t checker;
	float bg[4], inv[3][4], place[6][4];
} DragCb;

static struct {
	ID3D11Device *dev;
	ID3D11DeviceContext *ctx;
	ID3D11ComputeShader *cs;
	ID3D11Buffer *cb;
	ID3D11SamplerState *samp[2];
	ID3D11ShaderResourceView *srv[6];
	float place[6][4];
	bool failed;
} g_dv;

static ID3DBlob *shader_blob(void) {
	ID3DBlob *b = NULL, *err = NULL;
	size_t len = strlen(HLSL_DRAG_VIEW), clen = 0;
	void *cached = NULL;
	if (plat_gpu_dxbc_load(HLSL_DRAG_VIEW, len, "main", "cs_5_0", &cached, &clen)) {
		if (SUCCEEDED(D3DCreateBlob(clen, &b))) memcpy(ID3D10Blob_GetBufferPointer(b), cached, clen);
		pc_free(cached);
		if (b) return b;
	}
	HRESULT hr = D3DCompile(HLSL_DRAG_VIEW, len, NULL, NULL, NULL, "main", "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &b, &err);
	if (err) { OutputDebugStringA((const char *)ID3D10Blob_GetBufferPointer(err)); ID3D10Blob_Release(err); }
	if (FAILED(hr) || !b) return NULL;
	plat_gpu_dxbc_save(HLSL_DRAG_VIEW, len, "main", "cs_5_0", ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b));
	return b;
}

static void drag_release_all(void) {
	for (int i = 0; i < 6; i++) if (g_dv.srv[i]) ID3D11ShaderResourceView_Release(g_dv.srv[i]);
	for (int i = 0; i < 2; i++) if (g_dv.samp[i]) ID3D11SamplerState_Release(g_dv.samp[i]);
	if (g_dv.cb) ID3D11Buffer_Release(g_dv.cb);
	if (g_dv.cs) ID3D11ComputeShader_Release(g_dv.cs);
	memset(&g_dv, 0, sizeof g_dv);
}

void plat_gpu_drag_shutdown(void) { drag_release_all(); }

/* The device's own objects, made once; again after the device changed. The lock is held. */
static bool ready_locked(PlatGpu *g) {
	void *dev = NULL, *ctx = NULL;
	if (!plat_gpu_raw(g, &dev, &ctx)) return false;
	if (g_dv.dev == dev) return !g_dv.failed;
	drag_release_all();
	g_dv.dev = dev; g_dv.ctx = ctx; g_dv.failed = true;
	ID3DBlob *b = shader_blob();
	if (!b) return false;
	HRESULT hr = ID3D11Device_CreateComputeShader(g_dv.dev, ID3D10Blob_GetBufferPointer(b), ID3D10Blob_GetBufferSize(b), NULL, &g_dv.cs);
	ID3D10Blob_Release(b);
	D3D11_BUFFER_DESC cbd = { sizeof(DragCb), D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0 };
	if (FAILED(hr) || FAILED(ID3D11Device_CreateBuffer(g_dv.dev, &cbd, NULL, &g_dv.cb))) return false;
	for (int i = 0; i < 2; i++) {
		D3D11_SAMPLER_DESC sd = { .Filter = i ? D3D11_FILTER_MIN_MAG_MIP_POINT : D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT,
			.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP, .AddressV = D3D11_TEXTURE_ADDRESS_CLAMP, .AddressW = D3D11_TEXTURE_ADDRESS_CLAMP,
			.ComparisonFunc = D3D11_COMPARISON_NEVER, .MaxLOD = D3D11_FLOAT32_MAX };
		if (FAILED(ID3D11Device_CreateSamplerState(g_dv.dev, &sd, &g_dv.samp[i]))) return false;
	}
	g_dv.failed = false;
	return true;
}

bool plat_gpu_drag_set(PlatGpu *g, int which, const uint8_t *rgba, int w, int h, double x0, double y0, double doc_w, double doc_h) {
	if (!g || which < 0 || which > 5) return false;
	plat_gpu_lock(g);
	bool ok = ready_locked(g);
	if (ok) {
		if (g_dv.srv[which]) { ID3D11ShaderResourceView_Release(g_dv.srv[which]); g_dv.srv[which] = NULL; }
		memset(g_dv.place[which], 0, sizeof g_dv.place[which]);
	}
	if (ok && rgba && w > 0 && h > 0) {
		D3D11_TEXTURE2D_DESC td = { .Width = (UINT)w, .Height = (UINT)h, .MipLevels = 1, .ArraySize = 1, .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
			.SampleDesc = { 1, 0 }, .Usage = D3D11_USAGE_IMMUTABLE, .BindFlags = D3D11_BIND_SHADER_RESOURCE };
		D3D11_SUBRESOURCE_DATA sd = { rgba, (UINT)w * 4u, 0 };
		ID3D11Texture2D *tex = NULL;
		ok = SUCCEEDED(ID3D11Device_CreateTexture2D(g_dv.dev, &td, &sd, &tex)) &&
			SUCCEEDED(ID3D11Device_CreateShaderResourceView(g_dv.dev, (ID3D11Resource *)tex, NULL, &g_dv.srv[which]));
		if (tex) ID3D11Texture2D_Release(tex);
		if (ok) {
			g_dv.place[which][0] = (float)x0; g_dv.place[which][1] = (float)y0;
			g_dv.place[which][2] = (float)(1.0 / doc_w); g_dv.place[which][3] = (float)(1.0 / doc_h);
		}
	}
	plat_gpu_unlock(g);
	return ok;
}

bool plat_gpu_drag_draw(PlatGpu *g, const PlatGpuViewParams *vp, const float inv[9], float front, bool soft) {
	if (!g || !vp || vp->dst_w <= 0 || vp->dst_h <= 0) return false;
	ID3D11UnorderedAccessView *target = plat_gpu_view_target_begin(g, vp->dst_w, vp->dst_h), *no_uav = NULL;
	if (!target) return false;
	D3D11_MAPPED_SUBRESOURCE m = { 0 };
	bool ok = ready_locked(g) && SUCCEEDED(ID3D11DeviceContext_Map(g_dv.ctx, (ID3D11Resource *)g_dv.cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m));
	if (ok) {
		DragCb c = { (uint32_t)vp->dst_w, (uint32_t)vp->dst_h, (uint32_t)vp->doc_w, (uint32_t)vp->doc_h,
			(float)vp->pan_x, (float)vp->pan_y, (float)vp->inv_zoom, (uint32_t)(vp->checker_sz > 0 ? vp->checker_sz : 8),
			{ (float)((vp->bg_argb >> 16) & 255) / 255.0f, (float)((vp->bg_argb >> 8) & 255) / 255.0f, (float)(vp->bg_argb & 255) / 255.0f, 1.0f } };
		for (int r = 0; r < 3; r++) for (int k = 0; k < 3; k++) c.inv[r][k] = inv[r * 3 + k];
		c.inv[0][3] = soft ? 1.0f : 0.0f;
		c.inv[2][3] = front;
		memcpy(c.place, g_dv.place, sizeof c.place);
		memcpy(m.pData, &c, sizeof c);
		ID3D11DeviceContext_Unmap(g_dv.ctx, (ID3D11Resource *)g_dv.cb, 0);
		ID3D11ShaderResourceView *none[6] = { NULL };
		ID3D11DeviceContext_CSSetShader(g_dv.ctx, g_dv.cs, NULL, 0);
		ID3D11DeviceContext_CSSetConstantBuffers(g_dv.ctx, 0, 1, &g_dv.cb);
		ID3D11DeviceContext_CSSetSamplers(g_dv.ctx, 0, 2, g_dv.samp);
		ID3D11DeviceContext_CSSetShaderResources(g_dv.ctx, 0, 6, g_dv.srv);
		ID3D11DeviceContext_CSSetUnorderedAccessViews(g_dv.ctx, 0, 1, &target, NULL);
		ID3D11DeviceContext_Dispatch(g_dv.ctx, (UINT)((vp->dst_w + 15) / 16), (UINT)((vp->dst_h + 15) / 16), 1);
		ID3D11DeviceContext_CSSetUnorderedAccessViews(g_dv.ctx, 0, 1, &no_uav, NULL);
		ID3D11DeviceContext_CSSetShaderResources(g_dv.ctx, 0, 6, none);
	}
	plat_gpu_view_target_end(g);
	return ok;
}
