/* ONNX Runtime C API loader for AI Object Selection (EfficientSAM ViT-T) and Select Subject
 * (BiRefNet-Lite), dynamically loading onnxruntime.dll without link-time dependencies. */
#define PC_MEM_TAG MEM_MISC
#include "plat.h"
#include "base.h"
#include "trace/alloc.h"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct OrtEnv OrtEnv;
typedef struct OrtStatus OrtStatus;
typedef struct OrtMemoryInfo OrtMemoryInfo;
typedef struct OrtSession OrtSession;
typedef struct OrtValue OrtValue;
typedef struct OrtSessionOptions OrtSessionOptions;
typedef struct OrtRunOptions OrtRunOptions;
typedef struct OrtAllocator OrtAllocator;

#define ORT_API_VERSION_MIN 14
#define ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT 1
#define ONNX_TENSOR_ELEMENT_DATA_TYPE_INT64 7
#define ORT_LOGGING_LEVEL_WARNING 2
#define ORT_SEQUENTIAL 0
#define ORT_DISABLE_ALL 0
#define ORT_ENABLE_BASIC 1
#define ORT_ENABLE_ALL 99
#define ORT_ARENA_ALLOCATOR 0
#define ORT_MEM_DEFAULT 0

typedef struct {
	OrtStatus *(WINAPI *CreateStatus)(int code, const char *msg);
	int (WINAPI *GetErrorCode)(const OrtStatus *status);
	const char *(WINAPI *GetErrorMessage)(const OrtStatus *status);
	OrtStatus *(WINAPI *CreateEnv)(int log_level, const char *logid, OrtEnv **out);
	void *CreateEnvWithCustomLogger;
	void *EnableTelemetryEvents;
	void *DisableTelemetryEvents;
	OrtStatus *(WINAPI *CreateSession)(const OrtEnv *env, const wchar_t *model_path, const OrtSessionOptions *opts, OrtSession **out);
	void *CreateSessionFromArray;
	OrtStatus *(WINAPI *Run)(OrtSession *session, const OrtRunOptions *run_opts,
	                         const char *const *input_names, const OrtValue *const *inputs, size_t input_len,
	                         const char *const *output_names, size_t output_len, OrtValue **outputs);
	OrtStatus *(WINAPI *CreateSessionOptions)(OrtSessionOptions **out);
	void *SetOptimizedModelFilePath;
	void *CloneSessionOptions;
	OrtStatus *(WINAPI *SetSessionExecutionMode)(OrtSessionOptions *opts, int mode);
	void *EnableProfiling;
	void *DisableProfiling;
	void *EnableMemPattern;
	OrtStatus *(WINAPI *DisableMemPattern)(OrtSessionOptions *opts);
	void *EnableCpuMemArena;
	void *DisableCpuMemArena;
	void *SetSessionLogId;
	void *SetSessionLogVerbosityLevel;
	void *SetSessionLogSeverityLevel;
	OrtStatus *(WINAPI *SetSessionGraphOptimizationLevel)(OrtSessionOptions *opts, int level);
	OrtStatus *(WINAPI *SetIntraOpNumThreads)(OrtSessionOptions *opts, int n);
	void *SetInterOpNumThreads;
	void *CreateCustomOpDomain;
	void *CustomOpDomain_Add;
	void *AddCustomOpDomain;
	void *RegisterCustomOpsLibrary;
	void *SessionGetInputCount;
	void *SessionGetOutputCount;
	void *SessionGetOverridableInitializerCount;
	void *SessionGetInputTypeInfo;
	void *SessionGetOutputTypeInfo;
	void *SessionGetOverridableInitializerTypeInfo;
	void *SessionGetInputName;
	void *SessionGetOutputName;
	void *SessionGetOverridableInitializerName;
	void *CreateRunOptions;
	void *RunOptionsSetRunLogVerbosityLevel;
	void *RunOptionsSetRunLogSeverityLevel;
	void *RunOptionsSetRunTag;
	void *RunOptionsGetRunLogVerbosityLevel;
	void *RunOptionsGetRunLogSeverityLevel;
	void *RunOptionsGetRunTag;
	void *RunOptionsSetTerminate;
	void *RunOptionsUnsetTerminate;
	void *CreateTensorAsOrtValue;
	OrtStatus *(WINAPI *CreateTensorWithDataAsOrtValue)(const OrtMemoryInfo *info, void *p_data, size_t p_data_len,
	                                                   const int64_t *shape, size_t shape_len, int type, OrtValue **out);
	void *IsTensor;
	OrtStatus *(WINAPI *GetTensorMutableData)(OrtValue *value, void **out);
	void *FillStringTensor;
	void *GetStringTensorDataLength;
	void *GetStringTensorContent;
	void *CastTypeInfoToTensorInfo;
	void *GetOnnxTypeFromTypeInfo;
	void *CreateTensorTypeAndShapeInfo;
	void *SetTensorElementType;
	void *SetDimensions;
	void *GetTensorElementType;
	void *GetDimensionsCount;
	void *GetDimensions;
	void *GetSymbolicDimensions;
	void *GetTensorShapeElementCount;
	void *GetTensorTypeAndShape;
	void *GetTypeInfo;
	void *GetValueType;
	void *CreateMemoryInfo;
	OrtStatus *(WINAPI *CreateCpuMemoryInfo)(int alloc_type, int mem_type, OrtMemoryInfo **out);
	void *CompareMemoryInfo;
	void *MemoryInfoGetName;
	void *MemoryInfoGetId;
	void *MemoryInfoGetMemType;
	void *MemoryInfoGetType;
	void *AllocatorAlloc;
	void *AllocatorFree;
	void *AllocatorGetInfo;
	void *GetAllocatorWithDefaultOptions;
	void *AddFreeDimensionOverride;
	void *GetValue;
	void *GetValueCount;
	void *CreateValue;
	void *CreateOpaqueValue;
	void *GetOpaqueValue;
	void *KernelInfoGetAttribute_float;
	void *KernelInfoGetAttribute_int64;
	void *KernelInfoGetAttribute_string;
	void *KernelContext_GetInputCount;
	void *KernelContext_GetOutputCount;
	void *KernelContext_GetInput;
	void *KernelContext_GetOutput;
	void (WINAPI *ReleaseEnv)(OrtEnv *input);
	void (WINAPI *ReleaseStatus)(OrtStatus *input);
	void (WINAPI *ReleaseMemoryInfo)(OrtMemoryInfo *input);
	void (WINAPI *ReleaseSession)(OrtSession *input);
	void (WINAPI *ReleaseValue)(OrtValue *input);
	void *ReleaseRunOptions;
	void *ReleaseTypeInfo;
	void *ReleaseTensorTypeAndShapeInfo;
	void (WINAPI *ReleaseSessionOptions)(OrtSessionOptions *input);
} OrtApiMin;

typedef struct {
	const OrtApiMin *(WINAPI *GetApi)(uint32_t version);
	const char *(WINAPI *GetVersionString)(void);
} OrtApiBaseMin;

typedef const OrtApiBaseMin *(WINAPI *OrtGetApiBaseFn)(void);
typedef OrtStatus *(WINAPI *OrtAppendDmlFn)(OrtSessionOptions *opts, int device_id);

static struct {
	bool inited;
	bool ready;
	HMODULE dll;
	const OrtApiMin *api;
	OrtAppendDmlFn append_dml;
	OrtEnv *env;
	OrtMemoryInfo *mem;
	OrtSession *birefnet;
	OrtSession *sam_enc;
	OrtSession *sam_dec;
	bool sam2;
	uint64_t cached_key;
	int cached_w, cached_h;
	float *cached_emb; /* [1 * 256 * 64 * 64] = 1,048,576 floats */
	float *cached_hr0; /* SAM 2.1: [1 * 32 * 256 * 256] = 2,097,152 floats */
	float *cached_hr1; /* SAM 2.1: [1 * 64 * 128 * 128] = 1,048,576 floats */
	PlatRw lock;
} g_ai;

static bool file_exists_w(const wchar_t *p) {
	DWORD a = GetFileAttributesW(p);
	return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

static bool find_ort_dll(wchar_t *out, size_t cap) {
	wchar_t env[MAX_PATH];
	if (GetEnvironmentVariableW(L"CPHOTO_ORT_DYLIB", env, MAX_PATH) > 0 && file_exists_w(env)) {
		wcsncpy_s(out, cap, env, _TRUNCATE);
		return true;
	}
	wchar_t exe[MAX_PATH];
	if (GetModuleFileNameW(NULL, exe, MAX_PATH) > 0) {
		wchar_t *sl = wcsrchr(exe, L'\\');
		if (sl) {
			sl[1] = 0;
			_snwprintf_s(out, cap, _TRUNCATE, L"%sonnxruntime.dll", exe);
			if (file_exists_w(out)) return true;
		}
	}
	wchar_t local[MAX_PATH];
	if (GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH) > 0) {
		_snwprintf_s(out, cap, _TRUNCATE, L"%s\\Fotox\\models\\onnxruntime.dll", local);
		if (file_exists_w(out)) return true;
		_snwprintf_s(out, cap, _TRUNCATE, L"%s\\cphoto\\models\\onnxruntime.dll", local);
		if (file_exists_w(out)) return true;
	}
	return false;
}

static bool find_model_file(const wchar_t *rel, wchar_t *out, size_t cap) {
	wchar_t exe[MAX_PATH];
	if (GetModuleFileNameW(NULL, exe, MAX_PATH) > 0) {
		wchar_t *sl = wcsrchr(exe, L'\\');
		if (sl) {
			sl[1] = 0;
			_snwprintf_s(out, cap, _TRUNCATE, L"%smodels\\%s", exe, rel);
			if (file_exists_w(out)) return true;
		}
	}
	_snwprintf_s(out, cap, _TRUNCATE, L"models\\%s", rel);
	if (file_exists_w(out)) return true;
	wchar_t local[MAX_PATH];
	if (GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH) > 0) {
		_snwprintf_s(out, cap, _TRUNCATE, L"%s\\cphoto\\models\\%s", local, rel);
		if (file_exists_w(out)) return true;
		_snwprintf_s(out, cap, _TRUNCATE, L"%s\\Fotox\\models\\%s", local, rel);
		if (file_exists_w(out)) return true;
	}
	return false;
}

static bool ort_ok(OrtStatus *st) {
	if (!st) return true;
	g_ai.api->ReleaseStatus(st);
	return false;
}

static OrtSession *load_session(const wchar_t *rel_path, bool enable_dml, int opt_level) {
	wchar_t path[MAX_PATH];
	if (!find_model_file(rel_path, path, MAX_PATH)) return NULL;
	OrtSessionOptions *opts = NULL;
	if (!ort_ok(g_ai.api->CreateSessionOptions(&opts)) || !opts) return NULL;
	ort_ok(g_ai.api->SetSessionGraphOptimizationLevel(opts, opt_level));
	ort_ok(g_ai.api->SetIntraOpNumThreads(opts, 4));
	if (enable_dml && g_ai.append_dml) {
		ort_ok(g_ai.api->SetSessionExecutionMode(opts, ORT_SEQUENTIAL));
		ort_ok(g_ai.api->DisableMemPattern(opts));
		OrtStatus *dml_st = g_ai.append_dml(opts, 0);
		if (dml_st) g_ai.api->ReleaseStatus(dml_st);
	}
	OrtSession *sess = NULL;
	if (!ort_ok(g_ai.api->CreateSession(g_ai.env, path, opts, &sess))) sess = NULL;
	g_ai.api->ReleaseSessionOptions(opts);
	return sess;
}

static void ai_ensure_init(void) {
	if (g_ai.inited) return;
	wchar_t dll_path[MAX_PATH];
	if (!find_ort_dll(dll_path, MAX_PATH)) goto done;
	g_ai.dll = LoadLibraryW(dll_path);
	if (!g_ai.dll) goto done;
	OrtGetApiBaseFn get_base = (OrtGetApiBaseFn)GetProcAddress(g_ai.dll, "OrtGetApiBase");
	if (!get_base) goto fail;
	const OrtApiBaseMin *base = get_base();
	if (!base || !base->GetApi) goto fail;
	g_ai.api = base->GetApi(ORT_API_VERSION_MIN);
	if (!g_ai.api) goto fail;
	g_ai.append_dml = (OrtAppendDmlFn)GetProcAddress(g_ai.dll, "OrtSessionOptionsAppendExecutionProvider_DML");
	if (!ort_ok(g_ai.api->CreateEnv(ORT_LOGGING_LEVEL_WARNING, "cphoto", &g_ai.env)) || !g_ai.env) goto fail;
	if (!ort_ok(g_ai.api->CreateCpuMemoryInfo(ORT_ARENA_ALLOCATOR, ORT_MEM_DEFAULT, &g_ai.mem)) || !g_ai.mem) goto fail;
	g_ai.ready = true;
	goto done;
fail:
	if (g_ai.env && g_ai.api) { g_ai.api->ReleaseEnv(g_ai.env); g_ai.env = NULL; }
	if (g_ai.dll) { FreeLibrary(g_ai.dll); g_ai.dll = NULL; }
	g_ai.api = NULL;
done:
	plat_barrier();
	g_ai.inited = true;
}

bool plat_ai_available(void) {
	if (g_ai.inited) { plat_barrier(); return g_ai.ready; }
	plat_rw_exclusive(&g_ai.lock);
	ai_ensure_init();
	bool ok = g_ai.ready;
	plat_rw_exclusive_done(&g_ai.lock);
	return ok;
}

static OrtSession *load_birefnet(bool dml) {
	OrtSession *s = load_session(L"birefnet-lite\\model_fp16.onnx", dml, dml ? ORT_ENABLE_BASIC : ORT_ENABLE_BASIC);
	if (s) return s;
	return load_session(L"birefnet-lite\\BiRefNet-general-bb_swin_v1_tiny-epoch_232.onnx", dml, dml ? ORT_DISABLE_ALL : ORT_ENABLE_BASIC);
}

static bool ensure_sam_sessions(bool need_dec) {
	if (!g_ai.sam_enc) {
		g_ai.sam_enc = load_session(L"sam2.1-hiera-small\\vision_encoder_fp16.onnx", true, ORT_ENABLE_ALL);
		if (g_ai.sam_enc) {
			g_ai.sam2 = true;
		} else {
			g_ai.sam2 = false;
			g_ai.sam_enc = load_session(L"efficientsam-vitt\\efficient_sam_vitt_encoder.onnx", true, ORT_ENABLE_ALL);
		}
	}
	if (need_dec && !g_ai.sam_dec && g_ai.sam_enc) {
		g_ai.sam_dec = g_ai.sam2
			? load_session(L"sam2.1-hiera-small\\prompt_encoder_mask_decoder.onnx", false, ORT_ENABLE_ALL)
			: load_session(L"efficientsam-vitt\\efficient_sam_vitt_decoder.onnx", false, ORT_ENABLE_ALL);
	}
	return g_ai.sam_enc != NULL && (!need_dec || g_ai.sam_dec != NULL);
}

void plat_ai_warmup(void) {
	plat_rw_exclusive(&g_ai.lock);
	ai_ensure_init();
	if (g_ai.ready) ensure_sam_sessions(true);
	plat_rw_exclusive_done(&g_ai.lock);
}

bool plat_ai_subject(const float *nchw_rgb, int w, int h, float *out_logits) {
	if (!nchw_rgb || !out_logits || w <= 0 || h <= 0) return false;
	plat_rw_exclusive(&g_ai.lock);
	ai_ensure_init();
	if (!g_ai.ready) { plat_rw_exclusive_done(&g_ai.lock); return false; }
	if (!g_ai.birefnet) g_ai.birefnet = load_birefnet(true);
	if (!g_ai.birefnet) { plat_rw_exclusive_done(&g_ai.lock); return false; }

	int64_t shape[4] = { 1, 3, h, w };
	size_t bytes = (size_t)3 * (size_t)w * (size_t)h * sizeof(float);
	OrtValue *in_val = NULL, *out_val = NULL;
	bool ok = false;
	if (ort_ok(g_ai.api->CreateTensorWithDataAsOrtValue(g_ai.mem, (void *)nchw_rgb, bytes, shape, 4,
	                                                     ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &in_val))) {
		const char *in_names[1] = { "input_image" };
		const char *out_names[1] = { "output_image" };
		if (!ort_ok(g_ai.api->Run(g_ai.birefnet, NULL, in_names, (const OrtValue *const *)&in_val, 1,
		                          out_names, 1, &out_val)) || !out_val) {
			/* DML can hit OOM on 1024x1024 BiRefNet; fall back to CPU session. */
			if (out_val) { g_ai.api->ReleaseValue(out_val); out_val = NULL; }
			g_ai.api->ReleaseSession(g_ai.birefnet);
			g_ai.birefnet = load_birefnet(false);
			if (g_ai.birefnet &&
			    !ort_ok(g_ai.api->Run(g_ai.birefnet, NULL, in_names, (const OrtValue *const *)&in_val, 1,
			                          out_names, 1, &out_val))) {
				if (out_val) { g_ai.api->ReleaseValue(out_val); out_val = NULL; }
			}
		}
		if (out_val) {
			float *ptr = NULL;
			if (ort_ok(g_ai.api->GetTensorMutableData(out_val, (void **)&ptr)) && ptr) {
				memcpy(out_logits, ptr, (size_t)w * (size_t)h * sizeof(float));
				ok = true;
			}
		}
	}
	if (in_val) g_ai.api->ReleaseValue(in_val);
	if (out_val) g_ai.api->ReleaseValue(out_val);
	plat_rw_exclusive_done(&g_ai.lock);
	return ok;
}

#define SAM_EMB_FLOATS  (256 * 64 * 64)
#define SAM2_HR0_FLOATS (32 * 256 * 256)
#define SAM2_HR1_FLOATS (64 * 128 * 128)

static bool sam2_encode_locked(uint64_t image_key, const float *nchw_rgb, int w, int h) {
	if (!g_ai.cached_hr0) g_ai.cached_hr0 = (float *)xmalloc((size_t)SAM2_HR0_FLOATS * sizeof(float));
	if (!g_ai.cached_hr1) g_ai.cached_hr1 = (float *)xmalloc((size_t)SAM2_HR1_FLOATS * sizeof(float));
	if (!g_ai.cached_hr0 || !g_ai.cached_hr1) return false;
	size_t npix = (size_t)w * (size_t)h;
	float *norm = (float *)xmalloc(npix * 3 * sizeof(float));
	if (!norm) return false;
	const float mean[3] = { 0.485f, 0.456f, 0.406f }, inv_std[3] = { 1.0f / 0.229f, 1.0f / 0.224f, 1.0f / 0.225f };
	for (int c = 0; c < 3; c++) {
		const float *s = nchw_rgb + (size_t)c * npix;
		float *d = norm + (size_t)c * npix;
		for (size_t i = 0; i < npix; i++) d[i] = (s[i] - mean[c]) * inv_std[c];
	}
	int64_t shape[4] = { 1, 3, h, w };
	OrtValue *in_val = NULL, *out_vals[3] = { NULL, NULL, NULL };
	bool ok = false;
	if (ort_ok(g_ai.api->CreateTensorWithDataAsOrtValue(g_ai.mem, norm, npix * 3 * sizeof(float), shape, 4,
	                                                     ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &in_val))) {
		const char *in_names[1] = { "pixel_values" };
		const char *out_names[3] = { "image_embeddings.0", "image_embeddings.1", "image_embeddings.2" };
		if (ort_ok(g_ai.api->Run(g_ai.sam_enc, NULL, in_names, (const OrtValue *const *)&in_val, 1,
		                         out_names, 3, out_vals)) && out_vals[0] && out_vals[1] && out_vals[2]) {
			float *p0 = NULL, *p1 = NULL, *p2 = NULL;
			if (ort_ok(g_ai.api->GetTensorMutableData(out_vals[0], (void **)&p0)) &&
			    ort_ok(g_ai.api->GetTensorMutableData(out_vals[1], (void **)&p1)) &&
			    ort_ok(g_ai.api->GetTensorMutableData(out_vals[2], (void **)&p2)) && p0 && p1 && p2) {
				memcpy(g_ai.cached_hr0, p0, (size_t)SAM2_HR0_FLOATS * sizeof(float));
				memcpy(g_ai.cached_hr1, p1, (size_t)SAM2_HR1_FLOATS * sizeof(float));
				memcpy(g_ai.cached_emb, p2, (size_t)SAM_EMB_FLOATS * sizeof(float));
				g_ai.cached_key = image_key; g_ai.cached_w = w; g_ai.cached_h = h;
				ok = true;
			}
		}
	}
	if (in_val) g_ai.api->ReleaseValue(in_val);
	for (int i = 0; i < 3; i++) if (out_vals[i]) g_ai.api->ReleaseValue(out_vals[i]);
	xfree(norm);
	return ok;
}

static void upsample_logits_256(const float *src3, int dw, int dh, float *dst3) {
	const int sw = 256, sh = 256;
	float sx = (float)sw / (float)dw, sy = (float)sh / (float)dh;
	for (int k = 0; k < 3; k++) {
		const float *s = src3 + (size_t)k * sw * sh;
		float *d = dst3 + (size_t)k * (size_t)dw * (size_t)dh;
		for (int y = 0; y < dh; y++) {
			float fy = ((float)y + 0.5f) * sy - 0.5f;
			int y0 = iclamp((int)floorf(fy), 0, sh - 1), y1 = imin(y0 + 1, sh - 1);
			float wy = fclamp(fy - (float)y0, 0.0f, 1.0f);
			const float *r0 = s + (size_t)y0 * sw, *r1 = s + (size_t)y1 * sw;
			float *dr = d + (size_t)y * dw;
			for (int x = 0; x < dw; x++) {
				float fx = ((float)x + 0.5f) * sx - 0.5f;
				int x0 = iclamp((int)floorf(fx), 0, sw - 1), x1 = imin(x0 + 1, sw - 1);
				float wx = fclamp(fx - (float)x0, 0.0f, 1.0f);
				float t0 = r0[x0] + (r0[x1] - r0[x0]) * wx;
				float t1 = r1[x0] + (r1[x1] - r1[x0]) * wx;
				dr[x] = t0 + (t1 - t0) * wy;
			}
		}
	}
}

static bool sam2_decode_locked(int enc_w, int enc_h, const float *pt_coords, const float *pt_labels, int npts,
                               float *out_masks_3hw, float *out_ious_3) {
	bool is_box = npts == 2 && pt_labels[0] == 2.0f && pt_labels[1] == 3.0f;
	float box_buf[4] = { 0 }, dummy_pt[2] = { 0 };
	int64_t lbl_buf[32] = { 0 };
	int np = is_box ? 0 : imin(npts, 32), nb = is_box ? 1 : 0;
	if (is_box) memcpy(box_buf, pt_coords, sizeof box_buf);
	else for (int i = 0; i < np; i++) lbl_buf[i] = (int64_t)pt_labels[i];

	int64_t pts_sh[4] = { 1, 1, np, 2 }, lbl_sh[3] = { 1, 1, np }, box_sh[3] = { 1, nb, 4 };
	int64_t hr0_sh[4] = { 1, 32, 256, 256 }, hr1_sh[4] = { 1, 64, 128, 128 }, emb_sh[4] = { 1, 256, 64, 64 };
	OrtValue *in_vals[6] = { 0 }, *out_vals[2] = { 0 };
	bool ok = false;
	if (ort_ok(g_ai.api->CreateTensorWithDataAsOrtValue(g_ai.mem, np ? (void *)pt_coords : (void *)dummy_pt, (size_t)np * 2 * sizeof(float), pts_sh, 4, ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &in_vals[0])) &&
	    ort_ok(g_ai.api->CreateTensorWithDataAsOrtValue(g_ai.mem, lbl_buf, (size_t)np * sizeof(int64_t), lbl_sh, 3, ONNX_TENSOR_ELEMENT_DATA_TYPE_INT64, &in_vals[1])) &&
	    ort_ok(g_ai.api->CreateTensorWithDataAsOrtValue(g_ai.mem, box_buf, (size_t)nb * 4 * sizeof(float), box_sh, 3, ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &in_vals[2])) &&
	    ort_ok(g_ai.api->CreateTensorWithDataAsOrtValue(g_ai.mem, g_ai.cached_hr0, (size_t)SAM2_HR0_FLOATS * sizeof(float), hr0_sh, 4, ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &in_vals[3])) &&
	    ort_ok(g_ai.api->CreateTensorWithDataAsOrtValue(g_ai.mem, g_ai.cached_hr1, (size_t)SAM2_HR1_FLOATS * sizeof(float), hr1_sh, 4, ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &in_vals[4])) &&
	    ort_ok(g_ai.api->CreateTensorWithDataAsOrtValue(g_ai.mem, g_ai.cached_emb, (size_t)SAM_EMB_FLOATS * sizeof(float), emb_sh, 4, ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &in_vals[5]))) {
		const char *in_names[6] = { "input_points", "input_labels", "input_boxes", "image_embeddings.0", "image_embeddings.1", "image_embeddings.2" };
		const char *out_names[2] = { "pred_masks", "iou_scores" };
		if (ort_ok(g_ai.api->Run(g_ai.sam_dec, NULL, in_names, (const OrtValue *const *)in_vals, 6, out_names, 2, out_vals)) && out_vals[0] && out_vals[1]) {
			float *mptr = NULL, *iptr = NULL;
			if (ort_ok(g_ai.api->GetTensorMutableData(out_vals[0], (void **)&mptr)) &&
			    ort_ok(g_ai.api->GetTensorMutableData(out_vals[1], (void **)&iptr)) && mptr && iptr) {
				upsample_logits_256(mptr, enc_w, enc_h, out_masks_3hw);
				memcpy(out_ious_3, iptr, 3 * sizeof(float));
				ok = true;
			}
		}
	}
	for (int i = 0; i < 6; i++) if (in_vals[i]) g_ai.api->ReleaseValue(in_vals[i]);
	for (int i = 0; i < 2; i++) if (out_vals[i]) g_ai.api->ReleaseValue(out_vals[i]);
	return ok;
}

bool plat_ai_sam_encode(uint64_t image_key, const float *nchw_rgb, int w, int h) {
	if (!nchw_rgb || w <= 0 || h <= 0) return false;
	plat_rw_exclusive(&g_ai.lock);
	ai_ensure_init();
	if (!g_ai.ready) { plat_rw_exclusive_done(&g_ai.lock); return false; }
	if (g_ai.cached_emb && g_ai.cached_key == image_key && g_ai.cached_w == w && g_ai.cached_h == h) {
		plat_rw_exclusive_done(&g_ai.lock);
		return true;
	}
	if (!ensure_sam_sessions(false)) { plat_rw_exclusive_done(&g_ai.lock); return false; }
	if (!g_ai.cached_emb) {
		g_ai.cached_emb = (float *)xmalloc((size_t)SAM_EMB_FLOATS * sizeof(float));
		if (!g_ai.cached_emb) { plat_rw_exclusive_done(&g_ai.lock); return false; }
	}
	if (g_ai.sam2) {
		bool ok = sam2_encode_locked(image_key, nchw_rgb, w, h);
		plat_rw_exclusive_done(&g_ai.lock);
		return ok;
	}
	int64_t shape[4] = { 1, 3, h, w };
	size_t bytes = (size_t)3 * (size_t)w * (size_t)h * sizeof(float);
	OrtValue *in_val = NULL, *out_val = NULL;
	bool ok = false;
	if (ort_ok(g_ai.api->CreateTensorWithDataAsOrtValue(g_ai.mem, (void *)nchw_rgb, bytes, shape, 4,
	                                                     ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &in_val))) {
		const char *in_names[1] = { "batched_images" };
		const char *out_names[1] = { "image_embeddings" };
		if (ort_ok(g_ai.api->Run(g_ai.sam_enc, NULL, in_names, (const OrtValue *const *)&in_val, 1,
		                         out_names, 1, &out_val)) && out_val) {
			float *ptr = NULL;
			if (ort_ok(g_ai.api->GetTensorMutableData(out_val, (void **)&ptr)) && ptr) {
				memcpy(g_ai.cached_emb, ptr, (size_t)SAM_EMB_FLOATS * sizeof(float));
				g_ai.cached_key = image_key; g_ai.cached_w = w; g_ai.cached_h = h;
				ok = true;
			}
		}
	}
	if (in_val) g_ai.api->ReleaseValue(in_val);
	if (out_val) g_ai.api->ReleaseValue(out_val);
	plat_rw_exclusive_done(&g_ai.lock);
	return ok;
}

bool plat_ai_sam_decode(uint64_t image_key, int enc_w, int enc_h,
                        const float *pt_coords, const float *pt_labels, int npts,
                        float *out_masks_3hw, float *out_ious_3) {
	if (!pt_coords || !pt_labels || npts <= 0 || !out_masks_3hw || !out_ious_3) return false;
	plat_rw_exclusive(&g_ai.lock);
	if (!g_ai.ready || !g_ai.cached_emb || g_ai.cached_key != image_key ||
	    g_ai.cached_w != enc_w || g_ai.cached_h != enc_h) {
		plat_rw_exclusive_done(&g_ai.lock);
		return false;
	}
	if (!ensure_sam_sessions(true)) { plat_rw_exclusive_done(&g_ai.lock); return false; }
	if (g_ai.sam2) {
		bool ok = sam2_decode_locked(enc_w, enc_h, pt_coords, pt_labels, npts, out_masks_3hw, out_ious_3);
		plat_rw_exclusive_done(&g_ai.lock);
		return ok;
	}

	int64_t emb_shape[4] = { 1, 256, 64, 64 };
	int64_t pts_shape[4] = { 1, 1, npts, 2 };
	int64_t lbl_shape[3] = { 1, 1, npts };
	int64_t orig_shape[1] = { 2 };
	int64_t orig_sz[2] = { enc_h, enc_w };

	OrtValue *in_vals[4] = { NULL, NULL, NULL, NULL };
	OrtValue *out_vals[2] = { NULL, NULL };
	bool ok = false;
	if (ort_ok(g_ai.api->CreateTensorWithDataAsOrtValue(g_ai.mem, g_ai.cached_emb, (size_t)SAM_EMB_FLOATS * sizeof(float),
	                                                     emb_shape, 4, ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &in_vals[0])) &&
	    ort_ok(g_ai.api->CreateTensorWithDataAsOrtValue(g_ai.mem, (void *)pt_coords, (size_t)npts * 2 * sizeof(float),
	                                                     pts_shape, 4, ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &in_vals[1])) &&
	    ort_ok(g_ai.api->CreateTensorWithDataAsOrtValue(g_ai.mem, (void *)pt_labels, (size_t)npts * sizeof(float),
	                                                     lbl_shape, 3, ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &in_vals[2])) &&
	    ort_ok(g_ai.api->CreateTensorWithDataAsOrtValue(g_ai.mem, orig_sz, sizeof orig_sz,
	                                                     orig_shape, 1, ONNX_TENSOR_ELEMENT_DATA_TYPE_INT64, &in_vals[3]))) {
		const char *in_names[4] = { "image_embeddings", "batched_point_coords", "batched_point_labels", "orig_im_size" };
		const char *out_names[2] = { "output_masks", "iou_predictions" };
		if (ort_ok(g_ai.api->Run(g_ai.sam_dec, NULL, in_names, (const OrtValue *const *)in_vals, 4,
		                         out_names, 2, out_vals)) && out_vals[0] && out_vals[1]) {
			float *mptr = NULL, *iptr = NULL;
			if (ort_ok(g_ai.api->GetTensorMutableData(out_vals[0], (void **)&mptr)) &&
			    ort_ok(g_ai.api->GetTensorMutableData(out_vals[1], (void **)&iptr)) && mptr && iptr) {
				memcpy(out_masks_3hw, mptr, (size_t)3 * (size_t)enc_w * (size_t)enc_h * sizeof(float));
				memcpy(out_ious_3, iptr, 3 * sizeof(float));
				ok = true;
			}
		}
	}
	for (int i = 0; i < 4; i++) if (in_vals[i]) g_ai.api->ReleaseValue(in_vals[i]);
	for (int i = 0; i < 2; i++) if (out_vals[i]) g_ai.api->ReleaseValue(out_vals[i]);
	plat_rw_exclusive_done(&g_ai.lock);
	return ok;
}

void plat_ai_shutdown(void) {
	plat_rw_exclusive(&g_ai.lock);
	if (g_ai.api) {
		if (g_ai.birefnet) { g_ai.api->ReleaseSession(g_ai.birefnet); g_ai.birefnet = NULL; }
		if (g_ai.sam_enc)  { g_ai.api->ReleaseSession(g_ai.sam_enc);  g_ai.sam_enc = NULL; }
		if (g_ai.sam_dec)  { g_ai.api->ReleaseSession(g_ai.sam_dec);  g_ai.sam_dec = NULL; }
		if (g_ai.mem)      { g_ai.api->ReleaseMemoryInfo(g_ai.mem);   g_ai.mem = NULL; }
		if (g_ai.env)      { g_ai.api->ReleaseEnv(g_ai.env);          g_ai.env = NULL; }
	}
	if (g_ai.cached_emb) { xfree(g_ai.cached_emb); g_ai.cached_emb = NULL; }
	if (g_ai.cached_hr0) { xfree(g_ai.cached_hr0); g_ai.cached_hr0 = NULL; }
	if (g_ai.cached_hr1) { xfree(g_ai.cached_hr1); g_ai.cached_hr1 = NULL; }
	g_ai.sam2 = false;
	g_ai.cached_key = 0;
	g_ai.cached_w = g_ai.cached_h = 0;
	if (g_ai.dll) { FreeLibrary(g_ai.dll); g_ai.dll = NULL; }
	g_ai.api = NULL;
	g_ai.append_dml = NULL;
	g_ai.ready = false;
	g_ai.inited = false;
	plat_rw_exclusive_done(&g_ai.lock);
}
