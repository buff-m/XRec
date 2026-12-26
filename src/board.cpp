#include "board.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

#include "i18n.h"
#include "util.h"

namespace board {

namespace {

bool isEmpty(const RECT& rect) { return rect.right <= rect.left || rect.bottom <= rect.top; }

void unite(RECT* total, const RECT& rect) {
    if (isEmpty(rect)) return;
    if (isEmpty(*total)) {
        *total = rect;
        return;
    }
    if (rect.left < total->left) total->left = rect.left;
    if (rect.top < total->top) total->top = rect.top;
    if (rect.right > total->right) total->right = rect.right;
    if (rect.bottom > total->bottom) total->bottom = rect.bottom;
}

int lower(int a, int b) { return a < b ? a : b; }
int higher(int a, int b) { return a > b ? a : b; }
int apart(int a, int b) { return a > b ? a - b : b - a; }

// p 到线段 a–b 的距离的平方
double distanceSq(POINT p, POINT a, POINT b) {
    const double dx = b.x - a.x;
    const double dy = b.y - a.y;
    const double lengthSq = dx * dx + dy * dy;
    double t = 0;
    if (lengthSq > 0) {
        t = ((p.x - a.x) * dx + (p.y - a.y) * dy) / lengthSq;
        if (t < 0) t = 0;
        if (t > 1) t = 1;
    }
    const double x = a.x + t * dx - p.x;
    const double y = a.y + t * dy - p.y;
    return x * x + y * y;
}

long long cross2(POINT a, POINT b, POINT p) {
    return (long long)(b.x - a.x) * (p.y - a.y) - (long long)(b.y - a.y) * (p.x - a.x);
}

bool pointInTriangle(POINT p, const POINT tri[3]) {
    const long long c0 = cross2(tri[0], tri[1], p);
    const long long c1 = cross2(tri[1], tri[2], p);
    const long long c2 = cross2(tri[2], tri[0], p);
    return (c0 >= 0 && c1 >= 0 && c2 >= 0) || (c0 <= 0 && c1 <= 0 && c2 <= 0);
}

// 线、荧光笔、文字能事后改；马赛克只存了原位置的色块，橡皮没有笔画
bool editable(Tool tool) {
    return tool != Tool::Eraser && tool != Tool::Mosaic;
}

// 选区缩小或文字放大后，笔画可能已经压边，甚至比选区宽。允许在两端对齐的位置间移动，
// 也保留按下时的原位，避免刚按下就跳动。
int dragOffset(int delta, int alignStart, int alignEnd) {
    const int lo = lower(0, lower(alignStart, alignEnd));
    const int hi = higher(0, higher(alignStart, alignEnd));
    return lower(hi, higher(lo, delta));
}

// 文字这一笔换字号：旧的外接矩形先放进 *dirty，重排成功后并上新的。失败时 *dirty 是空矩形
bool resizeText(Table& table, int index, int size96, RECT* dirty) {
    const Stroke& stroke = table.at(index);
    if (dirty) *dirty = stroke.bounds;
    if (size96 == stroke.width96) return true;  // 没变
    int width = 0, height = 0;
    unsigned char* coverage = nullptr;
    if (!stroke.text || !rasterizeText(stroke.text, (int)wcslen(stroke.text), stroke.color, size96, stroke.dpi,
                                       &width, &height, &coverage)) {
        if (dirty) *dirty = RECT{0, 0, 0, 0};
        return false;
    }
    const RECT bounds = {stroke.textBounds.left, stroke.textBounds.top, stroke.textBounds.left + width,
                         stroke.textBounds.top + height};
    const bool ok = table.setTextSize(index, size96, bounds, coverage);
    util::detail::freeObject(coverage);
    if (!ok) {
        if (dirty) *dirty = RECT{0, 0, 0, 0};
        return false;
    }
    if (dirty) unite(dirty, bounds);
    return true;
}

}  // namespace

int scaleFor(UINT dpi, int value) { return MulDiv(value, dpi == 0 ? 96 : dpi, 96); }

const int* stepsOf(WidthKind kind, int* countOut) {
    switch (kind) {
    case WidthKind::Highlighter:  // 荧光笔用线的那张表
    case WidthKind::Line:
        if (countOut) *countOut = (int)(sizeof(kLineSteps) / sizeof(kLineSteps[0]));
        return kLineSteps;
    case WidthKind::Text:
        if (countOut) *countOut = (int)(sizeof(kTextSteps) / sizeof(kTextSteps[0]));
        return kTextSteps;
    case WidthKind::Mosaic:
        if (countOut) *countOut = (int)(sizeof(kMosaicSteps) / sizeof(kMosaicSteps[0]));
        return kMosaicSteps;
    default:
        break;
    }
    if (countOut) *countOut = 0;
    return nullptr;
}

bool kindOf(Tool tool, WidthKind* kindOut) {
    WidthKind kind = WidthKind::Line;
    switch (tool) {
    case Tool::Freehand:
    case Tool::Line:
    case Tool::Arrow:
    case Tool::Rect:
    case Tool::Ellipse:
        kind = WidthKind::Line;
        break;
    case Tool::Highlighter:
        kind = WidthKind::Highlighter;
        break;
    case Tool::Text:
        kind = WidthKind::Text;
        break;
    case Tool::Mosaic:
        kind = WidthKind::Mosaic;
        break;
    default:
        return false;  // 橡皮
    }
    if (kindOut) *kindOut = kind;
    return true;
}

int stepWidth(WidthKind kind, int current, int notches) {
    int count = 0;
    const int* steps = stepsOf(kind, &count);
    if (!steps || count <= 0) return current;
    int index = 0;
    for (int i = 1; i < count; ++i) {
        if (apart(steps[i], current) < apart(steps[index], current)) index = i;
    }
    index += notches;
    if (index < 0) index = 0;
    if (index >= count) index = count - 1;
    return steps[index];
}

Widths snapWidths(const Widths& widths) {
    Widths out;
    for (int i = 0; i < kWidthKindCount; ++i) {
        out.value[i] = stepWidth(static_cast<WidthKind>(i), widths.value[i], 0);
    }
    return out;
}

int wheelSteps(int* carry, short delta) {
    if (!carry) return 0;
    *carry += delta;
    const int steps = *carry / WHEEL_DELTA;
    *carry -= steps * WHEEL_DELTA;
    return steps;
}

void describeWidth(WidthKind kind, int value, wchar_t* out, size_t cap) {
    if (!out || cap == 0) return;
    i18n::Id kindId = i18n::Id::BoardWidthLine;
    if (kind == WidthKind::Highlighter) {
        kindId = i18n::Id::BoardWidthHighlighter;
    } else if (kind == WidthKind::Text) {
        kindId = i18n::Id::BoardWidthText;
    } else if (kind == WidthKind::Mosaic) {
        kindId = i18n::Id::BoardWidthMosaic;
    }
    i18n::format(out, cap, i18n::Id::BoardWidthFormat, i18n::tr(kindId), value);
}

LPARAM packWidths(const Widths& widths) {
    LPARAM packed = 0;
    for (int i = 0; i < kWidthKindCount; ++i) {
        packed |= static_cast<LPARAM>(widths.value[i] & 0xff) << (8 * i);
    }
    return packed;
}

Widths unpackWidths(LPARAM packed) {
    Widths widths;
    for (int i = 0; i < kWidthKindCount; ++i) {
        widths.value[i] = static_cast<int>((static_cast<DWORD_PTR>(packed) >> (8 * i)) & 0xff);
    }
    return widths;
}

int widthOf(const Stroke& stroke) {
    return scaleFor(stroke.dpi, stroke.width96);
}

int reachOf(const Stroke& stroke) { return widthOf(stroke) / 2 + kAntialiasMargin; }

void polylineBounds(const POINT* points, int count, int reach, RECT* out) {
    RECT total = {0, 0, 0, 0};
    for (int i = 0; i < count; ++i) {
        unite(&total,
              RECT{points[i].x - reach, points[i].y - reach, points[i].x + reach + 1, points[i].y + reach + 1});
    }
    *out = total;
}

RECT frameOf(const Stroke& stroke) {
    if (stroke.pointCount <= 0 || !stroke.points) return RECT{0, 0, 0, 0};
    const POINT a = stroke.points[0];
    const POINT b = stroke.points[stroke.pointCount - 1];
    return RECT{lower(a.x, b.x), lower(a.y, b.y), higher(a.x, b.x), higher(a.y, b.y)};
}

void strokeBounds(const Stroke& stroke, RECT* out) {
    if (!out) return;
    if (stroke.tool == Tool::Text) {
        *out = stroke.textBounds;
        return;
    }
    if ((stroke.tool == Tool::Rect || stroke.tool == Tool::Ellipse) && stroke.pointCount >= 2) {
        // 线骑在框上，里外各伸半个线宽：两个角各伸 reach 就是了
        const RECT frame = frameOf(stroke);
        const POINT corners[2] = {{frame.left, frame.top}, {frame.right, frame.bottom}};
        polylineBounds(corners, 2, reachOf(stroke), out);
        return;
    }
    polylineBounds(stroke.points, stroke.pointCount, reachOf(stroke), out);
    if (stroke.tool == Tool::Arrow && stroke.pointCount >= 2) {
        // 终点的三角伸出去：长是线宽的 3 倍、最少 12（线比它短就取线的长，外接矩形按长的算）
        const POINT end = stroke.points[stroke.pointCount - 1];
        const int reach = reachOf(stroke)
                          + scaleFor(stroke.dpi, higher(stroke.width96 * kArrowHeadWidths, kArrowHeadMin));
        unite(out, RECT{end.x - reach, end.y - reach, end.x + reach + 1, end.y + reach + 1});
    }
}

bool arrowHead(POINT from, POINT to, int width, UINT dpi, POINT out[3]) {
    if (!out) return false;
    const double dx = (double)(to.x - from.x);
    const double dy = (double)(to.y - from.y);
    const double dist = sqrt(dx * dx + dy * dy);
    if (dist < 1.0) return false;
    double len = (double)(width > 1 ? width : 1) * kArrowHeadWidths;
    const double minLen = (double)scaleFor(dpi, kArrowHeadMin);
    if (len < minLen) len = minLen;
    if (dist < len) len = dist;
    const double ux = dx / dist;
    const double uy = dy / dist;
    const double bx = to.x - ux * len;
    const double by = to.y - uy * len;
    const double hw = len * 0.5;
    out[0] = to;
    out[1] = POINT{(LONG)llround(bx - uy * hw), (LONG)llround(by + ux * hw)};
    out[2] = POINT{(LONG)llround(bx + uy * hw), (LONG)llround(by - ux * hw)};
    return true;
}

POINT constrainPoint(Tool tool, POINT from, POINT to) {
    if (tool != Tool::Rect && tool != Tool::Ellipse && tool != Tool::Line && tool != Tool::Arrow) return to;
    const double dx = (double)to.x - from.x;
    const double dy = (double)to.y - from.y;
    if (tool == Tool::Rect || tool == Tool::Ellipse) {
        // 正方形：横向、纵向里拖得远的那个当边长，方向照拖动的方向（0 当正的：正好横着、竖着拖时往右、往下展开）
        const double ax = dx < 0 ? -dx : dx;
        const double ay = dy < 0 ? -dy : dy;
        const double side = ax > ay ? ax : ay;
        return POINT{from.x + (LONG)llround(dx < 0 ? -side : side),
                     from.y + (LONG)llround(dy < 0 ? -side : side)};
    }
    // 直线、箭头：锁在最近的 45 度倍数上，长度不变（横竖相等时长度 × cos45° 正好还原成横竖的距离，落在整数上）
    const double length = sqrt(dx * dx + dy * dy);
    if (length <= 0.0) return to;
    const double quarter = 3.14159265358979 / 4.0;
    const double angle = llround(atan2(dy, dx) / quarter) * quarter;
    return POINT{from.x + (LONG)llround(length * cos(angle)),
                 from.y + (LONG)llround(length * sin(angle))};
}

bool strokeHit(const Stroke& stroke, POINT p) {
    if (stroke.tool == Tool::Text) {
        if (isEmpty(stroke.textBounds)) return false;
        RECT box = stroke.textBounds;
        const int pad = scaleFor(stroke.dpi, 4);
        InflateRect(&box, pad, pad);
        return PtInRect(&box, p) != 0;
    }
    if (stroke.tool == Tool::Mosaic) {
        if (stroke.cellCount <= 0 || !stroke.cells) return false;
        const int block = stroke.mosaicBlock > 0 ? stroke.mosaicBlock : 1;
        const int pad = scaleFor(stroke.dpi, kEraserReach);
        for (int i = 0; i < stroke.cellCount; ++i) {
            const MosaicCell& cell = stroke.cells[i];
            RECT box = {cell.gx * block, cell.gy * block, (cell.gx + 1) * block, (cell.gy + 1) * block};
            InflateRect(&box, pad, pad);
            if (PtInRect(&box, p) != 0) return true;
        }
        return false;
    }
    const int n = stroke.pointCount;
    if (n == 0) return false;
    const double reach = widthOf(stroke) / 2.0 + scaleFor(stroke.dpi, kEraserReach);
    const double limit = reach * reach;
    if ((stroke.tool == Tool::Rect || stroke.tool == Tool::Ellipse) && n >= 2) {
        const RECT frame = frameOf(stroke);
        if (stroke.tool == Tool::Rect) {
            const POINT corners[5] = {{frame.left, frame.top}, {frame.right, frame.top},
                                      {frame.right, frame.bottom}, {frame.left, frame.bottom},
                                      {frame.left, frame.top}};
            for (int i = 0; i < 4; ++i) {
                if (distanceSq(p, corners[i], corners[i + 1]) <= limit) return true;
            }
            return false;
        }
        // 椭圆：归一化到单位圆，轮廓上和 p 同一个方向的点；扁成一条线退化为线段，落在圆心按短半轴判
        const double cx = (frame.left + frame.right) / 2.0, cy = (frame.top + frame.bottom) / 2.0;
        const double rx = (frame.right - frame.left) / 2.0, ry = (frame.bottom - frame.top) / 2.0;
        if (rx <= 0 || ry <= 0) return distanceSq(p, stroke.points[0], stroke.points[n - 1]) <= limit;
        const double nx = (p.x - cx) / rx, ny = (p.y - cy) / ry;
        const double norm = sqrt(nx * nx + ny * ny);
        if (norm == 0) {
            const double nearest = rx < ry ? rx : ry;
            return nearest * nearest <= limit;
        }
        const double qx = cx + rx * nx / norm, qy = cy + ry * ny / norm;
        return (qx - p.x) * (qx - p.x) + (qy - p.y) * (qy - p.y) <= limit;
    }
    if (stroke.tool == Tool::Arrow && n >= 2) {
        POINT tri[3] = {};
        if (arrowHead(stroke.points[0], stroke.points[n - 1], widthOf(stroke), stroke.dpi, tri)) {
            if (pointInTriangle(p, tri)) return true;
            if (distanceSq(p, tri[0], tri[1]) <= limit || distanceSq(p, tri[1], tri[2]) <= limit ||
                distanceSq(p, tri[2], tri[0]) <= limit) {
                return true;
            }
        }
    }
    if (n == 1) return distanceSq(p, stroke.points[0], stroke.points[0]) <= limit;
    for (int i = 1; i < n; ++i) {
        if (distanceSq(p, stroke.points[i - 1], stroke.points[i]) <= limit) return true;
    }
    return false;
}

DragPart dragPartAt(const Stroke& stroke, POINT p) {
    if (!editable(stroke.tool) || !strokeHit(stroke, p)) return DragPart::None;
    if ((stroke.tool != Tool::Line && stroke.tool != Tool::Arrow) || stroke.pointCount != 2) return DragPart::Body;

    // 沿线投影，短线的中间三分之一留给平移。长箭头的三角形也能抓住转向。
    const POINT a = stroke.points[0], b = stroke.points[1];
    const double dx = b.x - a.x, dy = b.y - a.y;
    const double length = sqrt(dx * dx + dy * dy);
    if (length == 0) return DragPart::Body;
    const double along = ((p.x - a.x) * dx + (p.y - a.y) * dy) / length;
    const int width = widthOf(stroke);
    const int reach = width / 2 + scaleFor(stroke.dpi, kEraserReach);
    if (along * 3 < length && along <= reach) return DragPart::Start;
    const int tip = stroke.tool == Tool::Arrow ? higher(width * kArrowHeadWidths, scaleFor(stroke.dpi, kArrowHeadMin))
                                               : reach;
    if ((length - along) * 3 < length && length - along <= tip) return DragPart::End;
    return DragPart::Body;
}

int widthTarget(const Table& table, Tool tool) {
    if (!editable(tool)) return -1;
    const int index = table.lastOnCanvas();
    if (index < 0 || table.at(index).tool != tool) return -1;
    return index;
}

bool rasterizeText(const wchar_t* text, int length, COLORREF color, int size96, UINT dpi, int* widthOut,
                   int* heightOut, unsigned char** coverageOut) {
    if (widthOut) *widthOut = 0;
    if (heightOut) *heightOut = 0;
    if (coverageOut) *coverageOut = nullptr;
    if (!text || length <= 0 || size96 <= 0 || !widthOut || !heightOut || !coverageOut) return false;

    HDC dc = CreateCompatibleDC(nullptr);
    if (!dc) return false;
    bool ok = false;
    const HFONT font = util::messageFont(dpi, size96, false, true);
    const HGDIOBJ oldFont = font ? SelectObject(dc, font) : nullptr;
    SIZE extent = {};
    TEXTMETRICW metrics = {};
    GetTextExtentPoint32W(dc, text, length, &extent);
    GetTextMetricsW(dc, &metrics);
    // 和落字时一样：宽是字宽加抗锯齿的边（kAntialiasMargin = 2 像素；whiteboard.cpp 落字那条路写的是 ext.cx + 2），高是一行的高度
    const int width = extent.cx + kAntialiasMargin;
    const int height = metrics.tmHeight > 0 ? metrics.tmHeight : scaleFor(dpi, size96 + 7);
    if (oldFont) SelectObject(dc, oldFont);
    if (width > 0 && height > 0 && (long long)width * height <= 64 * 1024 * 1024) {
        BITMAPINFO info = {};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = width;
        info.bmiHeader.biHeight = -height;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        unsigned char* drawn = nullptr;
        HBITMAP bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, reinterpret_cast<void**>(&drawn), nullptr, 0);
        // 底：每个通道都和字色差得最远（COLORREF 是 0x00BBGGRR）
        const int back[3] = {(color & 0xff) < 128 ? 255 : 0, ((color >> 8) & 0xff) < 128 ? 255 : 0,
                             ((color >> 16) & 0xff) < 128 ? 255 : 0};
        const size_t pixels = (size_t)width * (size_t)height;
        unsigned char* backdrop = static_cast<unsigned char*>(util::detail::allocObject(pixels * 4));
        unsigned char* coverage = static_cast<unsigned char*>(util::detail::allocObject(pixels));
        if (bitmap && drawn && backdrop && coverage) {
            for (size_t i = 0; i < pixels; ++i) {
                backdrop[i * 4 + 0] = (unsigned char)back[0];
                backdrop[i * 4 + 1] = (unsigned char)back[1];
                backdrop[i * 4 + 2] = (unsigned char)back[2];
                backdrop[i * 4 + 3] = 0;
            }
            memcpy(drawn, backdrop, pixels * 4);
            const HGDIOBJ oldBitmap = SelectObject(dc, bitmap);
            const HGDIOBJ oldFontAgain = font ? SelectObject(dc, font) : nullptr;
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, color);
            ExtTextOutW(dc, 0, 0, 0, nullptr, text, (UINT)length, nullptr);
            GdiFlush();
            if (oldFontAgain) SelectObject(dc, oldFontAgain);
            SelectObject(dc, oldBitmap);
            coverageOf(drawn, backdrop, width * 4, width, height, color, coverage);
            *widthOut = width;
            *heightOut = height;
            *coverageOut = coverage;
            coverage = nullptr;  // 归调用方了
            ok = true;
        }
        if (coverage) util::detail::freeObject(coverage);
        if (backdrop) util::detail::freeObject(backdrop);
        if (bitmap) DeleteObject(bitmap);
    }
    DeleteDC(dc);
    return ok;
}

bool applyToStroke(Table& table, int target, int value, RECT* dirty) {
    if (dirty) *dirty = RECT{0, 0, 0, 0};
    if (target < 0 || target >= table.count() || value <= 0) return false;
    if (!table.at(target).alive || !editable(table.at(target).tool)) return false;
    if (table.at(target).tool == Tool::Text) return resizeText(table, target, value, dirty);
    if (!table.setWidth(target, value, dirty)) {
        if (dirty) *dirty = RECT{0, 0, 0, 0};
        return false;
    }
    if (dirty) unite(dirty, table.at(target).bounds);
    return true;
}

void coverageOf(const unsigned char* drawn, const unsigned char* backdrop, int stride, int width, int height,
                COLORREF color, unsigned char* out) {
    if (!drawn || !backdrop || !out || width <= 0 || height <= 0 || stride < width * 4) return;
    const int target[3] = {GetBValue(color), GetGValue(color), GetRValue(color)};
    for (int y = 0; y < height; ++y) {
        const unsigned char* dRow = drawn + (size_t)y * stride;
        const unsigned char* bRow = backdrop + (size_t)y * stride;
        unsigned char* oRow = out + (size_t)y * width;
        for (int x = 0; x < width; ++x) {
            const unsigned char* d = dRow + (size_t)x * 4;
            const unsigned char* b = bRow + (size_t)x * 4;
            int best = 0;
            int bestAbs = -1;
            for (int c = 0; c < 3; ++c) {
                const int diff = target[c] - (int)b[c];
                const int mag = diff < 0 ? -diff : diff;
                if (mag > bestAbs) {
                    bestAbs = mag;
                    best = c;
                }
            }
            if (bestAbs < 16) {
                oRow[x] = (d[0] != b[0] || d[1] != b[1] || d[2] != b[2]) ? 255 : 0;
                continue;
            }
            int den = target[best] - (int)b[best];
            int num = (int)d[best] - (int)b[best];
            if (den < 0) {
                den = -den;
                num = -num;
            }
            if (num <= 0) {
                oRow[x] = 0;
            } else if (num >= den) {
                oRow[x] = 255;
            } else {
                oRow[x] = (unsigned char)((num * 255 + den / 2) / den);
            }
        }
    }
}

void blendMask(unsigned char* bits, int stride, const unsigned char* coverage, int coverageStride, int width,
               int height, int left, int top, COLORREF color, int opacity) {
    for (int y = 0; y < height; ++y) {
        unsigned char* target = bits + (size_t)(top + y) * stride + (size_t)left * 4;
        const unsigned char* mask = coverage + (size_t)y * coverageStride;
        for (int x = 0; x < width; ++x, target += 4, ++mask) {
            const int alpha = *mask * opacity / 255;
            if (alpha == 0) continue;
            const int keep = 255 - alpha;
            // 四舍五入
            target[0] = (unsigned char)((GetBValue(color) * alpha + target[0] * keep + 127) / 255);
            target[1] = (unsigned char)((GetGValue(color) * alpha + target[1] * keep + 127) / 255);
            target[2] = (unsigned char)((GetRValue(color) * alpha + target[2] * keep + 127) / 255);
            target[3] = (unsigned char)((255 * alpha + target[3] * keep + 127) / 255);
        }
    }
}

void fillBottom(unsigned char* bits, int stride, int width, int height, const RECT& area) {
    RECT r = area;
    if (r.left < 0) r.left = 0;
    if (r.top < 0) r.top = 0;
    if (r.right > width) r.right = width;
    if (r.bottom > height) r.bottom = height;
    if (r.right <= r.left || r.bottom <= r.top) return;
    for (int y = r.top; y < r.bottom; ++y) {
        memset(bits + (size_t)y * stride + (size_t)r.left * 4, kBottom, (size_t)(r.right - r.left) * 4);
    }
}

void clampRectInto(RECT* rect, const RECT& bounds) {
    if (!rect || rect->right <= rect->left || rect->bottom <= rect->top) return;
    if (rect->right > bounds.right) OffsetRect(rect, bounds.right - rect->right, 0);
    if (rect->bottom > bounds.bottom) OffsetRect(rect, 0, bounds.bottom - rect->bottom);
    if (rect->left < bounds.left) OffsetRect(rect, bounds.left - rect->left, 0);
    if (rect->top < bounds.top) OffsetRect(rect, 0, bounds.top - rect->top);
}

COLORREF averageBlock(const unsigned char* bgrx, int stride, int width, int height, const RECT& box) {
    if (!bgrx || width <= 0 || height <= 0 || stride < width * 4) return RGB(0, 0, 0);
    RECT r = box;
    if (r.left < 0) r.left = 0;
    if (r.top < 0) r.top = 0;
    if (r.right > width) r.right = width;
    if (r.bottom > height) r.bottom = height;
    if (r.right <= r.left || r.bottom <= r.top) return RGB(0, 0, 0);
    unsigned long long sumB = 0;
    unsigned long long sumG = 0;
    unsigned long long sumR = 0;
    for (int y = r.top; y < r.bottom; ++y) {
        const unsigned char* px = bgrx + (size_t)y * stride + (size_t)r.left * 4;
        for (int x = r.left; x < r.right; ++x, px += 4) {
            sumB += px[0];
            sumG += px[1];
            sumR += px[2];
        }
    }
    const unsigned long long count =
        (unsigned long long)(r.right - r.left) * (unsigned long long)(r.bottom - r.top);
    const unsigned char b = (unsigned char)((sumB + count / 2) / count);
    const unsigned char g = (unsigned char)((sumG + count / 2) / count);
    const unsigned char red = (unsigned char)((sumR + count / 2) / count);
    return RGB(red, g, b);
}

// ---- Table ----

namespace {

// 容量翻倍的上限：超过它再乘 2 会触发有符号 int 溢出
constexpr int kMaxHalfCapacity = 0x3fffffff;

// 按两倍长算出至少能装下 wanted 个元素的新容量；参数不合法或再翻倍会溢出时返回 0
int nextCapacity(int current, int wanted) {
    if (wanted <= 0 || current < 0) return 0;
    if (wanted <= current) return current;
    int capacity = current ? current : 16;
    while (capacity < wanted) {
        if (capacity > kMaxHalfCapacity) return 0;
        capacity *= 2;
    }
    return capacity;
}

// 这一笔的点数组够不够放下一个；不够就按两倍长换一块
bool growPoints(Stroke& stroke) {
    if (stroke.pointCount < 0 || stroke.pointCapacity < 0 || stroke.pointCount >= 0x7fffffff) return false;
    if (stroke.pointCount < stroke.pointCapacity) return true;
    const int capacity = nextCapacity(stroke.pointCapacity, stroke.pointCount + 1);
    if (capacity == 0) return false;
    POINT* bigger = static_cast<POINT*>(util::detail::allocObject(sizeof(POINT) * capacity));
    if (!bigger) return false;
    if (stroke.pointCount) memcpy(bigger, stroke.points, sizeof(POINT) * stroke.pointCount);
    if (stroke.points) util::detail::freeObject(stroke.points);
    stroke.points = bigger;
    stroke.pointCapacity = capacity;
    return true;
}

// 马赛克格数组够不够放下一个；不够就按两倍长换一块
bool growCells(Stroke& stroke) {
    if (stroke.cellCount < 0 || stroke.cellCapacity < 0 || stroke.cellCount >= 0x7fffffff) return false;
    if (stroke.cellCount < stroke.cellCapacity) return true;
    const int capacity = nextCapacity(stroke.cellCapacity, stroke.cellCount + 1);
    if (capacity == 0) return false;
    MosaicCell* bigger = static_cast<MosaicCell*>(util::detail::allocObject(sizeof(MosaicCell) * capacity));
    if (!bigger) return false;
    if (stroke.cellCount) memcpy(bigger, stroke.cells, sizeof(MosaicCell) * stroke.cellCount);
    if (stroke.cells) util::detail::freeObject(stroke.cells);
    stroke.cells = bigger;
    stroke.cellCapacity = capacity;
    return true;
}

}  // namespace

Table::~Table() { wipe(); }

Table::Table(Table&& other) noexcept
    : strokes_(other.strokes_), count_(other.count_), capacity_(other.capacity_), ops_(other.ops_),
      opCount_(other.opCount_), opCapacity_(other.opCapacity_), redoCount_(other.redoCount_) {
    other.strokes_ = nullptr;
    other.count_ = 0;
    other.capacity_ = 0;
    other.ops_ = nullptr;
    other.opCount_ = 0;
    other.opCapacity_ = 0;
    other.redoCount_ = 0;
}

Table& Table::operator=(Table&& other) noexcept {
    if (this != &other) {
        wipe();
        strokes_ = other.strokes_;
        count_ = other.count_;
        capacity_ = other.capacity_;
        ops_ = other.ops_;
        opCount_ = other.opCount_;
        opCapacity_ = other.opCapacity_;
        redoCount_ = other.redoCount_;
        other.strokes_ = nullptr;
        other.count_ = 0;
        other.capacity_ = 0;
        other.ops_ = nullptr;
        other.opCount_ = 0;
        other.opCapacity_ = 0;
        other.redoCount_ = 0;
    }
    return *this;
}

bool Table::reserve(int wanted) {
    if (wanted <= 0) return false;
    if (wanted <= capacity_) return true;
    const int capacity = nextCapacity(capacity_, wanted);
    if (capacity == 0) return false;
    Stroke* bigger = static_cast<Stroke*>(util::detail::allocObject(sizeof(Stroke) * capacity));
    if (!bigger) return false;
    memset(bigger, 0, sizeof(Stroke) * capacity);
    if (count_) memcpy(bigger, strokes_, sizeof(Stroke) * count_);
    if (strokes_) util::detail::freeObject(strokes_);
    strokes_ = bigger;
    capacity_ = capacity;
    return true;
}

bool Table::reserveOps(int wanted) {
    if (wanted <= 0) return false;
    if (wanted <= opCapacity_) return true;
    const int capacity = nextCapacity(opCapacity_, wanted);
    if (capacity == 0) return false;
    Op* bigger = static_cast<Op*>(util::detail::allocObject(sizeof(Op) * capacity));
    if (!bigger) return false;
    memset(bigger, 0, sizeof(Op) * capacity);
    // 撤销掉、还能重做的那几步还各自占着一块序号数组，得连它们一起搬进新缓冲：旧数组一放，
    // push / clear 里紧跟在 reserveOps 后面的 discardUndone 就找不到可放的了（就漏了）
    const int live = opCount_ + redoCount_;
    if (live) memcpy(bigger, ops_, sizeof(Op) * live);
    if (ops_) util::detail::freeObject(ops_);
    ops_ = bigger;
    opCapacity_ = capacity;
    return true;
}

// 撤销掉、还能重做的那一段放掉：新的一步（画、擦、清空）把它作废
void Table::discardUndone() {
    for (int i = opCount_; i < opCount_ + redoCount_; ++i) {
        if (ops_[i].strokes) util::detail::freeObject(ops_[i].strokes);
    }
    redoCount_ = 0;
}

int Table::add(Tool tool, COLORREF color, int width96, UINT dpi) {
    if (count_ >= 0x7fffffff || !reserve(count_ + 1)) return -1;
    Stroke& stroke = strokes_[count_];
    stroke.tool = tool;
    stroke.color = color;
    stroke.width96 = width96;
    stroke.dpi = dpi;
    stroke.alive = true;  // 其余的字段是零（memset 过）
    return count_++;
}

int Table::addText(COLORREF color, int size96, UINT dpi, RECT bounds, const wchar_t* text,
                   const unsigned char* coverage) {
    if (isEmpty(bounds) || !text || !text[0] || !coverage) return -1;
    if (count_ >= kMaxHalfCapacity || !reserve(count_ + 1)) return -1;
    const size_t len = wcslen(text);
    const size_t w = (size_t)((long long)bounds.right - bounds.left);
    const size_t h = (size_t)((long long)bounds.bottom - bounds.top);
    if (len >= (size_t)-1 / sizeof(wchar_t) || w > (size_t)-1 / h) return -1;
    const size_t pixels = w * h;
    wchar_t* textCopy = static_cast<wchar_t*>(util::detail::allocObject((len + 1) * sizeof(wchar_t)));
    unsigned char* covCopy = static_cast<unsigned char*>(util::detail::allocObject(pixels));
    if (!textCopy || !covCopy) {
        if (textCopy) util::detail::freeObject(textCopy);
        if (covCopy) util::detail::freeObject(covCopy);
        return -1;
    }
    memcpy(textCopy, text, (len + 1) * sizeof(wchar_t));
    memcpy(covCopy, coverage, pixels);
    Stroke& stroke = strokes_[count_];
    memset(&stroke, 0, sizeof(stroke));
    stroke.tool = Tool::Text;
    stroke.color = color;
    stroke.width96 = size96;
    stroke.dpi = dpi;
    stroke.text = textCopy;
    stroke.textBounds = bounds;
    stroke.bounds = bounds;
    stroke.coverage = covCopy;
    stroke.alive = true;
    return count_++;
}

int Table::addMosaic(int width96, UINT dpi, int blockPx) {
    const int index = add(Tool::Mosaic, 0, width96, dpi);
    if (index < 0) return -1;
    strokes_[index].mosaicBlock = blockPx > 0 ? blockPx : 1;
    return index;
}

bool Table::appendMosaicCell(int index, MosaicCell cell) {
    if (index < 0 || index >= count_) return false;
    Stroke& stroke = strokes_[index];
    if (stroke.tool != Tool::Mosaic) return false;
    // 慢速移动时，重叠的块大多是刚加进去的。
    for (int i = stroke.cellCount - 1; i >= 0; --i) {
        if (stroke.cells[i].gx == cell.gx && stroke.cells[i].gy == cell.gy) return true;
    }
    if (!growCells(stroke)) return false;
    stroke.cells[stroke.cellCount++] = cell;
    const int block = stroke.mosaicBlock > 0 ? stroke.mosaicBlock : 1;
    unite(&stroke.bounds,
          RECT{cell.gx * block, cell.gy * block, (cell.gx + 1) * block, (cell.gy + 1) * block});
    return true;
}

void Table::paintMosaic(int index, POINT from, POINT to, const unsigned char* pixels, const RECT& image,
                        const RECT& clip, RECT* dirty) {
    if (index < 0 || index >= count_ || !pixels) return;
    Stroke& stroke = strokes_[index];
    const int block = stroke.mosaicBlock;
    RECT area = {};
    if (stroke.tool != Tool::Mosaic || block <= 0 || !IntersectRect(&area, &image, &clip)) return;
    const int width = image.right - image.left, height = image.bottom - image.top;
    const int radius = widthOf(stroke) / 2;
    const auto grid = [block](int v) { return v / block - (v % block < 0 ? 1 : 0); };

    // 一步最多半格，总是采到终点。鼠标慢慢挪一像素和只点一下也各采一次。
    const int length = higher(apart(to.x, from.x), apart(to.y, from.y));
    const int step = higher(1, block / 2);
    const int count = higher(1, (length + step - 1) / step);
    for (int i = 1; i <= count; ++i) {
        const int x = from.x + MulDiv(to.x - from.x, i, count);
        const int y = from.y + MulDiv(to.y - from.y, i, count);
        const int centerX = grid(x), centerY = grid(y);
        const int lastX = grid(x + radius), lastY = grid(y + radius);
        for (int gy = grid(y - radius); gy <= lastY; ++gy) {
            for (int gx = grid(x - radius); gx <= lastX; ++gx) {
                const int dx = gx * block + block / 2 - x;
                const int dy = gy * block + block / 2 - y;
                if ((gx != centerX || gy != centerY) && dx * dx + dy * dy > radius * radius) continue;
                const RECT cell = {gx * block, gy * block, (gx + 1) * block, (gy + 1) * block};
                RECT sample = {};
                if (!IntersectRect(&sample, &cell, &area)) continue;
                const int before = stroke.cellCount;
                if (!appendMosaicCell(index, MosaicCell{gx, gy, 0}) || stroke.cellCount == before) continue;
                if (dirty) unite(dirty, sample);
                OffsetRect(&sample, -image.left, -image.top);
                stroke.cells[before].color = averageBlock(pixels, width * 4, width, height, sample);
            }
        }
    }
}

bool Table::appendPoint(int index, POINT point) {
    if (index < 0 || index >= count_) return false;
    Stroke& stroke = strokes_[index];
    if (!growPoints(stroke)) return false;
    stroke.points[stroke.pointCount++] = point;
    strokeBounds(stroke, &stroke.bounds);
    return true;
}

bool Table::moveLastPoint(int index, POINT point) {
    if (index < 0 || index >= count_) return false;
    Stroke& stroke = strokes_[index];
    if (stroke.pointCount <= 0) return false;
    if (stroke.pointCount == 1) return appendPoint(index, point);
    stroke.points[stroke.pointCount - 1] = point;
    strokeBounds(stroke, &stroke.bounds);
    return true;
}

void Table::discard(int index) {
    if (index < 0 || index >= count_) return;
    strokes_[index].alive = false;
}

void Table::setAlive(int index, bool alive) {
    if (index < 0 || index >= count_) return;
    strokes_[index].alive = alive;
}

void Table::push(Op::Kind kind, const int* indices, int count) {
    if (count <= 0 || !indices) return;
    // 留位要连撤销掉的那一段一起算；留到位了才作废它（留不到位时重做的那段还在）
    if (opCount_ >= 0x7fffffff - redoCount_ || !reserveOps(opCount_ + redoCount_ + 1)) return;  // 内存不够：这一步进不了撤销栈，画面上其余的照旧
    discardUndone();
    int* copy = static_cast<int*>(util::detail::allocObject(sizeof(int) * count));
    if (!copy) return;
    memcpy(copy, indices, sizeof(int) * count);
    ops_[opCount_] = Op{kind, copy, count};
    ++opCount_;
}

void Table::pushAdd(int index) {
    if (index < 0 || index >= count_) return;
    push(Op::Add, &index, 1);
}

void Table::pushRemove(const int* indices, int count) {
    if (count <= 0 || !indices) return;
    push(Op::Remove, indices, count);
}

bool Table::clear(RECT* dirty) {
    RECT total = {0, 0, 0, 0};
    int alive = 0;
    for (int i = 0; i < count_; ++i) {
        if (strokes_[i].alive) ++alive;
    }
    if (dirty) *dirty = total;
    if (alive == 0) return false;
    if (opCount_ >= 0x7fffffff - redoCount_ || !reserveOps(opCount_ + redoCount_ + 1)) return false;
    discardUndone();  // 清空算新的一步：撤销掉的作废
    int* indices = static_cast<int*>(util::detail::allocObject(sizeof(int) * alive));
    if (!indices) return false;
    int found = 0;
    for (int i = 0; i < count_; ++i) {
        if (!strokes_[i].alive) continue;
        indices[found++] = i;
        unite(&total, strokes_[i].bounds);
        strokes_[i].alive = false;
    }
    ops_[opCount_] = Op{Op::Clear, indices, alive};
    ++opCount_;
    if (dirty) *dirty = total;
    return true;
}

bool Table::undo(RECT* dirty) {
    if (opCount_ == 0) return false;
    // 弹出来的那一步不放掉：它挪进「撤销掉的」那一段（opCount_ .. opCount_ + redoCount_)，重做还要拿它回来
    const Op op = ops_[opCount_ - 1];
    RECT total = {0, 0, 0, 0};
    for (int i = 0; i < op.count; ++i) {
        const int index = op.strokes[i];
        if (index < 0 || index >= count_) continue;
        Stroke& stroke = strokes_[index];
        // 撤销「画了一笔」是拿掉它；撤销「擦掉」「清空」是放回来
        stroke.alive = op.kind != Op::Add;
        unite(&total, stroke.bounds);
    }
    --opCount_;
    ++redoCount_;
    if (dirty) *dirty = total;
    return true;
}

bool Table::redo(RECT* dirty) {
    if (redoCount_ == 0) return false;
    // 把撤销掉的第一步照原样再做一遍（Add 的笔画改成在，Remove / Clear 的改成不在），
    // 先后和撤销的次序正好相反
    const Op op = ops_[opCount_];
    RECT total = {0, 0, 0, 0};
    for (int i = 0; i < op.count; ++i) {
        const int index = op.strokes[i];
        if (index < 0 || index >= count_) continue;
        Stroke& stroke = strokes_[index];
        stroke.alive = op.kind == Op::Add;
        unite(&total, stroke.bounds);
    }
    ++opCount_;
    --redoCount_;
    if (dirty) *dirty = total;
    return true;
}

int Table::lastOnCanvas() const {
    // 从撤销栈顶往下找第一个「画了一笔」，它那一笔还活着就是它（被后面的擦掉 / 清空杀了的跳过）。
    // 手抖作废的那一笔没进过栈，自然不算
    for (int i = opCount_ - 1; i >= 0; --i) {
        if (ops_[i].kind != Op::Add) continue;
        const int index = ops_[i].count > 0 ? ops_[i].strokes[0] : -1;
        if (index < 0 || index >= count_ || !strokes_[index].alive) continue;
        return index;
    }
    return -1;
}

bool Table::setColor(int index, COLORREF color) {
    if (index < 0 || index >= count_) return false;
    Stroke& stroke = strokes_[index];
    if (!stroke.alive || !editable(stroke.tool) || stroke.color == color) return false;
    stroke.color = color;
    return true;
}

bool Table::moveStroke(int index, const RECT& start, POINT delta, const RECT& area, RECT* dirty) {
    if (index < 0 || index >= count_ || isEmpty(area)) return false;
    Stroke& stroke = strokes_[index];
    if (!stroke.alive || !editable(stroke.tool) || isEmpty(stroke.bounds)) return false;
    const int movedX = stroke.bounds.left - start.left;
    const int movedY = stroke.bounds.top - start.top;
    RECT extent = start;
    if (stroke.tool == Tool::Arrow && stroke.pointCount >= 2) {
        // 重画用的 bounds 在箭尖四周都留了整个箭头的长度。限位只需包住线尾和实际三角形。
        POINT tri[3] = {};
        if (arrowHead(stroke.points[0], stroke.points[stroke.pointCount - 1], widthOf(stroke), stroke.dpi, tri)) {
            RECT head = {};
            polylineBounds(tri, 3, kAntialiasMargin, &head);
            polylineBounds(stroke.points, 1, reachOf(stroke), &extent);
            unite(&extent, head);
            OffsetRect(&extent, -movedX, -movedY);
        }
    }
    const int dx = dragOffset(delta.x, area.left - extent.left, area.right - extent.right) - movedX;
    const int dy = dragOffset(delta.y, area.top - extent.top, area.bottom - extent.bottom) - movedY;
    if (!dx && !dy) return false;
    if (dirty) *dirty = stroke.bounds;
    for (int i = 0; i < stroke.pointCount; ++i) {
        stroke.points[i].x += dx;
        stroke.points[i].y += dy;
    }
    if (stroke.tool == Tool::Text) OffsetRect(&stroke.textBounds, dx, dy);
    OffsetRect(&stroke.bounds, dx, dy);
    if (dirty) unite(dirty, stroke.bounds);
    return true;
}

bool Table::moveEndpoint(int index, DragPart part, POINT point, RECT* dirty) {
    if (index < 0 || index >= count_ || (part != DragPart::Start && part != DragPart::End)) return false;
    Stroke& stroke = strokes_[index];
    if (!stroke.alive || stroke.pointCount != 2 || (stroke.tool != Tool::Line && stroke.tool != Tool::Arrow))
        return false;
    if ((point.x == stroke.points[0].x && point.y == stroke.points[0].y)
        || (point.x == stroke.points[1].x && point.y == stroke.points[1].y)) return false;
    if (dirty) *dirty = stroke.bounds;
    stroke.points[part == DragPart::Start ? 0 : 1] = point;
    strokeBounds(stroke, &stroke.bounds);
    if (dirty) unite(dirty, stroke.bounds);
    return true;
}

bool Table::setWidth(int index, int width96, RECT* oldBounds) {
    if (index < 0 || index >= count_) return false;
    Stroke& stroke = strokes_[index];
    if (!stroke.alive || width96 <= 0 || stroke.tool == Tool::Text || !editable(stroke.tool)) return false;
    if (oldBounds) *oldBounds = stroke.bounds;
    stroke.width96 = width96;
    strokeBounds(stroke, &stroke.bounds);
    return true;
}

bool Table::setTextSize(int index, int size96, RECT bounds, const unsigned char* coverage) {
    if (index < 0 || index >= count_ || size96 <= 0 || isEmpty(bounds) || !coverage) return false;
    Stroke& stroke = strokes_[index];
    if (!stroke.alive || stroke.tool != Tool::Text) return false;
    const size_t width = (size_t)((long long)bounds.right - bounds.left);
    const size_t height = (size_t)((long long)bounds.bottom - bounds.top);
    if (height != 0 && width > (size_t)-1 / height) return false;
    unsigned char* copy = static_cast<unsigned char*>(util::detail::allocObject(width * height));
    if (!copy) return false;
    memcpy(copy, coverage, width * height);
    if (stroke.coverage) util::detail::freeObject(stroke.coverage);
    stroke.coverage = copy;
    stroke.width96 = size96;
    stroke.textBounds = bounds;
    stroke.bounds = bounds;
    return true;
}

bool Table::hasAlive() const {
    for (int i = 0; i < count_; ++i) {
        if (strokes_[i].alive) return true;
    }
    return false;
}

void Table::wipe() {
    for (int i = 0; i < count_; ++i) {
        if (strokes_[i].points) util::detail::freeObject(strokes_[i].points);
        if (strokes_[i].text) util::detail::freeObject(strokes_[i].text);
        if (strokes_[i].coverage) util::detail::freeObject(strokes_[i].coverage);
        if (strokes_[i].cells) util::detail::freeObject(strokes_[i].cells);
    }
    if (strokes_) util::detail::freeObject(strokes_);
    for (int i = 0; i < opCount_ + redoCount_; ++i) {  // 撤销掉的那一段也是活的
        if (ops_[i].strokes) util::detail::freeObject(ops_[i].strokes);
    }
    if (ops_) util::detail::freeObject(ops_);
    strokes_ = nullptr;
    count_ = 0;
    capacity_ = 0;
    ops_ = nullptr;
    opCount_ = 0;
    redoCount_ = 0;
    opCapacity_ = 0;
}

}  // namespace board
