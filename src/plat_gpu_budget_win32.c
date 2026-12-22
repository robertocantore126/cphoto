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

/* Above the budget Windows moves textures out to RAM and back, and every frame waits for that. Other programs
 * move the budget, so it is read again twice a second. */
uint32_t plat_gpu_slots_allowed(PlatGpu *g, uint32_t have, uint32_t slot_bytes) {
	enum { LEAST = 1024, READ_MS = 500 };
	static PlatRw lock;
	static IDXGIAdapter3 *ad3;
	static void *of; /* the device ad3 belongs to */
	static uint64_t next;
	static int64_t spare = INT64_MAX; /* budget - use; none known: no limit */
	void *dv = NULL, *cv = NULL;
	if (!plat_gpu_raw(g, &dv, &cv) || !dv) return UINT32_MAX;
	plat_rw_exclusive(&lock);
	if (of != dv) {
		if (ad3) IDXGIAdapter3_Release(ad3);
		ad3 = NULL; of = dv; next = 0; spare = INT64_MAX;
		IDXGIDevice *dxgi = NULL;
		IDXGIAdapter *ad = NULL;
		if (SUCCEEDED(ID3D11Device_QueryInterface((ID3D11Device *)dv, &IID_IDXGIDevice, (void **)&dxgi))) {
			if (SUCCEEDED(IDXGIDevice_GetAdapter(dxgi, &ad))) {
				if (FAILED(IDXGIAdapter_QueryInterface(ad, &ADAPTER3, (void **)&ad3))) ad3 = NULL;
				IDXGIAdapter_Release(ad);
			}
			IDXGIDevice_Release(dxgi);
		}
	}
	uint64_t now = plat_ticks();
	if (ad3 && now >= next) {
		DXGI_QUERY_VIDEO_MEMORY_INFO m;
		next = now + plat_tick_freq() * READ_MS / 1000;
		if (SUCCEEDED(IDXGIAdapter3_QueryVideoMemoryInfo(ad3, 0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &m)) && m.Budget > 0)
			spare = (int64_t)(m.Budget - m.Budget / 16) - (int64_t)m.CurrentUsage;
	}
	int64_t s = spare;
	plat_rw_exclusive_done(&lock);
	if (s == INT64_MAX) return UINT32_MAX;
	int64_t n = (int64_t)have + s / (int64_t)slot_bytes;
	return n < LEAST ? LEAST : n > (int64_t)UINT32_MAX ? UINT32_MAX : (uint32_t)n;
}
