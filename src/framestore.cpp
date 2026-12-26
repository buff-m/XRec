#include "framestore.h"

#include <compressapi.h>

#include <cstdio>
#include <cstring>
#include <cwchar>

#include "i18n.h"

// 系统压缩 API（compressapi.h）的实现位于 cabinet.dll
#pragma comment(lib, "cabinet.lib")

namespace {

const unsigned kMagic = 0x31465247;  // "GFR1"

struct FileHeader {
    unsigned magic;
    unsigned width;
    unsigned height;
    unsigned reserved[2];
};

struct RecordHeader {
    int x, y, w, h;
    unsigned repeats;
    unsigned rawSize;
    unsigned storedSize;
};

// 压缩输出最坏情况下会略大于输入，多留一些余量
const size_t kCompressSlack = 65536;

// 启动时清理遗留临时文件的时限：一天（FILETIME 的单位是 100 纳秒）
const ULONGLONG kStaleTempAge = 24ULL * 60 * 60 * 10000000;

void setError(wchar_t* error, size_t errorChars, const wchar_t* text) {
    if (!error || errorChars == 0) return;
    std::wcsncpy(error, text, errorChars - 1);
    error[errorChars - 1] = 0;
}

void setErrorWithCode(wchar_t* error, size_t errorChars, const wchar_t* text, DWORD code) {
    if (!error || errorChars == 0) return;
    i18n::format(error, errorChars, i18n::Id::CoreErrWithCode, text, (unsigned long)code);
}

// 保证缓冲区至少能放 needed 字节（只增不减）
bool ensureBuffer(unsigned char** buffer, size_t* capacity, size_t needed) {
    if (*capacity >= needed) return true;
    void* p = *buffer ? HeapReAlloc(GetProcessHeap(), 0, *buffer, needed)
                      : HeapAlloc(GetProcessHeap(), 0, needed);
    if (!p) return false;
    *buffer = (unsigned char*)p;
    *capacity = needed;
    return true;
}

bool writeBytes(HANDLE file, const unsigned char* data, size_t bytes) {
    while (bytes > 0) {
        const size_t chunkLimit = (size_t)1 << 30;
        const DWORD chunk = (DWORD)(bytes > chunkLimit ? chunkLimit : bytes);
        DWORD written = 0;
        if (!WriteFile(file, data, chunk, &written, nullptr) || written != chunk) return false;
        data += chunk;
        bytes -= chunk;
    }
    return true;
}

// 返回 a、b 两行里第一个不同像素的下标；完全相同返回 pixels
int firstDiffPixel(const unsigned* a, const unsigned* b, int pixels) {
    for (int i = 0; i < pixels; ++i)
        if (a[i] != b[i]) return i;
    return pixels;
}

// 返回 a、b 两行里最后一个不同像素的下标；完全相同返回 -1
int lastDiffPixel(const unsigned* a, const unsigned* b, int pixels) {
    for (int i = pixels - 1; i >= 0; --i)
        if (a[i] != b[i]) return i;
    return -1;
}

}  // namespace

// ---- FrameStore ----

FrameStore::FrameStore() = default;

FrameStore::~FrameStore() {
    discard();
}

bool FrameStore::open(int width, int height, wchar_t* error, size_t errorChars) {
    discard();
    if (width <= 0 || height <= 0 || width > 32767 || height > 32767) {
        setError(error, errorChars, i18n::tr(i18n::Id::CoreErrInvalidFrameSize));
        return false;
    }

    wchar_t tempDir[MAX_PATH + 1] = {};
    const DWORD tempLen = GetTempPathW(MAX_PATH + 1, tempDir);
    if (tempLen == 0 || tempLen > MAX_PATH + 1) {
        setErrorWithCode(error, errorChars, i18n::tr(i18n::Id::CoreErrGetTempDir), GetLastError());
        return false;
    }
    // GetTempFileNameW 会顺手创建一个空文件，保证名字唯一
    if (!GetTempFileNameW(tempDir, L"xre", 0, path_)) {
        setErrorWithCode(error, errorChars, i18n::tr(i18n::Id::CoreErrCreateTempName), GetLastError());
        return false;
    }

    file_ = CreateFileW(path_, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                        FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (file_ == INVALID_HANDLE_VALUE) {
        setErrorWithCode(error, errorChars, i18n::tr(i18n::Id::CoreErrCannotWriteTemp), GetLastError());
        release();
        return false;
    }
    if (!CreateCompressor(COMPRESS_ALGORITHM_XPRESS_HUFF, nullptr, (PCOMPRESSOR_HANDLE)&compressor_)) {
        setErrorWithCode(error, errorChars, i18n::tr(i18n::Id::CoreErrInitCompressor), GetLastError());
        release();
        return false;
    }
    prev_ = (unsigned char*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, (size_t)width * height * 4);
    if (!prev_) {
        setError(error, errorChars, i18n::tr(i18n::Id::CoreOutOfMemory));
        release();
        return false;
    }

    width_ = width;
    height_ = height;
    const FileHeader header = {kMagic, (unsigned)width, (unsigned)height, {0, 0}};
    if (!writeAll(&header, sizeof(header))) {
        setErrorWithCode(error, errorChars, i18n::tr(i18n::Id::CoreErrWriteTempFile), GetLastError());
        release();
        return false;
    }
    return true;
}

bool FrameStore::findChange(const unsigned char* bgrx, int* x, int* y, int* w, int* h) const {
    const size_t rowBytes = (size_t)width_ * 4;
    int minX = width_;
    int minY = height_;
    int maxX = -1;
    int maxY = -1;
    for (int row = 0; row < height_; ++row) {
        const unsigned char* a = prev_ + (size_t)row * rowBytes;
        const unsigned char* b = bgrx + (size_t)row * rowBytes;
        if (std::memcmp(a, b, rowBytes) == 0) continue;
        if (row < minY) minY = row;
        maxY = row;
        const unsigned* wa = (const unsigned*)a;
        const unsigned* wb = (const unsigned*)b;
        const int lo = firstDiffPixel(wa, wb, width_);
        const int hi = lastDiffPixel(wa, wb, width_);
        if (lo < minX) minX = lo;
        if (hi > maxX) maxX = hi;
    }
    if (maxX < 0) return false;
    *x = minX;
    *y = minY;
    *w = maxX - minX + 1;
    *h = maxY - minY + 1;
    return true;
}

bool FrameStore::flushPending() {
    if (pending_.repeats == 0) return true;
    const RecordHeader header = {pending_.x, pending_.y, pending_.w, pending_.h,
                                 pending_.repeats, pending_.rawSize, pending_.storedSize};
    if (!writeAll(&header, sizeof(header)) || !writeAll(pending_.data, pending_.storedSize)) {
        failed_ = true;
        return false;
    }
    pending_.repeats = 0;
    return true;
}

int FrameStore::add(const unsigned char* bgrx) {
    if (failed_ || file_ == INVALID_HANDLE_VALUE || !prev_) return -1;

    int x = 0;
    int y = 0;
    int w = width_;
    int h = height_;
    if (pending_.repeats > 0) {  // 第一帧恒为整幅，之后才需要比较
        if (!findChange(bgrx, &x, &y, &w, &h)) {
            ++pending_.repeats;
            return 0;
        }
    }
    if (!flushPending()) return -1;

    // 把变化矩形从新帧里取出来
    const size_t rowBytes = (size_t)w * 4;
    const size_t rawSize = rowBytes * (size_t)h;
    if (!ensureBuffer(&scratch_.data, &scratch_.capacity, rawSize)) {
        failed_ = true;
        return -1;
    }
    for (int row = 0; row < h; ++row) {
        std::memcpy(scratch_.data + (size_t)row * rowBytes,
                    bgrx + ((size_t)(y + row) * width_ + x) * 4, rowBytes);
    }

    // 压缩；压不小就原样存
    if (!ensureBuffer(&pending_.data, &pending_.capacity, rawSize + kCompressSlack)) {
        failed_ = true;
        return -1;
    }
    SIZE_T stored = 0;
    if (!Compress((COMPRESSOR_HANDLE)compressor_, scratch_.data, rawSize, pending_.data,
                  pending_.capacity, &stored)) {
        failed_ = true;
        return -1;
    }
    if (stored >= rawSize) {
        std::memcpy(pending_.data, scratch_.data, rawSize);
        stored = rawSize;
    }

    pending_.x = x;
    pending_.y = y;
    pending_.w = w;
    pending_.h = h;
    pending_.repeats = 1;
    pending_.rawSize = (unsigned)rawSize;
    pending_.storedSize = (unsigned)stored;

    // 用新内容更新「上一帧」
    for (int row = 0; row < h; ++row) {
        std::memcpy(prev_ + ((size_t)(y + row) * width_ + x) * 4,
                    bgrx + ((size_t)(y + row) * width_ + x) * 4, rowBytes);
    }
    return 1;
}

bool FrameStore::writeAll(const void* data, size_t bytes) {
    return writeBytes(file_, (const unsigned char*)data, bytes);
}

void FrameStore::release() {
    if (file_ != INVALID_HANDLE_VALUE) {
        CloseHandle(file_);
        file_ = INVALID_HANDLE_VALUE;
    }
    if (compressor_) {
        CloseCompressor((COMPRESSOR_HANDLE)compressor_);
        compressor_ = nullptr;
    }
    if (prev_) {
        HeapFree(GetProcessHeap(), 0, prev_);
        prev_ = nullptr;
    }
    if (scratch_.data) HeapFree(GetProcessHeap(), 0, scratch_.data);
    scratch_ = Pending();
    if (pending_.data) HeapFree(GetProcessHeap(), 0, pending_.data);
    pending_ = Pending();
}

void FrameStore::close() {
    flushPending();
    release();
}

void FrameStore::discard() {
    release();
    if (path_[0]) {
        DeleteFileW(path_);
        path_[0] = 0;
    }
}

int sweepStaleTempFiles() {
    wchar_t tempDir[MAX_PATH + 1] = {};
    const DWORD tempLen = GetTempPathW(MAX_PATH + 1, tempDir);
    if (tempLen == 0 || tempLen > MAX_PATH + 1) return 0;

    wchar_t pattern[MAX_PATH + 16] = {};
    _snwprintf_s(pattern, MAX_PATH + 16, _TRUNCATE, L"%lsxre*.tmp", tempDir);

    // 只删超过一天的：正好有个副本在录制时，它的文件肯定比这新（而且被占用着也删不掉）
    FILETIME now = {};
    GetSystemTimeAsFileTime(&now);
    const ULONGLONG nowTicks = ((ULONGLONG)now.dwHighDateTime << 32) | now.dwLowDateTime;
    const ULONGLONG cutoff = nowTicks - kStaleTempAge;

    int removed = 0;
    WIN32_FIND_DATAW found = {};
    HANDLE search = FindFirstFileW(pattern, &found);
    if (search == INVALID_HANDLE_VALUE) return 0;
    do {
        if (found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        const ULONGLONG written = ((ULONGLONG)found.ftLastWriteTime.dwHighDateTime << 32) |
                                  found.ftLastWriteTime.dwLowDateTime;
        // 比时限新的不动；取不到修改时间（为 0）的也不动，宁可漏删
        if (written == 0 || written >= cutoff) continue;
        wchar_t path[MAX_PATH + 1] = {};
        _snwprintf_s(path, MAX_PATH + 1, _TRUNCATE, L"%ls%ls", tempDir, found.cFileName);
        if (DeleteFileW(path)) ++removed;
    } while (FindNextFileW(search, &found));
    FindClose(search);
    return removed;
}

// ---- FrameStoreReader ----

FrameStoreReader::FrameStoreReader() = default;

FrameStoreReader::~FrameStoreReader() {
    close();
    if (decompressor_) {
        CloseDecompressor((DECOMPRESSOR_HANDLE)decompressor_);
        decompressor_ = nullptr;
    }
    if (stored_) HeapFree(GetProcessHeap(), 0, stored_);
    if (raw_) HeapFree(GetProcessHeap(), 0, raw_);
}

void FrameStoreReader::fail(const wchar_t* text) {
    setError(error_, sizeof(error_) / sizeof(error_[0]), text);
}

bool FrameStoreReader::readAll(void* data, size_t bytes) {
    unsigned char* p = (unsigned char*)data;
    while (bytes > 0) {
        const size_t chunkLimit = (size_t)1 << 30;
        const DWORD chunk = (DWORD)(bytes > chunkLimit ? chunkLimit : bytes);
        DWORD got = 0;
        if (!ReadFile(file_, p, chunk, &got, nullptr) || got == 0) return false;
        p += got;
        bytes -= got;
    }
    return true;
}

bool FrameStoreReader::open(const wchar_t* path, wchar_t* error, size_t errorChars) {
    close();
    error_[0] = 0;
    if (error && errorChars) error[0] = 0;

    file_ = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                        FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (file_ == INVALID_HANDLE_VALUE) {
        const DWORD code = GetLastError();
        fail(i18n::tr(i18n::Id::CoreErrOpenFrameStore));
        setErrorWithCode(error, errorChars, error_, code);
        return false;
    }

    FileHeader header = {};
    if (!readAll(&header, sizeof(header)) || header.magic != kMagic || header.width == 0 ||
        header.height == 0) {
        fail(i18n::tr(i18n::Id::CoreErrInvalidFrameStore));
        setError(error, errorChars, error_);
        close();
        return false;
    }
    width_ = (int)header.width;
    height_ = (int)header.height;

    // 先数一遍有多少条记录
    for (;;) {
        RecordHeader rec = {};
        DWORD got = 0;
        if (!ReadFile(file_, &rec, sizeof(rec), &got, nullptr)) {
            fail(i18n::tr(i18n::Id::CoreErrReadFrameStore));
            setError(error, errorChars, error_);
            close();
            return false;
        }
        if (got == 0) break;  // 正常读完
        if (got != sizeof(rec)) {
            fail(i18n::tr(i18n::Id::CoreErrTruncatedFrameStore));
            setError(error, errorChars, error_);
            close();
            return false;
        }
        LARGE_INTEGER skip;
        skip.QuadPart = rec.storedSize;
        if (!SetFilePointerEx(file_, skip, nullptr, FILE_CURRENT)) {
            fail(i18n::tr(i18n::Id::CoreErrReadFrameStore));
            setError(error, errorChars, error_);
            close();
            return false;
        }
        ++frameCount_;
    }

    LARGE_INTEGER start;
    start.QuadPart = (LONGLONG)sizeof(FileHeader);
    SetFilePointerEx(file_, start, nullptr, FILE_BEGIN);
    return true;
}

void FrameStoreReader::close() {
    if (file_ != INVALID_HANDLE_VALUE) {
        CloseHandle(file_);
        file_ = INVALID_HANDLE_VALUE;
    }
}

bool FrameStoreReader::next(unsigned char* frame, Record* rec) {
    if (file_ == INVALID_HANDLE_VALUE) return false;
    RecordHeader h = {};
    DWORD got = 0;
    if (!ReadFile(file_, &h, sizeof(h), &got, nullptr)) {
        fail(i18n::tr(i18n::Id::CoreErrReadFrameStore));
        return false;
    }
    if (got == 0) return false;  // 没有更多帧
    if (got != sizeof(h) || h.w <= 0 || h.h <= 0 || h.x < 0 || h.y < 0 || h.rawSize == 0 ||
        h.storedSize == 0 || h.x + h.w > width_ || h.y + h.h > height_) {
        fail(i18n::tr(i18n::Id::CoreErrTruncatedFrameStore));
        return false;
    }
    if (!ensureBuffer(&stored_, &storedCap_, h.storedSize) ||
        !ensureBuffer(&raw_, &rawCap_, h.rawSize)) {
        fail(i18n::tr(i18n::Id::CoreOutOfMemory));
        return false;
    }
    if (!readAll(stored_, h.storedSize)) {
        fail(i18n::tr(i18n::Id::CoreErrTruncatedFrameStore));
        return false;
    }

    const unsigned char* data = stored_;
    if (h.storedSize != h.rawSize) {
        if (!decompressor_ &&
            !CreateDecompressor(COMPRESS_ALGORITHM_XPRESS_HUFF, nullptr,
                                (PDECOMPRESSOR_HANDLE)&decompressor_)) {
            fail(i18n::tr(i18n::Id::CoreErrInitDecompressor));
            return false;
        }
        SIZE_T written = 0;
        if (!Decompress((DECOMPRESSOR_HANDLE)decompressor_, stored_, h.storedSize, raw_, h.rawSize,
                        &written) ||
            written != h.rawSize) {
            fail(i18n::tr(i18n::Id::CoreErrDecompressFrame));
            return false;
        }
        data = raw_;
    }

    const size_t rowBytes = (size_t)h.w * 4;
    for (int row = 0; row < h.h; ++row) {
        std::memcpy(frame + ((size_t)(h.y + row) * width_ + h.x) * 4,
                    data + (size_t)row * rowBytes, rowBytes);
    }
    rec->x = h.x;
    rec->y = h.y;
    rec->w = h.w;
    rec->h = h.h;
    rec->repeats = h.repeats;
    return true;
}
