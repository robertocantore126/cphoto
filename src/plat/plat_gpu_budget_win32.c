/* How much memory of the graphics card is there, and how much of it Windows lets this program use now. */
#define PC_MEM_TAG MEM_MISC
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include "plat.h"
#include "base.h"
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_4.h>

static const GUID ADAPTER3 = { 0x645967A4, 0x1392, 0x4310, { 0xA7, 0x98, 0x80, 0x53, 0xCE, 0x3E, 0x93, 0xFD } }; /* not in dxguid.lib */

uint64_t plat_gpu_vram_bytes(PlatGpu *g) {
	void *dv = NULL, *cv = NULL; if (!plat_gpu_raw(g, &dv, &cv) || !dv) return 4ULL << 30;
	ID3D11Device *dev = (ID3D11Device *)dv; IDXGIDevice *dxgi = NULL; uint64_t vram = 4ULL << 30;
	if (SUCCEEDED(ID3D11Device_QueryInterface(dev, &IID_IDXGIDevice, (void **)&dxgi))) {
		IDXGIAdapter *ad = NULL;
		if (SUCCEEDED(IDXGIDevice_GetAdapter(dxgi, &ad))) {
			DXGI_ADAPTER_DESC desc; if (SUCCEEDED(IDXGIAdapter_GetDesc(ad, &desc)) && desc.DedicatedVideoMemory > 0) vram = (uint64_t)desc.DedicatedVideoMemory;
			IDXGIAdapter_Release(ad);
		}
		IDXGIDevice_Release(dxgi);
	}
	return vram;
}

static PlatRw g_vram_lock;
static IDXGIAdapter3 *g_ad3;
static void *g_ad3_of;
static uint64_t g_vram_next;
static uint64_t g_vram_used, g_vram_budget, g_vram_ded;
static int64_t g_vram_spare = INT64_MAX;

static void vram_refresh_locked(void *dv) {
	enum { READ_MS = 500 };
	if (g_ad3_of != dv) {
		if (g_ad3) IDXGIAdapter3_Release(g_ad3);
		g_ad3 = NULL; g_ad3_of = dv; g_vram_next = 0; g_vram_spare = INT64_MAX;
		g_vram_used = 0; g_vram_budget = 0; g_vram_ded = 0;
		IDXGIDevice *dxgi = NULL;
		IDXGIAdapter *ad = NULL;
		if (SUCCEEDED(ID3D11Device_QueryInterface((ID3D11Device *)dv, &IID_IDXGIDevice, (void **)&dxgi))) {
			if (SUCCEEDED(IDXGIDevice_GetAdapter(dxgi, &ad))) {
				DXGI_ADAPTER_DESC desc;
				if (SUCCEEDED(IDXGIAdapter_GetDesc(ad, &desc))) g_vram_ded = (uint64_t)desc.DedicatedVideoMemory;
				if (FAILED(IDXGIAdapter_QueryInterface(ad, &ADAPTER3, (void **)&g_ad3))) g_ad3 = NULL;
				IDXGIAdapter_Release(ad);
			}
			IDXGIDevice_Release(dxgi);
		}
	}
	uint64_t now = plat_ticks();
	if (g_ad3 && now >= g_vram_next) {
		DXGI_QUERY_VIDEO_MEMORY_INFO m;
		g_vram_next = now + plat_tick_freq() * READ_MS / 1000;
		if (SUCCEEDED(IDXGIAdapter3_QueryVideoMemoryInfo(g_ad3, 0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &m)) && m.Budget > 0) {
			g_vram_used = m.CurrentUsage;
			g_vram_budget = m.Budget;
			g_vram_spare = (int64_t)(m.Budget - m.Budget / 16) - (int64_t)m.CurrentUsage;
		}
	}
}

bool plat_gpu_vram_info(PlatGpu *g, uint64_t *out_usage, uint64_t *out_budget, uint64_t *out_dedicated) {
	void *dv = NULL, *cv = NULL;
	if (!plat_gpu_raw(g, &dv, &cv) || !dv) return false;
	plat_rw_exclusive(&g_vram_lock);
	vram_refresh_locked(dv);
	bool ok = g_vram_budget > 0 || g_vram_ded > 0;
	if (out_usage) *out_usage = g_vram_used;
	if (out_budget) *out_budget = g_vram_budget;
	if (out_dedicated) *out_dedicated = g_vram_ded;
	plat_rw_exclusive_done(&g_vram_lock);
	return ok;
}

/* Above the budget Windows moves textures out to RAM and back, and every frame waits for that. Other programs
 * move the budget, so it is read again twice a second. */
uint32_t plat_gpu_slots_allowed(PlatGpu *g, uint32_t have, uint32_t slot_bytes) {
	enum { LEAST = 1024 };
	void *dv = NULL, *cv = NULL;
	if (!plat_gpu_raw(g, &dv, &cv) || !dv) return UINT32_MAX;
	plat_rw_exclusive(&g_vram_lock);
	vram_refresh_locked(dv);
	int64_t s = g_vram_spare;
	plat_rw_exclusive_done(&g_vram_lock);
	if (s == INT64_MAX) return UINT32_MAX;
	int64_t n = (int64_t)have + s / (int64_t)slot_bytes;
	return n < LEAST ? LEAST : n > (int64_t)UINT32_MAX ? UINT32_MAX : (uint32_t)n;
}
