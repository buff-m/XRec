#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <stddef.h>

// 清掉上次没来得及删除的帧缓存临时文件：程序崩溃或被强制结束时，
// 正在录制的临时文件会留在临时目录里。这里删除其中超过一天的 xre*.tmp。返回删除的个数。
int sweepStaleTempFiles();

// 帧缓存：录制时把「有变化的帧」顺序写进一个临时文件。
// 每条记录只存相对上一帧的变化矩形（已压缩），读回时按矩形贴回即可还原整帧。
// 这样内存占用与录制时长无关。
class FrameStore {
public:
    FrameStore();
    ~FrameStore();
    FrameStore(const FrameStore&) = delete;
    FrameStore& operator=(const FrameStore&) = delete;

    // 创建临时文件。失败时返回 false，并把原因写进 error。
    bool open(int width, int height, wchar_t* error, size_t errorChars);

    // 写入一帧（BGRX，自上而下，每行 width*4 字节，无行填充）。
    // 返回 1：与上一帧不同，已作为新帧记录；返回 0：与上一帧相同，已合并；返回 -1：出错。
    int add(const unsigned char* bgrx);

    // 结束写入。临时文件保留，供读回。
    void close();

    // 关闭并删除临时文件。
    void discard();

    const wchar_t* path() const { return path_; }

private:
    struct Pending {
        int x = 0, y = 0, w = 0, h = 0;  // 相对上一帧的变化矩形
        unsigned repeats = 0;            // 该画面持续的节拍数
        unsigned rawSize = 0;            // 未压缩字节数
        unsigned storedSize = 0;         // 实际存储字节数（与 rawSize 相等表示未压缩）
        unsigned char* data = nullptr;
        size_t capacity = 0;
    };

    void release();
    bool flushPending();
    bool writeAll(const void* data, size_t bytes);
    bool findChange(const unsigned char* bgrx, int* x, int* y, int* w, int* h) const;

    wchar_t path_[MAX_PATH + 1] = {};
    HANDLE file_ = INVALID_HANDLE_VALUE;
    void* compressor_ = nullptr;    // COMPRESSOR_HANDLE，类型只在 .cpp 里可见
    int width_ = 0;
    int height_ = 0;
    unsigned char* prev_ = nullptr;  // 上一帧的完整像素
    Pending scratch_;                // 当前帧变化矩形的未压缩数据
    Pending pending_;                // 尚不知会持续多久、还没写入文件的那条记录
    bool failed_ = false;
};

// 顺序读回帧缓存。
class FrameStoreReader {
public:
    FrameStoreReader();
    ~FrameStoreReader();
    FrameStoreReader(const FrameStoreReader&) = delete;
    FrameStoreReader& operator=(const FrameStoreReader&) = delete;

    struct Record {
        int x, y, w, h;   // 本帧相对上一帧的变化矩形（第一帧为整幅）
        unsigned repeats; // 本帧持续的节拍数
    };

    // 打开帧缓存文件。失败时返回 false，并把原因写进 error。
    bool open(const wchar_t* path, wchar_t* error, size_t errorChars);
    void close();

    int width() const { return width_; }
    int height() const { return height_; }
    long long frameCount() const { return frameCount_; }

    // 读下一条记录，并把变化矩形贴进 frame（调用方提供 width*height*4 的缓冲）。
    // 没有更多帧时返回 false；出错时也返回 false，此时 error() 非空。
    bool next(unsigned char* frameBgrx, Record* rec);

    const wchar_t* error() const { return error_; }

private:
    void fail(const wchar_t* text);
    bool readAll(void* data, size_t bytes);

    HANDLE file_ = INVALID_HANDLE_VALUE;
    void* decompressor_ = nullptr;   // DECOMPRESSOR_HANDLE
    int width_ = 0;
    int height_ = 0;
    long long frameCount_ = 0;
    unsigned char* stored_ = nullptr;  // 读入的记录数据
    size_t storedCap_ = 0;
    unsigned char* raw_ = nullptr;     // 解压后的记录数据
    size_t rawCap_ = 0;
    wchar_t error_[256] = {};
};
