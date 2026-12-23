/* Minimal C17 COM vtable bindings for Windows DirectWrite (L6). */
#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <unknwn.h>
#include <stdint.h>

typedef enum { DW_FACTORY_SHARED = 0, DW_FACTORY_ISOLATED = 1 } DW_FACTORY_TYPE;
typedef enum { DW_WEIGHT_NORMAL = 400, DW_WEIGHT_BOLD = 700 } DW_FONT_WEIGHT;
typedef enum { DW_STYLE_NORMAL = 0, DW_STYLE_OBLIQUE = 1, DW_STYLE_ITALIC = 2 } DW_FONT_STYLE;
typedef enum { DW_STRETCH_NORMAL = 5 } DW_FONT_STRETCH;
typedef enum { DW_ALIGN_LEADING = 0, DW_ALIGN_TRAILING = 1, DW_ALIGN_CENTER = 2 } DW_TEXT_ALIGN;
typedef enum { DW_WRAP_WRAP = 0, DW_WRAP_NO_WRAP = 1 } DW_WORD_WRAPPING;
typedef enum { DW_READ_LTR = 0, DW_READ_TTB = 2 } DW_READING_DIR;
typedef enum { DW_FLOW_TTB = 0, DW_FLOW_RTL = 3 } DW_FLOW_DIR;
typedef enum { DW_LINE_DEFAULT = 0, DW_LINE_UNIFORM = 1, DW_LINE_PROPORTIONAL = 2 } DW_LINE_SPACING_METHOD;
typedef enum { DW_MEASURING_NATURAL = 0 } DW_MEASURING_MODE;

typedef struct { UINT32 startPosition; UINT32 length; } DW_TEXT_RANGE;
typedef struct {
	FLOAT left, top, width, widthIncludingTrailingWhitespace, height, layoutWidth, layoutHeight;
	UINT32 maxBidiReorderingDepth, lineCount;
} DW_TEXT_METRICS;
typedef struct { FLOAT left, top, right, bottom; } DW_OVERHANG_METRICS;
/* Field order is DWRITE_HIT_TEST_METRICS's (dwrite.h): position and length come first. */
typedef struct {
	UINT32 textPosition, length;
	FLOAT left, top, width, height;
	UINT32 bidiLevel;
	BOOL isText, isTrimmed;
} DW_HIT_TEST_METRICS;

typedef struct IDWLocalizedStrings IDWLocalizedStrings;
typedef struct IDWFontCollection IDWFontCollection;
typedef struct IDWFontFamily IDWFontFamily;
typedef struct IDWTextFormat IDWTextFormat;
typedef struct IDWTextLayout IDWTextLayout;
typedef struct IDWTextLayout1 IDWTextLayout1;
typedef struct IDWFactory IDWFactory;

typedef struct {
	HRESULT(STDMETHODCALLTYPE *QueryInterface)(IDWLocalizedStrings *, REFIID, void **);
	ULONG(STDMETHODCALLTYPE *AddRef)(IDWLocalizedStrings *);
	ULONG(STDMETHODCALLTYPE *Release)(IDWLocalizedStrings *);
	UINT32(STDMETHODCALLTYPE *GetCount)(IDWLocalizedStrings *);
	HRESULT(STDMETHODCALLTYPE *FindLocaleName)(IDWLocalizedStrings *, const WCHAR *, UINT32 *, BOOL *);
	HRESULT(STDMETHODCALLTYPE *GetLocaleNameLength)(IDWLocalizedStrings *, UINT32, UINT32 *);
	HRESULT(STDMETHODCALLTYPE *GetLocaleName)(IDWLocalizedStrings *, UINT32, WCHAR *, UINT32);
	HRESULT(STDMETHODCALLTYPE *GetStringLength)(IDWLocalizedStrings *, UINT32, UINT32 *);
	HRESULT(STDMETHODCALLTYPE *GetString)(IDWLocalizedStrings *, UINT32, WCHAR *, UINT32);
} IDWLocalizedStringsVtbl;
struct IDWLocalizedStrings { const IDWLocalizedStringsVtbl *lpVtbl; };

typedef struct {
	HRESULT(STDMETHODCALLTYPE *QueryInterface)(IDWFontCollection *, REFIID, void **);
	ULONG(STDMETHODCALLTYPE *AddRef)(IDWFontCollection *);
	ULONG(STDMETHODCALLTYPE *Release)(IDWFontCollection *);
	UINT32(STDMETHODCALLTYPE *GetFontFamilyCount)(IDWFontCollection *);
	HRESULT(STDMETHODCALLTYPE *GetFontFamily)(IDWFontCollection *, UINT32, IDWFontFamily **);
	HRESULT(STDMETHODCALLTYPE *FindFamilyName)(IDWFontCollection *, const WCHAR *, UINT32 *, BOOL *);
	void *GetFontFromFontFace;
} IDWFontCollectionVtbl;
struct IDWFontCollection { const IDWFontCollectionVtbl *lpVtbl; };

typedef struct {
	HRESULT(STDMETHODCALLTYPE *QueryInterface)(IDWFontFamily *, REFIID, void **);
	ULONG(STDMETHODCALLTYPE *AddRef)(IDWFontFamily *);
	ULONG(STDMETHODCALLTYPE *Release)(IDWFontFamily *);
	void *GetFontCollection;
	UINT32(STDMETHODCALLTYPE *GetFontCount)(IDWFontFamily *);
	void *GetFont;
	HRESULT(STDMETHODCALLTYPE *GetFamilyNames)(IDWFontFamily *, IDWLocalizedStrings **);
	void *GetFirstMatchingFont;
	void *GetMatchingFonts;
} IDWFontFamilyVtbl;
struct IDWFontFamily { const IDWFontFamilyVtbl *lpVtbl; };

typedef struct {
	HRESULT(STDMETHODCALLTYPE *QueryInterface)(IDWTextFormat *, REFIID, void **);
	ULONG(STDMETHODCALLTYPE *AddRef)(IDWTextFormat *);
	ULONG(STDMETHODCALLTYPE *Release)(IDWTextFormat *);
	HRESULT(STDMETHODCALLTYPE *SetTextAlignment)(IDWTextFormat *, DW_TEXT_ALIGN);
	HRESULT(STDMETHODCALLTYPE *SetParagraphAlignment)(IDWTextFormat *, int);
	HRESULT(STDMETHODCALLTYPE *SetWordWrapping)(IDWTextFormat *, DW_WORD_WRAPPING);
	HRESULT(STDMETHODCALLTYPE *SetReadingDirection)(IDWTextFormat *, DW_READING_DIR);
	HRESULT(STDMETHODCALLTYPE *SetFlowDirection)(IDWTextFormat *, DW_FLOW_DIR);
	void *SetIncrementalTabStop, *SetTrimming;
	HRESULT(STDMETHODCALLTYPE *SetLineSpacing)(IDWTextFormat *, DW_LINE_SPACING_METHOD, FLOAT, FLOAT);
	void *GetTextAlignment, *GetParagraphAlignment, *GetWordWrapping, *GetReadingDirection, *GetFlowDirection;
	void *GetIncrementalTabStop, *GetTrimming, *GetLineSpacing, *GetFontCollection, *GetFontFamilyNameLength;
	void *GetFontFamilyName, *GetFontWeight, *GetFontStyle, *GetFontStretch, *GetFontSize;
	void *GetLocaleNameLength, *GetLocaleName;
} IDWTextFormatVtbl;
struct IDWTextFormat { const IDWTextFormatVtbl *lpVtbl; };

#define IDW_TEXTLAYOUT_METHODS \
	HRESULT(STDMETHODCALLTYPE *QueryInterface)(IDWTextLayout *, REFIID, void **); \
	ULONG(STDMETHODCALLTYPE *AddRef)(IDWTextLayout *); \
	ULONG(STDMETHODCALLTYPE *Release)(IDWTextLayout *); \
	HRESULT(STDMETHODCALLTYPE *SetTextAlignment)(IDWTextLayout *, DW_TEXT_ALIGN); \
	HRESULT(STDMETHODCALLTYPE *SetParagraphAlignment)(IDWTextLayout *, int); \
	HRESULT(STDMETHODCALLTYPE *SetWordWrapping)(IDWTextLayout *, DW_WORD_WRAPPING); \
	HRESULT(STDMETHODCALLTYPE *SetReadingDirection)(IDWTextLayout *, DW_READING_DIR); \
	HRESULT(STDMETHODCALLTYPE *SetFlowDirection)(IDWTextLayout *, DW_FLOW_DIR); \
	void *SetIncrementalTabStop, *SetTrimming; \
	HRESULT(STDMETHODCALLTYPE *SetLineSpacing)(IDWTextLayout *, DW_LINE_SPACING_METHOD, FLOAT, FLOAT); \
	void *GetTextAlignment, *GetParagraphAlignment, *GetWordWrapping, *GetReadingDirection, *GetFlowDirection; \
	void *GetIncrementalTabStop, *GetTrimming, *GetLineSpacing, *GetFontCollection, *GetFontFamilyNameLength; \
	void *GetFontFamilyName, *GetFontWeight, *GetFontStyle, *GetFontStretch, *GetFontSize; \
	void *GetLocaleNameLength, *GetLocaleName; \
	HRESULT(STDMETHODCALLTYPE *SetMaxWidth)(IDWTextLayout *, FLOAT); \
	HRESULT(STDMETHODCALLTYPE *SetMaxHeight)(IDWTextLayout *, FLOAT); \
	void *SetFontCollection; \
	HRESULT(STDMETHODCALLTYPE *SetFontFamilyName)(IDWTextLayout *, const WCHAR *, DW_TEXT_RANGE); \
	HRESULT(STDMETHODCALLTYPE *SetFontWeight)(IDWTextLayout *, DW_FONT_WEIGHT, DW_TEXT_RANGE); \
	HRESULT(STDMETHODCALLTYPE *SetFontStyle)(IDWTextLayout *, DW_FONT_STYLE, DW_TEXT_RANGE); \
	void *SetFontStretch; \
	HRESULT(STDMETHODCALLTYPE *SetFontSize)(IDWTextLayout *, FLOAT, DW_TEXT_RANGE); \
	HRESULT(STDMETHODCALLTYPE *SetUnderline)(IDWTextLayout *, BOOL, DW_TEXT_RANGE); \
	HRESULT(STDMETHODCALLTYPE *SetStrikethrough)(IDWTextLayout *, BOOL, DW_TEXT_RANGE); \
	HRESULT(STDMETHODCALLTYPE *SetDrawingEffect)(IDWTextLayout *, IUnknown *, DW_TEXT_RANGE); \
	void *SetInlineObject, *SetTypography, *SetLocaleName, *GetMaxWidth, *GetMaxHeight; \
	void *GetFontCollection2, *GetFontFamilyNameLength2, *GetFontFamilyName2, *GetFontWeight2, *GetFontStyle2; \
	void *GetFontStretch2, *GetFontSize2, *GetUnderline, *GetStrikethrough, *GetDrawingEffect; \
	void *GetInlineObject, *GetTypography, *GetLocaleNameLength2, *GetLocaleName2; \
	HRESULT(STDMETHODCALLTYPE *Draw)(IDWTextLayout *, void *, void *, FLOAT, FLOAT); \
	void *GetLineMetrics; \
	HRESULT(STDMETHODCALLTYPE *GetMetrics)(IDWTextLayout *, DW_TEXT_METRICS *); \
	HRESULT(STDMETHODCALLTYPE *GetOverhangMetrics)(IDWTextLayout *, DW_OVERHANG_METRICS *); \
	void *GetClusterMetrics, *DetermineMinWidth; \
	HRESULT(STDMETHODCALLTYPE *HitTestPoint)(IDWTextLayout *, FLOAT, FLOAT, BOOL *, BOOL *, DW_HIT_TEST_METRICS *); \
	HRESULT(STDMETHODCALLTYPE *HitTestTextPosition)(IDWTextLayout *, UINT32, BOOL, FLOAT *, FLOAT *, DW_HIT_TEST_METRICS *); \
	HRESULT(STDMETHODCALLTYPE *HitTestTextRange)(IDWTextLayout *, UINT32, UINT32, FLOAT, FLOAT, DW_HIT_TEST_METRICS *, UINT32, UINT32 *)

typedef struct { IDW_TEXTLAYOUT_METHODS; } IDWTextLayoutVtbl;
struct IDWTextLayout { const IDWTextLayoutVtbl *lpVtbl; };

typedef struct {
	IDW_TEXTLAYOUT_METHODS;
	HRESULT(STDMETHODCALLTYPE *SetPairKerning)(IDWTextLayout1 *, BOOL, DW_TEXT_RANGE);
	HRESULT(STDMETHODCALLTYPE *GetPairKerning)(IDWTextLayout1 *, UINT32, BOOL *, DW_TEXT_RANGE *);
	HRESULT(STDMETHODCALLTYPE *SetCharacterSpacing)(IDWTextLayout1 *, FLOAT, FLOAT, FLOAT, DW_TEXT_RANGE);
} IDWTextLayout1Vtbl;
struct IDWTextLayout1 { const IDWTextLayout1Vtbl *lpVtbl; };

typedef struct {
	HRESULT(STDMETHODCALLTYPE *QueryInterface)(IDWFactory *, REFIID, void **);
	ULONG(STDMETHODCALLTYPE *AddRef)(IDWFactory *);
	ULONG(STDMETHODCALLTYPE *Release)(IDWFactory *);
	HRESULT(STDMETHODCALLTYPE *GetSystemFontCollection)(IDWFactory *, IDWFontCollection **, BOOL);
	void *CreateCustomFontCollection, *RegisterFontCollectionLoader, *UnregisterFontCollectionLoader;
	void *CreateFontFileReference, *CreateCustomFontFileReference, *CreateFontFace;
	void *CreateRenderingParams, *CreateMonitorRenderingParams, *CreateCustomRenderingParams;
	void *RegisterFontFileLoader, *UnregisterFontFileLoader;
	HRESULT(STDMETHODCALLTYPE *CreateTextFormat)(IDWFactory *, const WCHAR *, IDWFontCollection *,
		DW_FONT_WEIGHT, DW_FONT_STYLE, DW_FONT_STRETCH, FLOAT, const WCHAR *, IDWTextFormat **);
	void *CreateTypography, *GetGdiInterop;
	HRESULT(STDMETHODCALLTYPE *CreateTextLayout)(IDWFactory *, const WCHAR *, UINT32, IDWTextFormat *,
		FLOAT, FLOAT, IDWTextLayout **);
	void *CreateGdiCompatibleTextLayout, *CreateEllipsisTrimmingSign, *CreateTextAnalyzer;
	void *CreateNumberSubstitution, *CreateGlyphRunAnalysis;
} IDWFactoryVtbl;
struct IDWFactory { const IDWFactoryVtbl *lpVtbl; };

HRESULT WINAPI DWriteCreateFactory(DW_FACTORY_TYPE factoryType, REFIID iid, IUnknown **factory);

typedef struct ID2DFactory ID2DFactory;
typedef struct ID2DRenderTarget ID2DRenderTarget;

typedef struct {
	HRESULT(STDMETHODCALLTYPE *QueryInterface)(ID2DFactory *, REFIID, void **);
	ULONG(STDMETHODCALLTYPE *AddRef)(ID2DFactory *);
	ULONG(STDMETHODCALLTYPE *Release)(ID2DFactory *);
	void *ReloadSystemMetrics, *GetDesktopDpi, *CreateRectangleGeometry, *CreateRoundedRectangleGeometry;
	void *CreateEllipseGeometry, *CreateGeometryGroup, *CreateTransformedGeometry, *CreatePathGeometry;
	void *CreateStrokeStyle, *CreateDrawingStateBlock;
	HRESULT(STDMETHODCALLTYPE *CreateWicBitmapRenderTarget)(ID2DFactory *, void *, const void *, ID2DRenderTarget **);
} ID2DFactoryVtbl;
struct ID2DFactory { const ID2DFactoryVtbl *lpVtbl; };

typedef struct {
	HRESULT(STDMETHODCALLTYPE *QueryInterface)(ID2DRenderTarget *, REFIID, void **);
	ULONG(STDMETHODCALLTYPE *AddRef)(ID2DRenderTarget *);
	ULONG(STDMETHODCALLTYPE *Release)(ID2DRenderTarget *);
	void *GetFactory;
	void *CreateBitmap, *CreateBitmapFromWicBitmap, *CreateSharedBitmap, *CreateBitmapBrush;
	HRESULT(STDMETHODCALLTYPE *CreateSolidColorBrush)(ID2DRenderTarget *, const void *, const void *, IUnknown **);
	void *CreateGradientStopCollection, *CreateLinearGradientBrush, *CreateRadialGradientBrush;
	void *CreateCompatibleRenderTarget, *CreateLayer, *CreateMesh;
	void *DrawLine, *DrawRectangle, *FillRectangle, *DrawRoundedRectangle, *FillRoundedRectangle;
	void *DrawEllipse, *FillEllipse, *DrawGeometry, *FillGeometry, *FillMesh, *FillOpacityMask;
	void *DrawBitmap, *DrawText;
	void(STDMETHODCALLTYPE *DrawTextLayout)(ID2DRenderTarget *, D2D1_POINT_2F, IDWTextLayout *, IUnknown *, UINT32);
	void *DrawGlyphRun;
	void(STDMETHODCALLTYPE *SetTransform)(ID2DRenderTarget *, const D2D1_MATRIX_3X2_F *);
	void *GetTransform, *SetAntialiasMode, *GetAntialiasMode;
	void(STDMETHODCALLTYPE *SetTextAntialiasMode)(ID2DRenderTarget *, UINT32);
	void *GetTextAntialiasMode, *SetTextRenderingParams, *GetTextRenderingParams, *SetTags, *GetTags;
	void *PushLayer, *PopLayer, *Flush, *SaveDrawingState, *RestoreDrawingState;
	void *PushAxisAlignedClip, *PopAxisAlignedClip;
	void(STDMETHODCALLTYPE *Clear)(ID2DRenderTarget *, const D2D1_COLOR_F *);
	void(STDMETHODCALLTYPE *BeginDraw)(ID2DRenderTarget *);
	HRESULT(STDMETHODCALLTYPE *EndDraw)(ID2DRenderTarget *, UINT64 *, UINT64 *);
} ID2DRenderTargetVtbl;
struct ID2DRenderTarget { const ID2DRenderTargetVtbl *lpVtbl; };
