#include "clipboard.h"

#include <shlobj.h>  // DROPFILES
#include <string.h>

#include "i18n.h"

namespace clipboard {
namespace {

// 把失败原因写进 error（可以为空）。放不下就截断，但一定以 0 结尾
void setError(wchar_t* error, size_t errorChars, const wchar_t* message) {
    if (!error || !errorChars) return;
    wcsncpy(error, message, errorChars - 1);
    error[errorChars - 1] = 0;
}

// 把拼好的数据块放进剪贴板（format 是 CF_HDROP 或 CF_DIB）。别的程序可能正占着剪贴板（复制、粘贴的瞬间），
// 隔一会儿再试。成功之后内存归系统所有，不能再释放；失败时内存放掉、原因写进 error，返回 false
bool put(UINT format, HGLOBAL memory, wchar_t* error, size_t errorChars) {
    bool opened = false;
    for (int attempt = 0; attempt < 5 && !opened; ++attempt) {
        if (attempt) Sleep(20);
        opened = OpenClipboard(nullptr) != FALSE;
    }
    if (!opened) {
        GlobalFree(memory);
        setError(error, errorChars, i18n::tr(i18n::Id::CoreErrClipboardBusy));
        return false;
    }
    const bool ok = EmptyClipboard() && SetClipboardData(format, memory) != nullptr;
    CloseClipboard();
    if (!ok) {
        GlobalFree(memory);
        setError(error, errorChars, i18n::tr(i18n::Id::CoreErrClipboardWrite));
        return false;
    }
    return true;
}

}  // namespace

size_t hdropBytes(const wchar_t* path) {
    return sizeof(DROPFILES) + (path ? wcslen(path) + 2 : 2) * sizeof(wchar_t);
}

bool buildHdrop(const wchar_t* path, unsigned char* buffer, size_t bufferBytes, size_t* outBytes) {
    if (outBytes) *outBytes = 0;
    if (!path || !path[0] || !buffer) return false;
    const size_t chars = wcslen(path);
    const size_t needed = sizeof(DROPFILES) + (chars + 2) * sizeof(wchar_t);
    if (bufferBytes < needed) return false;
    DROPFILES header = {};
    header.pFiles = sizeof(DROPFILES);
    header.fWide = TRUE;
    memcpy(buffer, &header, sizeof(header));
    wchar_t* files = (wchar_t*)(buffer + sizeof(DROPFILES));
    memcpy(files, path, chars * sizeof(wchar_t));
    files[chars] = 0;
    files[chars + 1] = 0;
    if (outBytes) *outBytes = needed;
    return true;
}

bool copyFile(const wchar_t* path, wchar_t* error, size_t errorChars) {
    if (error && errorChars) error[0] = 0;
    const size_t bytes = hdropBytes(path);
    HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!memory) {
        setError(error, errorChars, i18n::tr(i18n::Id::CoreOutOfMemory));
        return false;
    }
    void* data = GlobalLock(memory);
    const bool built = data && buildHdrop(path, (unsigned char*)data, bytes, nullptr);
    if (data) GlobalUnlock(memory);
    if (!built) {
        GlobalFree(memory);
        setError(error, errorChars, i18n::tr(i18n::Id::CoreErrInvalidPath));
        return false;
    }
    return put(CF_HDROP, memory, error, errorChars);
}

size_t dibBytes(int width, int height) {
    // 宽的上限和 buildDib 一样（画面每行 width × 4 字节要先放得进 int）
    if (width <= 0 || height <= 0 || width > 0x7fffffff / 4) return 0;
    return sizeof(BITMAPINFOHEADER) + ((size_t)width * 3 + 3) / 4 * 4 * (size_t)height;
}

bool buildDib(const unsigned char* bgrx, int width, int height, unsigned char* buffer, size_t bufferBytes,
              size_t* outBytes) {
    if (outBytes) *outBytes = 0;
    if (!bgrx || !buffer || width <= 0 || height <= 0 || width > 0x7fffffff / 4) return false;
    const size_t row = ((size_t)width * 3 + 3) / 4 * 4;  // 每行补齐到 4 字节
    const size_t needed = sizeof(BITMAPINFOHEADER) + row * (size_t)height;
    if (bufferBytes < needed) return false;
    BITMAPINFOHEADER header = {};
    header.biSize = sizeof(BITMAPINFOHEADER);
    header.biWidth = width;
    header.biHeight = height;  // 正数：自下而上
    header.biPlanes = 1;
    header.biBitCount = 24;
    header.biCompression = BI_RGB;
    header.biSizeImage = (DWORD)(row * (size_t)height);
    memcpy(buffer, &header, sizeof(header));
    for (int y = 0; y < height; ++y) {
        // 画面是自上而下的，DIB 是自下而上的：画面的最后一行是 DIB 的第一行
        const unsigned char* src = bgrx + (size_t)(height - 1 - y) * width * 4;
        unsigned char* dst = buffer + sizeof(BITMAPINFOHEADER) + row * (size_t)y;
        for (int x = 0; x < width; ++x) {
            dst[0] = src[0];
            dst[1] = src[1];
            dst[2] = src[2];  // BGR，丢掉第 4 个字节
            src += 4;
            dst += 3;
        }
        memset(dst, 0, row - (size_t)width * 3);  // 行尾补齐的字节清零
    }
    if (outBytes) *outBytes = needed;
    return true;
}

bool copyImage(const unsigned char* bgrx, int width, int height, wchar_t* error, size_t errorChars) {
    if (error && errorChars) error[0] = 0;
    const size_t bytes = dibBytes(width, height);
    HGLOBAL memory = bytes ? GlobalAlloc(GMEM_MOVEABLE, bytes) : nullptr;
    if (!memory) {
        setError(error, errorChars, i18n::tr(i18n::Id::CoreErrOomOrInvalidFrame));
        return false;
    }
    void* data = GlobalLock(memory);
    const bool built = data && buildDib(bgrx, width, height, (unsigned char*)data, bytes, nullptr);
    if (data) GlobalUnlock(memory);
    if (!built) {
        GlobalFree(memory);
        setError(error, errorChars, i18n::tr(i18n::Id::CoreErrInvalidFrame));
        return false;
    }
    return put(CF_DIB, memory, error, errorChars);
}

bool copyText(const wchar_t* text, wchar_t* error, size_t errorChars) {
    if (error && errorChars) error[0] = 0;
    if (!text || !text[0]) {
        setError(error, errorChars, i18n::tr(i18n::Id::CoreErrNoTextToCopy));
        return false;
    }
    const size_t bytes = (wcslen(text) + 1) * sizeof(wchar_t);
    HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!memory) {
        setError(error, errorChars, i18n::tr(i18n::Id::CoreOutOfMemory));
        return false;
    }
    void* data = GlobalLock(memory);
    if (!data) {
        GlobalFree(memory);
        setError(error, errorChars, i18n::tr(i18n::Id::CoreOutOfMemory));
        return false;
    }
    memcpy(data, text, bytes);
    GlobalUnlock(memory);
    return put(CF_UNICODETEXT, memory, error, errorChars);
}

}  // namespace clipboard
