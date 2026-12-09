/* D3D11 swapchain presentation for the Win32 framebuffer (replaces GDI BitBlt). */
#define PC_MEM_TAG MEM_UI
#include "base.h"
#include "plat.h"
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
	ID3D11VertexShader *vs;
	ID3D11PixelShader *ps;
	ID3D11Buffer *blit_cb;
	PlatGpu *gpu;
	int w, h;
} g_p;

void plat_present_shutdown(void) {
	if (g_p.gpu) { plat_gpu_destroy(g_p.gpu); g_p.gpu = NULL; }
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
}

static bool init_swapchain(HWND hwnd, int w, int h) {
	g_p.tried = true;
	if (cphoto_env_opt_in("CPHOTO_NO_GPU_PRESENT")) return false;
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
	ID3DBlob *vsb = NULL, *psb = NULL, *err = NULL;
	if (SUCCEEDED(D3DCompile(HLSL_BLIT, strlen(HLSL_BLIT), "blit.hlsl", NULL, NULL, "VSMain", "vs_5_0", 0, 0, &vsb, &err))) {
		ID3D11Device_CreateVertexShader(g_p.dev, ID3D10Blob_GetBufferPointer(vsb), ID3D10Blob_GetBufferSize(vsb), NULL, &g_p.vs);
		ID3D10Blob_Release(vsb);
	}
	if (err) { ID3D10Blob_Release(err); err = NULL; }
	if (SUCCEEDED(D3DCompile(HLSL_BLIT, strlen(HLSL_BLIT), "blit.hlsl", NULL, NULL, "PSMain", "ps_5_0", 0, 0, &psb, &err))) {
		ID3D11Device_CreatePixelShader(g_p.dev, ID3D10Blob_GetBufferPointer(psb), ID3D10Blob_GetBufferSize(psb), NULL, &g_p.ps);
		ID3D10Blob_Release(psb);
	}
	if (err) ID3D10Blob_Release(err);
	D3D11_BUFFER_DESC cbd = { 16, D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0 };
	ID3D11Device_CreateBuffer(g_p.dev, &cbd, NULL, &g_p.blit_cb);
	return true;
}

static bool ensure_size(int w, int h) {
	if (g_p.tex && g_p.bb_rtv && g_p.w == w && g_p.h == h) return true;
	if (g_p.bb_rtv) { ID3D11RenderTargetView_Release(g_p.bb_rtv); g_p.bb_rtv = NULL; }
	if (g_p.tex_srv) { ID3D11ShaderResourceView_Release(g_p.tex_srv); g_p.tex_srv = NULL; }
	if (g_p.tex) { ID3D11Texture2D_Release(g_p.tex); g_p.tex = NULL; }
	if (g_p.w != w || g_p.h != h) {
		HRESULT hr = IDXGISwapChain_ResizeBuffers(g_p.sc, 0, (UINT)w, (UINT)h, DXGI_FORMAT_UNKNOWN, 0);
		if (FAILED(hr)) return false;
	}
	ID3D11Texture2D *bb = NULL;
	if (FAILED(IDXGISwapChain_GetBuffer(g_p.sc, 0, &IID_ID3D11Texture2D, (void **)&bb))) return false;
	HRESULT hr_rtv = ID3D11Device_CreateRenderTargetView(g_p.dev, (ID3D11Resource *)bb, NULL, &g_p.bb_rtv);
	ID3D11Texture2D_Release(bb);
	if (FAILED(hr_rtv)) return false;
	D3D11_TEXTURE2D_DESC td = { 0 };
	td.Width = (UINT)w;
	td.Height = (UINT)h;
	td.MipLevels = 1;
	td.ArraySize = 1;
	td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
	td.SampleDesc.Count = 1;
	td.Usage = D3D11_USAGE_DEFAULT;
	td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
	if (FAILED(ID3D11Device_CreateTexture2D(g_p.dev, &td, NULL, &g_p.tex))) return false;
	if (FAILED(ID3D11Device_CreateShaderResourceView(g_p.dev, (ID3D11Resource *)g_p.tex, NULL, &g_p.tex_srv))) return false;
	g_p.w = w;
	g_p.h = h;
	return true;
}

static bool check_present_hr(HRESULT hr) {
	if (SUCCEEDED(hr)) return true;
	if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) {
		plat_present_shutdown();
		g_p.tried = false;
	}
	return false;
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
	if (FAILED(IDXGISwapChain_GetBuffer(g_p.sc, 0, &IID_ID3D11Texture2D, (void **)&bb))) return false;
	ID3D11DeviceContext_UpdateSubresource(g_p.ctx, (ID3D11Resource *)g_p.tex, 0, NULL, px, (UINT)(w * 4), 0);
	ID3D11DeviceContext_CopyResource(g_p.ctx, (ID3D11Resource *)bb, (ID3D11Resource *)g_p.tex);
	ID3D11Texture2D_Release(bb);
	return check_present_hr(IDXGISwapChain_Present(g_p.sc, 0, 0));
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
	if (FAILED(IDXGISwapChain_GetBuffer(g_p.sc, 0, &IID_ID3D11Texture2D, (void **)&bb))) { plat_gpu_unlock(g); return false; }
	ID3D11DeviceContext_UpdateSubresource(g_p.ctx, (ID3D11Resource *)g_p.tex, 0, NULL, ui_px, (UINT)(w * 4), 0);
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
	ID3D11DeviceContext_OMSetRenderTargets(g_p.ctx, 0, NULL, NULL);
	HRESULT hr = IDXGISwapChain_Present(g_p.sc, 0, 0);
	plat_gpu_unlock(g);
	return check_present_hr(hr);
}
