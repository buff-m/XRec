#include "gifdec.h"

#include <stdio.h>
#include <string.h>

#include "i18n.h"
#include "util.h"

namespace gifdec {

namespace {

constexpr size_t kMaxFileBytes = 128u * 1024 * 1024;  // 超过它不预览（复制、打开文件夹不受影响）
constexpr long long kMaxPixels = 1LL << 26;           // 约 8192×8192：再大的画布不分配
constexpr int kMaxCodeSize = 12;                      // LZW 的码最长 12 位
constexpr int kMaxCodes = 1 << kMaxCodeSize;

struct Frame {
    int left = 0;
    int top = 0;
    int width = 0;
    int height = 0;
    int delayCs = 0;         // 停留时间，厘秒
    int disposal = 0;        // 0 未指定 / 1 不清理 / 2 恢复成背景色 / 3 恢复成上一帧
    bool transparent = false;
    unsigned char transparentIndex = 0;
    bool interlaced = false;
    int colorTableOffset = -1;  // 局部调色板在 data 里的偏移；-1 表示用全局调色板
    int colorTableSize = 0;     // 调色板里的颜色数
    size_t lzwOffset = 0;       // 「LZW 最小码长」那个字节在 data 里的偏移
};

}  // namespace

struct Image {
    unsigned char* data = nullptr;  // 整个文件
    size_t size = 0;
    int width = 0;
    int height = 0;
    int background = 0;  // 背景色在全局调色板里的下标
    bool hasGlobalPalette = false;
    unsigned char globalPalette[768] = {};
    int globalColors = 0;
    Frame* frames = nullptr;
    int frameCount = 0;

    // 解码状态
    unsigned char* indices = nullptr;  // 正在解码的那一帧的调色板下标
    size_t indicesCapacity = 0;
    unsigned char* saved = nullptr;    // disposal 3 要还回去的那一块（BGRX）
    size_t savedCapacity = 0;
    size_t savedBytes = 0;
    int rendered = -1;                 // 画布上现在画着第几帧
};

namespace {

// 逐位读取数据子块里的 LZW 数据。GIF 的位序是低位在前。
struct BitReader {
    const unsigned char* data = nullptr;
    size_t size = 0;
    size_t pos = 0;    // 下一个子块长度字节的位置
    size_t left = 0;   // 当前子块里还没读的字节数
    unsigned buffer = 0;
    int bits = 0;

    // 读 count 位（低位在前）。数据已经用完时返回 -1。
    int read(int count) {
        while (bits < count) {
            if (left == 0) {  // 当前子块读完了，取下一块
                if (pos >= size) return -1;
                left = data[pos++];
                if (left == 0) return -1;  // 长度为 0 的结束子块
                if (pos + left > size) return -1;
            }
            buffer |= (unsigned)data[pos++] << bits;
            --left;
            bits += 8;
        }
        const int value = (int)(buffer & ((1u << count) - 1));
        buffer >>= count;
        bits -= count;
        return value;
    }
};

bool addFrame(Image* image, const Frame& frame, int* capacity) {
    if (image->frameCount == *capacity) {
        const int grown = *capacity ? *capacity * 2 : 16;
        const size_t bytes = (size_t)grown * sizeof(Frame);
        // HeapReAlloc 不接受空指针（和 realloc 不一样）：第一次分配要走 HeapAlloc
        Frame* frames = image->frames
                            ? (Frame*)HeapReAlloc(GetProcessHeap(), 0, image->frames, bytes)
                            : (Frame*)HeapAlloc(GetProcessHeap(), 0, bytes);
        if (!frames) return false;
        image->frames = frames;
        *capacity = grown;
    }
    image->frames[image->frameCount++] = frame;
    return true;
}

Status parse(Image* image) {
    const unsigned char* const d = image->data;
    const size_t n = image->size;
    if (n < 13) return Status::Truncated;
    if (memcmp(d, "GIF87a", 6) != 0 && memcmp(d, "GIF89a", 6) != 0) return Status::NotGif;
    image->width = d[6] | (d[7] << 8);
    image->height = d[8] | (d[9] << 8);
    if (image->width <= 0 || image->height <= 0 ||
        (long long)image->width * image->height > kMaxPixels) {
        return Status::Corrupt;
    }
    image->background = d[11];
    size_t pos = 13;
    if (d[10] & 0x80) {  // 全局颜色表
        image->hasGlobalPalette = true;
        image->globalColors = 2 << (d[10] & 7);
        const size_t bytes = (size_t)image->globalColors * 3;
        if (pos + bytes > n) return Status::Truncated;
        memcpy(image->globalPalette, d + pos, bytes);
        pos += bytes;
    }

    // 图形控制扩展先记在这里，后面第一个图像用它（中间夹着注释 / 应用扩展也算数；又来一个就换成新的）
    int delayCs = 0;
    int disposal = 0;
    bool transparent = false;
    bool hasControl = false;
    unsigned char transparentIndex = 0;
    int capacity = 0;
    for (;;) {
        if (pos >= n) return Status::Truncated;  // 连结尾标记都没有
        const unsigned char block = d[pos++];
        if (block == 0x3B) break;  // 结尾
        if (block == 0x21) {       // 扩展块
            if (pos >= n) return Status::Truncated;
            const unsigned char label = d[pos++];
            if (pos >= n) return Status::Truncated;
            size_t length = d[pos++];
            if (length) {
                if (pos + length > n) return Status::Truncated;
                if (label == 0xF9 && length >= 4) {  // 图形控制扩展
                    delayCs = d[pos + 1] | (d[pos + 2] << 8);
                    disposal = (d[pos] >> 2) & 7;
                    transparent = (d[pos] & 1) != 0;
                    transparentIndex = d[pos + 3];
                    hasControl = true;
                }
                pos += length;
            }
            for (;;) {  // 其余的子块（注释、应用扩展的内容）一律跳过
                if (pos >= n) return Status::Truncated;
                length = d[pos++];
                if (length == 0) break;
                if (pos + length > n) return Status::Truncated;
                pos += length;
            }
            continue;  // 注释、应用扩展这些不影响前面记下的图形控制扩展：它管的是后面第一个图像
        }
        if (block == 0x2C) {  // 图像
            if (pos + 9 > n) return Status::Truncated;
            Frame frame;
            frame.left = d[pos] | (d[pos + 1] << 8);
            frame.top = d[pos + 2] | (d[pos + 3] << 8);
            frame.width = d[pos + 4] | (d[pos + 5] << 8);
            frame.height = d[pos + 6] | (d[pos + 7] << 8);
            const unsigned char flags = d[pos + 8];
            pos += 9;
            frame.interlaced = (flags & 0x40) != 0;
            if (frame.width <= 0 || frame.height <= 0 || frame.left + frame.width > image->width ||
                frame.top + frame.height > image->height) {
                return Status::Corrupt;
            }
            if (flags & 0x80) {  // 局部颜色表
                frame.colorTableSize = 2 << (flags & 7);
                const size_t bytes = (size_t)frame.colorTableSize * 3;
                if (pos + bytes > n) return Status::Truncated;
                frame.colorTableOffset = (int)pos;
                pos += bytes;
            }
            if (pos >= n) return Status::Truncated;
            if (d[pos] < 2 || d[pos] > 8) return Status::Corrupt;  // LZW 最小码长
            frame.lzwOffset = pos;
            ++pos;
            for (;;) {  // 数据子块：解码的时候再按子块拼，这里只走到结束子块
                if (pos >= n) return Status::Truncated;
                const size_t length = d[pos++];
                if (length == 0) break;
                if (pos + length > n) return Status::Truncated;
                pos += length;
            }
            if (hasControl) {
                frame.delayCs = delayCs;
                frame.disposal = disposal;
                frame.transparent = transparent;
                frame.transparentIndex = transparentIndex;
            }
            hasControl = false;
            if (!addFrame(image, frame, &capacity)) return Status::OutOfMemory;
            continue;
        }
        return Status::Corrupt;  // 不认识的块
    }
    return image->frameCount > 0 ? Status::Ok : Status::Corrupt;  // 一帧图像都没有
}

// 解出一帧的调色板下标，写进 out（frame.width * frame.height 字节，按图像自己的行序）。
// 码的字典里有环、出现了还没加进字典的码、或者数据不够解完整帧时返回 false。
bool decodeLzw(const Image* image, const Frame& frame, unsigned char* out) {
    BitReader reader;
    reader.data = image->data;
    reader.size = image->size;
    reader.pos = frame.lzwOffset + 1;  // 跳过「LZW 最小码长」那个字节
    const int minCodeSize = image->data[frame.lzwOffset];
    const int clearCode = 1 << minCodeSize;
    const int endCode = clearCode + 1;
    unsigned short prefix[kMaxCodes] = {};  // 码 → 它前面那个码
    unsigned char suffix[kMaxCodes] = {};   // 码 → 最后一个字符
    unsigned char stack[kMaxCodes + 2] = {};  // 多留两位给「补首字符」时的整体挪动
    int nextCode = endCode + 1;
    int codeSize = minCodeSize + 1;
    int previous = -1;  // 上一次读到的码；字典刚复位时没有
    int written = 0;
    const int pixelCount = frame.width * frame.height;

    for (;;) {
        const int code = reader.read(codeSize);
        if (code < 0 || code == endCode) break;  // 数据读完，或者遇到结束码
        if (code == clearCode) {                 // 清码：字典复位
            nextCode = endCode + 1;
            codeSize = minCodeSize + 1;
            previous = -1;
            continue;
        }
        if (code > nextCode || (code == nextCode && previous < 0)) return false;
        // 这个码代表的字符串沿「前缀」链倒着压进 stack。code == nextCode 时它等于
        // 「上一串 + 上一串的第一个字符」：先展开上一串，末尾再补上那个首字符
        int chain = code == nextCode ? previous : code;
        int length = 0;
        while (chain >= clearCode) {
            if (length >= kMaxCodes) return false;  // 链成了环
            stack[length++] = suffix[chain];
            chain = prefix[chain];
        }
        const unsigned char first = (unsigned char)chain;  // 小于 clearCode 的码就是单个字符
        stack[length++] = first;
        if (code == nextCode) {  // 末尾还要再补一个首字符：它最后才输出，所以放在栈底
            for (int i = length; i > 0; --i) stack[i] = stack[i - 1];
            stack[0] = first;
            ++length;
        }
        for (int i = length - 1; i >= 0; --i) {  // 倒着取出来就是正序
            if (written < pixelCount) out[written++] = stack[i];
        }
        if (previous >= 0 && nextCode < kMaxCodes) {  // 往字典里加一条：上一串 + 这一串的首字符
            prefix[nextCode] = (unsigned short)previous;
            suffix[nextCode] = first;
            ++nextCode;
            if (nextCode == (1 << codeSize) && codeSize < kMaxCodeSize) ++codeSize;
        }
        previous = code;
    }
    // 像素没解码完就结束了（数据不够，或者提前遇到结束码）：算损坏。
    // 否则没写到的那些字节是从没初始化过的堆内存，会被当成颜色下标画出来
    return written >= pixelCount;
}

unsigned char* canvasRow(unsigned char* canvas, int canvasWidth, int x, int y) {
    return canvas + ((size_t)y * canvasWidth + x) * 4;
}

// 把画布上 rect 这一块填成一种颜色
void fillCanvasRect(unsigned char* canvas, int canvasWidth, int canvasHeight, RECT rect,
                    const unsigned char* bgr) {
    if (rect.left < 0) rect.left = 0;
    if (rect.top < 0) rect.top = 0;
    if (rect.right > canvasWidth) rect.right = canvasWidth;
    if (rect.bottom > canvasHeight) rect.bottom = canvasHeight;
    for (int y = rect.top; y < rect.bottom; ++y) {
        unsigned char* px = canvasRow(canvas, canvasWidth, rect.left, y);
        for (int x = rect.left; x < rect.right; ++x, px += 4) {
            px[0] = bgr[0];
            px[1] = bgr[1];
            px[2] = bgr[2];
            px[3] = 0;
        }
    }
}

void backgroundColor(const Image* image, unsigned char* bgr) {
    bgr[0] = 0;  // 没有全局调色板（内置编码器就是这样）时当黑色
    bgr[1] = 0;
    bgr[2] = 0;
    if (image->hasGlobalPalette && image->background < image->globalColors) {
        bgr[0] = image->globalPalette[image->background * 3 + 2];
        bgr[1] = image->globalPalette[image->background * 3 + 1];
        bgr[2] = image->globalPalette[image->background * 3];
    }
}

const unsigned char* colorTable(const Image* image, const Frame& frame, int* colors) {
    if (frame.colorTableOffset >= 0) {
        *colors = frame.colorTableSize;
        return image->data + frame.colorTableOffset;
    }
    *colors = image->globalColors;
    return image->globalPalette;
}

// 保证 *buffer 至少能放 bytes 字节（只增不减）
bool grow(unsigned char** buffer, size_t* capacity, size_t bytes) {
    if (*capacity >= bytes) return true;
    // HeapReAlloc 不接受空指针（和 realloc 不一样）：第一次分配要走 HeapAlloc
    unsigned char* grown =
        *buffer ? (unsigned char*)HeapReAlloc(GetProcessHeap(), 0, *buffer, bytes)
                : (unsigned char*)HeapAlloc(GetProcessHeap(), 0, bytes);
    if (!grown) return false;
    *buffer = grown;
    *capacity = bytes;
    return true;
}

}  // namespace

const char* statusMessage(Status status) {
    switch (status) {
        case Status::CannotOpen: return i18n::trU8(i18n::U8Id::GifDecCannotOpen);
        case Status::TooLarge: return i18n::trU8(i18n::U8Id::GifDecTooLarge);
        case Status::OutOfMemory: return i18n::trU8(i18n::U8Id::OutOfMemory);
        case Status::NotGif: return i18n::trU8(i18n::U8Id::GifDecNotGif);
        case Status::Truncated: return i18n::trU8(i18n::U8Id::GifDecTruncated);
        case Status::Corrupt: return i18n::trU8(i18n::U8Id::GifDecCorrupt);
        case Status::Ok: break;
    }
    return "";
}

Status open(const wchar_t* path, Image** out) {
    if (out) *out = nullptr;
    if (!out || !path || !path[0]) return Status::CannotOpen;
    HANDLE file = CreateFileW(path, GENERIC_READ,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                              OPEN_EXISTING, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE) return Status::CannotOpen;
    LARGE_INTEGER size = {};
    Image* image = nullptr;
    Status status = Status::Ok;
    if (!GetFileSizeEx(file, &size)) {
        status = Status::CannotOpen;
    } else if ((unsigned long long)size.QuadPart > kMaxFileBytes) {
        status = Status::TooLarge;
    } else {
        image = util::construct<Image>();
        if (!image) {
            status = Status::OutOfMemory;
        } else {
            image->size = (size_t)size.QuadPart;
            image->data = (unsigned char*)HeapAlloc(GetProcessHeap(), 0, image->size ? image->size : 1);
            DWORD read = 0;
            if (!image->data) {
                status = Status::OutOfMemory;
            } else if (image->size && !(ReadFile(file, image->data, (DWORD)image->size, &read, nullptr) &&
                                        read == image->size)) {
                status = Status::CannotOpen;
            } else {
                status = parse(image);
            }
        }
    }
    CloseHandle(file);
    if (status != Status::Ok) {
        close(image);
        return status;
    }
    *out = image;
    return Status::Ok;
}

void close(Image* image) {
    if (!image) return;
    if (image->data) HeapFree(GetProcessHeap(), 0, image->data);
    if (image->frames) HeapFree(GetProcessHeap(), 0, image->frames);
    if (image->indices) HeapFree(GetProcessHeap(), 0, image->indices);
    if (image->saved) HeapFree(GetProcessHeap(), 0, image->saved);
    util::destroy(image);
}

int width(const Image* image) { return image ? image->width : 0; }
int height(const Image* image) { return image ? image->height : 0; }
int frameCount(const Image* image) { return image ? image->frameCount : 0; }

int frameDelayMs(const Image* image, int index) {
    if (!image || index < 0 || index >= image->frameCount) return 0;
    const int centiseconds = image->frames[index].delayCs;
    return centiseconds > 0 ? centiseconds * 10 : 100;  // 0 在各家播放器里都按 100 毫秒算
}

long long totalDurationMs(const Image* image) {
    long long total = 0;
    for (int i = 0; image && i < image->frameCount; ++i) total += frameDelayMs(image, i);
    return total;
}

bool renderFrame(Image* image, int index, unsigned char* canvas) {
    if (!image || !canvas || index < 0 || index >= image->frameCount) return false;
    const bool restart = index == 0 && image->rendered == image->frameCount - 1;  // 循环回开头
    if (!restart && index != image->rendered + 1) return false;                    // 必须按顺序画
    const Frame& frame = image->frames[index];
    const int frameBytes = frame.width * frame.height;
    if (!grow(&image->indices, &image->indicesCapacity, (size_t)frameBytes)) return false;

    // 1. 上一帧的收尾
    unsigned char background[3] = {};
    backgroundColor(image, background);
    if (index == 0) {
        fillCanvasRect(canvas, image->width, image->height, RECT{0, 0, image->width, image->height},
                       background);
    } else {
        const Frame& previous = image->frames[index - 1];
        const RECT area = {previous.left, previous.top, previous.left + previous.width,
                           previous.top + previous.height};
        if (previous.disposal == 2) {  // 恢复成背景色
            fillCanvasRect(canvas, image->width, image->height, area, background);
        } else if (previous.disposal == 3 && image->savedBytes) {  // 恢复成上一帧画之前的样子
            const size_t row = (size_t)previous.width * 4;
            for (int y = 0; y < previous.height; ++y) {
                memcpy(canvasRow(canvas, image->width, previous.left, previous.top + y),
                       image->saved + (size_t)y * row, row);
            }
            image->savedBytes = 0;
        }
    }
    // 2. 这一帧之后要「恢复成上一帧」的话，先把它盖住的那一块存起来
    if (frame.disposal == 3) {
        const size_t bytes = (size_t)frameBytes * 4;
        if (!grow(&image->saved, &image->savedCapacity, bytes)) return false;
        const size_t row = (size_t)frame.width * 4;
        for (int y = 0; y < frame.height; ++y) {
            memcpy(image->saved + (size_t)y * row,
                   canvasRow(canvas, image->width, frame.left, frame.top + y), row);
        }
        image->savedBytes = bytes;
    }
    // 3. 解码
    if (!decodeLzw(image, frame, image->indices)) return false;
    // 4. 按行贴到画布上（隔行的图按 4 遍的顺序对回去）
    static const int kPassStart[] = {0, 4, 2, 1};
    static const int kPassStep[] = {8, 8, 4, 2};
    int colors = 0;
    const unsigned char* palette = colorTable(image, frame, &colors);
    const int passes = frame.interlaced ? 4 : 1;
    int sourceRow = 0;
    for (int pass = 0; pass < passes; ++pass) {
        const int start = frame.interlaced ? kPassStart[pass] : 0;
        const int step = frame.interlaced ? kPassStep[pass] : 1;
        for (int y = start; y < frame.height; y += step, ++sourceRow) {
            const unsigned char* source = image->indices + (size_t)sourceRow * frame.width;
            unsigned char* target = canvasRow(canvas, image->width, frame.left, frame.top + y);
            for (int x = 0; x < frame.width; ++x, target += 4) {
                const unsigned char colorIndex = source[x];
                if (frame.transparent && colorIndex == frame.transparentIndex) {
                    continue;  // 透明：留底下原来的像素
                }
                const int entry = colorIndex < colors ? colorIndex : 0;
                target[0] = palette[entry * 3 + 2];  // B
                target[1] = palette[entry * 3 + 1];  // G
                target[2] = palette[entry * 3];      // R
                target[3] = 0;
            }
        }
    }
    image->rendered = index;
    return true;
}

}  // namespace gifdec
