// 把一张 BGRX 的画面写成 PNG：WIC 编码，24 位真彩、没有透明通道。
// BGRX 的第四个字节是填充，写入时只取蓝、绿、红三个分量。
#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <stddef.h>

namespace pngwrite {

// bgrx：自上而下，每行 width × 4 字节。先写 path 的 .tmp，成了再改成 path：中途失败不留半个 PNG。
// 失败返回 false，error 里写哪一步、码是多少（放不下就截断，一定以 0 结尾）。
// 哪条线程上都能调（函数自己初始化 COM）
bool writePng(const unsigned char* bgrx, int width, int height, const wchar_t* path, wchar_t* error,
              size_t errorChars);

}  // namespace pngwrite
