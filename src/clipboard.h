// 把文件（CF_HDROP）或一张画面（24 位的 CF_DIB）放进剪贴板。预览窗的「复制」和托盘的「复制上一次的文件」放的是文件
// ——录出来的 GIF 放位图会丢掉动画；白板的「复制为图片」放的是画面。
#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <stddef.h>

namespace clipboard {

// CF_HDROP 数据块需要多少字节
size_t hdropBytes(const wchar_t* path);

// 构造 CF_HDROP 数据块：DROPFILES 头（宽字符）+ 以两个空字符结尾的路径列表。
// 路径为空或缓冲区不够时返回 false（此时 *outBytes 为 0）。
bool buildHdrop(const wchar_t* path, unsigned char* buffer, size_t bufferBytes, size_t* outBytes);

// 把文件放进剪贴板。剪贴板被别的程序占着时重试几次。失败返回 false，原因写进 error。
bool copyFile(const wchar_t* path, wchar_t* error, size_t errorChars);

// 24 位的 CF_DIB 数据块（BITMAPINFOHEADER 加像素）需要多少字节。width 或 height 不是正数时返回 0
size_t dibBytes(int width, int height);

// 把 BGRX 的画面（自上而下，每行 width × 4 字节）拼成 24 位的 CF_DIB 数据块：BITMAPINFOHEADER 加像素，
// 自下而上、每行补齐到 4 字节。画面为空或缓冲区不够时返回 false（此时 *outBytes 为 0）
bool buildDib(const unsigned char* bgrx, int width, int height, unsigned char* buffer, size_t bufferBytes,
              size_t* outBytes);

// 把一张画面放进剪贴板（24 位真彩，不带透明度：第 4 个字节有的软件当成透明度、有的忽略，24 位最稳）。
// 剪贴板被别的程序占着时重试几次。失败返回 false，原因写进 error
bool copyImage(const unsigned char* bgrx, int width, int height, wchar_t* error, size_t errorChars);

// 把一段文字放进剪贴板（CF_UNICODETEXT，带结尾的空字符）。剪贴板被别的程序占着时重试几次。
// 文字为空（空指针或空串）算无效。失败返回 false，原因写进 error
bool copyText(const wchar_t* text, wchar_t* error, size_t errorChars);

}  // namespace clipboard
