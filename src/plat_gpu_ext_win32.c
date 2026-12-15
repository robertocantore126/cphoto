/* X8.1 D3D11.2 sparse tiled resources, X8.2 D3D12/DirectStorage probe, and X10 GPU brush dab accumulator. */
#define PC_MEM_TAG MEM_MISC
#include "plat.h"
#include "base.h"
#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#include <windows.h>
#include <d3d11_2.h>
#include <d3dcompiler.h>
#include <math.h>
#include <string.h>

/* ---- X8.1: D3D11.2 Tiled Resources (Sparse Virtual GPU Textures) ---- */

static const GUID PC_IID_ID3D11Device2 = { 0x9d06dffa, 0xd1e5, 0x4d07, { 0x83, 0xa8, 0x1b, 0xb1, 0x23, 0xf2, 0xf8, 0x41 } };
static const GUID PC_IID_ID3D11DeviceContext2 = { 0x420d5b32, 0xb90c, 0x4da4, { 0xbe, 0xf0, 0x35, 0x9f, 0x6a, 0x24, 0xa8, 0x3a } };

struct PlatGpuSparse {
	PlatGpu *gpu;
	ID3D11Device2 *dev2;
	ID3D11DeviceContext2 *ctx2;
	ID3D11Buffer *tile_pool;
	ID3D11Texture2D *tex;
	int w, h, tiles_x, tiles_y, pool_tiles;
};

int plat_gpu_tiled_tier(PlatGpu *g) {
	if (!g || cphoto_env_opt_in("CPHOTO_NO_TILED_GPU")) return 0;
	void *vdev = NULL, *vctx = NULL;
	if (!plat_gpu_raw(g, &vdev, &vctx)) return 0;
	ID3D11Device *dev = (ID3D11Device *)vdev;
	D3D11_FEATURE_DATA_D3D11_OPTIONS1 opts = { 0 };
	plat_gpu_lock(g);
	HRESULT hr = ID3D11Device_CheckFeatureSupport(dev, D3D11_FEATURE_D3D11_OPTIONS1, &opts, sizeof opts);
	plat_gpu_unlock(g);
	return SUCCEEDED(hr) ? (int)opts.TiledResourcesTier : 0;
}

PlatGpuSparse *plat_gpu_sparse_create(PlatGpu *g, int w, int h, int pool_tiles) {
	if (!g || w <= 0 || h <= 0 || pool_tiles <= 0 || plat_gpu_tiled_tier(g) < 1) return NULL;
	void *vdev = NULL, *vctx = NULL;
	if (!plat_gpu_raw(g, &vdev, &vctx)) return NULL;
	ID3D11Device *dev = (ID3D11Device *)vdev;
	ID3D11DeviceContext *ctx = (ID3D11DeviceContext *)vctx;
	ID3D11Device2 *dev2 = NULL;
	ID3D11DeviceContext2 *ctx2 = NULL;
	plat_gpu_lock(g);
	HRESULT hr1 = ID3D11Device_QueryInterface(dev, &PC_IID_ID3D11Device2, (void **)&dev2);
	HRESULT hr2 = ID3D11DeviceContext_QueryInterface(ctx, &PC_IID_ID3D11DeviceContext2, (void **)&ctx2);
	if (FAILED(hr1) || FAILED(hr2) || !dev2 || !ctx2) {
		if (dev2) ID3D11Device2_Release(dev2);
		if (ctx2) ID3D11DeviceContext2_Release(ctx2);
		plat_gpu_unlock(g);
		return NULL;
	}
	D3D11_BUFFER_DESC pbd = { 0 };
	pbd.ByteWidth = (UINT)pool_tiles * 65536u;
	pbd.Usage = D3D11_USAGE_DEFAULT;
	pbd.MiscFlags = D3D11_RESOURCE_MISC_TILE_POOL;
	ID3D11Buffer *pool = NULL;
	HRESULT hrp = ID3D11Device2_CreateBuffer(dev2, &pbd, NULL, &pool);

	/* Round texture dimensions up to standard 128x128 RGBA8 D3D11.2 tile multiples */
	int tw = (w + 127) & ~127, th = (h + 127) & ~127;
	D3D11_TEXTURE2D_DESC td = { 0 };
	td.Width = (UINT)tw; td.Height = (UINT)th; td.MipLevels = 1; td.ArraySize = 1;
	td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
	td.SampleDesc.Count = 1;
	td.Usage = D3D11_USAGE_DEFAULT;
	td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
	td.MiscFlags = D3D11_RESOURCE_MISC_TILED;
	ID3D11Texture2D *tex = NULL;
	HRESULT hrt = SUCCEEDED(hrp) ? ID3D11Device2_CreateTexture2D(dev2, &td, NULL, &tex) : E_FAIL;
	plat_gpu_unlock(g);
	if (FAILED(hrt) || !pool || !tex) {
		if (tex) ID3D11Texture2D_Release(tex);
		if (pool) ID3D11Buffer_Release(pool);
		ID3D11DeviceContext2_Release(ctx2);
		ID3D11Device2_Release(dev2);
		return NULL;
	}
	PlatGpuSparse *s = (PlatGpuSparse *)pc_calloc(1, sizeof *s, MEM_MISC);
	s->gpu = g; s->dev2 = dev2; s->ctx2 = ctx2; s->tile_pool = pool; s->tex = tex;
	s->w = tw; s->h = th; s->tiles_x = tw / 128; s->tiles_y = th / 128; s->pool_tiles = pool_tiles;
	return s;
}

bool plat_gpu_sparse_map(PlatGpuSparse *s, int tile_x, int tile_y, int pool_slot) {
	if (!s || tile_x < 0 || tile_y < 0 || tile_x >= s->tiles_x || tile_y >= s->tiles_y) return false;
	if (pool_slot >= s->pool_tiles) return false;
	D3D11_TILED_RESOURCE_COORDINATE coord = { (UINT)tile_x, (UINT)tile_y, 0, 0 };
	D3D11_TILE_REGION_SIZE reg = { 1, FALSE, 0, 0, 0 };
	UINT flags = (pool_slot < 0) ? D3D11_TILE_RANGE_NULL : 0u;
	UINT start_off = (pool_slot < 0) ? 0u : (UINT)pool_slot;
	UINT count = 1u;
	plat_gpu_lock(s->gpu);
	HRESULT hr = ID3D11DeviceContext2_UpdateTileMappings(s->ctx2, (ID3D11Resource *)s->tex,
		1, &coord, &reg, s->tile_pool, 1, &flags, &start_off, &count, 0);
	plat_gpu_unlock(s->gpu);
	return SUCCEEDED(hr);
}

void plat_gpu_sparse_destroy(PlatGpuSparse *s) {
	if (!s) return;
	plat_gpu_lock(s->gpu);
	if (s->tex) ID3D11Texture2D_Release(s->tex);
	if (s->tile_pool) ID3D11Buffer_Release(s->tile_pool);
	if (s->ctx2) ID3D11DeviceContext2_Release(s->ctx2);
	if (s->dev2) ID3D11Device2_Release(s->dev2);
	plat_gpu_unlock(s->gpu);
	pc_free(s);
}

/* ---- X8.2: Runtime D3D12 + DirectStorage readiness probe (no hard link dep) ---- */

typedef HRESULT (WINAPI *PFN_D3D12CreateDevice)(IUnknown *, D3D_FEATURE_LEVEL, REFIID, void **);
static const GUID PC_IID_ID3D12Device = { 0x189819f1, 0x1db6, 0x4b57, { 0xbe, 0x54, 0x18, 0x21, 0x33, 0x9b, 0x85, 0xf7 } };

void plat_gpu_probe_next(PlatGpuNextCaps *out) {
	if (!out) return;
	memset(out, 0, sizeof *out);
	HMODULE m12 = LoadLibraryW(L"d3d12.dll");
	if (m12) {
		PFN_D3D12CreateDevice fn = (PFN_D3D12CreateDevice)GetProcAddress(m12, "D3D12CreateDevice");
		IUnknown *dev12 = NULL;
		if (fn && SUCCEEDED(fn(NULL, D3D_FEATURE_LEVEL_11_0, &PC_IID_ID3D12Device, (void **)&dev12)) && dev12) {
			out->d3d12 = true;
			out->feature_level = (uint32_t)D3D_FEATURE_LEVEL_11_0;
			IUnknown_Release(dev12);
		}
		FreeLibrary(m12);
	}
	HMODULE mds = LoadLibraryW(L"dstorage.dll");
	if (mds) { out->direct_storage = true; FreeLibrary(mds); }
}

/* ---- X10: D3D11 Compute GPU Brush Dab Accumulator ---- */

static const char *HLSL_GPU_BRUSH_DAB =
"cbuffer DabCB : register(b0) {\n"
"    uint w, h, x0, y0;\n"
"    float cx, cy, inv_r, hardness;\n"
"    float flow; uint pad0, pad1, pad2;\n"
"};\n"
"RWStructuredBuffer<float> cov_buf : register(u0);\n"
"[numthreads(16, 16, 1)]\n"
"void main(uint3 id : SV_DispatchThreadID) {\n"
"    uint x = x0 + id.x, y = y0 + id.y;\n"
"    if (x >= w || y >= h) return;\n"
"    float dx = (float(x) + 0.5) - cx, dy = (float(y) + 0.5) - cy;\n"
"    float d = sqrt(dx * dx + dy * dy) * inv_r;\n"
"    if (d >= 1.0) return;\n"
"    float a;\n"
"    if (hardness >= 0.999) { a = 1.0; }\n"
"    else if (d <= hardness) { a = 1.0; }\n"
"    else { float t = saturate((d - hardness) / (1.0 - hardness)); a = 1.0 - t * t * (3.0 - 2.0 * t); }\n"
"    float c = saturate(a * flow);\n"
"    uint idx = y * w + x;\n"
"    float prev = cov_buf[idx];\n"
"    cov_buf[idx] = prev + c * (1.0 - prev);\n"
"}\n";

typedef struct {
	uint32_t w, h, x0, y0;
	float cx, cy, inv_r, hardness;
	float flow; uint32_t pad[3];
} BrushDabCB;

struct PlatGpuBrush {
	PlatGpu *gpu;
	ID3D11Device *dev;
	ID3D11DeviceContext *ctx;
	ID3D11ComputeShader *cs;
	ID3D11Buffer *cb, *buf, *stg;
	ID3D11UnorderedAccessView *uav;
	int w, h;
};

static ID3D11ComputeShader *brush_compile_cs(ID3D11Device *dev) {
	size_t len = strlen(HLSL_GPU_BRUSH_DAB);
	void *cached = NULL; size_t clen = 0;
	ID3D11ComputeShader *cs = NULL;
	if (plat_gpu_dxbc_load(HLSL_GPU_BRUSH_DAB, len, "main", "cs_5_0", &cached, &clen)) {
		HRESULT hr = ID3D11Device_CreateComputeShader(dev, cached, clen, NULL, &cs);
		pc_free(cached);
		if (SUCCEEDED(hr) && cs) return cs;
	}
	ID3DBlob *blob = NULL, *err = NULL;
	HRESULT hr = D3DCompile(HLSL_GPU_BRUSH_DAB, len, NULL, NULL, NULL, "main", "cs_5_0", 0, 0, &blob, &err);
	if (err) ID3D10Blob_Release(err);
	if (FAILED(hr) || !blob) return NULL;
	plat_gpu_dxbc_save(HLSL_GPU_BRUSH_DAB, len, "main", "cs_5_0", ID3D10Blob_GetBufferPointer(blob), ID3D10Blob_GetBufferSize(blob));
	hr = ID3D11Device_CreateComputeShader(dev, ID3D10Blob_GetBufferPointer(blob), ID3D10Blob_GetBufferSize(blob), NULL, &cs);
	ID3D10Blob_Release(blob);
	return SUCCEEDED(hr) ? cs : NULL;
}

PlatGpuBrush *plat_gpu_brush_create(PlatGpu *g, int w, int h) {
	if (!g || w <= 0 || h <= 0 || cphoto_env_opt_in("CPHOTO_NO_GPU_BRUSH")) return NULL;
	void *vdev = NULL, *vctx = NULL;
	if (!plat_gpu_raw(g, &vdev, &vctx)) return NULL;
	ID3D11Device *dev = (ID3D11Device *)vdev;
	ID3D11DeviceContext *ctx = (ID3D11DeviceContext *)vctx;
	size_t n = (size_t)w * (size_t)h;
	plat_gpu_lock(g);
	ID3D11ComputeShader *cs = brush_compile_cs(dev);
	D3D11_BUFFER_DESC cbd = { sizeof(BrushDabCB), D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0 };
	ID3D11Buffer *cb = NULL;
	if (cs) ID3D11Device_CreateBuffer(dev, &cbd, NULL, &cb);
	D3D11_BUFFER_DESC bd = { (UINT)(n * 4u), D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS, 0, D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, 4u };
	ID3D11Buffer *buf = NULL;
	if (cb) ID3D11Device_CreateBuffer(dev, &bd, NULL, &buf);
	D3D11_UNORDERED_ACCESS_VIEW_DESC ud = { 0 };
	ud.Format = DXGI_FORMAT_UNKNOWN; ud.ViewDimension = D3D11_UAV_DIMENSION_BUFFER; ud.Buffer.NumElements = (UINT)n;
	ID3D11UnorderedAccessView *uav = NULL;
	if (buf) ID3D11Device_CreateUnorderedAccessView(dev, (ID3D11Resource *)buf, &ud, &uav);
	D3D11_BUFFER_DESC sbd = { (UINT)(n * 4u), D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0, 0 };
	ID3D11Buffer *stg = NULL;
	if (uav) ID3D11Device_CreateBuffer(dev, &sbd, NULL, &stg);
	plat_gpu_unlock(g);
	if (!cs || !cb || !buf || !uav || !stg) {
		if (stg) ID3D11Buffer_Release(stg);
		if (uav) ID3D11UnorderedAccessView_Release(uav);
		if (buf) ID3D11Buffer_Release(buf);
		if (cb) ID3D11Buffer_Release(cb);
		if (cs) ID3D11ComputeShader_Release(cs);
		return NULL;
	}
	PlatGpuBrush *b = (PlatGpuBrush *)pc_calloc(1, sizeof *b, MEM_MISC);
	b->gpu = g; b->dev = dev; b->ctx = ctx; b->cs = cs; b->cb = cb; b->buf = buf; b->stg = stg; b->uav = uav; b->w = w; b->h = h;
	plat_gpu_brush_clear(b);
	return b;
}

bool plat_gpu_brush_clear(PlatGpuBrush *b) {
	if (!b) return false;
	const UINT zeros[4] = { 0, 0, 0, 0 };
	plat_gpu_lock(b->gpu);
	ID3D11DeviceContext_ClearUnorderedAccessViewUint(b->ctx, b->uav, zeros);
	plat_gpu_unlock(b->gpu);
	return true;
}

bool plat_gpu_brush_dab(PlatGpuBrush *b, float cx, float cy, float radius, float hardness, float flow) {
	if (!b || radius <= 0.0f || flow <= 0.0f) return false;
	int x0 = imax(0, (int)floorf(cx - radius - 1.0f));
	int y0 = imax(0, (int)floorf(cy - radius - 1.0f));
	int x1 = imin(b->w, (int)ceilf(cx + radius + 1.0f));
	int y1 = imin(b->h, (int)ceilf(cy + radius + 1.0f));
	if (x0 >= x1 || y0 >= y1) return true;
	BrushDabCB cb = { (uint32_t)b->w, (uint32_t)b->h, (uint32_t)x0, (uint32_t)y0, cx, cy, 1.0f / radius, fclamp(hardness, 0.0f, 1.0f), fclamp(flow, 0.0f, 1.0f), { 0 } };
	plat_gpu_lock(b->gpu);
	D3D11_MAPPED_SUBRESOURCE m;
	if (SUCCEEDED(ID3D11DeviceContext_Map(b->ctx, (ID3D11Resource *)b->cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
		memcpy(m.pData, &cb, sizeof cb);
		ID3D11DeviceContext_Unmap(b->ctx, (ID3D11Resource *)b->cb, 0);
	}
	ID3D11DeviceContext_CSSetShader(b->ctx, b->cs, NULL, 0);
	ID3D11DeviceContext_CSSetConstantBuffers(b->ctx, 0, 1, &b->cb);
	ID3D11DeviceContext_CSSetUnorderedAccessViews(b->ctx, 0, 1, &b->uav, NULL);
	ID3D11DeviceContext_Dispatch(b->ctx, (UINT)((x1 - x0 + 15) / 16), (UINT)((y1 - y0 + 15) / 16), 1);
	ID3D11UnorderedAccessView *null_uav = NULL;
	ID3D11DeviceContext_CSSetUnorderedAccessViews(b->ctx, 0, 1, &null_uav, NULL);
	plat_gpu_unlock(b->gpu);
	return true;
}

bool plat_gpu_brush_read(PlatGpuBrush *b, float *out_cov) {
	if (!b || !out_cov) return false;
	plat_gpu_lock(b->gpu);
	ID3D11DeviceContext_CopyResource(b->ctx, (ID3D11Resource *)b->stg, (ID3D11Resource *)b->buf);
	D3D11_MAPPED_SUBRESOURCE m;
	bool ok = SUCCEEDED(ID3D11DeviceContext_Map(b->ctx, (ID3D11Resource *)b->stg, 0, D3D11_MAP_READ, 0, &m));
	if (ok) {
		memcpy(out_cov, m.pData, (size_t)b->w * (size_t)b->h * sizeof(float));
		ID3D11DeviceContext_Unmap(b->ctx, (ID3D11Resource *)b->stg, 0);
	}
	plat_gpu_unlock(b->gpu);
	return ok;
}

void plat_gpu_brush_destroy(PlatGpuBrush *b) {
	if (!b) return;
	plat_gpu_lock(b->gpu);
	if (b->stg) ID3D11Buffer_Release(b->stg);
	if (b->uav) ID3D11UnorderedAccessView_Release(b->uav);
	if (b->buf) ID3D11Buffer_Release(b->buf);
	if (b->cb) ID3D11Buffer_Release(b->cb);
	if (b->cs) ID3D11ComputeShader_Release(b->cs);
	plat_gpu_unlock(b->gpu);
	pc_free(b);
}
