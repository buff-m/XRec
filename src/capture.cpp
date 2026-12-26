#include "capture.h"

#include <dwmapi.h>
#include <math.h>
#include <stdio.h>

#include "i18n.h"
#include "keydisp.h"
#include "util.h"

#pragma comment(lib, "dwmapi.lib")

namespace {

void setError(wchar_t* error, size_t errorChars, const wchar_t* text) {
    if (!error || errorChars == 0) return;
    wcsncpy(error, text, errorChars - 1);
    error[errorChars - 1] = 0;
}

unsigned char clampByte(int value) {
    if (value < 0) return 0;
    if (value > 255) return 255;
    return (unsigned char)value;
}

// 指针高亮圈的固定样式（设计 5.4）：黄色 #FFC800、35% 不透明。颜色和大小不做设置
constexpr COLORREF kPointerHaloColor = RGB(255, 200, 0);
constexpr double kPointerHaloAlpha = 0.35;

void pushRipple(ClickTracker* tracker, POINT cursor, ULONGLONG now, bool rightButton) {
    if (tracker->count < kMaxRipples) {
        tracker->items[tracker->count++] = ClickRipple{cursor, now, rightButton};
        return;
    }
    // 满 kMaxRipples 时覆盖最旧的一条，保持时间顺序递增
    for (int i = 1; i < kMaxRipples; ++i) {
        tracker->items[i - 1] = tracker->items[i];
    }
    tracker->items[kMaxRipples - 1] = ClickRipple{cursor, now, rightButton};
}

// 在 dc 上建一张 自上而下的 32 位 DIB 并选进去，成功返回位图（dc 上原来的位图记在 *old 里，换下来之前
// 不能删它），失败返回空。要直接读像素的调用方把 bits 交进来，不读的传空
HBITMAP selectDib(HDC dc, int width, int height, void** bits, HGDIOBJ* old) {
    BITMAPINFO info = {};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height;  // 负数表示自上而下
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    HBITMAP bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, bits, nullptr, 0);
    if (!bitmap || (bits && !*bits)) {
        if (bitmap) DeleteObject(bitmap);
        return nullptr;
    }
    *old = SelectObject(dc, bitmap);
    return bitmap;
}

}  // namespace

void blendPointerHalo(unsigned char* bgrx, int width, int height, POINT at, int radius, COLORREF color,
                      double alpha) {
    if (!bgrx || width <= 0 || height <= 0 || radius <= 0 || alpha <= 0.0) return;
    // 自己移位取通道值：GetRValue / GetGValue / GetBValue 作用在常量上会报 C4310
    const double srcB = (double)((color >> 16) & 0xFF);
    const double srcG = (double)((color >> 8) & 0xFF);
    const double srcR = (double)(color & 0xFF);
    int minX = at.x - radius - 1;
    int maxX = at.x + radius + 1;
    int minY = at.y - radius - 1;
    int maxY = at.y + radius + 1;
    if (minX < 0) minX = 0;
    if (minY < 0) minY = 0;
    if (maxX > width - 1) maxX = width - 1;
    if (maxY > height - 1) maxY = height - 1;
    for (int y = minY; y <= maxY; ++y) {
        unsigned char* row = bgrx + (size_t)y * (size_t)width * 4;
        for (int x = minX; x <= maxX; ++x) {
            const double dx = (double)(x - at.x);
            const double dy = (double)(y - at.y);
            const double dist = sqrt(dx * dx + dy * dy);
            // 实心的圆：半径之内全盖，边缘 1 像素线性过渡
            double coverage = (double)radius + 0.5 - dist;
            if (coverage <= 0.0) continue;
            if (coverage > 1.0) coverage = 1.0;
            const double a = alpha * coverage;
            const double inv = 1.0 - a;
            unsigned char* px = row + (size_t)x * 4;
            px[0] = clampByte((int)(px[0] * inv + srcB * a + 0.5));
            px[1] = clampByte((int)(px[1] * inv + srcG * a + 0.5));
            px[2] = clampByte((int)(px[2] * inv + srcR * a + 0.5));
        }
    }
}

void scaleCursorBitmap(const unsigned char* src, int w, int h, int srcStride, int scale, unsigned char* out,
                       int outStride) {
    if (!src || !out || w <= 0 || h <= 0 || scale <= 0) return;
    const int outWidth = w * scale;
    const int outHeight = h * scale;
    for (int y = 0; y < outHeight; ++y) {
        // 双线性插值：目标像素中心在源里的位置夹在边界之内（最外半像素取边上的值）。
        // scale == 1 时位置正好落在源像素上，结果就是原样
        double sourceY = ((double)y + 0.5) / (double)scale - 0.5;
        if (sourceY < 0.0) sourceY = 0.0;
        if (sourceY > (double)(h - 1)) sourceY = (double)(h - 1);
        const int y0 = (int)sourceY;
        const int y1 = y0 + 1 < h ? y0 + 1 : h - 1;
        const double fy = sourceY - (double)y0;
        const unsigned char* row0 = src + (size_t)y0 * srcStride;
        const unsigned char* row1 = src + (size_t)y1 * srcStride;
        unsigned char* dst = out + (size_t)y * outStride;
        for (int x = 0; x < outWidth; ++x) {
            double sourceX = ((double)x + 0.5) / (double)scale - 0.5;
            if (sourceX < 0.0) sourceX = 0.0;
            if (sourceX > (double)(w - 1)) sourceX = (double)(w - 1);
            const int x0 = (int)sourceX;
            const int x1 = x0 + 1 < w ? x0 + 1 : w - 1;
            const double fx = sourceX - (double)x0;
            double value[4];
            for (int channel = 0; channel < 4; ++channel) {
                value[channel] =
                    row0[(size_t)x0 * 4 + channel] * (1.0 - fx) * (1.0 - fy) +
                    row0[(size_t)x1 * 4 + channel] * fx * (1.0 - fy) +
                    row1[(size_t)x0 * 4 + channel] * (1.0 - fx) * fy +
                    row1[(size_t)x1 * 4 + channel] * fx * fy;
            }
            // 源已经是预乘的：只插值，不再乘一遍 alpha（用例 capture_scaled_cursor_matches_draw_icon_ex_at_one_times
            // 判定的：按「直的」处理时最大通道差 4、差超过 1 的像素成片落在指针的半透明轮廓上）
            dst[(size_t)x * 4 + 0] = clampByte((int)(value[0] + 0.5));
            dst[(size_t)x * 4 + 1] = clampByte((int)(value[1] + 0.5));
            dst[(size_t)x * 4 + 2] = clampByte((int)(value[2] + 0.5));
            dst[(size_t)x * 4 + 3] = clampByte((int)(value[3] + 0.5));
        }
    }
}

void blendPremultiplied(unsigned char* bgrx, int width, int height, POINT at, const unsigned char* argb, int w,
                        int h) {
    if (!bgrx || !argb || width <= 0 || height <= 0 || w <= 0 || h <= 0) return;
    for (int row = 0; row < h; ++row) {
        const int fy = at.y + row;
        if (fy < 0 || fy >= height) continue;
        const unsigned char* source = argb + (size_t)row * (size_t)w * 4;
        unsigned char* dst = bgrx + (size_t)fy * (size_t)width * 4;
        for (int column = 0; column < w; ++column) {
            const int fx = at.x + column;
            if (fx < 0 || fx >= width) continue;
            const unsigned char* s = source + (size_t)column * 4;
            unsigned char* d = dst + (size_t)fx * 4;
            const int alpha = s[3];
            if (alpha >= 255) {
                d[0] = s[0];
                d[1] = s[1];
                d[2] = s[2];
            } else if (alpha > 0) {
                const int inv = 255 - alpha;
                d[0] = clampByte((s[0] * alpha + d[0] * inv + 127) / 255);
                d[1] = clampByte((s[1] * alpha + d[1] * inv + 127) / 255);
                d[2] = clampByte((s[2] * alpha + d[2] * inv + 127) / 255);
            }
        }
    }
}

void pollClickTracker(ClickTracker* tracker, ULONGLONG now, bool leftDown, bool rightDown, POINT cursor) {
    if (!tracker) return;
    if (tracker->count < 0) tracker->count = 0;
    if (tracker->count > kMaxRipples) tracker->count = kMaxRipples;

    // 先清理已过期的涟漪（经过 kRippleDurationMs 即已完全淡出）
    int kept = 0;
    for (int i = 0; i < tracker->count; ++i) {
        const ClickRipple& item = tracker->items[i];
        if (now >= item.startTick && (now - item.startTick) >= kRippleDurationMs) continue;
        if (kept != i) tracker->items[kept] = item;
        ++kept;
    }
    tracker->count = kept;

    // 检测左右键从松开到按下的上升沿
    if (leftDown && !tracker->leftDown) pushRipple(tracker, cursor, now, false);
    if (rightDown && !tracker->rightDown) pushRipple(tracker, cursor, now, true);
    tracker->leftDown = leftDown;
    tracker->rightDown = rightDown;
}

void blendClickRipples(unsigned char* bgrx, int width, int height, RECT region, int percent,
                       const ClickRipple* ripples, int count, ULONGLONG now) {
    if (!bgrx || width <= 0 || height <= 0 || !ripples || count <= 0) return;
    const int regionW = region.right - region.left;
    const int regionH = region.bottom - region.top;
    if (regionW <= 0 || regionH <= 0) return;

    const double scale = (percent > 0 ? percent : 100) / 100.0;
    double strokeW = 2.5 * scale;
    if (strokeW < 1.5) strokeW = 1.5;
    const double halfW = strokeW * 0.5;
    const double outerEdge = halfW + 0.5;

    for (int i = 0; i < count; ++i) {
        const ClickRipple& rp = ripples[i];
        if (now < rp.startTick) continue;
        const ULONGLONG elapsed = now - rp.startTick;
        if (elapsed >= kRippleDurationMs) continue;

        const double t = (double)elapsed / (double)kRippleDurationMs;
        const double radius = (6.0 + 18.0 * t) * scale;
        const double baseAlpha = 0.85 * (1.0 - t);
        if (baseAlpha <= 0.0) continue;

        const double cx = (double)(rp.screenPos.x - region.left) * (double)width / (double)regionW;
        const double cy = (double)(rp.screenPos.y - region.top) * (double)height / (double)regionH;
        const double bound = radius + outerEdge + 1.0;

        int minX = (int)floor(cx - bound);
        int maxX = (int)ceil(cx + bound);
        int minY = (int)floor(cy - bound);
        int maxY = (int)ceil(cy + bound);
        if (minX < 0) minX = 0;
        if (minY < 0) minY = 0;
        if (maxX >= width) maxX = width - 1;
        if (maxY >= height) maxY = height - 1;
        if (minX > maxX || minY > maxY) continue;

        // 自己移位取通道值，避免 GetRValue/GetGValue/GetBValue 宏在常量上触发 C4310
        const COLORREF color = rp.rightButton ? kRightRippleColor : kLeftRippleColor;
        const double srcR = (double)(color & 0xFF);
        const double srcG = (double)((color >> 8) & 0xFF);
        const double srcB = (double)((color >> 16) & 0xFF);

        for (int y = minY; y <= maxY; ++y) {
            const double dy = (double)y - cy;
            unsigned char* row = bgrx + (size_t)y * (size_t)width * 4;
            for (int x = minX; x <= maxX; ++x) {
                const double dx = (double)x - cx;
                const double dist = sqrt(dx * dx + dy * dy);
                const double edgeDist = fabs(dist - radius);
                if (edgeDist >= outerEdge) continue;
                double cov = outerEdge - edgeDist;
                if (cov > 1.0) cov = 1.0;
                const double a = baseAlpha * cov;
                if (a <= 0.0) continue;
                const double invA = 1.0 - a;
                unsigned char* px = row + (size_t)x * 4;
                px[0] = clampByte((int)(px[0] * invA + srcB * a + 0.5));
                px[1] = clampByte((int)(px[1] * invA + srcG * a + 0.5));
                px[2] = clampByte((int)(px[2] * invA + srcR * a + 0.5));
            }
        }
    }
}

ScreenCapture::ScreenCapture() = default;

ScreenCapture::~ScreenCapture() {
    end();
}

bool ScreenCapture::begin(RECT region, wchar_t* error, size_t errorChars) {
    end();
    if (error && errorChars) error[0] = 0;
    if (region.right - region.left <= 0 || region.bottom - region.top <= 0) {
        setError(error, errorChars, i18n::tr(i18n::Id::CoreErrEmptyRegion));
        return false;
    }

    // DISPLAY 设备上下文覆盖整个虚拟桌面，坐标可以为负（主显示器左上方的外接屏）
    screenDc_ = CreateDCW(L"DISPLAY", nullptr, nullptr, nullptr);
    memoryDc_ = screenDc_ ? CreateCompatibleDC(screenDc_) : nullptr;
    if (!memoryDc_) {
        setError(error, errorChars, i18n::tr(i18n::Id::CoreErrAccessScreen));
        release();
        return false;
    }
    // HALFTONE 的缩小质量最好；文档要求切换缩放模式后重设画刷原点
    SetStretchBltMode(memoryDc_, HALFTONE);
    SetBrushOrgEx(memoryDc_, 0, 0, nullptr);
    region_ = region;
    return true;
}

bool ScreenCapture::prepare(int width, int height) {
    if (bits_ && width == width_ && height == height_) return true;
    if (oldBitmap_ && memoryDc_) SelectObject(memoryDc_, oldBitmap_);
    if (bitmap_) DeleteObject(bitmap_);
    bitmap_ = nullptr;
    oldBitmap_ = nullptr;
    bits_ = nullptr;
    width_ = 0;
    height_ = 0;
    bitmap_ = selectDib(memoryDc_, width, height, &bits_, &oldBitmap_);
    if (!bitmap_) return false;
    width_ = width;
    height_ = height;
    return true;
}

bool ScreenCapture::prepareNative(int width, int height) {
    if (nativeBitmap_ && nativeBits_ && width == nativeWidth_ && height == nativeHeight_) return true;
    if (!nativeDc_) nativeDc_ = CreateCompatibleDC(memoryDc_);
    if (!nativeDc_) return false;
    if (nativeOld_) SelectObject(nativeDc_, nativeOld_);
    if (nativeBitmap_) DeleteObject(nativeBitmap_);
    nativeOld_ = nullptr;
    nativeBits_ = nullptr;
    nativeBitmap_ = selectDib(nativeDc_, width, height, &nativeBits_, &nativeOld_);
    nativeWidth_ = nativeBitmap_ ? width : 0;
    nativeHeight_ = nativeBitmap_ ? height : 0;
    return nativeBitmap_ != nullptr;
}

bool ScreenCapture::prepareScaledCursor(HBITMAP color, int iconWidth, int iconHeight, int scale) {
    const size_t scaledBytes = (size_t)iconWidth * iconHeight * scale * scale * 4;
    if (!cursorScaled_ || cursorScaledCap_ < scaledBytes) {
        if (cursorScaled_) util::detail::freeObject(cursorScaled_);
        cursorScaled_ = (unsigned char*)util::detail::allocObject(scaledBytes);
        cursorScaledCap_ = cursorScaled_ ? scaledBytes : 0;
        cursorScaledW_ = 0;
        cursorScaledH_ = 0;
        if (!cursorScaled_) return false;
    }
    const size_t sourceBytes = (size_t)iconWidth * iconHeight * 4;
    if (!cursorSource_ || cursorSourceCap_ < sourceBytes) {
        if (cursorSource_) util::detail::freeObject(cursorSource_);
        cursorSource_ = (unsigned char*)util::detail::allocObject(sourceBytes);
        cursorSourceCap_ = cursorSource_ ? sourceBytes : 0;
        if (!cursorSource_) return false;
    }
    BITMAPINFO info = {};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = iconWidth;
    info.bmiHeader.biHeight = -iconHeight;  // 负数表示自上而下
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    // GetDIBits 只要一个 DC 定格式（位图单独传）。失败、内存不够都按「放大没放大成」处理（设计 8）
    if (!GetDIBits(memoryDc_, color, 0, iconHeight, cursorSource_, &info, DIB_RGB_COLORS)) return false;
    scaleCursorBitmap(cursorSource_, iconWidth, iconHeight, iconWidth * 4, scale, cursorScaled_,
                      iconWidth * scale * 4);
    cursorScaledW_ = iconWidth * scale;
    cursorScaledH_ = iconHeight * scale;
    return true;
}

const unsigned char* ScreenCapture::grabImpl(HDC sourceDc, const RECT& region, int percent,
                                             const CURSORINFO* pointer, const ClickRipple* ripples,
                                             int rippleCount, ULONGLONG now, const PointerStyle& style) {
    if (!memoryDc_ || !sourceDc) return nullptr;
    const int sourceWidth = region.right - region.left;
    const int sourceHeight = region.bottom - region.top;
    int width = 0;
    int height = 0;
    util::scaledSize(sourceWidth, sourceHeight, percent, &width, &height);
    if (!prepare(width, height)) return nullptr;

    // 指针：正显示着才画。GetIconInfo 会拷出两张小位图（icon.hbmMask / hbmColor），画完要删掉
    ICONINFO icon = {};
    HCURSOR cursor = nullptr;
    int iconWidth = 0;
    int iconHeight = 0;
    POINT iconAt = {};
    POINT hotspot = {};  // 热点在这一帧里的位置
    if (pointer && (pointer->flags & CURSOR_SHOWING) && pointer->hCursor && GetIconInfo(pointer->hCursor, &icon)) {
        cursor = pointer->hCursor;
        BITMAP shape = {};
        GetObjectW(icon.hbmColor ? icon.hbmColor : icon.hbmMask, sizeof(shape), &shape);
        iconWidth = shape.bmWidth;
        iconHeight = shape.bmHeight / (icon.hbmColor ? 1 : 2);  // 黑白的指针：掩码是上下叠在一起的两张
        hotspot = POINT{pointer->ptScreenPos.x - region.left, pointer->ptScreenPos.y - region.top};
        iconAt = POINT{hotspot.x - (int)icon.xHotspot, hotspot.y - (int)icon.yHotspot};
        // 热点在选区外面就不画，哪怕指针的图片有一角伸进了选区
        if (!PtInRect(&region, pointer->ptScreenPos)) cursor = nullptr;
    }
    // 指针放大只做 2 倍（设置里只认 100 和 200，别的当 100）
    const int scale = cursor && style.scalePercent == 200 ? 2 : 1;
    // 想放大：有颜色位图的先把位图读出来、插值放大进复用的缓冲（画的时候混上去）；黑白的指针交给
    // DrawIconEx 按放大后的宽高画（锯齿一点，细杆的指针看不出什么，设计 5.4）。颜色位图读不出来 /
    // 内存不够：不放大、不画高亮圈，照老办法画原大小的指针（画错了比不画更糟，设计 8）
    bool blended = false;      // 放大后的位图已经备好：画指针走 blendPremultiplied
    bool scaleFailed = false;
    if (cursor && scale > 1 && icon.hbmColor) {
        blended = prepareScaledCursor(icon.hbmColor, iconWidth, iconHeight, scale);
        if (!blended) scaleFailed = true;
    }
    const bool drawScaled = cursor != nullptr && (blended || (scale > 1 && !scaleFailed));
    const int drawWidth = drawScaled ? iconWidth * scale : iconWidth;
    const int drawHeight = drawScaled ? iconHeight * scale : iconHeight;
    const POINT topLeft = drawScaled ? POINT{iconAt.x - (int)icon.xHotspot * (scale - 1),
                                             iconAt.y - (int)icon.yHotspot * (scale - 1)}
                                     : iconAt;
    // 高亮圈：指针底下的半透明黄圆，涟漪和指针都盖在它上面（设计 6.4 的次序：圈 → 涟漪 → 指针）。
    // 半径按画上去的宽高算（放大时跟着指针一起变大）
    const bool drawHalo = cursor != nullptr && style.halo && !scaleFailed;
    const int haloRadius = (drawWidth > drawHeight ? drawWidth : drawHeight) * 3 / 4;
    const bool hasRipples = ripples && rippleCount > 0;
    BOOL copied = FALSE;
    if (cursor && (width != sourceWidth || height != sourceHeight)) {
        // 缩小录制：指针不能缩小了再画（黑白的 I 形指针缩小后一根线都不剩），也不能只把指针那一小块单独
        // 缩小再贴回去（那一小块和整帧对不上，有接缝）。所以整帧按原大小抓好、先画高亮圈、叠涟漪、
        // 再画上指针（放大就在这一帧上放大）、最后整帧一起缩小
        if (prepareNative(sourceWidth, sourceHeight)) {
            const BOOL grabbed =
                BitBlt(nativeDc_, 0, 0, sourceWidth, sourceHeight, sourceDc, region.left, region.top, SRCCOPY);
            if (grabbed) {
                if (drawHalo) {
                    GdiFlush();
                    blendPointerHalo((unsigned char*)nativeBits_, sourceWidth, sourceHeight, hotspot, haloRadius,
                                     kPointerHaloColor, kPointerHaloAlpha);
                }
                if (hasRipples) {
                    GdiFlush();
                    blendClickRipples((unsigned char*)nativeBits_, sourceWidth, sourceHeight, region, 100, ripples,
                                      rippleCount, now);
                }
                if (blended) {
                    blendPremultiplied((unsigned char*)nativeBits_, sourceWidth, sourceHeight, topLeft,
                                       cursorScaled_, cursorScaledW_, cursorScaledH_);
                } else {
                    DrawIconEx(nativeDc_, topLeft.x, topLeft.y, cursor, drawWidth, drawHeight, 0, nullptr,
                               DI_NORMAL);
                }
                copied = StretchBlt(memoryDc_, 0, 0, width, height, nativeDc_, 0, 0, sourceWidth, sourceHeight,
                                    SRCCOPY);
            }
            if (!copied) cursor = nullptr;
        } else {
            cursor = nullptr;  // 原大小的位图建不出来：这一帧不画指针
        }
    }
    if (!copied) {
        copied = (width == sourceWidth && height == sourceHeight)
                     ? BitBlt(memoryDc_, 0, 0, width, height, sourceDc, region.left, region.top, SRCCOPY)
                     : StretchBlt(memoryDc_, 0, 0, width, height, sourceDc, region.left, region.top, sourceWidth,
                                  sourceHeight, SRCCOPY);
        // 走到这里的 cursor 只在 1:1 的帧上（缩放录制里要画指针的走上面那一条）。同一个次序：
        // 高亮圈、涟漪、指针；这一张就是最终画面
        if (copied && cursor && drawHalo) {
            GdiFlush();
            blendPointerHalo((unsigned char*)bits_, width, height, hotspot, haloRadius, kPointerHaloColor,
                             kPointerHaloAlpha);
        }
        if (copied && hasRipples) {
            GdiFlush();
            blendClickRipples((unsigned char*)bits_, width, height, region, percent, ripples, rippleCount, now);
        }
        // 不缩放：直接画在抓下来的这一帧上（放在涟漪之后，让指针盖在圆环上方）
        if (copied && cursor) {
            if (blended) {
                blendPremultiplied((unsigned char*)bits_, width, height, topLeft, cursorScaled_, cursorScaledW_,
                                   cursorScaledH_);
            } else {
                DrawIconEx(memoryDc_, topLeft.x, topLeft.y, cursor, drawWidth, drawHeight, 0, nullptr, DI_NORMAL);
            }
        }
    }
    if (icon.hbmMask) DeleteObject(icon.hbmMask);
    if (icon.hbmColor) DeleteObject(icon.hbmColor);
    // GDI 是批量执行的，直接读位图内存之前必须刷新
    GdiFlush();
    return copied ? (const unsigned char*)bits_ : nullptr;
}

const unsigned char* ScreenCapture::grabFrom(HDC sourceDc, const RECT& region, int percent,
                                             const CURSORINFO* pointer, const PointerStyle& style) {
    return grabImpl(sourceDc, region, percent, pointer, nullptr, 0, 0, style);
}

const unsigned char* ScreenCapture::grabWithOptions(int percent, bool drawPointer, const ClickRipple* ripples,
                                                    int rippleCount, ULONGLONG now, const wchar_t* keyLabel,
                                                    const PointerStyle& style) {
    if (!screenDc_) return nullptr;
    // 等 DWM 把当前画面合成完再抓，减少抓到半截更新的情况；指针的位置也就和这一帧对得上
    DwmFlush();
    CURSORINFO pointer = {};
    const CURSORINFO* ptr = nullptr;
    if (drawPointer) {
        pointer.cbSize = sizeof(CURSORINFO);
        if (GetCursorInfo(&pointer)) ptr = &pointer;
    }
    const unsigned char* frame = grabImpl(screenDc_, region_, percent, ptr, ripples, rippleCount, now, style);
    if (frame && keyLabel && keyLabel[0]) {
        // 按键显示的牌子画在最后这一帧上（缩放之后的），字才不会被 StretchBlt 弄糊（设计 6.4）。
        // 帧就是位图本身的那块缓冲（bits_），drawLabel 还要把牌子那一块的 alpha 置回 255
        keydisp::drawLabel(memoryDc_, const_cast<unsigned char*>(frame), width_, height_, keyLabel);
    }
    return frame;
}

const unsigned char* ScreenCapture::grab(int percent) {
    return grabWithOptions(percent, true, nullptr, 0, 0);
}

const unsigned char* ScreenCapture::grabWithoutPointer(int percent) {
    return grabWithOptions(percent, false, nullptr, 0, 0);
}

void ScreenCapture::end() {
    if (oldBitmap_ && memoryDc_) SelectObject(memoryDc_, oldBitmap_);
    oldBitmap_ = nullptr;
    if (bitmap_) DeleteObject(bitmap_);
    bitmap_ = nullptr;
    bits_ = nullptr;
    if (nativeOld_ && nativeDc_) SelectObject(nativeDc_, nativeOld_);
    nativeOld_ = nullptr;
    if (nativeBitmap_) DeleteObject(nativeBitmap_);
    nativeBitmap_ = nullptr;
    nativeBits_ = nullptr;
    nativeWidth_ = 0;
    nativeHeight_ = 0;
    if (nativeDc_) DeleteDC(nativeDc_);
    nativeDc_ = nullptr;
    if (cursorSource_) {
        util::detail::freeObject(cursorSource_);
        cursorSource_ = nullptr;
    }
    cursorSourceCap_ = 0;
    if (cursorScaled_) {
        util::detail::freeObject(cursorScaled_);
        cursorScaled_ = nullptr;
    }
    cursorScaledCap_ = 0;
    cursorScaledW_ = 0;
    cursorScaledH_ = 0;
    if (memoryDc_) DeleteDC(memoryDc_);
    memoryDc_ = nullptr;
    if (screenDc_) DeleteDC(screenDc_);
    screenDc_ = nullptr;
    width_ = 0;
    height_ = 0;
}

void ScreenCapture::release() {
    end();
}
