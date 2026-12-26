// GIF 编码（基于内嵌的裁剪版 ffmpeg）。分两步：
//   1. 录制期间：PaletteBuilder 累计调色板统计（只占固定内存）；
//   2. 停止后：encode 回放帧并写出 GIF。
// 像素格式固定为 BGRX（32 位，自上而下，每行 width*4 字节）。
// ffmpeg 的头文件不出现在头文件里（只在 gifenc、avlog、videnc、viddec 四个 .cpp 里），对外全部是不透明句柄。
#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <stddef.h>

class FrameStoreReader;

namespace gifenc {

struct Encoder;  // 不透明句柄

// 创建编码器并开始统计调色板。失败返回 nullptr，原因（UTF-8）写进 error。
Encoder* create(int width, int height, char* error, size_t errorChars);

// 录制期间喂一帧与其他帧不同的画面。失败返回 false。
bool addFrame(Encoder* enc, const unsigned char* bgrx);

// 结束统计。之后才能调用 encode。
bool finishPalette(Encoder* enc, char* error, size_t errorChars);

// 逐帧来源。next 把下一帧写进 bgrx（width*height*4 字节），并给出它持续的节拍数。
// 返回 1 成功，0 没有更多帧，-1 出错。
struct FrameSource {
    void* ctx = nullptr;
    int (*next)(void* ctx, unsigned char* bgrx, unsigned* repeats) = nullptr;
};

// 用帧缓存读出器当帧来源（录制结束后回放用）。reader 为空时返回的来源不可用。
FrameSource makeFrameSource(FrameStoreReader* reader);

struct EncodeOptions {
    int fps = 10;
    FrameSource source;
    long long totalFrames = 0;   // 仅供进度回调使用，不知道就留 0
    void* progressCtx = nullptr;   // 可为空
    void (*onProgress)(void* ctx, long long done, long long total) = nullptr;  // 可为空
};

// 回放 source 给出的帧并写出 GIF。失败返回 false，原因（UTF-8）写进 error。
bool encode(Encoder* enc, const EncodeOptions& options, const wchar_t* path, char* error,
             size_t errorChars);

void destroy(Encoder* enc);

}  // namespace gifenc
