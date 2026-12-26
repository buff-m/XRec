// tools/make_icon.cpp — 生成 XRec 的程序图标 res/app.ico（方案「取景」）。
// 修改轮廓时同步核对 src/tray.cpp 的 hitTest。
// 可传入第二个文件名预览生成的图标。
//
// 画面按距离场光栅化。五档里 256 那一档写成 PNG：自己实现了一个最小的 deflate
//（LZ77 + 固定哈夫曼码），不引入 zlib。不能用 store 模式——那是原样存，
// 这一档会有 262 KB，真压缩之后只有几 KB。
//
// 写完之后用 Windows 自己的加载器把五档逐个取回来核对：加载不出来、尺寸不对、
// 探针像素不对，都以非零退出。预览图也是从取回来的图标画的，不是从内存里的画面画的
//（ICO 里的数据写坏了，内存图上看不出来）。
//
// 用法: make_icon <输出.ico> [预览.png]
// 工具代码允许用 STL（与 ui_smoke 同类，不进产品目标）。

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace {

constexpr double kPi = 3.14159265358979323846;

struct Vec2 { double x, y; };
struct Rgba { uint8_t r, g, b, a; };

// 取景框、录制点和底板的颜色
constexpr Rgba kInk    = {43, 48, 56, 255};     // #2B3038 石板黑（括号）
constexpr Rgba kAccent = {232, 40, 40, 255};    // #E82828 信号红（REC 点）
constexpr Rgba kTile   = {247, 248, 250, 255};  // #F7F8FA 浅色圆角底
constexpr Rgba kEdge   = {217, 221, 227, 255};  // #D9DDE3 底的细描边

// ICO 的五档：16 / 24 是无底加粗版，32 / 48 / 256 是浅色圆角底版
// 小尺寸省略底板，保留取景框和录制点的辨识度。
const int kSizes[5] = {16, 24, 32, 48, 256};

struct Img {
    int w = 0, h = 0;
    std::vector<Rgba> px;  // 自上而下
};

struct Polyline {
    std::vector<Vec2> pts;
    double width;  // 线宽（几何坐标系内）
};

struct Scene {
    int size = 0;    // 输出像素
    double grid = 0; // 几何坐标边长（加粗版 16/24，圆角底版 256）
    bool tile = false;
    std::vector<Polyline> strokes;
    Vec2 dotC = {0, 0};
    double dotR = 0;
    double tileR = 0;  // 圆角底的圆角半径
};

double len(double x, double y) { return std::sqrt(x * x + y * y); }

// 点到线段的距离（括号折线的胶囊判定）
double segDist(double px, double py, Vec2 a, Vec2 b) {
    const double vx = b.x - a.x, vy = b.y - a.y;
    double t = ((px - a.x) * vx + (py - a.y) * vy) / (vx * vx + vy * vy);
    if (t < 0) t = 0;
    if (t > 1) t = 1;
    return len(px - (a.x + t * vx), py - (a.y + t * vy));
}

// 左上角括号中心线：横臂 → 四分之一圆角（270°→180°，经 225° 方向外凸）→ 竖臂。
// inset: 到画布边距离；armEnd: 臂末端坐标；r: 圆角半径。其余三角旋转得到。
std::vector<Vec2> bracketTL(double inset, double armEnd, double r) {
    std::vector<Vec2> pts;
    pts.push_back({armEnd, inset});
    pts.push_back({inset + r, inset});
    const Vec2 c = {inset + r, inset + r};
    const int kSegs = 12;  // 圆角的逼近段数
    for (int i = 1; i < kSegs; ++i) {
        const double a = (270.0 - 90.0 * i / kSegs) * kPi / 180.0;
        pts.push_back({c.x + r * std::cos(a), c.y + r * std::sin(a)});
    }
    pts.push_back({inset, inset + r});
    pts.push_back({inset, armEnd});
    return pts;
}

// 绕画布中心顺时针转 90°：左上 → 右上 → 右下 → 左下
Vec2 rot90(Vec2 p, double grid) { return {grid - p.y, p.x}; }

Polyline rotBracket(const Polyline& base, int turns, double grid) {
    Polyline p = base;
    for (int j = 0; j < turns; ++j)
        for (size_t i = 0; i < p.pts.size(); ++i) p.pts[i] = rot90(p.pts[i], grid);
    return p;
}

// 16/24 px 的无底加粗版：preview.html 里 d1s 的几何等比放大（不重新设计）
Scene boldScene(int size, double grid) {
    Scene s;
    s.size = size;
    s.grid = grid;
    s.dotC = {grid / 2.0, grid / 2.0};
    s.dotR = 0.2 * grid;
    const Polyline tl = {bracketTL(0.1 * grid, 0.4 * grid, 0.1 * grid), 0.125 * grid};
    s.strokes.push_back(tl);
    for (int k = 1; k < 4; ++k) s.strokes.push_back(rotBracket(tl, k, grid));
    return s;
}

// 32/48/256 px 的浅色圆角底标准版：preview.html 里 d1L 的几何
Scene tileScene(int size) {
    Scene s;
    s.size = size;
    s.grid = 256.0;
    s.tile = true;
    s.dotC = {128.0, 128.0};
    s.dotR = 50.0;
    s.tileR = 56.0;
    const Polyline tl = {bracketTL(44.0, 92.0, 22.0), 22.0};
    s.strokes.push_back(tl);
    for (int k = 1; k < 4; ++k) s.strokes.push_back(rotBracket(tl, k, 256.0));
    return s;
}

// 单个子采样点的颜色；没命中任何元素返回 false
bool sampleAt(const Scene& s, double gx, double gy, Rgba* out) {
    if (len(gx - s.dotC.x, gy - s.dotC.y) <= s.dotR) { *out = kAccent; return true; }
    for (size_t i = 0; i < s.strokes.size(); ++i) {
        const Polyline& p = s.strokes[i];
        double best = 1e30;
        for (size_t k = 0; k + 1 < p.pts.size(); ++k) {
            const double d = segDist(gx, gy, p.pts[k], p.pts[k + 1]);
            if (d < best) best = d;
        }
        if (best <= p.width / 2.0) { *out = kInk; return true; }
    }
    if (s.tile) {
        // 圆角矩形 SDF（iq 标准式），靠边 3px（|d| ≤ 1.5）是细描边
        const double half = s.grid / 2.0;
        const double r = s.tileR;
        const double qx = std::fabs(gx - half) - (half - r);
        const double qy = std::fabs(gy - half) - (half - r);
        const double d = len(std::max(qx, 0.0), std::max(qy, 0.0)) +
                         std::min(std::max(qx, qy), 0.0) - r;
        if (d <= 0.0) { *out = (d >= -1.5) ? kEdge : kTile; return true; }
    }
    return false;
}

Img render(const Scene& s) {
    Img img;
    img.w = img.h = s.size;
    img.px.assign((size_t)s.size * s.size, Rgba{0, 0, 0, 0});
    const int kSS = 4;  // 每像素 4×4 子采样抗锯齿
    const double kInv = 1.0 / (kSS * kSS);
    for (int y = 0; y < s.size; ++y) {
        for (int x = 0; x < s.size; ++x) {
            double sr = 0, sg = 0, sb = 0;
            int hits = 0;
            for (int sy = 0; sy < kSS; ++sy) {
                for (int sx = 0; sx < kSS; ++sx) {
                    const double gx = (x + (sx + 0.5) / kSS) * s.grid / s.size;
                    const double gy = (y + (sy + 0.5) / kSS) * s.grid / s.size;
                    Rgba c;
                    if (sampleAt(s, gx, gy, &c)) {
                        sr += c.r;
                        sg += c.g;
                        sb += c.b;
                        ++hits;
                    }
                }
            }
            if (hits > 0) {
                Rgba& o = img.px[(size_t)y * s.size + x];
                o.r = (uint8_t)(sr / hits + 0.5);
                o.g = (uint8_t)(sg / hits + 0.5);
                o.b = (uint8_t)(sb / hits + 0.5);
                o.a = (uint8_t)(hits * kInv * 255.0 + 0.5);
            }
        }
    }
    return img;
}

void be32(std::vector<uint8_t>& v, uint32_t x) {
    v.push_back((uint8_t)(x >> 24));
    v.push_back((uint8_t)(x >> 16));
    v.push_back((uint8_t)(x >> 8));
    v.push_back((uint8_t)x);
}

uint32_t crc32(const std::vector<uint8_t>& data) {
    static uint32_t table[256];
    static bool ready = false;
    if (!ready) {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            table[i] = c;
        }
        ready = true;
    }
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < data.size(); ++i) c = table[(c ^ data[i]) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

void pngChunk(std::vector<uint8_t>& out, const char* type, const std::vector<uint8_t>& body) {
    std::vector<uint8_t> buf;
    be32(buf, (uint32_t)body.size());
    for (int i = 0; i < 4; ++i) buf.push_back((uint8_t)type[i]);
    buf.insert(buf.end(), body.begin(), body.end());
    be32(buf, crc32(std::vector<uint8_t>(buf.begin() + 4, buf.end())));  // CRC 覆盖 type+body
    out.insert(out.end(), buf.begin(), buf.end());
}

// ---- 最小 deflate：LZ77 + 固定哈夫曼码（RFC 1951 的 BTYPE=01）----

// deflate 的位流是低位先出；哈夫曼码是按高位先出定义的，写入前要翻转位序
struct BitWriter {
    std::vector<uint8_t>& out;
    uint32_t pending = 0;  // 还没凑满一个字节的位
    int bits = 0;
    explicit BitWriter(std::vector<uint8_t>& o) : out(o) {}
    // 原样写入 count 位：块头和附加位用
    void put(uint32_t value, int count) {
        pending |= value << bits;
        bits += count;
        while (bits >= 8) {
            out.push_back((uint8_t)pending);
            pending >>= 8;
            bits -= 8;
        }
    }
    // 写入哈夫曼码：码值按高位先出定义，翻转后再写
    void putCode(uint32_t code, int count) {
        uint32_t reversed = 0;
        for (int i = 0; i < count; ++i) reversed = (reversed << 1) | ((code >> i) & 1u);
        put(reversed, count);
    }
    // 流的末尾：最后凑不满一个字节的位补零
    void alignToByte() {
        if (bits > 0) put(0, 8 - bits);
    }
};

// 长度 3..258 对应长度码 257..285：每一档的基值和附加位数
const int kLenBase[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35,
                          43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
const int kLenExtra[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
                           3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
// 距离 1..32768 对应距离码 0..29
const int kDistBase[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
                           257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145,
                           8193, 12289, 16385, 24577};
const int kDistExtra[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
                            7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

void putLiteral(BitWriter& w, int value) {
    if (value < 144) w.putCode(0x30 + (uint32_t)value, 8);  // 00110000 起
    else w.putCode(0x190 + (uint32_t)(value - 144), 9);     // 110010000 起
}

// 哈希链：表的大小是 2 的 kHashBits 次方，每个 3 字节序列最多往回找 kChain 处
constexpr int kHashBits = 16;
constexpr int kChain = 16;

// 不大于 value 的最后一档
int slot(const int* base, int count, int value) {
    int i = 0;
    while (i + 1 < count && base[i + 1] <= value) ++i;
    return i;
}

// LZ77：贪心匹配。每个 3 字节序列用它出现过的位置串成一条哈希链，当前位置顺着链往回找
// kChain 处，取最长的一个。压缩率比不上 zlib（这张图的 256 档 zlib 压到 5.0 KB），
// 但图标大片是纯色，几 KB 也就够了。
std::vector<uint8_t> deflate(const std::vector<uint8_t>& raw) {
    std::vector<uint8_t> out;
    BitWriter w(out);
    w.put(1, 1);  // BFINAL：只有这一个块
    w.put(1, 2);  // BTYPE = 01：固定哈夫曼码
    // 这里不能对齐到字节：哈夫曼码紧跟着 3 位块头，只有 store 块才跳到下一个字节边界。
    // 多补的零比特会被读成「块结束」。

    const size_t n = raw.size();
    std::vector<int32_t> head(1u << kHashBits, -1);  // 每个 3 字节序列最近出现在哪
    std::vector<int32_t> prev(n, -1);                // 每个位置上，同样的 3 字节序列上一次出现在哪
    const auto hashAt = [&raw](size_t i) {
        const uint32_t key = (uint32_t)raw[i] << 16 | (uint32_t)raw[i + 1] << 8 | raw[i + 2];
        return (int)(key * 2654435761u >> (32 - kHashBits));
    };
    const auto remember = [&](size_t i) {
        const int h = hashAt(i);
        prev[i] = head[h];
        head[h] = (int32_t)i;
    };
    size_t i = 0;
    while (i < n) {
        int bestLen = 0, bestDist = 0;
        if (i + 2 < n) {
            const size_t limit = std::min((size_t)258, n - i);
            int32_t cand = head[hashAt(i)];
            for (int tries = 0; tries < kChain && cand >= 0 && i - (size_t)cand <= 32768; ++tries) {
                size_t len = 0;
                while (len < limit && raw[(size_t)cand + len] == raw[i + len]) ++len;
                if ((int)len > bestLen) {
                    bestLen = (int)len;
                    bestDist = (int)(i - (size_t)cand);
                }
                cand = prev[(size_t)cand];
            }
            remember(i);  // 先查后记，免得匹配到自己
        }
        if (bestLen >= 3) {
            // 匹配盖住的位置也记进链里，后面的数据才找得到它们
            for (size_t j = i + 1; j < i + (size_t)bestLen && j + 2 < n; ++j) remember(j);
            const int lc = slot(kLenBase, 29, bestLen);
            const int symbol = 257 + lc;
            if (symbol <= 279) w.putCode((uint32_t)(symbol - 256), 7);
            else w.putCode(0xC0 + (uint32_t)(symbol - 280), 8);
            w.put((uint32_t)(bestLen - kLenBase[lc]), kLenExtra[lc]);
            const int dc = slot(kDistBase, 30, bestDist);
            w.putCode((uint32_t)dc, 5);  // 固定码表里距离码就是 5 位的码值
            w.put((uint32_t)(bestDist - kDistBase[dc]), kDistExtra[dc]);
            i += (size_t)bestLen;
        } else {
            putLiteral(w, raw[i]);
            ++i;
        }
    }
    w.putCode(0, 7);  // 块结束符（256）
    w.alignToByte();
    return out;
}

// PNG 编码：RGBA 8 位，每行过滤类型 0，IDAT 是 zlib 封装的 deflate 流
std::vector<uint8_t> pngData(const Img& img) {
    std::vector<uint8_t> raw;
    raw.reserve((size_t)img.h * ((size_t)img.w * 4 + 1));
    for (int y = 0; y < img.h; ++y) {
        raw.push_back(0);
        for (int x = 0; x < img.w; ++x) {
            const Rgba& p = img.px[(size_t)y * img.w + x];
            raw.push_back(p.r);
            raw.push_back(p.g);
            raw.push_back(p.b);
            raw.push_back(p.a);
        }
    }
    std::vector<uint8_t> z;
    z.push_back(0x78);
    z.push_back(0x01);
    const std::vector<uint8_t> body = deflate(raw);
    z.insert(z.end(), body.begin(), body.end());
    uint32_t a = 1, b = 0;  // Adler-32
    for (size_t i = 0; i < raw.size(); ++i) {
        a = (a + raw[i]) % 65521;
        b = (b + a) % 65521;
    }
    be32(z, (b << 16) | a);

    std::vector<uint8_t> out;
    const uint8_t sig[8] = {137, 'P', 'N', 'G', '\r', '\n', 26, '\n'};
    out.insert(out.end(), sig, sig + 8);
    std::vector<uint8_t> ihdr;
    be32(ihdr, (uint32_t)img.w);
    be32(ihdr, (uint32_t)img.h);
    ihdr.push_back(8);  // 位深
    ihdr.push_back(6);  // 颜色类型 RGBA
    ihdr.push_back(0);
    ihdr.push_back(0);
    ihdr.push_back(0);
    pngChunk(out, "IHDR", ihdr);
    pngChunk(out, "IDAT", z);
    pngChunk(out, "IEND", std::vector<uint8_t>());
    return out;
}

// ICO 里的 BMP 档：BITMAPINFOHEADER + 自底向上的 BGRA + 全 0 的 AND 掩码
//（透明度由 alpha 通道决定，掩码全部置「不透明」）。
// biPlanes 和 biBitCount 是两个 16 位字段，合起来正好 4 个字节。写成两个 32 位的话
// 文件头就成了 44 字节，Windows 一档都加载不了。
std::vector<uint8_t> bmpData(const Img& img) {
    std::vector<uint8_t> v;
    auto u32 = [&v](uint32_t x) {
        v.push_back((uint8_t)x);
        v.push_back((uint8_t)(x >> 8));
        v.push_back((uint8_t)(x >> 16));
        v.push_back((uint8_t)(x >> 24));
    };
    auto u16 = [&v](uint16_t x) {
        v.push_back((uint8_t)x);
        v.push_back((uint8_t)(x >> 8));
    };
    u32(40);                     // biSize
    u32((uint32_t)img.w);        // biWidth
    u32((uint32_t)(img.h * 2));  // biHeight = XOR + AND 两块
    u16(1);                      // biPlanes
    u16(32);                     // biBitCount
    u32(0);                      // biCompression = BI_RGB
    u32(0);                      // biSizeImage
    u32(0);                      // biXPelsPerMeter
    u32(0);                      // biYPelsPerMeter
    u32(0);                      // biClrUsed
    u32(0);                      // biClrImportant
    for (int y = img.h - 1; y >= 0; --y) {
        for (int x = 0; x < img.w; ++x) {
            const Rgba& p = img.px[(size_t)y * img.w + x];
            v.push_back(p.b);
            v.push_back(p.g);
            v.push_back(p.r);
            v.push_back(p.a);
        }
    }
    const int rowBytes = ((img.w + 31) / 32) * 4;
    for (int y = img.h - 1; y >= 0; --y) v.insert(v.end(), rowBytes, 0);
    return v;
}

struct IcoEntry {
    int size;
    bool png;
    std::vector<uint8_t> data;
};

std::vector<uint8_t> icoData(const std::vector<IcoEntry>& entries) {
    std::vector<uint8_t> v;
    auto u16 = [&v](uint32_t x) {
        v.push_back((uint8_t)(x & 0xFF));
        v.push_back((uint8_t)((x >> 8) & 0xFF));
    };
    auto u32 = [&v](uint32_t x) {
        v.push_back((uint8_t)x);
        v.push_back((uint8_t)(x >> 8));
        v.push_back((uint8_t)(x >> 16));
        v.push_back((uint8_t)(x >> 24));
    };
    u16(0);
    u16(1);  // 类型：图标
    u16((uint32_t)entries.size());
    uint32_t offset = 6 + 16 * (uint32_t)entries.size();
    for (size_t i = 0; i < entries.size(); ++i) {
        const IcoEntry& e = entries[i];
        const uint8_t dim = e.size >= 256 ? 0 : (uint8_t)e.size;
        v.push_back(dim);
        v.push_back(dim);
        v.push_back(0);  // 调色板色数
        v.push_back(0);
        u16(1);  // planes
        u16(32); // bitcount
        u32((uint32_t)e.data.size());
        u32(offset);
        offset += (uint32_t)e.data.size();
    }
    for (size_t i = 0; i < entries.size(); ++i)
        v.insert(v.end(), entries[i].data.begin(), entries[i].data.end());
    return v;
}

bool writeFile(const std::wstring& path, const std::vector<uint8_t>& data) {
    FILE* f = _wfopen(path.c_str(), L"wb");
    if (!f) return false;
    const bool ok = fwrite(data.data(), 1, data.size(), f) == data.size();
    fclose(f);
    return ok;
}

// ---- 用 Windows 自己的加载器核对产物 ----

// 32 位、自上而下的 DIB 画布：画图标、读像素都用它
struct Canvas {
    HDC dc = nullptr;
    HBITMAP bitmap = nullptr;
    unsigned char* px = nullptr;  // BGRA，自上而下
    int w = 0, h = 0;
};

// 铺好背景色的新画布；建不出来时 px 为空
Canvas makeCanvas(int w, int h, COLORREF bg) {
    Canvas c;
    BITMAPINFO info = {};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = w;
    info.bmiHeader.biHeight = -h;  // 负数：自上而下
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    HDC screen = GetDC(nullptr);
    HBITMAP bitmap = CreateDIBSection(screen, &info, DIB_RGB_COLORS, (void**)&c.px, nullptr, 0);
    HDC dc = CreateCompatibleDC(screen);
    ReleaseDC(nullptr, screen);
    if (bitmap && dc && c.px) {
        SelectObject(dc, bitmap);
        c.bitmap = bitmap;
        c.dc = dc;
        c.w = w;
        c.h = h;
        for (int i = 0; i < w * h; ++i) {
            c.px[i * 4 + 0] = GetBValue(bg);
            c.px[i * 4 + 1] = GetGValue(bg);
            c.px[i * 4 + 2] = GetRValue(bg);
            c.px[i * 4 + 3] = 255;
        }
    } else {
        if (dc) DeleteDC(dc);
        if (bitmap) DeleteObject(bitmap);
        c = Canvas();
    }
    return c;
}

void destroyCanvas(Canvas& c) {
    if (c.dc) DeleteDC(c.dc);
    if (c.bitmap) DeleteObject(c.bitmap);
    c = Canvas();
}

// 把图标画到一张大小恰好是 size 的画布上（缩放交给 DrawIconEx）
Canvas drawIcon(HICON icon, int size, COLORREF bg) {
    Canvas c = makeCanvas(size, size, bg);
    if (c.px) {
        DrawIconEx(c.dc, 0, 0, icon, size, size, 0, nullptr, DI_NORMAL);
        GdiFlush();  // 画完再读位，否则读到的还是背景
    }
    return c;
}

const unsigned char* pixel(const Canvas& c, int x, int y) {
    return c.px + ((size_t)y * c.w + x) * 4;  // BGRA
}

// 图标自身的边长；取不到返回 0
int iconSize(HICON icon) {
    ICONINFO info = {};
    if (!icon || !GetIconInfo(icon, &info)) return 0;
    BITMAP bitmap = {};
    int side = 0;
    if (info.hbmColor) {
        GetObject(info.hbmColor, sizeof(bitmap), &bitmap);
        side = bitmap.bmWidth;
        DeleteObject(info.hbmColor);
    }
    if (info.hbmMask) DeleteObject(info.hbmMask);
    return side;
}

// 画面上的探针，每一档都必须成立。坐标是几何坐标（加粗版 16 网格，圆角底版 256 网格）：
//   红点：中心和往外 0.8 倍半径的四个点都是红的（红点偏了，四个点里就有不在圆里的）；
//   括号：左上横臂的中点是深的；四个角是深的——圆弧往外凸才经过下面这两处，画反了
//         （凹进去）就是空的。圆角底版取弧顶，即圆角中心线在 45° 方向的点；加粗版线条
//         太粗，弧顶那一格里外凸、内凹两种弧都有，分不出来，改取弧顶外侧的那一格；
//   顶边中点：加粗版没有底，是透明的；圆角底版是不透明的浅色。
// 黑、白两种背景各画一遍：透明的像素等于背景色；半透明的深色笔画在黑底上是暗的，
// 在白底上发暗但浅一些。
// 都成立返回 nullptr，否则返回是哪一条不成立。
const char* probe(HICON icon, int size) {
    const bool bold = size <= 24;
    const double grid = bold ? 16.0 : 256.0;
    const double scale = size / grid;
    const double half = grid / 2.0;
    const double ring = bold ? 3.2 * 0.8 : 50.0 * 0.8;  // 红点半径的 0.8 倍
    const double kRed[5][2] = {
        {half, half}, {half - ring, half}, {half + ring, half}, {half, half - ring}, {half, half + ring}};
    // 左上角：圆角底版的圆角是圆心 (66, 66)、半径 22；加粗版取弧顶外侧那一格的中心 (1.5, 1.5)
    const double corner = bold ? 1.5 : 66.0 - 22.0 * 0.7071;
    const double opposite = grid - corner;  // 其余三个角按对称得到
    const double kInkPoints[5][2] = {
        {bold ? 4.8 : 79.0, bold ? 1.6 : 44.0},  // 左上括号横臂的中点
        {corner, corner},
        {opposite, corner},
        {opposite, opposite},
        {corner, opposite},
    };
    const double kTop[2] = {half, 0.5};

    Canvas onBlack = drawIcon(icon, size, RGB(0, 0, 0));
    Canvas onWhite = drawIcon(icon, size, RGB(255, 255, 255));
    if (!onBlack.px || !onWhite.px) {
        destroyCanvas(onBlack);
        destroyCanvas(onWhite);
        return "画不出来";
    }
    const auto at = [&](const Canvas& c, const double* p) {
        return pixel(c, (int)(p[0] * scale), (int)(p[1] * scale));
    };
    const char* result = nullptr;
    for (int k = 0; k < 5 && !result; ++k) {
        const unsigned char* b = at(onBlack, kRed[k]);
        const unsigned char* w = at(onWhite, kRed[k]);
        if (!(b[2] > 200 && b[1] < 80 && b[0] < 80 && w[2] > 200 && w[1] < 80 && w[0] < 80))
            result = k == 0 ? "中心不是红点" : "红点不在正中（往外 0.8 倍半径处有一点不是红的）";
    }
    for (int k = 0; k < 5 && !result; ++k) {
        const unsigned char* b = at(onBlack, kInkPoints[k]);
        const unsigned char* w = at(onWhite, kInkPoints[k]);
        if (!(b[2] < 80 && b[1] < 80 && b[0] < 80 && w[2] < 200 && w[1] < 200 && w[0] < 200))
            result = k == 0 ? "左上括号不是深色" : "四个角不都是深色（圆弧画反了）";
    }
    if (!result) {
        const unsigned char* b = at(onBlack, kTop);
        const unsigned char* w = at(onWhite, kTop);
        if (bold) {
            // 透明：两边都等于背景色
            if (!(b[0] == 0 && b[1] == 0 && b[2] == 0 && w[0] == 255 && w[1] == 255 && w[2] == 255))
                result = "顶边中点应当是透明的";
        } else if (!(b[0] > 200 && b[1] > 200 && b[2] > 200 && w[0] > 200 && w[1] > 200 && w[2] > 200)) {
            result = "顶边中点应当是不透明的浅色";
        }
    }
    destroyCanvas(onBlack);
    destroyCanvas(onWhite);
    return result;
}

// 写完的 ICO 用 Windows 自己的加载器逐档取回来核对。取回的图标句柄放进 icons，调用方负责销毁
bool verifyIco(const std::wstring& path, std::vector<HICON>* icons) {
    bool ok = true;
    for (int i = 0; i < 5; ++i) {
        const int size = kSizes[i];
        HICON icon = (HICON)LoadImageW(nullptr, path.c_str(), IMAGE_ICON, size, size, LR_LOADFROMFILE);
        if (!icon) {
            std::printf("  %3d px  Windows 加载不了\n", size);
            ok = false;
            continue;
        }
        const char* why = iconSize(icon) != size ? "取回来的尺寸不对" : probe(icon, size);
        if (why) {
            std::printf("  %3d px  不对：%s\n", size, why);
            ok = false;
            DestroyIcon(icon);
        } else {
            icons->push_back(icon);
        }
    }
    return ok;
}

// 预览图：一行浅底、一行深色，从左到右五档，小尺寸用最近邻放大到 256 px 上下
bool writePreview(const std::wstring& path, const std::vector<HICON>& icons) {
    const int kCell = 256, kGap = 8;
    const int kZoom[5] = {16, 10, 8, 5, 1};
    const COLORREF kBgs[2] = {RGB(243, 243, 243), RGB(36, 36, 36)};  // 近似 Win11 的浅色 / 深色任务栏
    Img sheet;
    sheet.w = kGap + 5 * (kCell + kGap);
    sheet.h = kGap + 2 * (kCell + kGap);
    sheet.px.assign((size_t)sheet.w * sheet.h, Rgba{160, 165, 172, 255});
    for (int row = 0; row < 2; ++row) {
        const int oy = kGap + row * (kCell + kGap);
        for (int i = 0; i < 5; ++i) {
            const int ox = kGap + i * (kCell + kGap);
            for (int y = 0; y < kCell; ++y) {
                for (int x = 0; x < kCell; ++x) {
                    Rgba& o = sheet.px[(size_t)(oy + y) * sheet.w + ox + x];
                    o = {GetBValue(kBgs[row]), GetGValue(kBgs[row]), GetRValue(kBgs[row]), 255};
                }
            }
            Canvas c = drawIcon(icons[i], kSizes[i], kBgs[row]);
            if (!c.px) {
                destroyCanvas(c);
                return false;
            }
            const int side = kSizes[i] * kZoom[i];
            for (int y = 0; y < side; ++y) {
                for (int x = 0; x < side; ++x) {
                    const unsigned char* s = pixel(c, x / kZoom[i], y / kZoom[i]);
                    sheet.px[(size_t)(oy + y) * sheet.w + ox + x] = {s[2], s[1], s[0], 255};
                }
            }
            destroyCanvas(c);
        }
    }
    return writeFile(path, pngData(sheet));
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc < 2) {
        std::fwprintf(stderr, L"用法: make_icon <输出.ico> [预览.png]\n");
        return 2;
    }
    std::vector<IcoEntry> entries;
    for (int i = 0; i < 5; ++i) {
        const int size = kSizes[i];
        const Img img = render(size <= 24 ? boldScene(size, (double)size) : tileScene(size));
        IcoEntry e;
        e.size = size;
        e.png = size == 256;  // 只有 256 档用 PNG，其余未压缩 BMP
        e.data = e.png ? pngData(img) : bmpData(img);
        entries.push_back(e);
    }
    const std::vector<uint8_t> ico = icoData(entries);
    if (!writeFile(argv[1], ico)) {
        std::fwprintf(stderr, L"写不出去：%ls\n", argv[1]);
        return 1;
    }
    std::printf("%ls: %zu 字节\n", argv[1], ico.size());
    for (size_t i = 0; i < entries.size(); ++i)
        std::printf("  %3d px  %s  %zu 字节\n", entries[i].size, entries[i].png ? "PNG" : "BMP",
                    entries[i].data.size());

    std::vector<HICON> icons;
    bool ok = verifyIco(argv[1], &icons);
    if (ok && argc >= 3 && !writePreview(argv[2], icons)) {
        std::fwprintf(stderr, L"预览写不出去：%ls\n", argv[2]);
        ok = false;
    }
    for (size_t i = 0; i < icons.size(); ++i) DestroyIcon(icons[i]);
    if (!ok) {
        std::printf("五档没有全部通过核对，不要提交这个文件。\n");
        return 1;
    }
    std::printf("五档都通过了 Windows 加载器的核对。\n");
    return 0;
}
