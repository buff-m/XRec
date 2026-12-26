// 测试用：最小 GIF 结构解析器。只读头部、扩展块和帧边界，不解码像素。
// 用来校验生成的 GIF 的尺寸、帧数、每帧延迟和循环标记。
#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cstring>
#include <string>
#include <vector>

struct GifInfo {
    int width = 0;
    int height = 0;
    int loopCount = -2;        // -2: 没有循环扩展；-1: 无限循环；其他: 循环次数
    std::vector<int> delays;   // 每帧延迟，单位厘秒
    bool trailer = false;      // 文件是否以 0x3B 结尾
    std::string error;
};

inline bool readWholeFile(const std::wstring& path, std::vector<unsigned char>* out) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                              0, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    unsigned char buffer[65536];
    for (;;) {
        DWORD got = 0;
        if (!ReadFile(file, buffer, sizeof(buffer), &got, nullptr) || got == 0) break;
        out->insert(out->end(), buffer, buffer + got);
    }
    CloseHandle(file);
    return true;
}

inline bool parseGif(const std::wstring& path, GifInfo* info) {
    std::vector<unsigned char> d;
    if (!readWholeFile(path, &d)) {
        info->error = "cannot read file";
        return false;
    }
    const auto fail = [&](const char* message) {
        info->error = message;
        return false;
    };
    const size_t total = d.size();
    if (total < 13 || std::memcmp(d.data(), "GIF8", 4) != 0) return fail("bad header");
    info->width = d[6] | (d[7] << 8);
    info->height = d[8] | (d[9] << 8);
    const unsigned screenPacked = d[10];
    size_t p = 13;
    if (screenPacked & 0x80) p += (size_t)3 << ((screenPacked & 7) + 1);  // 全局颜色表

    int pendingDelay = 0;
    while (p < total) {
        const unsigned char block = d[p++];
        if (block == 0x3B) {
            info->trailer = true;
            break;
        }
        if (block == 0x21) {  // 扩展块
            if (p + 1 > total) return fail("truncated extension");
            const unsigned char label = d[p++];
            bool first = true;
            bool netHeader = false;  // 循环扩展分两个子块：先标识，再循环次数
            for (;;) {
                if (p + 1 > total) return fail("truncated sub-block");
                const size_t n = d[p++];
                if (n == 0) break;
                if (p + n > total) return fail("truncated sub-block");
                if (first && label == 0xF9 && n >= 4) {  // 图形控制扩展
                    pendingDelay = d[p + 1] | (d[p + 2] << 8);
                }
                if (first && label == 0xFF && n == 11 &&
                    std::memcmp(d.data() + p, "NETSCAPE2.0", 11) == 0) {
                    netHeader = true;
                } else if (netHeader && n >= 3) {
                    const unsigned count = d[p + 1] | (d[p + 2] << 8);
                    info->loopCount = (count == 0) ? -1 : (int)count;
                    netHeader = false;
                }
                p += n;
                first = false;
            }
            continue;
        }
        if (block == 0x2C) {  // 图像描述符
            if (p + 9 > total) return fail("truncated image descriptor");
            const unsigned imagePacked = d[p + 8];
            p += 9;
            if (imagePacked & 0x80) p += (size_t)3 << ((imagePacked & 7) + 1);  // 局部颜色表
            if (p + 1 > total) return fail("truncated image data");
            ++p;  // LZW 最小码长
            for (;;) {
                if (p + 1 > total) return fail("truncated image data");
                const size_t n = d[p++];
                if (n == 0) break;
                if (p + n > total) return fail("truncated image data");
                p += n;
            }
            info->delays.push_back(pendingDelay);
            pendingDelay = 0;
            continue;
        }
        return fail("unknown block");
    }
    if (!info->trailer) return fail("missing trailer");
    return true;
}
