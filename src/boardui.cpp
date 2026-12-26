#include "boardui.h"

#include <stdio.h>

#include "theme.h"
#include "util.h"

namespace boardui {

void drawWidth(theme::Canvas* canvas, HDC dc, const RECT& box, UINT dpi, board::WidthKind kind, int value,
               COLORREF ink) {
    const auto scale = [dpi](int n) { return board::scaleFor(dpi, n); };
    const auto& palette = theme::colors();
    int count = 0;
    const int* steps = board::stepsOf(kind, &count);
    int index = 0;
    while (index + 1 < count && steps[index] < value) ++index;
    // 在按钮高度内给每一档留出差别，实际笔径由数字和画布上的光标呈现。
    const int diameter = scale(4) + MulDiv(index, scale(16), count - 1);
    const int x = box.left + scale(18), y = (box.top + box.bottom) / 2;
    const RECT dot = {x - diameter / 2, y - diameter / 2, x - diameter / 2 + diameter, y - diameter / 2 + diameter};
    RECT label = {box.left + scale(32), box.top, box.right - scale(24), box.bottom};
    const int arrow = box.right - scale(14);
    const POINT v[] = {{arrow - scale(4), y - scale(2)}, {arrow, y + scale(2)}, {arrow + scale(4), y - scale(2)}};
    wchar_t text[12] = {};
    _snwprintf_s(text, 12, _TRUNCATE, L"%d", value);
    if (canvas) {
        canvas->strokeRound(box, scale(6), scale(1), palette.fieldLine);
        canvas->fillEllipse(dot, ink);
        canvas->text(text, -1, label, theme::Font::LargeBold, ink, theme::Align::Center);
        canvas->strokePath(v, 3, scale(2), palette.ink2, 255);
        return;
    }
    const int saved = SaveDC(dc);
    if (!saved) return;
    FrameRect(dc, &box, theme::solidBrush(palette.fieldLine));
    SelectObject(dc, GetStockObject(NULL_PEN));
    SelectObject(dc, theme::solidBrush(ink));
    Ellipse(dc, dot.left, dot.top, dot.right + 1, dot.bottom + 1);
    SelectObject(dc, util::messageFont(dpi, 14, true));
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, ink);
    DrawTextW(dc, text, -1, &label, DT_CENTER | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
    HPEN pen = CreatePen(PS_SOLID, scale(2), palette.ink2);
    if (pen) {
        SelectObject(dc, pen);
        Polyline(dc, v, 3);
    }
    RestoreDC(dc, saved);
    if (pen) DeleteObject(pen);
}

int chooseWidth(HWND bar, const RECT& box, board::WidthKind kind, int value) {
    HMENU menu = CreatePopupMenu();
    if (!menu) return 0;
    int count = 0;
    const int* steps = board::stepsOf(kind, &count);
    for (int i = 0; i < count; ++i) {
        wchar_t text[64] = {};
        board::describeWidth(kind, steps[i], text, 64);
        AppendMenuW(menu, MF_STRING | (steps[i] == value ? MF_CHECKED : 0), steps[i], text);
    }
    TPMPARAMS pos = {};
    pos.cbSize = sizeof(pos);
    pos.rcExclude = box;
    MapWindowPoints(bar, nullptr, (POINT*)&pos.rcExclude, 2);
    const int result = TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_VERTICAL, pos.rcExclude.left,
                                        pos.rcExclude.bottom, bar, &pos);
    DestroyMenu(menu);
    return result;
}

namespace {

constexpr int kEraserSize = 24;

// 在 24 × 24 的网格上沿两条对角线取坐标。白色擦头朝左下，右上是粉色套子，右下侧留一条阴影。
DWORD eraserPixel(int x, int y, int size) {
    const int along = MulDiv(x - y, kEraserSize, size);
    const int across = MulDiv(x + y + 1 - size, kEraserSize, size);
    const int a = along < 0 ? -along : along;
    const int b = across < 0 ? -across : across;
    if (a > 15 || b > 9 || a + b > 22) return 0;
    if (a > 14 || b > 8) return 0xffffffff;
    if (a >= 13 || b >= 7 || a + b > 18 || along == 0 || along == -1) return 0xff172233;
    if (along < 0) return across >= 4 ? 0xffb1c2d9 : 0xfff6f8fb;
    return across >= 4 ? 0xffda556a : 0xffff93a1;
}

HCURSOR makeToolCursor(board::Tool tool, int size, COLORREF color) {
    BITMAPINFO info = {};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = size;
    info.bmiHeader.biHeight = -size;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    DWORD* bits = nullptr;
    HBITMAP image = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, reinterpret_cast<void**>(&bits), nullptr, 0);
    HCURSOR cursor = nullptr;
    if (image && bits) {
        ICONINFO icon = {};
        if (tool == board::Tool::Eraser) {
            icon.xHotspot = MulDiv(5, size, kEraserSize);
            icon.yHotspot = size - 1 - icon.xHotspot;
            for (int y = 0; y < size; ++y)
                for (int x = 0; x < size; ++x) bits[y * size + x] = eraserPixel(x, y, size);
        } else {
            icon.xHotspot = icon.yHotspot = size / 2;
            // 马赛克用深色描边。荧光笔整圆用笔迹的原色和透明度，系统绘制光标时会混色。
            const int rim = size >= 32 ? 2 : 1;
            const int inner = size - 2 * rim;
            DWORD fill = 0xfff6f8fb;
            if (tool == board::Tool::Highlighter) {
                fill = (DWORD(board::kHighlighterAlpha) << 24) |
                       RGB(GetBValue(color), GetGValue(color), GetRValue(color));
            }
            for (int y = 0; y < size; ++y) {
                for (int x = 0; x < size; ++x) {
                    const int dx = 2 * x + 1 - size, dy = 2 * y + 1 - size;
                    const int r2 = dx * dx + dy * dy;
                    const bool border = tool == board::Tool::Mosaic && r2 >= inner * inner;
                    bits[y * size + x] = r2 > size * size ? 0 : border ? 0xff172233 : fill;
                }
            }
        }
        icon.hbmColor = image;
        icon.hbmMask = CreateBitmap(size, size, 1, 1, nullptr);
        if (icon.hbmMask) {
            cursor = CreateIconIndirect(&icon);
            DeleteObject(icon.hbmMask);
        }
    }
    if (image) DeleteObject(image);
    return cursor;
}

}  // namespace

void ToolCursor::reset() {
    if (handle) {
        if (GetCursor() == handle) SetCursor(LoadCursorW(nullptr, IDC_ARROW));
        DestroyIcon(handle);
        handle = nullptr;
    }
}

void ToolCursor::show(board::Tool selected, UINT dpi, const board::Widths& widths, COLORREF ink,
                      int viewWidth, int imageWidth) {
    int pixels = 0;
    if (selected == board::Tool::Eraser) {
        pixels = board::scaleFor(dpi, kEraserSize);
    } else if (selected == board::Tool::Mosaic || selected == board::Tool::Highlighter) {
        // 贴图按原图像素保存笔径，显示时还要乘实际缩放比例，缩小后最少保留一个像素。
        const auto kind = selected == board::Tool::Mosaic ? board::WidthKind::Mosaic : board::WidthKind::Highlighter;
        pixels = MulDiv(board::scaleFor(dpi, widths.value[(int)kind]), viewWidth, imageWidth);
        if (pixels < 1) pixels = 1;
    } else {
        SetCursor(LoadCursorW(nullptr, selected == board::Tool::Text ? IDC_IBEAM : IDC_CROSS));
        return;
    }
    if (selected != board::Tool::Highlighter) ink = 0;
    if (!handle || selected != tool || pixels != size || ink != color) {
        reset();
        tool = selected;
        size = pixels;
        color = ink;
        handle = makeToolCursor(tool, size, color);
    }
    SetCursor(handle ? handle : LoadCursorW(nullptr, IDC_CROSS));
}

// 滚轮不一定跟着鼠标移动消息。只更新正指着的画布，别盖住工具条和其他程序的光标。
void refreshCursor(HWND canvas) {
    POINT p = {};
    if (canvas && GetCursorPos(&p) && WindowFromPoint(p) == canvas)
        SendMessageW(canvas, WM_SETCURSOR, (WPARAM)canvas, MAKELPARAM(HTCLIENT, WM_MOUSEMOVE));
}

}  // namespace boardui
