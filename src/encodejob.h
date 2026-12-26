#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <stddef.h>

#include "framestore.h"
#include "gifenc.h"

// 把一段录好的帧缓存在后台线程里编码成 GIF。
// 不拥有 store 和 encoder：调用方在 wait() 返回之后自己释放它们。
class EncodeJob {
public:
    EncodeJob(FrameStore* store, gifenc::Encoder* encoder, int fps, const wchar_t* path);
    ~EncodeJob();  // 必须在 wait() 返回之后才能析构

    // 启动线程。结束后向 notify 投递 message（notify 可以为空）。
    bool start(HWND notify, UINT message, char* error, size_t errorChars);

    // 等线程结束，返回是否成功。失败原因见 error()。
    bool wait();

    long long done() const { return done_; }    // 已编码的帧数（线程运行中可读）
    long long total() const { return total_; }  // 总帧数
    const char* error() const { return error_; }  // UTF-8
    FrameStore* store() const { return store_; }
    gifenc::Encoder* encoder() const { return encoder_; }
    const wchar_t* path() const { return path_; }

private:
    static unsigned __stdcall threadMain(void* self);
    static void onProgress(void* ctx, long long done, long long total);

    FrameStore* store_ = nullptr;
    gifenc::Encoder* encoder_ = nullptr;
    int fps_ = 10;
    wchar_t path_[MAX_PATH] = {};
    HWND notify_ = nullptr;
    UINT message_ = 0;
    HANDLE thread_ = nullptr;
    volatile LONG64 done_ = 0;
    volatile LONG64 total_ = 0;
    bool ok_ = false;
    char error_[512] = {};
};
