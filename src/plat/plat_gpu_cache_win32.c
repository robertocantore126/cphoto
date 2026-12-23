/* Disk cache for compiled D3D11 compute shader DXBC bytecode (%TEMP%\cphoto_cs_<hash>.dxbc). */
#define PC_MEM_TAG MEM_MISC
#define WIN32_LEAN_AND_MEAN
#include "plat.h"
#include "base.h"
#include "lz4.h"
#include <windows.h>
#include <stdio.h>
#include <string.h>

static uint64_t dxbc_key_hash(const char *src, size_t len, const char *entry, const char *target) {
	uint64_t h = 14695981039346656037ULL;
	for (size_t i = 0; i < len; i++) {
		h ^= (uint8_t)src[i];
		h *= 1099511628211ULL;
	}
	const char *tags[2] = { entry ? entry : "", target ? target : "" };
	for (int k = 0; k < 2; k++) {
		for (const char *p = tags[k]; *p; p++) {
			h ^= (uint8_t)*p;
			h *= 1099511628211ULL;
		}
		h ^= 0xFFu;
		h *= 1099511628211ULL;
	}
	return h;
}

static bool dxbc_path(uint64_t h, wchar_t *out, size_t cap) {
	wchar_t tmp[MAX_PATH];
	DWORD n = GetTempPathW(MAX_PATH, tmp);
	if (n == 0 || n >= MAX_PATH) return false;
	_snwprintf(out, cap, L"%scphoto_cs_%016llx.dxbc", tmp, (unsigned long long)h);
	out[cap - 1] = 0;
	return true;
}

bool plat_gpu_dxbc_load(const char *src, size_t len, const char *entry, const char *target, void **out_data, size_t *out_len) {
	if (!src || !len || !out_data || !out_len) return false;
	*out_data = NULL;
	*out_len = 0;
	wchar_t path[520];
	if (!dxbc_path(dxbc_key_hash(src, len, entry, target), path, 520)) return false;
	FILE *f = _wfopen(path, L"rb");
	if (!f) return false;
	uint8_t hdr[16];
	bool ok = fread(hdr, 1, 16, f) == 16 && memcmp(hdr, "CPDXBC01", 8) == 0;
	uint32_t sz = 0, crc = 0;
	if (ok) {
		memcpy(&sz, hdr + 8, 4);
		memcpy(&crc, hdr + 12, 4);
		ok = sz > 0 && sz <= (16u << 20);
	}
	uint8_t *buf = ok ? (uint8_t *)xmalloc(sz) : NULL;
	if (ok && fread(buf, 1, sz, f) != sz) ok = false;
	fclose(f);
	if (!ok || crc32_ieee(buf, sz) != crc) {
		xfree(buf);
		return false;
	}
	*out_data = buf;
	*out_len = sz;
	return true;
}

void plat_gpu_dxbc_save(const char *src, size_t len, const char *entry, const char *target, const void *data, size_t data_len) {
	if (!src || !len || !data || data_len == 0 || data_len > (16u << 20)) return;
	uint64_t h = dxbc_key_hash(src, len, entry, target);
	wchar_t path[520], tmp[560];
	if (!dxbc_path(h, path, 520)) return;
	_snwprintf(tmp, 560, L"%s.%lu.tmp", path, (unsigned long)GetCurrentProcessId());
	tmp[559] = 0;
	FILE *f = _wfopen(tmp, L"wb");
	if (!f) return;
	uint8_t hdr[16];
	memcpy(hdr, "CPDXBC01", 8);
	uint32_t sz = (uint32_t)data_len;
	uint32_t crc = crc32_ieee(data, data_len);
	memcpy(hdr + 8, &sz, 4);
	memcpy(hdr + 12, &crc, 4);
	bool ok = fwrite(hdr, 1, 16, f) == 16 && fwrite(data, 1, sz, f) == sz;
	if (fclose(f) != 0) ok = false;
	if (ok) MoveFileExW(tmp, path, MOVEFILE_REPLACE_EXISTING);
	else DeleteFileW(tmp);
}
