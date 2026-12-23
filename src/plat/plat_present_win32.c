/* D3D11 swapchain presentation for the Win32 framebuffer (replaces GDI BitBlt). */
#define PC_MEM_TAG MEM_UI
#include "base.h"
#include "plat.h"
#include "compose.h"
#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#include <windows.h>
#include <initguid.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <string.h>

static const char *HLSL_BLIT =
"struct VSOut { float4 pos : SV_Position; };\n"
"VSOut VSMain(uint id : SV_VertexID) {\n"
"    VSOut o;\n"
"    float2 uv = float2((id << 1) & 2, id & 2);\n"
"    o.pos = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);\n"
"    return o;\n"
"}\n"
"cbuffer BlitCB : register(b0) { int cr_x0, cr_y0, pad0, pad1; };\n"
"Texture2D<float4> canvas_tex : register(t0);\n"
"Texture2D<float4> ui_tex : register(t1);\n"
"float4 PSMain(VSOut i) : SV_Target {\n"
"    int sx = (int)i.pos.x, sy = (int)i.pos.y;\n"
"    float4 u = ui_tex.Load(int3(sx, sy, 0));\n"
"    float3 sent = float3(30.0 / 255.0, 30.0 / 255.0, 30.0 / 255.0);\n"
"    if (all(abs(u.rgb - sent) <= 0.002)) {\n"
"        if (abs(u.a - 1.0 / 255.0) <= 0.002)\n"
"            return float4(canvas_tex.Load(int3(sx - cr_x0, sy - cr_y0, 0)).rgb, 1.0);\n"
"        if (abs(u.a - 2.0 / 255.0) <= 0.002)\n"
"            return float4(canvas_tex.Load(int3(sx - cr_x0, sy - cr_y0, 0)).rgb * (195.0 / 255.0), 1.0);\n"
"    }\n"
"    return float4(u.rgb, 1.0);\n"
"}\n";

static struct {
	bool tried, ok;
	HWND hwnd;
	ID3D11Device *dev;
	ID3D11DeviceContext *ctx;
	IDXGISwapChain *sc;
	ID3D11Texture2D *tex;
	ID3D11ShaderResourceView *tex_srv;
	ID3D11RenderTargetView *bb_rtv;
	ID3D11VertexShader *vs, *ov_vs;
	ID3D11PixelShader *ps, *ov_ps;
	ID3D11Buffer *blit_cb, *ov_cb;
	ID3D11BlendState *ov_blend;
	PlatGpu *gpu;
	int w, h;
	bool band_valid;
	uint64_t band_hash[128];
	PlatGpuOverlay ovs[16];
	int n_ov;
} g_p;

static const char *HLSL_OV =
"struct OvItem { float4 a; float2 p; uint col, kind; };\n"
"cbuffer OvCB : register(b0) { float4 vp; OvItem items[16]; };\n"
"struct VSOut { float4 pos : SV_Position; float2 px : TEXCOORD0; nointerpolation uint idx : TEXCOORD1; };\n"
"VSOut VSMain(uint vid : SV_VertexID, uint iid : SV_InstanceID) {\n"
"    OvItem it = items[iid];\n"
"    float x0, y0, x1, y1;\n"
"    if (it.kind == 0u) { float pad = it.a.z + 3.0; x0 = it.a.x - pad; y0 = it.a.y - pad; x1 = it.a.x + pad; y1 = it.a.y + pad; }\n"
"    else { float pad = max(it.p.x, 1.0) + 2.0; x0 = min(it.a.x, it.a.z) - pad; y0 = min(it.a.y, it.a.w) - pad; x1 = max(it.a.x, it.a.z) + pad; y1 = max(it.a.y, it.a.w) + pad; }\n"
"    float2 corners[6] = { float2(x0,y0), float2(x1,y0), float2(x0,y1), float2(x1,y0), float2(x1,y1), float2(x0,y1) };\n"
"    float2 pt = corners[vid];\n"
"    float2 ndc = float2((pt.x - vp.x) / vp.z * 2.0 - 1.0, 1.0 - (pt.y - vp.y) / vp.w * 2.0);\n"
"    VSOut o; o.pos = float4(ndc, 0.0, 1.0); o.px = pt; o.idx = iid; return o;\n"
"}\n"
"float4 PSMain(VSOut i) : SV_Target {\n"
"    OvItem it = items[i.idx];\n"
"    if (it.kind == 0u) {\n"
"        float d = length(i.px - it.a.xy);\n"
"        float a_out = saturate(1.0 - abs(d - (it.a.z + 0.5))) * it.p.x;\n"
"        float a_in  = saturate(1.0 - abs(d - (it.a.z - 0.5))) * it.a.w;\n"
"        float ao = a_in + a_out * (1.0 - a_in);\n"
"        if (ao <= 0.001) discard;\n"
"        float w = a_in / ao;\n"
"        return float4(w, w, w, ao);\n"
"    }\n"
"    float2 ab = it.a.zw - it.a.xy, ap = i.px - it.a.xy;\n"
"    float h = saturate(dot(ap, ab) / max(dot(ab, ab), 1e-6));\n"
"    float dist = length(ap - ab * h);\n"
"    float cov = saturate(it.p.x * 0.5 + 0.5 - dist);\n"
"    float4 c = float4((it.col >> 16) & 255u, (it.col >> 8) & 255u, it.col & 255u, it.col >> 24) / 255.0;\n"
"    if (cov * c.a <= 0.001) discard;\n"
"    return float4(c.rgb, cov * c.a);\n"
"}\n";

void plat_present_clear_overlays(void) { g_p.n_ov = 0; }
void plat_present_add_overlay(const PlatGpuOverlay *ov) { if (ov && g_p.n_ov < 16) g_p.ovs[g_p.n_ov++] = *ov; }

#define UI_BAND_H 64

static uint64_t hash_ui_band(const uint32_t *px, int w, int y0, int y1) {
	uint64_t h = 0xcbf29ce484222325ULL;
	size_t n64 = ((size_t)(y1 - y0) * (size_t)w) >> 1;
	const uint64_t *p = (const uint64_t *)(const void *)(px + (size_t)y0 * (size_t)w);
	for (size_t i = 0; i < n64; i++) h = (h ^ p[i]) * 0x100000001b3ULL;
	if (((y1 - y0) * w) & 1) h = (h ^ px[(size_t)y1 * (size_t)w - 1]) * 0x100000001b3ULL;
	return h;
}

static void upload_ui_dirty(const uint32_t *px, int w, int h) {
	int nb = (h + UI_BAND_H - 1) / UI_BAND_H;
	if (!g_p.band_valid || nb > 128) {
		ID3D11DeviceContext_UpdateSubresource(g_p.ctx, (ID3D11Resource *)g_p.tex, 0, NULL, px, (UINT)(w * 4), 0);
		if (nb <= 128) {
			for (int b = 0; b < nb; b++) {
				int y0 = b * UI_BAND_H, y1 = y0 + UI_BAND_H < h ? y0 + UI_BAND_H : h;
				g_p.band_hash[b] = hash_ui_band(px, w, y0, y1);
			}
			g_p.band_valid = true;
		}
		return;
	}
	int run_start = -1;
	for (int b = 0; b <= nb; b++) {
		bool dirty = false;
		if (b < nb) {
			int y0 = b * UI_BAND_H, y1 = y0 + UI_BAND_H < h ? y0 + UI_BAND_H : h;
			uint64_t hv = hash_ui_band(px, w, y0, y1);
			if (hv != g_p.band_hash[b]) { g_p.band_hash[b] = hv; dirty = true; }
		}
		if (dirty && run_start < 0) run_start = b;
		else if (!dirty && run_start >= 0) {
			int ry0 = run_start * UI_BAND_H, ry1 = b * UI_BAND_H < h ? b * UI_BAND_H : h;
			D3D11_BOX box = { 0, (UINT)ry0, 0, (UINT)w, (UINT)ry1, 1 };
			ID3D11DeviceContext_UpdateSubresource(g_p.ctx, (ID3D11Resource *)g_p.tex, 0, &box,
				px + (size_t)ry0 * (size_t)w, (UINT)(w * 4), 0);
			run_start = -1;
		}
	}
}

void plat_present_shutdown(void) {
	plat_gpu_set_shared(NULL);
	compose_gpu_view_drop();
	plat_gpu_drag_shutdown();
	compose_set_mip_gpu(NULL);
	if (g_p.gpu) { plat_gpu_timer_shutdown(g_p.gpu); plat_gpu_destroy(g_p.gpu); g_p.gpu = NULL; }
	if (g_p.ov_blend) { ID3D11BlendState_Release(g_p.ov_blend); g_p.ov_blend = NULL; }
	if (g_p.ov_cb) { ID3D11Buffer_Release(g_p.ov_cb); g_p.ov_cb = NULL; }
	if (g_p.ov_ps) { ID3D11PixelShader_Release(g_p.ov_ps); g_p.ov_ps = NULL; }
	if (g_p.ov_vs) { ID3D11VertexShader_Release(g_p.ov_vs); g_p.ov_vs = NULL; }
	if (g_p.blit_cb) { ID3D11Buffer_Release(g_p.blit_cb); g_p.blit_cb = NULL; }
	if (g_p.ps) { ID3D11PixelShader_Release(g_p.ps); g_p.ps = NULL; }
	if (g_p.vs) { ID3D11VertexShader_Release(g_p.vs); g_p.vs = NULL; }
	if (g_p.bb_rtv) { ID3D11RenderTargetView_Release(g_p.bb_rtv); g_p.bb_rtv = NULL; }
	if (g_p.tex_srv) { ID3D11ShaderResourceView_Release(g_p.tex_srv); g_p.tex_srv = NULL; }
	if (g_p.tex) { ID3D11Texture2D_Release(g_p.tex); g_p.tex = NULL; }
	if (g_p.sc) { IDXGISwapChain_Release(g_p.sc); g_p.sc = NULL; }
	if (g_p.ctx) { ID3D11DeviceContext_Release(g_p.ctx); g_p.ctx = NULL; }
	if (g_p.dev) { ID3D11Device_Release(g_p.dev); g_p.dev = NULL; }
	g_p.hwnd = NULL;
	g_p.w = g_p.h = 0;
	g_p.ok = false;
	g_p.tried = false;
	g_p.band_valid = false;
	g_p.n_ov = 0;
}

static void compile_vs_ps_cached(ID3D11Device *dev, const char *hlsl, const char *name,
	ID3D11VertexShader **out_vs, ID3D11PixelShader **out_ps) {
	size_t len = strlen(hlsl);
	const char *entries[2] = { "VSMain", "PSMain" }, *profs[2] = { "vs_5_0", "ps_5_0" };
	for (int i = 0; i < 2; i++) {
		void *cached = NULL; size_t clen = 0;
		if (plat_gpu_dxbc_load(hlsl, len, entries[i], profs[i], &cached, &clen)) {
			if (i == 0) ID3D11Device_CreateVertexShader(dev, cached, clen, NULL, out_vs);
			else ID3D11Device_CreatePixelShader(dev, cached, clen, NULL, out_ps);
			pc_free(cached);
			if ((i == 0 && *out_vs) || (i == 1 && *out_ps)) continue;
		}
		ID3DBlob *b = NULL, *err = NULL;
		if (SUCCEEDED(D3DCompile(hlsl, len, name, NULL, NULL, entries[i], profs[i], 0, 0, &b, &err)) && b) {
			void *ptr = ID3D10Blob_GetBufferPointer(b); size_t sz = ID3D10Blob_GetBufferSize(b);
			plat_gpu_dxbc_save(hlsl, len, entries[i], profs[i], ptr, sz);
			if (i == 0) ID3D11Device_CreateVertexShader(dev, ptr, sz, NULL, out_vs);
			else ID3D11Device_CreatePixelShader(dev, ptr, sz, NULL, out_ps);
			ID3D10Blob_Release(b);
		}
		if (err) ID3D10Blob_Release(err);
	}
}

static bool init_swapchain(HWND hwnd, int w, int h) {
	g_p.tried = true;
	if (CPHOTO_SW(CPHOTO_NO_GPU_PRESENT)) return false;
	DXGI_SWAP_CHAIN_DESC sd = { 0 };
	sd.BufferCount = 3;
	sd.BufferDesc.Width = (UINT)w;
	sd.BufferDesc.Height = (UINT)h;
	sd.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
	sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
	sd.OutputWindow = hwnd;
	sd.SampleDesc.Count = 1;
	sd.Windowed = TRUE;
	sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
	D3D_FEATURE_LEVEL fl;
	HRESULT hr = D3D11CreateDeviceAndSwapChain(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, NULL, 0,
		D3D11_SDK_VERSION, &sd, &g_p.sc, &g_p.dev, &fl, &g_p.ctx);
	if (FAILED(hr)) {
		sd.BufferCount = 1;
		sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
		hr = D3D11CreateDeviceAndSwapChain(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, NULL, 0,
			D3D11_SDK_VERSION, &sd, &g_p.sc, &g_p.dev, &fl, &g_p.ctx);
	}
	if (FAILED(hr)) { plat_present_shutdown(); g_p.tried = true; return false; }
	g_p.hwnd = hwnd;
	g_p.ok = true;
	g_p.gpu = plat_gpu_create_on_device(g_p.dev, g_p.ctx);
	plat_gpu_set_shared(g_p.gpu);
	compile_vs_ps_cached(g_p.dev, HLSL_BLIT, "blit.hlsl", &g_p.vs, &g_p.ps);
	D3D11_BUFFER_DESC cbd = { 16, D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0 };
	ID3D11Device_CreateBuffer(g_p.dev, &cbd, NULL, &g_p.blit_cb);
	compile_vs_ps_cached(g_p.dev, HLSL_OV, "ov.hlsl", &g_p.ov_vs, &g_p.ov_ps);
	D3D11_BUFFER_DESC ocbd = { 16 + 16 * sizeof(PlatGpuOverlay), D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0 };
	ID3D11Device_CreateBuffer(g_p.dev, &ocbd, NULL, &g_p.ov_cb);
	D3D11_BLEND_DESC bld = { 0 };
	bld.RenderTarget[0].BlendEnable = TRUE;
	bld.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
	bld.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
	bld.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
	bld.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
	bld.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
	bld.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
	bld.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
	ID3D11Device_CreateBlendState(g_p.dev, &bld, &g_p.ov_blend);
	return true;
}

static bool check_present_hr(HRESULT hr) {
	if (SUCCEEDED(hr)) return true;
	if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET ||
		(g_p.dev && ID3D11Device_GetDeviceRemovedReason(g_p.dev) != S_OK)) {
		plat_present_shutdown();
		g_p.tried = false;
	}
	return false;
}

static bool ensure_size(int w, int h) {
	if (g_p.tex && g_p.bb_rtv && g_p.w == w && g_p.h == h) return true;
	if (g_p.bb_rtv) { ID3D11RenderTargetView_Release(g_p.bb_rtv); g_p.bb_rtv = NULL; }
	if (g_p.tex_srv) { ID3D11ShaderResourceView_Release(g_p.tex_srv); g_p.tex_srv = NULL; }
	if (g_p.tex) { ID3D11Texture2D_Release(g_p.tex); g_p.tex = NULL; }
	if (g_p.w != w || g_p.h != h) {
		if (g_p.gpu) plat_gpu_lock(g_p.gpu);
		HRESULT hr = IDXGISwapChain_ResizeBuffers(g_p.sc, 0, (UINT)w, (UINT)h, DXGI_FORMAT_UNKNOWN, 0);
		if (g_p.gpu) plat_gpu_unlock(g_p.gpu);
		if (FAILED(hr)) return check_present_hr(hr);
	}
	ID3D11Texture2D *bb = NULL;
	HRESULT hr = IDXGISwapChain_GetBuffer(g_p.sc, 0, &IID_ID3D11Texture2D, (void **)&bb);
	if (FAILED(hr)) return check_present_hr(hr);
	HRESULT hr_rtv = ID3D11Device_CreateRenderTargetView(g_p.dev, (ID3D11Resource *)bb, NULL, &g_p.bb_rtv);
	ID3D11Texture2D_Release(bb);
	if (FAILED(hr_rtv)) return check_present_hr(hr_rtv);
	D3D11_TEXTURE2D_DESC td = { 0 };
	td.Width = (UINT)w;
	td.Height = (UINT)h;
	td.MipLevels = 1;
	td.ArraySize = 1;
	td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
	td.SampleDesc.Count = 1;
	td.Usage = D3D11_USAGE_DEFAULT;
	td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
	hr = ID3D11Device_CreateTexture2D(g_p.dev, &td, NULL, &g_p.tex);
	if (FAILED(hr)) return check_present_hr(hr);
	hr = ID3D11Device_CreateShaderResourceView(g_p.dev, (ID3D11Resource *)g_p.tex, NULL, &g_p.tex_srv);
	if (FAILED(hr)) return check_present_hr(hr);
	g_p.w = w;
	g_p.h = h;
	g_p.band_valid = false;
	return true;
}

PlatGpu *plat_present_gpu(void) {
	return g_p.ok ? g_p.gpu : NULL;
}

void plat_present_ensure(void *hwnd_ptr, int w, int h) {
	if (!g_p.tried && hwnd_ptr && w >= 1 && h >= 1) init_swapchain((HWND)hwnd_ptr, w, h);
}

bool plat_present_d3d11(void *hwnd_ptr, const uint32_t *px, int w, int h) {
	HWND hwnd = (HWND)hwnd_ptr;
	if (!hwnd || !px || w < 1 || h < 1) return false;
	if (!g_p.tried && !init_swapchain(hwnd, w, h)) return false;
	if (!g_p.ok || g_p.hwnd != hwnd) return false;
	if (!ensure_size(w, h)) return false;
	ID3D11Texture2D *bb = NULL;
	HRESULT hr_bb = IDXGISwapChain_GetBuffer(g_p.sc, 0, &IID_ID3D11Texture2D, (void **)&bb);
	if (FAILED(hr_bb)) return check_present_hr(hr_bb);
	if (g_p.gpu) plat_gpu_lock(g_p.gpu);
	int ts = g_p.gpu ? plat_gpu_timer_begin(g_p.gpu, GPU_TIMER_PRESENT) : -1;
	upload_ui_dirty(px, w, h);
	ID3D11DeviceContext_CopyResource(g_p.ctx, (ID3D11Resource *)bb, (ID3D11Resource *)g_p.tex);
	ID3D11Texture2D_Release(bb);
	if (g_p.gpu) plat_gpu_timer_end(g_p.gpu, ts);
	HRESULT hr = IDXGISwapChain_Present(g_p.sc, 0, 0);
	if (g_p.gpu) { plat_gpu_timer_frame_end_locked(g_p.gpu); plat_gpu_unlock(g_p.gpu); }
	return check_present_hr(hr);
}

bool plat_present_d3d11_view(void *hwnd_ptr, const uint32_t *ui_px, int w, int h, Rect cr, PlatGpu *g) {
	HWND hwnd = (HWND)hwnd_ptr;
	ID3D11ShaderResourceView *vsrv = (ID3D11ShaderResourceView *)plat_gpu_view_srv(g);
	if (!hwnd || !ui_px || w < 1 || h < 1 || !vsrv || !g_p.vs || !g_p.ps || !g_p.blit_cb)
		return plat_present_d3d11(hwnd_ptr, ui_px, w, h);
	if (!g_p.tried && !init_swapchain(hwnd, w, h)) return false;
	if (!g_p.ok || g_p.hwnd != hwnd) return false;
	if (!ensure_size(w, h)) return false;
	plat_gpu_lock(g);
	ID3D11Texture2D *bb = NULL;
	HRESULT hr_bb = IDXGISwapChain_GetBuffer(g_p.sc, 0, &IID_ID3D11Texture2D, (void **)&bb);
	if (FAILED(hr_bb)) { plat_gpu_unlock(g); return check_present_hr(hr_bb); }
	int ts = plat_gpu_timer_begin(g, GPU_TIMER_PRESENT);
	upload_ui_dirty(ui_px, w, h);
	ID3D11DeviceContext_CopyResource(g_p.ctx, (ID3D11Resource *)bb, (ID3D11Resource *)g_p.tex);
	ID3D11Texture2D_Release(bb);
	D3D11_MAPPED_SUBRESOURCE cb_ms;
	if (SUCCEEDED(ID3D11DeviceContext_Map(g_p.ctx, (ID3D11Resource *)g_p.blit_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &cb_ms))) {
		int cb_data[4] = { cr.x0, cr.y0, 0, 0 };
		memcpy(cb_ms.pData, cb_data, sizeof cb_data);
		ID3D11DeviceContext_Unmap(g_p.ctx, (ID3D11Resource *)g_p.blit_cb, 0);
	}
	D3D11_VIEWPORT vp = { (float)cr.x0, (float)cr.y0, (float)rect_w(cr), (float)rect_h(cr), 0.0f, 1.0f };
	ID3D11DeviceContext_RSSetViewports(g_p.ctx, 1, &vp);
	ID3D11DeviceContext_OMSetRenderTargets(g_p.ctx, 1, &g_p.bb_rtv, NULL);
	ID3D11DeviceContext_IASetPrimitiveTopology(g_p.ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	ID3D11DeviceContext_IASetInputLayout(g_p.ctx, NULL);
	ID3D11DeviceContext_VSSetShader(g_p.ctx, g_p.vs, NULL, 0);
	ID3D11DeviceContext_PSSetShader(g_p.ctx, g_p.ps, NULL, 0);
	ID3D11DeviceContext_PSSetConstantBuffers(g_p.ctx, 0, 1, &g_p.blit_cb);
	ID3D11ShaderResourceView *srvs[2] = { vsrv, g_p.tex_srv };
	ID3D11DeviceContext_PSSetShaderResources(g_p.ctx, 0, 2, srvs);
	ID3D11DeviceContext_Draw(g_p.ctx, 3, 0);
	ID3D11ShaderResourceView *null_srvs[2] = { NULL, NULL };
	ID3D11DeviceContext_PSSetShaderResources(g_p.ctx, 0, 2, null_srvs);
	if (g_p.n_ov > 0 && g_p.ov_vs && g_p.ov_ps && g_p.ov_cb && g_p.ov_blend) {
		D3D11_MAPPED_SUBRESOURCE oms;
		if (SUCCEEDED(ID3D11DeviceContext_Map(g_p.ctx, (ID3D11Resource *)g_p.ov_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &oms))) {
			float vpf[4] = { (float)cr.x0, (float)cr.y0, (float)rect_w(cr), (float)rect_h(cr) };
			memcpy(oms.pData, vpf, 16);
			memcpy((uint8_t *)oms.pData + 16, g_p.ovs, (size_t)g_p.n_ov * sizeof(PlatGpuOverlay));
			ID3D11DeviceContext_Unmap(g_p.ctx, (ID3D11Resource *)g_p.ov_cb, 0);
		}
		float bf[4] = { 0, 0, 0, 0 };
		ID3D11DeviceContext_OMSetBlendState(g_p.ctx, g_p.ov_blend, bf, 0xFFFFFFFFu);
		ID3D11DeviceContext_VSSetShader(g_p.ctx, g_p.ov_vs, NULL, 0);
		ID3D11DeviceContext_PSSetShader(g_p.ctx, g_p.ov_ps, NULL, 0);
		ID3D11DeviceContext_VSSetConstantBuffers(g_p.ctx, 0, 1, &g_p.ov_cb);
		ID3D11DeviceContext_PSSetConstantBuffers(g_p.ctx, 0, 1, &g_p.ov_cb);
		ID3D11DeviceContext_DrawInstanced(g_p.ctx, 6, (UINT)g_p.n_ov, 0, 0);
		ID3D11DeviceContext_OMSetBlendState(g_p.ctx, NULL, bf, 0xFFFFFFFFu);
	}
	ID3D11DeviceContext_OMSetRenderTargets(g_p.ctx, 0, NULL, NULL);
	plat_gpu_timer_end(g, ts);
	HRESULT hr = IDXGISwapChain_Present(g_p.sc, 0, 0);
	plat_gpu_timer_frame_end_locked(g);
	plat_gpu_unlock(g);
	return check_present_hr(hr);
}
