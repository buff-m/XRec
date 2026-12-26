#include "pngwrite.h"

#include <objbase.h>
#include <ocidl.h>
#include <stdio.h>
#include <wchar.h>

#include "i18n.h"

#include <initguid.h>  // 放在别的头之后、紧挨着 wincodec.h：只有 WIC 的 GUID 在这一个文件里生成定义（和 audiocap.cpp 一样），不多链库
#include <wincodec.h>

namespace pngwrite {
namespace {

// 把失败原因写进 error：哪一步、码是多少。放不下就截断，但一定以 0 结尾
void setFailure(wchar_t* error, size_t errorChars, const wchar_t* step, HRESULT result) {
    if (!error || !errorChars) return;
    wchar_t hex[16] = {};
    _snwprintf_s(hex, 16, _TRUNCATE, L"%08lX", (unsigned long)result);
    i18n::format(error, errorChars, i18n::Id::CoreErrWithHex, step, hex);
}

// COM 的账是「谁初始化、谁收」：S_OK、S_FALSE 都把计数加了 1，要收一次；RPC_E_CHANGED_MODE（线程已经按别的
// 套间初始化过）和别的失败不动它
struct ComScope {
    bool balanced = false;
    ComScope() { balanced = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)); }
    ~ComScope() {
        if (balanced) CoUninitialize();
    }
};

}  // namespace

bool writePng(const unsigned char* bgrx, int width, int height, const wchar_t* path, wchar_t* error,
              size_t errorChars) {
    if (error && errorChars) error[0] = 0;
    // 画面总的字节数要放得进 32 位（CreateBitmapFromMemory 的缓冲大小是 UINT），宽的上限单独防一行放不进 int
    const bool tooBig = width > 0x7fffffff / 4 || (unsigned long long)width * (unsigned long long)height > 0xffffffffull / 4;
    if (!bgrx || !path || !path[0] || width <= 0 || height <= 0 || tooBig) {
        if (error && errorChars) {
            wcsncpy(error, i18n::tr(i18n::Id::CoreErrInvalidFrameOrPath), errorChars - 1);
            error[errorChars - 1] = 0;
        }
        return false;
    }
    wchar_t temporary[MAX_PATH + 8] = {};
    if (_snwprintf_s(temporary, MAX_PATH + 8, _TRUNCATE, L"%ls.tmp", path) < 0) {
        setFailure(error, errorChars, i18n::tr(i18n::Id::CoreErrTempPathTooLong), E_INVALIDARG);
        return false;
    }
    const UINT stride = (UINT)width * 4;
    ComScope com;
    IWICImagingFactory* factory = nullptr;
    IWICBitmap* source = nullptr;
    IWICBitmapEncoder* encoder = nullptr;
    IWICStream* stream = nullptr;
    IWICBitmapFrameEncode* frame = nullptr;
    IPropertyBag2* properties = nullptr;
    // 一步一步往下走，哪一步失败就记下那一步（step）
    const wchar_t* step = i18n::tr(i18n::Id::CoreErrWicCreate);
    HRESULT result = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
    if (SUCCEEDED(result)) {
        // 画面是 32 位 BGR 的位图，交给 WriteSource 时由 WIC 换成 24 位（IPropertyBag2 没有 WriteByName，像素格式设在帧上）
        step = i18n::tr(i18n::Id::CoreErrWicBitmap);
        result = factory->CreateBitmapFromMemory((UINT)width, (UINT)height, GUID_WICPixelFormat32bppBGR, stride,
                                                 stride * (UINT)height, const_cast<BYTE*>(bgrx), &source);
    }
    if (SUCCEEDED(result)) {
        step = i18n::tr(i18n::Id::CoreErrWicEncoder);
        result = factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder);
    }
    if (SUCCEEDED(result)) {
        step = i18n::tr(i18n::Id::CoreErrWicStream);
        result = factory->CreateStream(&stream);
    }
    if (SUCCEEDED(result)) {
        step = i18n::tr(i18n::Id::CoreErrWicOpenTemp);
        result = stream->InitializeFromFilename(temporary, GENERIC_WRITE);
    }
    if (SUCCEEDED(result)) {
        step = i18n::tr(i18n::Id::CoreErrWicInitEncoder);
        result = encoder->Initialize(stream, WICBitmapEncoderNoCache);
    }
    if (SUCCEEDED(result)) {
        step = i18n::tr(i18n::Id::CoreErrWicCreateFrame);
        result = encoder->CreateNewFrame(&frame, &properties);
    }
    if (SUCCEEDED(result)) {
        step = i18n::tr(i18n::Id::CoreErrWicInitFrame);
        result = frame->Initialize(properties);
    }
    if (SUCCEEDED(result)) {
        step = i18n::tr(i18n::Id::CoreErrWicSetSize);
        result = frame->SetSize((UINT)width, (UINT)height);
    }
    if (SUCCEEDED(result)) {
        step = i18n::tr(i18n::Id::CoreErrWicSetFormat);
        WICPixelFormatGUID format = GUID_WICPixelFormat24bppBGR;
        result = frame->SetPixelFormat(&format);
        // WIC 可能换成它支持的别的格式：不是 24 位 BGR 就算失败（PNG 编码器不会换，防着）
        if (SUCCEEDED(result) && !IsEqualGUID(format, GUID_WICPixelFormat24bppBGR)) result = E_FAIL;
    }
    if (SUCCEEDED(result)) {
        step = i18n::tr(i18n::Id::CoreErrWicWritePixels);
        result = frame->WriteSource(source, nullptr);
    }
    if (SUCCEEDED(result)) {
        step = i18n::tr(i18n::Id::CoreErrWicCommitFrame);
        result = frame->Commit();
    }
    if (SUCCEEDED(result)) {
        step = i18n::tr(i18n::Id::CoreErrWicCommitEncoder);
        result = encoder->Commit();
    }
    // 先放对象：流放掉之前文件是开着的，改不了名。COM 的 Xxx_Release 宏参数会求值两次，这里一律用 ->Release()
    if (properties) properties->Release();
    if (frame) frame->Release();
    if (stream) stream->Release();
    if (encoder) encoder->Release();
    if (source) source->Release();
    if (factory) factory->Release();
    if (SUCCEEDED(result) && !MoveFileExW(temporary, path, MOVEFILE_REPLACE_EXISTING)) {
        result = HRESULT_FROM_WIN32(GetLastError());
        step = i18n::tr(i18n::Id::CoreErrRenameTemp);
    }
    if (FAILED(result)) {
        DeleteFileW(temporary);  // 中途失败不留半个 PNG
        setFailure(error, errorChars, step, result);
        return false;
    }
    return true;
}

}  // namespace pngwrite
