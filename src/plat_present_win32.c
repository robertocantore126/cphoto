/* D3D11 swapchain presentation for the Win32 framebuffer (replaces GDI BitBlt). */
#define PC_MEM_TAG MEM_UI
#include "base.h"
#include "plat.h"
#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#include <windows.h>
#include <initguid.h>
#include <d3d11.h>
#include <string.h>

static struct {
	bool tried, ok;
	HWND hwnd;
	ID3D11Device *dev;
	ID3D11DeviceContext *ctx;
	IDXGISwapChain *sc;
	ID3D11Texture2D *tex;
	int w, h;
} g_p;

void plat_present_shutdown(void) {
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
	sd.BufferCount = 2;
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
	return true;
}

static bool ensure_size(int w, int h) {
	if (g_p.tex && g_p.w == w && g_p.h == h) return true;
	if (g_p.tex) { ID3D11Texture2D_Release(g_p.tex); g_p.tex = NULL; }
	if (g_p.w != w || g_p.h != h) {
		HRESULT hr = IDXGISwapChain_ResizeBuffers(g_p.sc, 0, (UINT)w, (UINT)h, DXGI_FORMAT_UNKNOWN, 0);
		if (FAILED(hr)) return false;
	}
	D3D11_TEXTURE2D_DESC td = { 0 };
	td.Width = (UINT)w;
	td.Height = (UINT)h;
	td.MipLevels = 1;
	td.ArraySize = 1;
	td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
	td.SampleDesc.Count = 1;
	td.Usage = D3D11_USAGE_DEFAULT;
	if (FAILED(ID3D11Device_CreateTexture2D(g_p.dev, &td, NULL, &g_p.tex))) return false;
	g_p.w = w;
	g_p.h = h;
	return true;
}

bool plat_present_d3d11(void *hwnd_ptr, const uint32_t *px, int w, int h) {
	HWND hwnd = (HWND)hwnd_ptr;
	if (!hwnd || !px || w < 1 || h < 1) return false;
	if (!g_p.tried && !init_swapchain(hwnd, w, h)) return false;
	if (!g_p.ok || g_p.hwnd != hwnd) return false;
	if (!ensure_size(w, h)) { plat_present_shutdown(); g_p.tried = true; return false; }
	ID3D11Texture2D *bb = NULL;
	if (FAILED(IDXGISwapChain_GetBuffer(g_p.sc, 0, &IID_ID3D11Texture2D, (void **)&bb))) return false;
	ID3D11DeviceContext_UpdateSubresource(g_p.ctx, (ID3D11Resource *)g_p.tex, 0, NULL, px, (UINT)(w * 4), 0);
	ID3D11DeviceContext_CopyResource(g_p.ctx, (ID3D11Resource *)bb, (ID3D11Resource *)g_p.tex);
	ID3D11Texture2D_Release(bb);
	HRESULT hr = IDXGISwapChain_Present(g_p.sc, 0, 0);
	return SUCCEEDED(hr);
}
