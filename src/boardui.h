#pragma once

#include "board.h"

namespace theme {
class Canvas;
}

namespace boardui {

// 工具条的第二行，左边是当前档位的示意圆点，右边是实际数值和下拉箭头。
constexpr int kPickerWidth = 92;
void drawWidth(theme::Canvas* canvas, HDC dc, const RECT& box, UINT dpi, board::WidthKind kind, int value,
               COLORREF ink);
int chooseWidth(HWND bar, const RECT& box, board::WidthKind kind, int value);

// 每个画布只缓存一枚自建光标。相同直径的荧光笔和马赛克画法不同，荧光笔还要跟着色块换色。
struct ToolCursor {
    HCURSOR handle = nullptr;
    board::Tool tool = board::Tool::Freehand;
    int size = 0;
    COLORREF color = 0;
    void show(board::Tool selected, UINT dpi, const board::Widths& widths, COLORREF ink,
              int viewWidth = 1, int imageWidth = 1);
    void reset();
};
void refreshCursor(HWND canvas);

}  // namespace boardui
