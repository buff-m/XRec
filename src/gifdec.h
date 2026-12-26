// 预览用的最小 GIF 解码器，只服务于本程序刚生成的文件：
// GIF87a/89a、全局 / 局部调色板、图形控制扩展（延迟、透明色、disposal 0–3）、隔行、LZW。
// 内存里只保留文件字节和一小块解码状态；画面由调用方提供缓冲，按帧往上叠。
#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <stddef.h>

namespace gifdec {

enum class Status {
    Ok,
    CannotOpen,
    TooLarge,     // 超过大小上限
    OutOfMemory,
    NotGif,       // 文件头不对
    Truncated,    // 数据不完整
    Corrupt,      // 结构或数据有错
};

// 给用户看的简短说明（UTF-8）。Ok 时是空串。
const char* statusMessage(Status status);

struct Image;  // 不透明

// 读入并解析一个 GIF。失败时 *out 为空。
Status open(const wchar_t* path, Image** out);
void close(Image* image);

int width(const Image* image);
int height(const Image* image);
int frameCount(const Image* image);
// 第 index 帧的停留时间（毫秒）
int frameDelayMs(const Image* image, int index);
// 整个循环一遍的时间（毫秒）
long long totalDurationMs(const Image* image);

// 把第 index 帧画到 canvas（width*height*4 的 BGRX 缓冲）上。必须按 0,1,2… 的顺序调用：
// 画某一帧之前先执行上一帧的 disposal，再把这一帧叠上去；循环回来画第 0 帧时先清空画布。
// 顺序不对、或数据有错时返回 false。
bool renderFrame(Image* image, int index, unsigned char* canvas);

}  // namespace gifdec
