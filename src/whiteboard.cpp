// 白板的画布。
// 一张盖住整个虚拟桌面的分层窗口：位图是预乘的 32 位 DIB，底是预乘的白（不透明度 1 / 255，屏幕上看着是透明的、
// 抓屏里也是）。每一笔都记在笔画表里，改哪一块就把那一块按表重画（repaint），再用 UpdateLayeredWindowIndirect
// 只提交那一块。平时带 WS_EX_TRANSPARENT 点穿，按住修饰键时去掉它、接鼠标。
// 坐标：笔画表里是屏幕坐标（主屏左上角是 (0, 0)）；窗口的客户区坐标 = 屏幕坐标 − (left, top)。
#include "whiteboard.h"

#include <windowsx.h>
#include <commctrl.h>
#include <shellscalingapi.h>

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "app.h"
#include "board.h"
#include "boardui.h"
#include "capture.h"
#include "i18n.h"
#include "theme.h"
#include "util.h"

namespace whiteboard {

namespace {

constexpr wchar_t kCanvasClass[] = L"xrec_Board";
constexpr wchar_t kBarClass[] = L"xrec_BoardBar";
constexpr wchar_t kTextClass[] = L"xrec_BoardText";
constexpr UINT kTimerRepaint = 1;  // 重画的节拍：把 12 毫秒里欠下的重画合成一次
constexpr UINT kTimerPoll = 2;     // 看修饰键的节拍
constexpr UINT kRepaintMs = 12;
constexpr UINT kPollMs = 10;
constexpr UINT_PTR kTimerFeedback = 1;  // 工具条上「已复制 / 已保存」反馈自动恢复
constexpr UINT kFeedbackMs = 2000;
constexpr int kToolCount = 9;
constexpr int kUndoBtn = 9;
constexpr int kRedoBtn = 10;
constexpr int kClearBtn = 11;
constexpr int kCopyBtn = 12;
constexpr int kSaveBtn = 13;
constexpr int kCloseBtn = 14;
constexpr int kColorFirst = 15;
constexpr int kWidthBtn = 20;
constexpr int kBarButtonCount = kWidthBtn + 1;
constexpr int kShadowReach = 10;
constexpr int kShadowBelow = 13;
constexpr int kMaxErased = 128;    // 橡皮一次拖动最多记这么多笔（再多的照删，只是撤销时找不回来）
constexpr int kMaxTextChars = 200;
constexpr int kTextMinWidth96 = 240;
constexpr int kTextRightPad96 = 8;
// 内部消息：避免在 EDIT 自己的 WM_KEYDOWN / WM_KILLFOCUS 回调栈内同步销毁自己
constexpr UINT kMsgTextCommit = WM_APP + 1;  // wParam != 0 恢复原前台窗口；0 表示失焦触发不抢回焦点
constexpr UINT kMsgTextCancel = WM_APP + 2;  // wParam != 0 恢复原前台窗口
constexpr int kColorCount = (int)(sizeof(board::kColors) / sizeof(board::kColors[0]));

// 工具条第一行前 9 个按钮对应的工具：下标 7 为马赛克、下标 8 为橡皮
constexpr board::Tool kBarTools[kToolCount] = {
    board::Tool::Freehand,    board::Tool::Line, board::Tool::Arrow,  board::Tool::Rect,
    board::Tool::Ellipse,     board::Tool::Highlighter, board::Tool::Text, board::Tool::Mosaic,
    board::Tool::Eraser,
};

int barIndexForTool(board::Tool tool) {
    for (int i = 0; i < kToolCount; ++i) {
        if (kBarTools[i] == tool) return i;
    }
    return -1;
}

// 21 个按钮的悬停提示词条：0..8 工具、9..14 操作、15..19 颜色、20 粗细（词条在 i18n 词表里，跟随语言）
constexpr i18n::Id kButtonTipIds[kBarButtonCount] = {
    i18n::Id::ToolFreehand, i18n::Id::ToolLine,       i18n::Id::ToolArrow,  i18n::Id::ToolRect,
    i18n::Id::ToolEllipse,  i18n::Id::ToolHighlighter, i18n::Id::ToolText,  i18n::Id::ToolMosaic,
    i18n::Id::ToolEraser,
    i18n::Id::ToolUndo,     i18n::Id::ToolRedo,        i18n::Id::ToolClear,  i18n::Id::ToolCopyImage,
    i18n::Id::ToolSavePng,  i18n::Id::ToolCloseBoard,
    i18n::Id::ColorRed,     i18n::Id::ColorOrange,     i18n::Id::ColorGreen, i18n::Id::ColorBlue,
    i18n::Id::ColorPurple,
    i18n::Id::WidthPicker,
};

detail::ModifierReader g_modifier = nullptr;  // 空：按 g.modifier 问 GetAsyncKeyState
bool (*g_constraint)() = nullptr;  // 空：按画图按键问（见 constraintHeld）
bool g_render = true;                 // 测试用：假就只走 GDI 的兜底画法
RECT g_area = {0, 0, 0, 0};           // 限定的一块（屏幕坐标的 left / top / right / bottom）；空的是整个虚拟桌面
bool g_recordingExcluded = false;  // 是否处于录制抓帧态（跨开合保留）
bool g_snapshotExcluded = false;   // 是否处于白板复制/保存截图瞬态
ScreenCapture g_mosaicCapture;     // 马赛克拖动期间临时持有的屏幕抓帧

struct Board {
    HWND owner = nullptr;            // begin 时记下，建文字框与工具条作 owner
    HWND window = nullptr;
    HWND bar = nullptr;
    HWND tooltip = nullptr;
    bool barLayered = false;         // 工具条是不是逐像素 alpha 的分层窗口
    bool barHiddenForCapture = false; // 老系统排除失败时临时隐藏工具条
    RECT barCard = {0, 0, 0, 0};     // 卡片区域（工具条客户区坐标）
    RECT barDivider = {0, 0, 0, 0};  // 第一行工具与操作之间的竖线
    RECT barDivider2 = {0, 0, 0, 0};  // 第一行「撤销 重做 清空」和后面的操作按钮之间的第二道竖线
    RECT barHint = {0, 0, 0, 0};     // 第二行右下角提示文字区域
    RECT barButtons[kBarButtonCount] = {};
    int barHover = -1;
    int barPressed = -1;
    bool barTracking = false;
    int copyFeedback = 0;            // 0 正常、1 已复制、2 复制失败
    int saveFeedback = 0;            // 0 正常、1 已保存、2 保存失败
    HDC dc = nullptr;                // 画布的内存 DC，位图选在里面
    HBITMAP bitmap = nullptr;
    HGDIOBJ oldBitmap = nullptr;
    unsigned char* bits = nullptr;   // 预乘的 BGRX，自上而下，每行 width × 4 字节
    int left = 0;                    // 画布左上角的屏幕坐标（虚拟桌面的左上角）
    int top = 0;
    int width = 0;
    int height = 0;
    board::Table table;              // 画过的笔画，连正在画的那一笔
    RECT owed = {0, 0, 0, 0};        // 欠着的重画范围（屏幕坐标）；空矩形是不欠
    bool repaintScheduled = false;   // 重画的定时器排上了
    bool passThrough = true;         // 现在点不点穿（真：带着 WS_EX_TRANSPARENT）
    int current = -1;                // 正在画的那一笔在表里的序号；没在画是 -1
    bool erasing = false;            // 鼠标按着、工具是橡皮
    POINT last = {0, 0};             // 上一次的鼠标位置（屏幕坐标）
    int erased[kMaxErased] = {};     // 这一次拖动擦掉的笔画
    int eraseCount = 0;
    board::Tool tool = board::Tool::Freehand;
    int colorIndex = 0;
    board::Widths widths;            // 四类各记各的粗细（滚轮设计文档 4.2）
    boardui::ToolCursor toolCursor;
    int widthCarry = 0;              // 调粗细的滚轮没攒够一格（120）的余数
    int widthFeedbackValue = 0;      // 工具条右下角正显示着的粗细数值（0：没在显示）
    board::WidthKind widthFeedbackKind = board::WidthKind::Line;
    int modifier = 0;                // 0 = Ctrl，1 = Shift，2 = Alt
    COLORREF color = board::kColors[0];
    // 原地文字框（设计文档 6.4、7.5）
    HWND textWindow = nullptr;
    HWND textEdit = nullptr;
    HWND prevForeground = nullptr;
    RECT textRect = {0, 0, 0, 0};    // 屏幕坐标
    UINT textDpi = 96;
    int textSize96 = 24;
    COLORREF textColor = 0;
    HBITMAP textBackdropBitmap = nullptr;
    unsigned char* textBackdropBits = nullptr;
    HBRUSH textBackdropBrush = nullptr;
    bool closingText = false;        // 防止销毁过程中重入提交 / 取消
    // 马赛克拖动采样状态（仅按下到松开期间有效）
    RECT mosaicMonitor = {0, 0, 0, 0};
    const unsigned char* mosaicBits = nullptr;
    // GDI 兜底用的蒙版（按需建大；只在兜底那条路上用）
    HDC maskDc = nullptr;
    HBITMAP maskBitmap = nullptr;
    HGDIOBJ maskOld = nullptr;
    unsigned char* maskBits = nullptr;
    int maskWidth = 0;
    int maskHeight = 0;
};

Board g;

void refreshBar();
void placeWindows();
void runOwedRepaint();

void releaseTextResources() {
    if (g.textBackdropBrush) {
        DeleteObject(g.textBackdropBrush);
        g.textBackdropBrush = nullptr;
    }
    if (g.textBackdropBitmap) {
        DeleteObject(g.textBackdropBitmap);
        g.textBackdropBitmap = nullptr;
    }
    g.textBackdropBits = nullptr;
}

bool empty(const RECT& rect) { return rect.right <= rect.left || rect.bottom <= rect.top; }

// 现在画布该盖的那一块（屏幕坐标）：测试限定过就是限定的那一块，不然是整个虚拟桌面
RECT desktopRect() {
    if (!empty(g_area)) return g_area;
    const int left = GetSystemMetrics(SM_XVIRTUALSCREEN);
    const int top = GetSystemMetrics(SM_YVIRTUALSCREEN);
    return RECT{left, top, left + GetSystemMetrics(SM_CXVIRTUALSCREEN), top + GetSystemMetrics(SM_CYVIRTUALSCREEN)};
}

bool validTool(board::Tool tool) {
    const int value = static_cast<int>(tool);
    return value >= static_cast<int>(board::Tool::Freehand) && value <= static_cast<int>(board::Tool::Mosaic);
}

int clampRange(int value, int low, int high) {
    if (value < low) return low;
    if (value > high) return high;
    return value;
}

// 工具条上的粗细按钮、落笔时用的是哪一类的值：选着橡皮（它没有粗细）时按线的算
board::WidthKind barWidthKind() {
    board::WidthKind kind = board::WidthKind::Line;
    board::kindOf(g.tool, &kind);
    return kind;
}

void unite(RECT* total, const RECT& rect) {
    if (empty(rect)) return;
    if (empty(*total)) {
        *total = rect;
        return;
    }
    if (rect.left < total->left) total->left = rect.left;
    if (rect.top < total->top) total->top = rect.top;
    if (rect.right > total->right) total->right = rect.right;
    if (rect.bottom > total->bottom) total->bottom = rect.bottom;
}

// 「修饰键按着吗」只从这里读（设计文档 5.4）。GetAsyncKeyState 左右两个键都算
bool modifierHeld() {
    if (g_modifier) return g_modifier();
    const int vk = g.modifier == 1 ? VK_SHIFT : (g.modifier == 2 ? VK_MENU : VK_CONTROL);
    return (GetAsyncKeyState(vk) & 0x8000) != 0;
}

// 「约束键按着吗」只从这里读：画图按键是 Shift 时约束键是 Ctrl，其余是 Shift。
// 和 modifierHeld 一样，测试能换成自己的读法
bool constraintHeld() {
    if (g_constraint) return g_constraint();
    return (GetAsyncKeyState(detail::constraintKey(g.modifier)) & 0x8000) != 0;
}

// 鼠标所在的显示器按每像素 DPI 给的是多少。问不到按 96
UINT dpiAt(POINT screen) {
    UINT x = 96, y = 96;
    if (FAILED(GetDpiForMonitor(MonitorFromPoint(screen, MONITOR_DEFAULTTONEAREST), MDT_EFFECTIVE_DPI, &x, &y))) {
        return 96;
    }
    return x;
}

POINT screenPoint(LPARAM position) {
    // 客户区坐标换成屏幕坐标
    return POINT{GET_X_LPARAM(position) + g.left, GET_Y_LPARAM(position) + g.top};
}

// ---- 提交 ----

// 只把 area 这一块（屏幕坐标）贴到屏幕上（设计文档 7.1）。目标点传空（窗口不动），大小给整张的：
// 大小传空的话它什么都不提交、却返回成功；照 UpdateLayeredWindow 给局部的目标点和大小，窗口会被挪走、
// 缩成那么大（设计文档 3.2 量到的）。结构体叫 UPDATELAYEREDWINDOWINFO；画布的内存 DC 是源，给 hdcSrc
void upload(const RECT& area) {
    RECT local = {area.left - g.left, area.top - g.top, area.right - g.left, area.bottom - g.top};
    POINT source = {0, 0};
    SIZE size = {g.width, g.height};
    BLENDFUNCTION blend = {};
    blend.BlendOp = AC_SRC_OVER;
    blend.SourceConstantAlpha = 255;
    blend.AlphaFormat = AC_SRC_ALPHA;
    UPDATELAYEREDWINDOWINFO info = {};
    info.cbSize = sizeof(info);
    info.hdcSrc = g.dc;
    info.pptSrc = &source;
    info.psize = &size;
    info.pblend = &blend;
    info.prcDirty = &local;   // 相对窗口左上角
    info.dwFlags = ULW_ALPHA;
    UpdateLayeredWindowIndirect(g.window, &info);
}

bool isFreehand(board::Tool tool) {
    return tool == board::Tool::Freehand || tool == board::Tool::Highlighter;
}

unsigned char alphaOf(const board::Stroke& stroke) {
    return stroke.tool == board::Tool::Highlighter ? board::kHighlighterAlpha : 255;
}

// 这一笔画不画：活着，文字有覆盖率且范围非空，马赛克有方块且块边长为正，随手画有一个点、别的有两个
bool drawable(const board::Stroke& stroke) {
    if (!stroke.alive) return false;
    if (stroke.tool == board::Tool::Text) return stroke.coverage != nullptr && !empty(stroke.textBounds);
    if (stroke.tool == board::Tool::Mosaic) return stroke.cellCount > 0 && stroke.mosaicBlock > 0;
    return stroke.pointCount >= (isFreehand(stroke.tool) ? 1 : 2);
}

// 算箭头杆的终点：线段长于三角长时画到三角底边中点（圆头伸进三角内部半个线宽，密封接缝且不把尖角戳钝）；
// 线段不长于三角长时返回 false，只画实心三角
bool arrowShaft(POINT from, POINT to, int width, UINT dpi, POINT shaft[2]) {
    const double dx = (double)to.x - from.x;
    const double dy = (double)to.y - from.y;
    const double dist = sqrt(dx * dx + dy * dy);
    double len = (double)(width > 1 ? width : 1) * board::kArrowHeadWidths;
    const double minLen = (double)board::scaleFor(dpi, board::kArrowHeadMin);
    if (len < minLen) len = minLen;
    if (dist <= len) return false;
    shaft[0] = from;
    shaft[1] = POINT{(LONG)llround(to.x - dx / dist * len), (LONG)llround(to.y - dy / dist * len)};
    return true;
}

void drawStrokeRange(theme::Canvas& canvas, const RECT& area, int fromIndex, int toIndex) {
    // 整条笔画交给 Direct2D，由绑定的那一块裁着：代价和这一块的面积成正比、和笔画多长关系不大
    // （设计文档 3.3）。矩形、圆形：strokeRound / strokeEllipse 画在 bounds 的里侧，所以把框往外放大
    // 半个线宽，线就骑在框上（里外各半个线宽）
    for (int i = fromIndex; i < toIndex; ++i) {
        const board::Stroke& stroke = g.table.at(i);
        RECT overlap = {};
        if (!drawable(stroke) || stroke.tool == board::Tool::Text || !IntersectRect(&overlap, &stroke.bounds, &area)) {
            continue;
        }
        const int width = board::widthOf(stroke);
        if (stroke.tool == board::Tool::Mosaic) {
            const int block = stroke.mosaicBlock;
            for (int c = 0; c < stroke.cellCount; ++c) {
                const board::MosaicCell& cell = stroke.cells[c];
                const RECT r = {cell.gx * block, cell.gy * block, (cell.gx + 1) * block, (cell.gy + 1) * block};
                RECT cellOverlap = {};
                if (IntersectRect(&cellOverlap, &r, &area)) {
                    canvas.fillRect(r, cell.color, 255);
                }
            }
        } else if (stroke.tool == board::Tool::Rect || stroke.tool == board::Tool::Ellipse) {
            RECT frame = board::frameOf(stroke);
            InflateRect(&frame, width / 2, width / 2);
            if (stroke.tool == board::Tool::Rect) {
                canvas.strokeRound(frame, 0, width, stroke.color);
            } else {
                canvas.strokeEllipse(frame, width, stroke.color);
            }
        } else if (stroke.tool == board::Tool::Arrow) {
            const POINT from = stroke.points[0];
            const POINT to = stroke.points[stroke.pointCount - 1];
            POINT shaft[2] = {};
            if (arrowShaft(from, to, width, stroke.dpi, shaft)) {
                canvas.strokePath(shaft, 2, width, stroke.color, 255);
            }
            POINT tri[3] = {};
            if (board::arrowHead(from, to, width, stroke.dpi, tri)) {
                canvas.fillTriangle(tri[0], tri[1], tri[2], stroke.color);
            }
        } else {
            // 随手画、荧光笔、直线
            canvas.strokePath(stroke.points, stroke.pointCount, width, stroke.color, alphaOf(stroke));
        }
    }
}

void blendTextStroke(const board::Stroke& stroke, const RECT& clipped) {
    RECT overlap = {};
    if (!IntersectRect(&overlap, &stroke.textBounds, &clipped)) return;
    const int textWidth = stroke.textBounds.right - stroke.textBounds.left;
    const int srcX = overlap.left - stroke.textBounds.left;
    const int srcY = overlap.top - stroke.textBounds.top;
    const unsigned char* mask = stroke.coverage + (size_t)srcY * textWidth + srcX;
    board::blendMask(g.bits, g.width * 4, mask, textWidth, overlap.right - overlap.left,
                     overlap.bottom - overlap.top, overlap.left - g.left, overlap.top - g.top, stroke.color, 255);
}

// ---- GDI 的兜底（设计文档 7.6）----
// 每一笔画到一张至少和这一块一样大的蒙版上（盖住的地方是白的，32 位 DIB），再把每个像素压成一个字节的
// 覆盖率交给 board::blendMask 把颜色叠进画布。没有抗锯齿；粗细、颜色、荧光笔的 40% 都一样

void ensureMask(int width, int height) {
    if (g.maskDc && g.maskWidth >= width && g.maskHeight >= height) return;
    // 宽、高各自只增不减：脏矩形一会儿宽一会儿高，别来回重建
    const int nextWidth = width > g.maskWidth ? width : g.maskWidth;
    const int nextHeight = height > g.maskHeight ? height : g.maskHeight;
    if (g.maskDc) {
        SelectObject(g.maskDc, g.maskOld);
        DeleteDC(g.maskDc);
        DeleteObject(g.maskBitmap);
        g.maskDc = nullptr;
        g.maskBitmap = nullptr;
        g.maskOld = nullptr;
        g.maskBits = nullptr;
        g.maskWidth = 0;
        g.maskHeight = 0;
    }
    BITMAPINFO info = {};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = nextWidth;
    info.bmiHeader.biHeight = -nextHeight;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    g.maskBitmap = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, reinterpret_cast<void**>(&g.maskBits), nullptr, 0);
    if (!g.maskBitmap) return;
    g.maskDc = CreateCompatibleDC(nullptr);
    if (!g.maskDc) {
        DeleteObject(g.maskBitmap);
        g.maskBitmap = nullptr;
        g.maskBits = nullptr;
        return;
    }
    g.maskOld = SelectObject(g.maskDc, g.maskBitmap);
    g.maskWidth = nextWidth;
    g.maskHeight = nextHeight;
}

void drawPlainStroke(const board::Stroke& stroke, const RECT& local, int width, int height) {
    const int maskStride = g.maskWidth * 4;
    LOGBRUSH brush = {};
    brush.lbStyle = BS_SOLID;
    brush.lbColor = RGB(255, 255, 255);
    const int penWidth = board::widthOf(stroke);
    HPEN pen = ExtCreatePen(PS_GEOMETRIC | PS_SOLID | PS_ENDCAP_ROUND | PS_JOIN_ROUND, (DWORD)penWidth, &brush, 0,
                            nullptr);
    if (!pen) return;
    const HGDIOBJ oldPen = SelectObject(g.maskDc, pen);
    for (int y = 0; y < height; ++y) memset(g.maskBits + (size_t)y * maskStride, 0, (size_t)width * 4);
    if (stroke.tool == board::Tool::Rect || stroke.tool == board::Tool::Ellipse) {
        // GDI 的几何画笔（不是 PS_INSIDEFRAME）描边本来就骑在 Rectangle / Ellipse 的框上，
        // 所以这里不用像 Direct2D 那样把框外扩半个线宽
        const RECT frame = board::frameOf(stroke);
        if (stroke.tool == board::Tool::Rect) {
            Rectangle(g.maskDc, frame.left, frame.top, frame.right, frame.bottom);
        } else {
            Ellipse(g.maskDc, frame.left, frame.top, frame.right, frame.bottom);
        }
    } else if (stroke.tool == board::Tool::Arrow) {
        const POINT from = stroke.points[0];
        const POINT to = stroke.points[stroke.pointCount - 1];
        POINT shaft[2] = {};
        if (arrowShaft(from, to, penWidth, stroke.dpi, shaft)) {
            Polyline(g.maskDc, shaft, 2);
        }
        POINT tri[3] = {};
        if (board::arrowHead(from, to, penWidth, stroke.dpi, tri)) {
            const HGDIOBJ prevBrush = SelectObject(g.maskDc, GetStockObject(WHITE_BRUSH));
            const HGDIOBJ prevPen = SelectObject(g.maskDc, GetStockObject(NULL_PEN));
            Polygon(g.maskDc, tri, 3);
            SelectObject(g.maskDc, prevPen);
            SelectObject(g.maskDc, prevBrush);
        }
    } else if (stroke.pointCount == 1) {
        // 圆点：Polyline 一个点画不出东西；用实心的白圆（不描边——描边的 Ellipse 会骑在轮廓上，粗一倍）
        const POINT p = stroke.points[0];
        const int radius = penWidth / 2;
        const HGDIOBJ prevBrush = SelectObject(g.maskDc, GetStockObject(WHITE_BRUSH));
        const HGDIOBJ prevPen = SelectObject(g.maskDc, GetStockObject(NULL_PEN));
        Ellipse(g.maskDc, p.x - radius, p.y - radius, p.x - radius + penWidth + 1, p.y - radius + penWidth + 1);
        SelectObject(g.maskDc, prevPen);
        SelectObject(g.maskDc, prevBrush);
    } else {
        Polyline(g.maskDc, stroke.points, stroke.pointCount);
    }
    GdiFlush();  // GDI 是攒着画的：读蒙版之前先画完
    // 蒙版是 32 位的，blendMask 读的是每像素一个字节：就地压到每行的前面
    for (int y = 0; y < height; ++y) {
        unsigned char* row = g.maskBits + (size_t)y * maskStride;
        for (int x = 0; x < width; ++x) row[x] = row[x * 4];
    }
    board::blendMask(g.bits, g.width * 4, g.maskBits, maskStride, width, height, local.left, local.top,
                     stroke.color, alphaOf(stroke));
    SelectObject(g.maskDc, oldPen);
    DeleteObject(pen);
}

void drawPlainMosaic(const board::Stroke& stroke, const RECT& area) {
    const int block = stroke.mosaicBlock;
    const int stride = g.width * 4;
    for (int c = 0; c < stroke.cellCount; ++c) {
        const board::MosaicCell& cell = stroke.cells[c];
        const RECT r = {cell.gx * block, cell.gy * block, (cell.gx + 1) * block, (cell.gy + 1) * block};
        RECT ov = {};
        if (!IntersectRect(&ov, &r, &area)) continue;
        const unsigned char b = (unsigned char)((cell.color >> 16) & 0xFF);
        const unsigned char gr = (unsigned char)((cell.color >> 8) & 0xFF);
        const unsigned char red = (unsigned char)(cell.color & 0xFF);
        for (int y = ov.top; y < ov.bottom; ++y) {
            unsigned char* row = g.bits + (size_t)(y - g.top) * stride;
            for (int x = ov.left; x < ov.right; ++x) {
                unsigned char* px = row + (size_t)(x - g.left) * 4;
                px[0] = b;
                px[1] = gr;
                px[2] = red;
                px[3] = 255;
            }
        }
    }
}

void drawPlain(const RECT& local, const RECT& area) {
    const int width = local.right - local.left;
    const int height = local.bottom - local.top;
    bool maskReady = false;
    HGDIOBJ oldBrush = nullptr;
    for (int i = 0; i < g.table.count(); ++i) {
        const board::Stroke& stroke = g.table.at(i);
        RECT overlap = {};
        if (!drawable(stroke) || !IntersectRect(&overlap, &stroke.bounds, &area)) continue;
        if (stroke.tool == board::Tool::Text) {
            blendTextStroke(stroke, area);
            continue;
        }
        if (stroke.tool == board::Tool::Mosaic) {
            drawPlainMosaic(stroke, area);
            continue;
        }
        if (!maskReady) {
            ensureMask(width, height);
            if (!g.maskDc) continue;
            // 笔画的点是屏幕坐标：视口原点扣掉的是 area（屏幕坐标），不是画布坐标 local
            SetViewportOrgEx(g.maskDc, -area.left, -area.top, nullptr);
            oldBrush = SelectObject(g.maskDc, GetStockObject(NULL_BRUSH));
            maskReady = true;
        }
        drawPlainStroke(stroke, local, width, height);
    }
    if (maskReady) {
        SelectObject(g.maskDc, oldBrush);
        SetViewportOrgEx(g.maskDc, 0, 0, nullptr);
    }
}

// ---- 画一笔的过程中（设计文档 7.3）----

// 欠下一块重画：并进「欠着的」范围里，重画的定时器没排上就排一个。鼠标消息来得再密也最多每 12 毫秒画一次
void owe(const RECT& rect) {
    if (empty(rect)) return;
    unite(&g.owed, rect);
    if (g.repaintScheduled) return;
    g.repaintScheduled = SetTimer(g.window, kTimerRepaint, kRepaintMs, nullptr) != 0;
    if (!g.repaintScheduled) runOwedRepaint();  // 排不上定时器：当场画掉，别等到下一次（设计文档 21.2）
}

// 从 a 到 b 这一段新画出来的地方（连线的粗细和抗锯齿的边）
RECT segmentBox(POINT a, POINT b, int reach) {
    RECT box = {0, 0, 0, 0};
    const POINT both[2] = {a, b};
    board::polylineBounds(both, 2, reach, &box);
    return box;
}

int apart(int a, int b) { return a > b ? a - b : b - a; }

void releaseMosaicCapture() {
    g_mosaicCapture.end();
    g.mosaicBits = nullptr;
    g.mosaicMonitor = RECT{0, 0, 0, 0};
}

void beginStroke(POINT p) {
    if (g.tool == board::Tool::Mosaic) {
        if (!util::monitorRectAt(p, &g.mosaicMonitor)) return;
        wchar_t err[128] = {};
        if (!g_mosaicCapture.begin(g.mosaicMonitor, err, 128)) return;
        g.mosaicBits = g_mosaicCapture.grabWithoutPointer(100);
        if (!g.mosaicBits) {
            releaseMosaicCapture();
            return;
        }
        const UINT dpi = dpiAt(p);
        int blockPx = board::scaleFor(dpi, board::kMosaicBlock);
        if (blockPx < 4) blockPx = 4;
        g.current = g.table.addMosaic(g.widths.value[(int)board::WidthKind::Mosaic], dpi, blockPx);
        if (g.current < 0) {
            releaseMosaicCapture();
            return;
        }
        g.last = p;
        SetCapture(g.window);
        RECT dirty = {0, 0, 0, 0};
        g.table.paintMosaic(g.current, p, p, g.mosaicBits, g.mosaicMonitor, g.mosaicMonitor, &dirty);
        owe(dirty);
        return;
    }
    // 这一笔一开始就在表里，松开鼠标时才进撤销栈。粗细按开始那一笔的 DPI
    g.current = g.table.add(g.tool, g.color, g.widths.value[(int)barWidthKind()], dpiAt(p));
    if (g.current < 0) return;
    if (!g.table.appendPoint(g.current, p)) {
        g.table.discard(g.current);
        g.current = -1;
        return;
    }
    g.last = p;
    SetCapture(g.window);  // 之后移动、松开都送到画布；中途松开那个键也把这一笔画完
    if (isFreehand(g.tool)) owe(g.table.at(g.current).bounds);   // 点下去就有一个点
}

void moveTo(POINT p) {
    const board::Stroke& stroke = g.table.at(g.current);
    if (stroke.tool == board::Tool::Mosaic) {
        if (!g.mosaicBits) return;
        if (p.x == g.last.x && p.y == g.last.y) return;
        RECT dirty = {};
        g.table.paintMosaic(g.current, g.last, p, g.mosaicBits, g.mosaicMonitor, g.mosaicMonitor, &dirty);
        owe(dirty);
        g.last = p;
        return;
    }
    if (isFreehand(stroke.tool)) {
        // 离上一个折点 1 像素以上才记一个点；只重画新增的这一段的地方
        if (p.x == g.last.x && p.y == g.last.y) return;
        const RECT added = segmentBox(g.last, p, board::reachOf(stroke));
        if (g.table.appendPoint(g.current, p)) {
            owe(added);
            g.last = p;
        }
    } else {
        // moveLastPoint 会原地改掉 stroke.bounds：先把旧的存下来，不然拖小橡皮筋时旧的那截擦不掉
        const RECT previous = stroke.bounds;
        // 约束键按着时终点先吸附：矩形、圆形吸成正方形，直线、箭头锁 45 度
        const POINT target =
            constraintHeld() ? board::constrainPoint(stroke.tool, stroke.points[0], p) : p;
        if (g.table.moveLastPoint(g.current, target)) {
            // 直线、矩形、圆形：终点跟着鼠标走，重画范围是上一次和这一次的外接矩形的并集
            RECT dirty = previous;
            unite(&dirty, g.table.at(g.current).bounds);
            owe(dirty);
            g.last = p;
        }
    }
}

void endStroke() {
    if (g.erasing) {
        g.erasing = false;
        if (g.eraseCount > 0) g.table.pushRemove(g.erased, g.eraseCount);   // 一次拖动算一步撤销
    }
    if (g.current >= 0) {
        const board::Stroke& stroke = g.table.at(g.current);
        // 手抖：直线、箭头、矩形、圆形拖出去不到 4 × 4 像素的不算一笔，从表里拿掉、把那一块重画回来。
        // 随手画、荧光笔点一下就是一个圆点，不算手抖；马赛克没有采样到任何块才丢弃
        bool tooSmall = false;
        if (stroke.tool == board::Tool::Mosaic) {
            tooSmall = stroke.cellCount == 0;
        } else {
            const int shake = board::scaleFor(stroke.dpi, board::kShakePixels);
            tooSmall = !isFreehand(stroke.tool)
                       && (stroke.pointCount < 2
                           || (apart(stroke.points[1].x, stroke.points[0].x) < shake
                               && apart(stroke.points[1].y, stroke.points[0].y) < shake));
        }
        if (tooSmall) {
            const RECT dirty = stroke.bounds;
            g.table.discard(g.current);
            owe(dirty);
        } else {
            g.table.pushAdd(g.current);   // 松开鼠标不用再多画一次：最后一拍已经把这一笔画全了
        }
        g.current = -1;
    }
    releaseMosaicCapture();
    if (GetCapture() == g.window) ReleaseCapture();
    refreshBar();
}

// 橡皮从 from 划到 to：每隔判定范围的一半看一个点，划到的笔画整笔删掉（设计文档 6.2）
void eraseAlong(POINT from, POINT to) {
    const int reach = board::scaleFor(dpiAt(to), board::kEraserReach);
    const int dx = to.x - from.x, dy = to.y - from.y;
    const int length = apart(to.x, from.x) > apart(to.y, from.y) ? apart(to.x, from.x) : apart(to.y, from.y);
    const int step = reach / 2 > 0 ? reach / 2 : 1;
    RECT dirty = {0, 0, 0, 0};
    for (int at = 0; at <= length; at += step) {
        const int t = at + step > length ? length : at;   // 最后一定看到终点
        const POINT p = {from.x + dx * t / (length > 0 ? length : 1), from.y + dy * t / (length > 0 ? length : 1)};
        for (int i = 0; i < g.table.count(); ++i) {
            const board::Stroke& stroke = g.table.at(i);
            if (!drawable(stroke)) continue;
            RECT around = stroke.bounds;   // 别叫 near：那是 rpcndr.h 里的宏
            const int margin = board::scaleFor(stroke.dpi, board::kEraserReach);
            InflateRect(&around, margin, margin);
            if (!PtInRect(&around, p) || !board::strokeHit(stroke, p)) continue;
            g.table.setAlive(i, false);
            unite(&dirty, stroke.bounds);
            if (g.eraseCount < kMaxErased) g.erased[g.eraseCount++] = i;
        }
    }
    owe(dirty);
}

// ---- 重画 ----

// 把 area（屏幕坐标）这一块按表重画、提交（设计文档 7.2）
void repaint(const RECT& area) {
    // 1. 夹到画布里
    RECT clipped = {};
    const RECT whole = {g.left, g.top, g.left + g.width, g.top + g.height};
    if (!IntersectRect(&clipped, &area, &whole)) return;
    const RECT local = {clipped.left - g.left, clipped.top - g.top, clipped.right - g.left, clipped.bottom - g.top};
    // 2. 铺回底色
    board::fillBottom(g.bits, g.width * 4, g.width, g.height, local);
    // 3. 没有任何相交的可画笔画时跳过 Direct2D / GDI，直接提交干净底
    const int count = g.table.count();
    bool any = false;
    for (int i = 0; i < count; ++i) {
        const board::Stroke& stroke = g.table.at(i);
        RECT overlap = {};
        if (drawable(stroke) && IntersectRect(&overlap, &stroke.bounds, &clipped)) {
            any = true;
            break;
        }
    }
    if (!any) {
        upload(clipped);
        return;
    }
    // 4. 按表顺序混画：连续相交的非文字笔画合并成一次 paintDib，遇到相交文字先落前一批再按覆盖率混合；
    // Direct2D 任一步失败就重铺底色、按表顺序走 GDI 蒙版与文字兜底
    bool d2dFailed = false;
    if (g_render) {
        int runStart = -1;
        int runEnd = -1;
        auto flushRun = [&]() -> bool {
            if (runStart < 0) return true;
            const int start = runStart;
            const int end = runEnd;
            runStart = -1;
            runEnd = -1;
            return theme::paintDib(g.dc, local, 96, [&](theme::Canvas& canvas) {
                // 这一块的左上角在屏幕上的位置：之后坐标按屏幕坐标给
                canvas.setOrigin(clipped.left, clipped.top);
                drawStrokeRange(canvas, clipped, start, end);
            });
        };
        for (int i = 0; i < count; ++i) {
            const board::Stroke& stroke = g.table.at(i);
            RECT overlap = {};
            if (!drawable(stroke) || !IntersectRect(&overlap, &stroke.bounds, &clipped)) continue;
            if (stroke.tool == board::Tool::Text) {
                if (!flushRun()) {
                    d2dFailed = true;
                    break;
                }
                blendTextStroke(stroke, clipped);
            } else {
                if (runStart < 0) runStart = i;
                runEnd = i + 1;
            }
        }
        if (!d2dFailed && !flushRun()) d2dFailed = true;
    }
    if (!g_render || d2dFailed) {
        if (d2dFailed) board::fillBottom(g.bits, g.width * 4, g.width, g.height, local);
        drawPlain(local, clipped);
    }
    // 5. 提交
    upload(clipped);
}

// 把欠着的重画做掉：定时器到点了，或者复制、保存要抄屏幕（flushRepaint）。没欠着是无事
void runOwedRepaint() {
    KillTimer(g.window, kTimerRepaint);
    g.repaintScheduled = false;
    if (empty(g.owed)) return;
    const RECT dirty = g.owed;
    g.owed = RECT{0, 0, 0, 0};
    repaint(dirty);
}

// 统一维护三窗叠放顺序（设计文档 5.2）：其他置顶窗口 → 工具条 → 文字框 → 画布 → 普通窗口。
// 别用 HWND_BOTTOM：置顶窗口被放到最底下时连置顶一起丢了。
// 最底下的置顶窗可能属于提权进程（如隐藏的 IME 窗），UIPI 会拒绝普通进程把窗口插到它后面
// （SetWindowPos 返回 FALSE、ERROR_ACCESS_DENIED），这时顺着置顶段往回退到第一个插得进去的置顶窗
void placeWindows() {
    if (!g.window && !g.bar && !g.textWindow) return;
    HWND lowest = nullptr;
    for (HWND w = GetTopWindow(nullptr); w; w = GetWindow(w, GW_HWNDNEXT)) {
        if (w == g.window || w == g.bar || w == g.textWindow || w == g.tooltip) continue;
        // 置顶的窗口在最上面连成一段，遇到第一个不置顶的就到头了
        if (!(GetWindowLongPtrW(w, GWL_EXSTYLE) & WS_EX_TOPMOST)) break;
        lowest = w;
    }
    const UINT flags = SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER;
    HWND first = g.bar ? g.bar : (g.textWindow ? g.textWindow : g.window);
    bool placed = false;
    for (HWND target = lowest; target; target = GetWindow(target, GW_HWNDPREV)) {
        if (target == g.window || target == g.bar || target == g.textWindow || target == g.tooltip) continue;
        if (!(GetWindowLongPtrW(target, GWL_EXSTYLE) & WS_EX_TOPMOST)) break;
        if (SetWindowPos(first, target, 0, 0, 0, 0, flags)) {
            placed = true;
            break;
        }
    }
    if (!placed) SetWindowPos(first, HWND_TOPMOST, 0, 0, 0, 0, flags);
    HWND prev = first;
    if (g.textWindow && g.textWindow != first) {
        SetWindowPos(g.textWindow, prev, 0, 0, 0, 0, flags);
        prev = g.textWindow;
    }
    if (g.window && g.window != first) {
        SetWindowPos(g.window, prev, 0, 0, 0, 0, flags);
    }
}

void releaseObjects() {
    releaseMosaicCapture();
    releaseTextResources();
    if (g.maskDc) {
        if (g.maskOld) SelectObject(g.maskDc, g.maskOld);
        DeleteDC(g.maskDc);
    }
    if (g.maskBitmap) DeleteObject(g.maskBitmap);
    if (g.dc) {
        if (g.oldBitmap) SelectObject(g.dc, g.oldBitmap);
        DeleteDC(g.dc);
    }
    if (g.bitmap) DeleteObject(g.bitmap);
}

// ---- 原地文字框（设计文档 3.4、6.4、7.5）----

bool isTextSpace(wchar_t ch) {
    return ch == L' ' || ch == L'\t' || ch == L'\r' || ch == L'\n';
}

// 文字框、工具条哪一步建不出来都记一条日志，带上当时的错误码（设计文档 10.1）；错误码要紧跟失败的调用取
void logBoardFailure(const char* what) {
    char line[160] = {};
    snprintf(line, sizeof(line), "board: %s FAILED (GetLastError=%lu)", what, GetLastError());
    util::logPrint(line);
}

void closeTextBox(bool commit, bool restoreFocus) {
    if (!g.textWindow || g.closingText) return;
    g.closingText = true;
    const HWND prev = g.prevForeground;
    const HWND fgNow = GetForegroundWindow();
    const bool weHadFocus = fgNow == g.textWindow || fgNow == g.textEdit;

    if (commit && g.textEdit && g.textBackdropBits) {
        wchar_t buf[kMaxTextChars + 4] = {};
        int len = GetWindowTextW(g.textEdit, buf, kMaxTextChars + 4);
        // 去掉末尾空白，保留前导空格让落字水平位置与编辑框一致；全空白时 len 归零，不入表
        while (len > 0 && isTextSpace(buf[len - 1])) --len;
        buf[len] = 0;
        if (len > 0) {
            const int stripW = g.textRect.right - g.textRect.left;
            const int stripH = g.textRect.bottom - g.textRect.top;
            if (stripW > 0 && stripH > 0) {
                BITMAPINFO info = {};
                info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
                info.bmiHeader.biWidth = stripW;
                info.bmiHeader.biHeight = -stripH;
                info.bmiHeader.biPlanes = 1;
                info.bmiHeader.biBitCount = 32;
                unsigned char* drawnBits = nullptr;
                HDC dc = CreateCompatibleDC(nullptr);
                HBITMAP bmp = dc ? CreateDIBSection(dc, &info, DIB_RGB_COLORS,
                                                    reinterpret_cast<void**>(&drawnBits), nullptr, 0)
                                 : nullptr;
                if (dc && bmp && drawnBits) {
                    const HGDIOBJ oldBmp = SelectObject(dc, bmp);
                    memcpy(drawnBits, g.textBackdropBits, (size_t)stripW * (size_t)stripH * 4);
                    const HFONT font = util::messageFont(g.textDpi, g.textSize96, false, true);
                    const HGDIOBJ oldFont = font ? SelectObject(dc, font) : nullptr;
                    SIZE ext = {};
                    GetTextExtentPoint32W(dc, buf, len, &ext);
                    // 为抗锯齿边缘多留 2 像素
                    int textW = ext.cx + 2;
                    if (textW < 1) textW = 1;
                    if (textW > stripW) textW = stripW;
                    SetBkMode(dc, TRANSPARENT);
                    SetTextColor(dc, g.textColor);
                    const RECT clip = {0, 0, textW, stripH};
                    ExtTextOutW(dc, 0, 0, ETO_CLIPPED, &clip, buf, (UINT)len, nullptr);
                    GdiFlush();
                    if (oldFont) SelectObject(dc, oldFont);
                    SelectObject(dc, oldBmp);

                    unsigned char* coverage =
                        static_cast<unsigned char*>(util::detail::allocObject((size_t)textW * (size_t)stripH));
                    int index = -1;
                    const RECT bounds = {g.textRect.left, g.textRect.top, g.textRect.left + textW,
                                         g.textRect.top + stripH};
                    if (coverage) {
                        board::coverageOf(drawnBits, g.textBackdropBits, stripW * 4, textW, stripH, g.textColor,
                                          coverage);
                        index = g.table.addText(g.textColor, g.textSize96, g.textDpi, bounds, buf, coverage);
                        if (index < 0) util::logPrint("board: adding the text stroke to the table FAILED");
                        util::detail::freeObject(coverage);
                    } else {
                        util::logPrint("board: coverage for the text could not be allocated");
                    }
                    DeleteObject(bmp);
                    DeleteDC(dc);
                    if (index >= 0) {
                        g.table.pushAdd(index);
                        // 在销毁文字框之前先重画并提交画布，收起文字框的一刻零闪烁
                        repaint(bounds);
                    }
                } else {
                    logBoardFailure("the text could not be drawn onto its backdrop");
                    if (bmp) DeleteObject(bmp);
                    if (dc) DeleteDC(dc);
                }
            }
        }
    }

    const HWND tw = g.textWindow;
    g.textWindow = nullptr;
    g.textEdit = nullptr;
    g.prevForeground = nullptr;
    DestroyWindow(tw);
    releaseTextResources();
    g.closingText = false;

    if (restoreFocus && weHadFocus && prev && IsWindow(prev) && prev != g.window && prev != g.bar) {
        SetForegroundWindow(prev);
    }
    refreshBar();
}

LRESULT CALLBACK editSubclassProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam, UINT_PTR uIdSubclass,
                                  DWORD_PTR dwRefData) {
    (void)dwRefData;
    switch (message) {
    case WM_KEYDOWN:
        if (wParam == VK_RETURN) {
            PostMessageW(GetParent(hwnd), kMsgTextCommit, 1, 0);
            return 0;
        }
        if (wParam == VK_ESCAPE) {
            PostMessageW(GetParent(hwnd), kMsgTextCancel, 1, 0);
            return 0;
        }
        break;
    case WM_CHAR:
        // 吞掉回车和 Esc 对应的字符，避免单行 EDIT 响系统提示音
        if (wParam == L'\r' || wParam == L'\x1b') return 0;
        break;
    case WM_KILLFOCUS:
        if (!g.closingText && g.textWindow) {
            PostMessageW(GetParent(hwnd), kMsgTextCommit, 0, 0);
        }
        break;
    case WM_NCDESTROY:
        RemoveWindowSubclass(hwnd, editSubclassProc, uIdSubclass);
        break;
    default:
        break;
    }
    return DefSubclassProc(hwnd, message, wParam, lParam);
}

LRESULT CALLBACK textProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    switch (message) {
    case WM_ERASEBKGND:
        return 1;
    case WM_CTLCOLOREDIT: {
        HDC dc = (HDC)wParam;
        SetTextColor(dc, g.textColor);
        SetBkMode(dc, TRANSPARENT);
        SetBrushOrgEx(dc, 0, 0, nullptr);
        return (LRESULT)g.textBackdropBrush;
    }
    case kMsgTextCommit:
        closeTextBox(true, wParam != 0);
        return 0;
    case kMsgTextCancel:
        closeTextBox(false, wParam != 0);
        return 0;
    case WM_NCDESTROY:
        if (g.textWindow == window) {
            g.textWindow = nullptr;
            g.textEdit = nullptr;
            g.prevForeground = nullptr;
            releaseTextResources();
        }
        return 0;
    default:
        break;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

void openTextBox(POINT p) {
    HWND inheritedPrev = nullptr;
    if (g.textWindow) {
        inheritedPrev = g.prevForeground;
        closeTextBox(true, false);
    }

    RECT rcMonitor = {};
    const HMONITOR monitor = MonitorFromPoint(p, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi = {};
    mi.cbSize = sizeof(mi);
    if (monitor && GetMonitorInfoW(monitor, &mi)) {
        rcMonitor = mi.rcMonitor;
    } else {
        rcMonitor.left = GetSystemMetrics(SM_XVIRTUALSCREEN);
        rcMonitor.top = GetSystemMetrics(SM_YVIRTUALSCREEN);
        rcMonitor.right = rcMonitor.left + GetSystemMetrics(SM_CXVIRTUALSCREEN);
        rcMonitor.bottom = rcMonitor.top + GetSystemMetrics(SM_CYVIRTUALSCREEN);
    }

    const UINT dpi = dpiAt(p);
    const int size96 = g.widths.value[(int)board::WidthKind::Text];
    const HFONT font = util::messageFont(dpi, size96, false, true);
    int lineH = board::scaleFor(dpi, size96 + 7);
    HDC measureDc = CreateCompatibleDC(nullptr);
    if (measureDc) {
        const HGDIOBJ oldFont = font ? SelectObject(measureDc, font) : nullptr;
        TEXTMETRICW tm = {};
        if (GetTextMetricsW(measureDc, &tm) && tm.tmHeight > 0) lineH = tm.tmHeight;
        if (oldFont) SelectObject(measureDc, oldFont);
        DeleteDC(measureDc);
    }

    const int minW = board::scaleFor(dpi, kTextMinWidth96);
    const int rightPad = board::scaleFor(dpi, kTextRightPad96);
    int x = p.x;
    if (rcMonitor.right - rightPad - x < minW) x = rcMonitor.right - rightPad - minW;
    if (x < rcMonitor.left) x = rcMonitor.left;
    int y = p.y;
    if (y + lineH > rcMonitor.bottom) y = rcMonitor.bottom - lineH;
    if (y < rcMonitor.top) y = rcMonitor.top;
    const int w = rcMonitor.right - rightPad - x;
    if (w < 16 || lineH < 4) {
        util::logPrint("board: no room on the monitor for the text box");
        return;
    }

    // 显示文字框之前先截取屏幕底图，并做成图案刷子（避免删字残影，设计文档 3.4）
    BITMAPINFO info = {};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = w;
    info.bmiHeader.biHeight = -lineH;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    HDC screenDc = GetDC(nullptr);
    HDC memDc = screenDc ? CreateCompatibleDC(screenDc) : nullptr;
    if (memDc) {
        g.textBackdropBitmap =
            CreateDIBSection(memDc, &info, DIB_RGB_COLORS, reinterpret_cast<void**>(&g.textBackdropBits), nullptr, 0);
    }
    if (!g.textBackdropBitmap || !g.textBackdropBits) {
        logBoardFailure("the text box backdrop could not be captured");
        if (memDc) DeleteDC(memDc);
        if (screenDc) ReleaseDC(nullptr, screenDc);
        releaseTextResources();
        return;
    }
    const HGDIOBJ oldBmp = SelectObject(memDc, g.textBackdropBitmap);
    BitBlt(memDc, 0, 0, w, lineH, screenDc, x, y, SRCCOPY);
    GdiFlush();
    SelectObject(memDc, oldBmp);
    DeleteDC(memDc);
    ReleaseDC(nullptr, screenDc);

    g.textBackdropBrush = CreatePatternBrush(g.textBackdropBitmap);
    if (!g.textBackdropBrush) {
        logBoardFailure("the text box backdrop brush could not be created");
        releaseTextResources();
        return;
    }

    if (inheritedPrev && IsWindow(inheritedPrev) && inheritedPrev != g.window && inheritedPrev != g.bar) {
        g.prevForeground = inheritedPrev;
    } else {
        const HWND fg = GetForegroundWindow();
        g.prevForeground = (fg && fg != g.window && fg != g.bar) ? fg : nullptr;
    }

    const HINSTANCE hInst = GetModuleHandleW(nullptr);
    WNDCLASSW klass = {};
    klass.lpfnWndProc = textProc;
    klass.hInstance = hInst;
    klass.hCursor = LoadCursorW(nullptr, IDC_IBEAM);
    klass.hbrBackground = nullptr;
    klass.lpszClassName = kTextClass;
    if (!RegisterClassW(&klass) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        logBoardFailure("the text box window class could not be registered");
        g.prevForeground = nullptr;
        releaseTextResources();
        return;
    }

    g.textRect = {x, y, x + w, y + lineH};
    g.textDpi = dpi;
    g.textSize96 = size96;
    g.textColor = g.color;

    // 不加 WS_EX_LAYERED、不加 WS_EX_NOACTIVATE、不排除出抓屏（打字过程入镜）
    g.textWindow = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, kTextClass, L"", WS_POPUP, x, y, w, lineH,
                                   g.owner, nullptr, hInst, nullptr);
    if (!g.textWindow) {
        logBoardFailure("the text box window could not be created");
        g.prevForeground = nullptr;
        releaseTextResources();
        return;
    }
    g.textEdit = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_LEFT | ES_AUTOHSCROLL, 0, 0, w, lineH,
                                 g.textWindow, nullptr, hInst, nullptr);
    if (!g.textEdit) {
        logBoardFailure("the text box edit control could not be created");
        g.closingText = true;
        const HWND tw = g.textWindow;
        g.textWindow = nullptr;
        g.prevForeground = nullptr;
        DestroyWindow(tw);
        releaseTextResources();
        g.closingText = false;
        return;
    }
    if (font) SendMessageW(g.textEdit, WM_SETFONT, (WPARAM)font, FALSE);
    SendMessageW(g.textEdit, EM_SETLIMITTEXT, kMaxTextChars, 0);
    // EM_SETMARGINS 必须在 WM_SETFONT 之后发：WM_SETFONT 会重置单行 EDIT 的默认左右边距
    SendMessageW(g.textEdit, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(0, 0));
    if (!SetWindowSubclass(g.textEdit, editSubclassProc, 1, 0)) {
        logBoardFailure("the text box edit control could not be subclassed");
        g.closingText = true;
        const HWND tw = g.textWindow;
        g.textWindow = nullptr;
        g.textEdit = nullptr;
        g.prevForeground = nullptr;
        DestroyWindow(tw);
        releaseTextResources();
        g.closingText = false;
        return;
    }

    ShowWindow(g.textWindow, SW_SHOW);
    SetForegroundWindow(g.textWindow);
    SetFocus(g.textEdit);
    // ShowWindow / SetForegroundWindow 会把置顶窗口拉到最顶层：在 SetFocus 之后用 SWP_NOACTIVATE 调回工具条下方，
    // 保持「其他置顶窗 → 工具条 → 文字框 → 画布」的叠放顺序且不丢焦点
    placeWindows();
}

// ---- 浮动工具条（设计文档 5.1–5.2、8.1–8.6）----

int barScale(UINT dpi, int value96) {
    return theme::scale(dpi ? dpi : 96, value96);
}

UINT barDpi() {
    const UINT dpi = g.bar ? GetDpiForWindow(g.bar) : 96;
    return dpi ? dpi : 96;
}

bool isButtonEnabled(int index) {
    if (!g.bar || index < 0 || index >= kBarButtonCount) return false;
    if (index == kUndoBtn) return g.table.undoCount() > 0;
    if (index == kRedoBtn) return g.table.redoCount() > 0;
    if (index == kClearBtn) return g.table.hasAlive();
    return true;
}

int barButtonAt(POINT pt) {
    for (int i = 0; i < kBarButtonCount; ++i) {
        if (PtInRect(&g.barButtons[i], pt)) return i;
    }
    return -1;
}

RECT iconBox(const RECT& button, UINT dpi) {
    const int size = barScale(dpi, 16);
    const int cx = (button.left + button.right) / 2;
    const int cy = (button.top + button.bottom) / 2;
    return RECT{cx - size / 2, cy - size / 2, cx - size / 2 + size, cy - size / 2 + size};
}

POINT iconPoint(const RECT& box, int x16, int y16) {
    return POINT{box.left + (box.right - box.left) * x16 / 16, box.top + (box.bottom - box.top) * y16 / 16};
}

// 工具条右下角提示文字与颜色：复制/保存反馈优先，否则显示当前按住画画的修饰键提示（文案走 i18n，跟随语言）
const wchar_t* barHintText(const theme::Palette& palette, COLORREF* colorOut) {
    if (g.widthFeedbackValue > 0) {
        *colorOut = palette.accentText;
        static wchar_t hint[64] = {};
        board::describeWidth(g.widthFeedbackKind, g.widthFeedbackValue, hint, 64);
        return hint;
    }
    if (g.copyFeedback == 1) {
        *colorOut = palette.accentText;
        return i18n::tr(i18n::Id::BoardFeedbackCopied);
    }
    if (g.copyFeedback == 2) {
        *colorOut = palette.recText;
        return i18n::tr(i18n::Id::BoardFeedbackCopyFailed);
    }
    if (g.saveFeedback == 1) {
        *colorOut = palette.accentText;
        return i18n::tr(i18n::Id::BoardFeedbackSaved);
    }
    if (g.saveFeedback == 2) {
        *colorOut = palette.recText;
        return i18n::tr(i18n::Id::BoardFeedbackSaveFailed);
    }
    *colorOut = palette.ink2;
    if (g.modifier == 1) return i18n::tr(i18n::Id::BoardHintHoldShift);
    if (g.modifier == 2) return i18n::tr(i18n::Id::BoardHintHoldAlt);
    return i18n::tr(i18n::Id::BoardHintHoldCtrl);
}

// 按钮底色、图标色与是否画成功对勾
void buttonStyle(int index, const theme::Palette& palette, bool* hasFillOut, COLORREF* fillOut, COLORREF* iconOut,
                 bool* drawTickOut) {
    const bool enabled = isButtonEnabled(index);
    const bool hover = enabled && g.barHover == index;
    const bool pressed = enabled && g.barPressed == index;
    const bool selected = (index >= 0 && index < kToolCount && barIndexForTool(g.tool) == index);
    *drawTickOut = false;

    const int feedback = index == kCopyBtn ? g.copyFeedback : (index == kSaveBtn ? g.saveFeedback : 0);
    if (feedback == 1) {
        const theme::Look look = theme::lookFor(palette, theme::Kind::Done, hover, pressed, enabled, false);
        *hasFillOut = look.hasFill;
        *fillOut = look.fill;
        *iconOut = look.text;
        *drawTickOut = true;
        return;
    }
    if (feedback == 2) {
        const theme::Look look = theme::lookFor(palette, theme::Kind::Danger, hover, pressed, enabled, false);
        *hasFillOut = look.hasFill;
        *fillOut = look.fill;
        *iconOut = look.text;
        return;
    }
    if (selected) {
        *hasFillOut = true;
        *fillOut = palette.accentSoft;
        *iconOut = palette.accentText;
        return;
    }
    if (pressed) {
        *hasFillOut = true;
        *fillOut = palette.pressed;
    } else if (hover) {
        *hasFillOut = true;
        *fillOut = palette.hover;
    } else {
        *hasFillOut = false;
        *fillOut = palette.card;
    }
    *iconOut = enabled ? palette.ink : palette.ink3;
}

// 14 个工具/操作图标的 Direct2D 几何画法（与 paintIconPlain 共用同一套 16×16 坐标）
void drawIconD2D(theme::Canvas& canvas, int index, const RECT& box, UINT dpi, COLORREF color, bool drawTick) {
    const int lineW = barScale(dpi, 2) > 1 ? barScale(dpi, 2) : 1;
    const int thinW = barScale(dpi, 1) > 1 ? barScale(dpi, 1) : 1;
    auto pt = [&](int x, int y) { return iconPoint(box, x, y); };

    if ((index == kCopyBtn || index == kSaveBtn) && drawTick) {
        const POINT tick[3] = {pt(3, 8), pt(6, 12), pt(13, 4)};
        canvas.strokePath(tick, 3, lineW, color, 255);
        return;
    }

    switch (index) {
    case 0: {  // 随手画
        const POINT curve[4] = {pt(2, 13), pt(5, 5), pt(10, 11), pt(14, 3)};
        canvas.strokePath(curve, 4, lineW, color, 255);
        break;
    }
    case 1: {  // 直线
        const POINT seg[2] = {pt(3, 13), pt(13, 3)};
        canvas.strokePath(seg, 2, lineW, color, 255);
        break;
    }
    case 2: {  // 箭头
        const POINT shaft[2] = {pt(3, 13), pt(11, 5)};
        canvas.strokePath(shaft, 2, lineW, color, 255);
        canvas.fillTriangle(pt(14, 2), pt(8, 3), pt(13, 8), color);
        break;
    }
    case 3: {  // 矩形
        const POINT tl = pt(2, 3);
        const POINT br = pt(14, 13);
        canvas.strokeRound(RECT{tl.x, tl.y, br.x, br.y}, barScale(dpi, 1), lineW, color);
        break;
    }
    case 4: {  // 圆形
        const POINT tl = pt(2, 2);
        const POINT br = pt(14, 14);
        canvas.strokeEllipse(RECT{tl.x, tl.y, br.x, br.y}, lineW, color);
        break;
    }
    case 5: {  // 荧光笔
        const POINT marker[2] = {pt(4, 11), pt(12, 3)};
        const int broad = barScale(dpi, 4) > 2 ? barScale(dpi, 4) : 2;
        canvas.strokePath(marker, 2, broad, color, 140);
        const POINT base[2] = {pt(2, 14), pt(14, 14)};
        canvas.strokePath(base, 2, thinW, color, 255);
        break;
    }
    case 6: {  // 文字 T
        const POINT topBar[2] = {pt(3, 3), pt(13, 3)};
        const POINT stem[2] = {pt(8, 3), pt(8, 14)};
        const POINT foot[2] = {pt(6, 14), pt(10, 14)};
        canvas.strokePath(topBar, 2, lineW, color, 255);
        canvas.strokePath(stem, 2, lineW, color, 255);
        canvas.strokePath(foot, 2, thinW, color, 255);
        break;
    }
    case 7: {  // 马赛克（3×3 棋盘格）
        for (int row = 0; row < 3; ++row) {
            for (int col = 0; col < 3; ++col) {
                if ((row + col) % 2 != 0) continue;
                const POINT tl = pt(2 + col * 4, 2 + row * 4);
                const POINT br = pt(2 + (col + 1) * 4, 2 + (row + 1) * 4);
                canvas.fillRect(RECT{tl.x, tl.y, br.x, br.y}, color, 255);
            }
        }
        break;
    }
    case 8: {  // 橡皮
        const POINT body[5] = {pt(6, 13), pt(2, 9), pt(9, 2), pt(13, 6), pt(6, 13)};
        const POINT base[2] = {pt(5, 13), pt(14, 13)};
        canvas.strokePath(body, 5, thinW, color, 255);
        canvas.strokePath(base, 2, lineW, color, 255);
        break;
    }
    case kUndoBtn: {  // 撤销
        const POINT head[3] = {pt(6, 3), pt(3, 6), pt(6, 9)};
        const POINT body[6] = {pt(3, 6), pt(11, 6), pt(13, 8), pt(13, 11), pt(11, 13), pt(6, 13)};
        canvas.strokePath(head, 3, lineW, color, 255);
        canvas.strokePath(body, 6, lineW, color, 255);
        break;
    }
    case kRedoBtn: {  // 重做：撤销那个弯箭头的镜像
        const POINT head[3] = {pt(10, 3), pt(13, 6), pt(10, 9)};
        const POINT body[6] = {pt(13, 6), pt(5, 6), pt(3, 8), pt(3, 11), pt(5, 13), pt(10, 13)};
        canvas.strokePath(head, 3, lineW, color, 255);
        canvas.strokePath(body, 6, lineW, color, 255);
        break;
    }
    case kClearBtn: {  // 清空
        const POINT lid[2] = {pt(2, 4), pt(14, 4)};
        const POINT handle[2] = {pt(6, 2), pt(10, 2)};
        const POINT bin[4] = {pt(4, 4), pt(5, 14), pt(11, 14), pt(12, 4)};
        canvas.strokePath(lid, 2, lineW, color, 255);
        canvas.strokePath(handle, 2, lineW, color, 255);
        canvas.strokePath(bin, 4, thinW, color, 255);
        break;
    }
    case kCopyBtn: {  // 复制
        const POINT back[3] = {pt(6, 2), pt(13, 2), pt(13, 10)};
        const POINT tl = pt(3, 5);
        const POINT br = pt(10, 14);
        canvas.strokePath(back, 3, thinW, color, 255);
        canvas.strokeRound(RECT{tl.x, tl.y, br.x, br.y}, barScale(dpi, 1), thinW, color);
        break;
    }
    case kSaveBtn: {  // 保存
        const POINT stem[2] = {pt(8, 2), pt(8, 10)};
        const POINT head[3] = {pt(5, 7), pt(8, 10), pt(11, 7)};
        const POINT tray[4] = {pt(3, 10), pt(3, 13), pt(13, 13), pt(13, 10)};
        canvas.strokePath(stem, 2, lineW, color, 255);
        canvas.strokePath(head, 3, lineW, color, 255);
        canvas.strokePath(tray, 4, thinW, color, 255);
        break;
    }
    case kCloseBtn: {  // 关闭 ×
        const POINT diagA[2] = {pt(4, 4), pt(12, 12)};
        const POINT diagB[2] = {pt(12, 4), pt(4, 12)};
        canvas.strokePath(diagA, 2, lineW, color, 255);
        canvas.strokePath(diagB, 2, lineW, color, 255);
        break;
    }
    default:
        break;
    }
}

// GDI 兜底辅助：临时几何笔用完立即选出并销毁，绝不泄漏 GDI 句柄
void gdiStrokePolyline(HDC dc, const POINT* points, int count, int width, COLORREF color) {
    LOGBRUSH lb = {};
    lb.lbStyle = BS_SOLID;
    lb.lbColor = color;
    HPEN pen = ExtCreatePen(PS_GEOMETRIC | PS_SOLID | PS_ENDCAP_ROUND | PS_JOIN_ROUND, (DWORD)(width > 1 ? width : 1),
                            &lb, 0, nullptr);
    if (!pen) return;
    const HGDIOBJ oldPen = SelectObject(dc, pen);
    Polyline(dc, points, count);
    SelectObject(dc, oldPen);
    DeleteObject(pen);
}

void gdiStrokeRect(HDC dc, const RECT& rect, int width, COLORREF color) {
    LOGBRUSH lb = {};
    lb.lbStyle = BS_SOLID;
    lb.lbColor = color;
    HPEN pen = ExtCreatePen(PS_GEOMETRIC | PS_SOLID | PS_JOIN_ROUND, (DWORD)(width > 1 ? width : 1), &lb, 0, nullptr);
    if (!pen) return;
    const HGDIOBJ oldPen = SelectObject(dc, pen);
    const HGDIOBJ oldBrush = SelectObject(dc, GetStockObject(NULL_BRUSH));
    Rectangle(dc, rect.left, rect.top, rect.right, rect.bottom);
    SelectObject(dc, oldBrush);
    SelectObject(dc, oldPen);
    DeleteObject(pen);
}

void gdiStrokeEllipse(HDC dc, const RECT& rect, int width, COLORREF color) {
    LOGBRUSH lb = {};
    lb.lbStyle = BS_SOLID;
    lb.lbColor = color;
    HPEN pen = ExtCreatePen(PS_GEOMETRIC | PS_SOLID, (DWORD)(width > 1 ? width : 1), &lb, 0, nullptr);
    if (!pen) return;
    const HGDIOBJ oldPen = SelectObject(dc, pen);
    const HGDIOBJ oldBrush = SelectObject(dc, GetStockObject(NULL_BRUSH));
    Ellipse(dc, rect.left, rect.top, rect.right, rect.bottom);
    SelectObject(dc, oldBrush);
    SelectObject(dc, oldPen);
    DeleteObject(pen);
}

void gdiFillTriangle(HDC dc, POINT a, POINT b, POINT c, COLORREF color) {
    const POINT tri[3] = {a, b, c};
    const HGDIOBJ oldPen = SelectObject(dc, GetStockObject(NULL_PEN));
    const HGDIOBJ oldBrush = SelectObject(dc, theme::solidBrush(color));
    Polygon(dc, tri, 3);
    SelectObject(dc, oldBrush);
    SelectObject(dc, oldPen);
}

// 14 个工具/操作图标的 GDI 兜底画法
void paintIconPlain(HDC dc, int index, const RECT& box, UINT dpi, COLORREF color, bool drawTick) {
    const int lineW = barScale(dpi, 2) > 1 ? barScale(dpi, 2) : 1;
    const int thinW = barScale(dpi, 1) > 1 ? barScale(dpi, 1) : 1;
    auto pt = [&](int x, int y) { return iconPoint(box, x, y); };

    if ((index == kCopyBtn || index == kSaveBtn) && drawTick) {
        const POINT tick[3] = {pt(3, 8), pt(6, 12), pt(13, 4)};
        gdiStrokePolyline(dc, tick, 3, lineW, color);
        return;
    }

    switch (index) {
    case 0: {
        const POINT curve[4] = {pt(2, 13), pt(5, 5), pt(10, 11), pt(14, 3)};
        gdiStrokePolyline(dc, curve, 4, lineW, color);
        break;
    }
    case 1: {
        const POINT seg[2] = {pt(3, 13), pt(13, 3)};
        gdiStrokePolyline(dc, seg, 2, lineW, color);
        break;
    }
    case 2: {
        const POINT shaft[2] = {pt(3, 13), pt(11, 5)};
        gdiStrokePolyline(dc, shaft, 2, lineW, color);
        gdiFillTriangle(dc, pt(14, 2), pt(8, 3), pt(13, 8), color);
        break;
    }
    case 3: {
        const POINT tl = pt(2, 3);
        const POINT br = pt(14, 13);
        gdiStrokeRect(dc, RECT{tl.x, tl.y, br.x, br.y}, lineW, color);
        break;
    }
    case 4: {
        const POINT tl = pt(2, 2);
        const POINT br = pt(14, 14);
        gdiStrokeEllipse(dc, RECT{tl.x, tl.y, br.x, br.y}, lineW, color);
        break;
    }
    case 5: {
        const POINT marker[2] = {pt(4, 11), pt(12, 3)};
        const int broad = barScale(dpi, 4) > 2 ? barScale(dpi, 4) : 2;
        gdiStrokePolyline(dc, marker, 2, broad, color);
        const POINT base[2] = {pt(2, 14), pt(14, 14)};
        gdiStrokePolyline(dc, base, 2, thinW, color);
        break;
    }
    case 6: {
        const POINT topBar[2] = {pt(3, 3), pt(13, 3)};
        const POINT stem[2] = {pt(8, 3), pt(8, 14)};
        const POINT foot[2] = {pt(6, 14), pt(10, 14)};
        gdiStrokePolyline(dc, topBar, 2, lineW, color);
        gdiStrokePolyline(dc, stem, 2, lineW, color);
        gdiStrokePolyline(dc, foot, 2, thinW, color);
        break;
    }
    case 7: {  // 马赛克（3×3 棋盘格）
        HBRUSH brush = theme::solidBrush(color);
        for (int row = 0; row < 3; ++row) {
            for (int col = 0; col < 3; ++col) {
                if ((row + col) % 2 != 0) continue;
                const POINT tl = pt(2 + col * 4, 2 + row * 4);
                const POINT br = pt(2 + (col + 1) * 4, 2 + (row + 1) * 4);
                const RECT r = {tl.x, tl.y, br.x, br.y};
                FillRect(dc, &r, brush);
            }
        }
        break;
    }
    case 8: {
        const POINT body[5] = {pt(6, 13), pt(2, 9), pt(9, 2), pt(13, 6), pt(6, 13)};
        const POINT base[2] = {pt(5, 13), pt(14, 13)};
        gdiStrokePolyline(dc, body, 5, thinW, color);
        gdiStrokePolyline(dc, base, 2, lineW, color);
        break;
    }
    case kUndoBtn: {
        const POINT head[3] = {pt(6, 3), pt(3, 6), pt(6, 9)};
        const POINT body[6] = {pt(3, 6), pt(11, 6), pt(13, 8), pt(13, 11), pt(11, 13), pt(6, 13)};
        gdiStrokePolyline(dc, head, 3, lineW, color);
        gdiStrokePolyline(dc, body, 6, lineW, color);
        break;
    }
    case kRedoBtn: {  // 重做：撤销那个弯箭头的镜像
        const POINT head[3] = {pt(10, 3), pt(13, 6), pt(10, 9)};
        const POINT body[6] = {pt(13, 6), pt(5, 6), pt(3, 8), pt(3, 11), pt(5, 13), pt(10, 13)};
        gdiStrokePolyline(dc, head, 3, lineW, color);
        gdiStrokePolyline(dc, body, 6, lineW, color);
        break;
    }
    case kClearBtn: {
        const POINT lid[2] = {pt(2, 4), pt(14, 4)};
        const POINT handle[2] = {pt(6, 2), pt(10, 2)};
        const POINT bin[4] = {pt(4, 4), pt(5, 14), pt(11, 14), pt(12, 4)};
        gdiStrokePolyline(dc, lid, 2, lineW, color);
        gdiStrokePolyline(dc, handle, 2, lineW, color);
        gdiStrokePolyline(dc, bin, 4, thinW, color);
        break;
    }
    case kCopyBtn: {
        const POINT back[3] = {pt(6, 2), pt(13, 2), pt(13, 10)};
        const POINT tl = pt(3, 5);
        const POINT br = pt(10, 14);
        gdiStrokePolyline(dc, back, 3, thinW, color);
        gdiStrokeRect(dc, RECT{tl.x, tl.y, br.x, br.y}, thinW, color);
        break;
    }
    case kSaveBtn: {
        const POINT stem[2] = {pt(8, 2), pt(8, 10)};
        const POINT head[3] = {pt(5, 7), pt(8, 10), pt(11, 7)};
        const POINT tray[4] = {pt(3, 10), pt(3, 13), pt(13, 13), pt(13, 10)};
        gdiStrokePolyline(dc, stem, 2, lineW, color);
        gdiStrokePolyline(dc, head, 3, lineW, color);
        gdiStrokePolyline(dc, tray, 4, thinW, color);
        break;
    }
    case kCloseBtn: {
        const POINT diagA[2] = {pt(4, 4), pt(12, 12)};
        const POINT diagB[2] = {pt(12, 4), pt(4, 12)};
        gdiStrokePolyline(dc, diagA, 2, lineW, color);
        gdiStrokePolyline(dc, diagB, 2, lineW, color);
        break;
    }
    default:
        break;
    }
}

void drawBar(theme::Canvas& canvas) {
    if (!g.bar) return;
    const UINT dpi = barDpi();
    const theme::Palette& palette = theme::colors();
    const int cardRadius = barScale(dpi, 12);
    const int btnRadius = barScale(dpi, 6);
    const int unit = barScale(dpi, 1) > 1 ? barScale(dpi, 1) : 1;

    if (g.barLayered) canvas.shadow(g.barCard, cardRadius);
    canvas.fillRound(g.barCard, cardRadius, palette.card);
    canvas.strokeRound(g.barCard, cardRadius, unit, palette.floatLine);
    canvas.fillRect(g.barDivider, palette.line);
    canvas.fillRect(g.barDivider2, palette.line);

    for (int i = 0; i < kBarButtonCount; ++i) {
        const RECT& btn = g.barButtons[i];
        bool hasFill = false;
        COLORREF fillColor = palette.card;
        COLORREF iconColor = palette.ink;
        bool drawTick = false;
        buttonStyle(i, palette, &hasFill, &fillColor, &iconColor, &drawTick);
        if (hasFill) canvas.fillRound(btn, btnRadius, fillColor);

        if (i < kColorFirst) {
            drawIconD2D(canvas, i, iconBox(btn, dpi), dpi, iconColor, drawTick);
        } else if (i < kWidthBtn) {
            const int cx = (btn.left + btn.right) / 2;
            const int cy = (btn.top + btn.bottom) / 2;
            const int dot = barScale(dpi, 14);
            const RECT dotRect = {cx - dot / 2, cy - dot / 2, cx - dot / 2 + dot, cy - dot / 2 + dot};
            if (g.colorIndex == i - kColorFirst) {
                const int ring = barScale(dpi, 20);
                const int ringW = barScale(dpi, 2) > 1 ? barScale(dpi, 2) : 1;
                const RECT ringRect = {cx - ring / 2, cy - ring / 2, cx - ring / 2 + ring, cy - ring / 2 + ring};
                canvas.strokeEllipse(ringRect, ringW, palette.accent);
            }
            canvas.fillEllipse(dotRect, board::kColors[i - kColorFirst]);
        } else {
            const board::WidthKind kind = barWidthKind();
            boardui::drawWidth(&canvas, nullptr, btn, dpi, kind, g.widths.value[(int)kind], iconColor);
        }
    }

    COLORREF hintColor = palette.ink2;
    const wchar_t* hint = barHintText(palette, &hintColor);
    canvas.text(hint, -1, g.barHint, theme::Font::Caption, hintColor, theme::Align::Right);
}

void paintBarPlain(HDC dc) {
    if (!g.bar || !dc) return;
    const UINT dpi = barDpi();
    const theme::Palette& palette = theme::colors();

    FillRect(dc, &g.barCard, theme::solidBrush(palette.card));
    FrameRect(dc, &g.barCard, theme::solidBrush(palette.floatLine));
    FillRect(dc, &g.barDivider, theme::solidBrush(palette.line));
    FillRect(dc, &g.barDivider2, theme::solidBrush(palette.line));

    for (int i = 0; i < kBarButtonCount; ++i) {
        const RECT& btn = g.barButtons[i];
        bool hasFill = false;
        COLORREF fillColor = palette.card;
        COLORREF iconColor = palette.ink;
        bool drawTick = false;
        buttonStyle(i, palette, &hasFill, &fillColor, &iconColor, &drawTick);
        if (hasFill) FillRect(dc, &btn, theme::solidBrush(fillColor));

        if (i < kColorFirst) {
            paintIconPlain(dc, i, iconBox(btn, dpi), dpi, iconColor, drawTick);
        } else if (i < kWidthBtn) {
            const int cx = (btn.left + btn.right) / 2;
            const int cy = (btn.top + btn.bottom) / 2;
            const int dot = barScale(dpi, 14);
            const RECT dotRect = {cx - dot / 2, cy - dot / 2, cx - dot / 2 + dot, cy - dot / 2 + dot};
            if (g.colorIndex == i - kColorFirst) {
                const int ring = barScale(dpi, 20);
                const int ringW = barScale(dpi, 2) > 1 ? barScale(dpi, 2) : 1;
                const RECT ringRect = {cx - ring / 2, cy - ring / 2, cx - ring / 2 + ring, cy - ring / 2 + ring};
                gdiStrokeEllipse(dc, ringRect, ringW, palette.accent);
            }
            const HGDIOBJ oldPen = SelectObject(dc, GetStockObject(NULL_PEN));
            // 颜色点用 DC_BRUSH：五个颜色轮流来，走 solidBrush 的缓存会把别的颜色挤出去
            const COLORREF oldBrushColor = SetDCBrushColor(dc, board::kColors[i - kColorFirst]);
            const HGDIOBJ oldBrush = SelectObject(dc, GetStockObject(DC_BRUSH));
            Ellipse(dc, dotRect.left, dotRect.top, dotRect.right + 1, dotRect.bottom + 1);
            SelectObject(dc, oldBrush);
            SetDCBrushColor(dc, oldBrushColor);
            SelectObject(dc, oldPen);
        } else {
            const board::WidthKind kind = barWidthKind();
            boardui::drawWidth(nullptr, dc, btn, dpi, kind, g.widths.value[(int)kind], iconColor);
        }
    }

    COLORREF hintColor = palette.ink2;
    const wchar_t* hint = barHintText(palette, &hintColor);
    const HFONT captionFont = util::messageFont(dpi, 11, false);
    const HGDIOBJ oldFont = captionFont ? SelectObject(dc, captionFont) : nullptr;
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, hintColor);
    RECT hintRect = g.barHint;
    DrawTextW(dc, hint, -1, &hintRect, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    if (oldFont) SelectObject(dc, oldFont);
}

void layoutBar() {
    if (!g.bar) return;
    const UINT dpi = barDpi();
    const int shadowSide = g.barLayered ? barScale(dpi, kShadowReach) : 0;
    const int shadowBottom = g.barLayered ? barScale(dpi, kShadowBelow) : 0;
    const int pad = barScale(dpi, 8);
    const int btnW = barScale(dpi, 28);
    const int btnH = barScale(dpi, 28);
    const int gap = barScale(dpi, 4);
    const int rowGap = barScale(dpi, 8);
    const int divPad = barScale(dpi, 8);
    const int divW = barScale(dpi, 1) > 1 ? barScale(dpi, 1) : 1;
    const int divInset = barScale(dpi, 4);
    const int colorW = barScale(dpi, 24);
    const int groupGap = barScale(dpi, 12);

    // 第一行：0..8 工具 + 竖线 + 9..11 撤销重做清空 + 竖线 + 12..14 操作；卡片宽由最右按钮右边缘加 pad 定出
    //（96 DPI 下正好 518 × 80）
    const int y1 = shadowSide + pad;
    int x = shadowSide + pad;
    for (int i = 0; i < kToolCount; ++i) {
        g.barButtons[i] = RECT{x, y1, x + btnW, y1 + btnH};
        x += btnW + (i < kToolCount - 1 ? gap : 0);
    }
    x += divPad;
    g.barDivider = RECT{x, y1 + divInset, x + divW, y1 + btnH - divInset};
    x += divW + divPad;
    // 撤销、重做、清空
    for (int i = kUndoBtn; i <= kClearBtn; ++i) {
        g.barButtons[i] = RECT{x, y1, x + btnW, y1 + btnH};
        x += btnW + (i < kClearBtn ? gap : 0);
    }
    x += divPad;
    g.barDivider2 = RECT{x, y1 + divInset, x + divW, y1 + btnH - divInset};
    x += divW + divPad;
    for (int i = kCopyBtn; i <= kCloseBtn; ++i) {
        g.barButtons[i] = RECT{x, y1, x + btnW, y1 + btnH};
        x += btnW + (i < kCloseBtn ? gap : 0);
    }
    const int cardW = (x + pad) - shadowSide;
    const int cardH = pad + btnH + rowGap + btnH + pad;
    g.barCard = RECT{shadowSide, shadowSide, shadowSide + cardW, shadowSide + cardH};

    // 第二行：15..19 颜色 + 空 groupGap + 20 粗细 + 右下角提示小字
    const int y2 = y1 + btnH + rowGap;
    x = g.barCard.left + pad;
    for (int i = kColorFirst; i < kColorFirst + kColorCount; ++i) {
        g.barButtons[i] = RECT{x, y2, x + colorW, y2 + btnH};
        x += colorW + (i < kColorFirst + kColorCount - 1 ? gap : 0);
    }
    x += groupGap;
    const int picker = barScale(dpi, boardui::kPickerWidth);
    g.barButtons[kWidthBtn] = RECT{x, y2, x + picker, y2 + btnH};
    x += picker;
    g.barHint = RECT{x + barScale(dpi, 8), y2, g.barCard.right - pad, y2 + btnH};

    const int winW = cardW + shadowSide * 2;
    const int winH = cardH + shadowSide + shadowBottom;
    SetWindowPos(g.bar, nullptr, 0, 0, winW, winH, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);

    if (g.tooltip) {
        for (int i = 0; i < kBarButtonCount; ++i) {
            TTTOOLINFOW ti = {};
            ti.cbSize = sizeof(ti);
            ti.hwnd = g.bar;
            ti.uId = (UINT_PTR)(i + 1);
            ti.rect = g.barButtons[i];
            SendMessageW(g.tooltip, TTM_NEWTOOLRECTW, 0, (LPARAM)&ti);
        }
    }
    g.barHover = -1;
}

void refreshBar() {
    if (!g.bar) return;
    if (g.barLayered) {
        RECT client = {};
        GetClientRect(g.bar, &client);
        if (client.right > 0 && client.bottom > 0
            && theme::paintLayered(g.bar, client.right, client.bottom, barDpi(),
                                   [](theme::Canvas& canvas) { drawBar(canvas); })) {
            return;
        }
        // 分层绘制失败：去掉 WS_EX_LAYERED、重排去掉投影留白，退回普通 GDI 绘制
        SetWindowLongPtrW(g.bar, GWL_EXSTYLE, GetWindowLongPtrW(g.bar, GWL_EXSTYLE) & ~WS_EX_LAYERED);
        g.barLayered = false;
        layoutBar();
    }
    InvalidateRect(g.bar, nullptr, FALSE);
}

bool wantBarExcluded() {
    return g_recordingExcluded || g_snapshotExcluded;
}

void applyBarExclusion() {
    if (!g.bar || !IsWindow(g.bar)) return;
    if (wantBarExcluded()) {
        const bool barOk = util::setCaptureExcluded(g.bar, true);
        const bool tipOk = !g.tooltip || util::setCaptureExcluded(g.tooltip, true);
        if (barOk && tipOk) {
            g.barHiddenForCapture = false;
            return;
        }
        // 任一排除失败（老系统不支持）：恢复属性并隐藏工具条，收起悬停提示
        util::setCaptureExcluded(g.bar, false);
        if (g.tooltip) {
            util::setCaptureExcluded(g.tooltip, false);
            SendMessageW(g.tooltip, TTM_POP, 0, 0);
        }
        if (!g.barHiddenForCapture) {
            util::logPrint("board: cannot exclude the toolbar from capture; hiding during capture");
        }
        ShowWindow(g.bar, SW_HIDE);
        g.barHiddenForCapture = true;
    } else {
        util::setCaptureExcluded(g.bar, false);
        if (g.tooltip) util::setCaptureExcluded(g.tooltip, false);
        if (g.barHiddenForCapture) {
            g.barHiddenForCapture = false;
            ShowWindow(g.bar, SW_SHOWNOACTIVATE);
            placeWindows();
            refreshBar();
        }
    }
}

void relayTooltip(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    if (!g.tooltip || g.barHiddenForCapture) return;
    MSG msg = {};
    msg.hwnd = window;
    msg.message = message;
    msg.wParam = wParam;
    msg.lParam = lParam;
    msg.time = GetMessageTime();
    const DWORD pos = GetMessagePos();
    msg.pt.x = GET_X_LPARAM(pos);
    msg.pt.y = GET_Y_LPARAM(pos);
    SendMessageW(g.tooltip, TTM_RELAYEVENT, 0, (LPARAM)&msg);
}

// 工具条右下角显示两秒当前粗细（设计文档 4.4）：和「已复制 ✓」共用定时器，谁最后发生显示谁
void showWidthHint(board::WidthKind kind, int value) {
    g.widthFeedbackKind = kind;
    g.widthFeedbackValue = value;
    g.copyFeedback = 0;
    g.saveFeedback = 0;
    if (g.bar) SetTimer(g.bar, kTimerFeedback, kFeedbackMs, nullptr);
    refreshBar();
}

// 把粗细报给主窗口记进设置：四个值打包在 lParam 里带着来，主窗口不用回头问（那时白板可能已经关了）
void postWidths() {
    if (g.owner) PostMessageW(g.owner, app::kMsgBoardPreference, 0, board::packWidths(g.widths));
}

// 把 kind 这一类的粗细设成 value（设计文档 4.3）：记着的值变；画布上的最后一笔是用当前工具画的、而且能改，
// 它跟着变。这一笔跟不上时（重排不出来）只改记着的值，下一笔用它
void applyWidth(board::WidthKind kind, int value) {
    g.widths.value[(int)kind] = value;
    const int target = board::widthTarget(g.table, g.tool);
    // 最后一笔跟不跟着变，看的是它现在的粗细，不是记着的值：换了工具选过粗细、再换回来点同一档，它也要跟上
    if (target >= 0 && g.table.at(target).width96 != value) {
        RECT dirty = {0, 0, 0, 0};
        if (board::applyToStroke(g.table, target, value, &dirty)) {
            owe(dirty);
        } else {
            util::logPrint("board: changing the width of the last stroke FAILED");
        }
    }
    if (kind == board::WidthKind::Mosaic || kind == board::WidthKind::Highlighter) boardui::refreshCursor(g.window);
    showWidthHint(kind, value);
    postWidths();
}

// 滚轮调粗细（设计文档 4.1、4.3）：拖着、擦着、文字框开着、选着橡皮时不理；攒够一格才走一档
void turnWheel(short delta, bool onPicker = false) {
    if (g.current >= 0 || g.erasing || g.textWindow) return;
    board::WidthKind kind = board::WidthKind::Line;
    if (!board::kindOf(g.tool, &kind) && !onPicker) return;
    const int notches = board::wheelSteps(&g.widthCarry, delta);
    if (notches == 0) return;
    // 从这一笔现在的粗细出发走（它是 6、记着的是 10：滚一格到 8）
    const int target = board::widthTarget(g.table, g.tool);
    const int from = target >= 0 ? g.table.at(target).width96 : g.widths.value[(int)kind];
    applyWidth(kind, board::stepWidth(kind, from, notches));
}

void clickBarButton(int index) {
    // 文字框开着时点任何按钮先落字（设计文档 6.4）
    commitText();
    if (!g.bar) return;
    if (index >= 0 && index < kToolCount) {
        g.tool = kBarTools[index];
        refreshBar();
        postWidths();
        return;
    }
    if (index >= kColorFirst && index < kColorFirst + kColorCount) {
        g.colorIndex = index - kColorFirst;
        g.color = board::kColors[g.colorIndex];
        if (g.tool == board::Tool::Highlighter) boardui::refreshCursor(g.window);
        refreshBar();
        postWidths();
        return;
    }
    if (index == kWidthBtn) {
        const HWND bar = g.bar;
        const board::WidthKind kind = barWidthKind();
        const int value = boardui::chooseWidth(bar, g.barButtons[index], kind, g.widths.value[(int)kind]);
        // 菜单有自己的消息循环，期间窗口可能已经关掉。
        if (value && g.bar == bar && barWidthKind() == kind) applyWidth(kind, value);
        return;
    }
    if (index == kUndoBtn) {
        undo();
        return;
    }
    if (index == kRedoBtn) {
        redo();
        return;
    }
    if (index == kClearBtn) {
        clear();
        return;
    }
    if (index == kCopyBtn) {
        if (g.owner) PostMessageW(g.owner, WM_COMMAND, MAKEWPARAM(app::CmdBoardCopy, BN_CLICKED), (LPARAM)g.bar);
        return;
    }
    if (index == kSaveBtn) {
        if (g.owner) PostMessageW(g.owner, WM_COMMAND, MAKEWPARAM(app::CmdBoardSave, BN_CLICKED), (LPARAM)g.bar);
        return;
    }
    if (index == kCloseBtn) {
        if (g.owner) PostMessageW(g.owner, WM_COMMAND, MAKEWPARAM(app::CmdBoardToggle, BN_CLICKED), (LPARAM)g.bar);
        return;
    }
}

LRESULT CALLBACK barProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    switch (message) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps = {};
        HDC dc = BeginPaint(window, &ps);
        if (g.barLayered) {
            RECT client = {};
            GetClientRect(window, &client);
            if (client.right <= 0 || client.bottom <= 0
                || !theme::paintLayered(window, client.right, client.bottom, barDpi(),
                                        [](theme::Canvas& canvas) { drawBar(canvas); })) {
                SetWindowLongPtrW(window, GWL_EXSTYLE, GetWindowLongPtrW(window, GWL_EXSTYLE) & ~WS_EX_LAYERED);
                g.barLayered = false;
                layoutBar();
                paintBarPlain(dc);
            }
        } else {
            paintBarPlain(dc);
        }
        EndPaint(window, &ps);
        return 0;
    }
    case WM_PRINTCLIENT: {
        HDC dc = (HDC)wParam;
        RECT client = {};
        GetClientRect(window, &client);
        if (g.barLayered
            && theme::paint(dc, client, barDpi(), [](theme::Canvas& canvas) { drawBar(canvas); })) {
            return 0;
        }
        paintBarPlain(dc);
        return 0;
    }
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_NCHITTEST: {
        POINT pt = {GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        ScreenToClient(window, &pt);
        if (barButtonAt(pt) >= 0) return HTCLIENT;
        if (PtInRect(&g.barCard, pt)) return HTCAPTION;
        return HTTRANSPARENT;
    }
    case WM_MOUSEMOVE: {
        relayTooltip(window, message, wParam, lParam);
        const POINT pt = {GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        const int idx = barButtonAt(pt);
        const int nextHover = (idx >= 0 && isButtonEnabled(idx)) ? idx : -1;
        if (nextHover != g.barHover) {
            g.barHover = nextHover;
            refreshBar();
        }
        if (!g.barTracking) {
            TRACKMOUSEEVENT tme = {};
            tme.cbSize = sizeof(tme);
            tme.dwFlags = TME_LEAVE;
            tme.hwndTrack = window;
            g.barTracking = TrackMouseEvent(&tme) != FALSE;
        }
        return 0;
    }
    case WM_MOUSEWHEEL: {
        POINT p = {GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        ScreenToClient(window, &p);
        if (barButtonAt(p) != kWidthBtn) break;
        turnWheel(GET_WHEEL_DELTA_WPARAM(wParam), true);
        return 0;
    }
    case WM_MOUSELEAVE:
        g.barTracking = false;
        if (g.barHover >= 0) {
            g.barHover = -1;
            refreshBar();
        }
        return 0;
    case WM_LBUTTONDOWN: {
        relayTooltip(window, message, wParam, lParam);
        const POINT pt = {GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        const int idx = barButtonAt(pt);
        if (idx >= 0 && isButtonEnabled(idx)) {
            g.barPressed = idx;
            SetCapture(window);
            refreshBar();
        }
        return 0;
    }
    case WM_LBUTTONUP: {
        relayTooltip(window, message, wParam, lParam);
        if (g.barPressed < 0) return 0;
        const int idx = g.barPressed;
        const RECT rect = g.barButtons[idx];
        const POINT pt = {GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        g.barPressed = -1;
        if (GetCapture() == window) ReleaseCapture();
        refreshBar();
        if (PtInRect(&rect, pt) && isButtonEnabled(idx)) {
            clickBarButton(idx);
        }
        return 0;
    }
    case WM_CAPTURECHANGED:
        if (g.barPressed >= 0) {
            g.barPressed = -1;
            refreshBar();
        }
        return 0;
    case WM_EXITSIZEMOVE:
        placeWindows();
        if (g.owner) PostMessageW(g.owner, app::kMsgBoardMoved, 0, 0);
        return 0;
    case WM_DPICHANGED:
        layoutBar();
        refreshBar();
        return 0;
    case WM_TIMER:
        if (wParam == kTimerFeedback) {
            KillTimer(window, kTimerFeedback);
            g.copyFeedback = 0;
            g.saveFeedback = 0;
            g.widthFeedbackValue = 0;
            refreshBar();
            return 0;
        }
        break;
    case WM_NCDESTROY:
        if (g.bar == window) {
            g.bar = nullptr;
            g.tooltip = nullptr;
        }
        return 0;
    default:
        break;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

// 工具条哪块屏都不在了（显示器拔了、分辨率变小了）：挪到离它左上角最近的那块屏的工作区里；在屏上就不动。
// 挪过不通知主窗口——旧的位置等屏接回来还有效，设置里留着它（设计文档 21.1）。跨到缩放比例不同的屏上时
// 系统自己会给工具条发 WM_DPICHANGED，它照旧重排
void keepBarOnScreen() {
    if (!g.bar) return;
    RECT rect = {};
    if (!GetWindowRect(g.bar, &rect)) return;
    if (MonitorFromRect(&rect, MONITOR_DEFAULTTONULL)) return;   // 还在某一块屏上
    MONITORINFO info = {};
    info.cbSize = sizeof(info);
    if (!GetMonitorInfoW(MonitorFromPoint(POINT{rect.left, rect.top}, MONITOR_DEFAULTTONEAREST), &info)) return;
    board::clampRectInto(&rect, info.rcWork);
    SetWindowPos(g.bar, nullptr, rect.left, rect.top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

bool createBar(const Config* config) {
    const HINSTANCE hInst = GetModuleHandleW(nullptr);
    WNDCLASSW klass = {};
    klass.lpfnWndProc = barProc;
    klass.hInstance = hInst;
    klass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    klass.hbrBackground = nullptr;
    klass.lpszClassName = kBarClass;
    if (!RegisterClassW(&klass) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        logBoardFailure("the toolbar window class could not be registered");
        return false;
    }

    g.barLayered = g_render && theme::available();

    // 先按目标显示器放好初始位置，确保 layoutBar 按该显示器的 DPI 计算宽高
    POINT cursor = {};
    GetCursorPos(&cursor);
    int initX = 0;
    int initY = 0;
    bool foundInit = false;
    if (config && config->hasBarPosition) {
        HMONITOR savedMon = MonitorFromPoint(POINT{config->barX, config->barY}, MONITOR_DEFAULTTONULL);
        if (!savedMon) {
            const RECT est = {config->barX, config->barY, config->barX + 518, config->barY + 80};
            savedMon = MonitorFromRect(&est, MONITOR_DEFAULTTONULL);
        }
        MONITORINFO mi = {};
        mi.cbSize = sizeof(mi);
        if (savedMon && GetMonitorInfoW(savedMon, &mi)) {
            initX = mi.rcWork.left;
            initY = mi.rcWork.top;
            foundInit = true;
        }
    }
    if (!foundInit) {
        HMONITOR curMon = MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi = {};
        mi.cbSize = sizeof(mi);
        if (curMon && GetMonitorInfoW(curMon, &mi)) {
            initX = mi.rcWork.left;
            initY = mi.rcWork.top;
        }
    }

    const DWORD exStyle = WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE | (g.barLayered ? WS_EX_LAYERED : 0);
    g.bar = CreateWindowExW(exStyle, kBarClass, L"", WS_POPUP, initX, initY, 0, 0, g.owner, nullptr, hInst, nullptr);
    if (!g.bar) {
        logBoardFailure("the toolbar window could not be created");
        return false;
    }

    // 悬停提示始终创建，由 applyBarExclusion 在录制或截图瞬态动态排除
    INITCOMMONCONTROLSEX icc = {sizeof(icc), ICC_WIN95_CLASSES};
    InitCommonControlsEx(&icc);
    g.tooltip = CreateWindowExW(WS_EX_TOPMOST | WS_EX_NOACTIVATE, TOOLTIPS_CLASSW, nullptr,
                                WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX, CW_USEDEFAULT, CW_USEDEFAULT,
                                CW_USEDEFAULT, CW_USEDEFAULT, g.bar, nullptr, hInst, nullptr);
    if (g.tooltip) {
        for (int i = 0; i < kBarButtonCount; ++i) {
            TTTOOLINFOW ti = {};
            ti.cbSize = sizeof(ti);
            ti.uFlags = 0;
            ti.hwnd = g.bar;
            ti.uId = (UINT_PTR)(i + 1);
            // 文字指向 i18n 的静态词表（永不失效）；语言切换由 refreshLanguage 用 TTM_UPDATETIPTEXTW 换
            ti.lpszText = const_cast<wchar_t*>(i18n::tr(kButtonTipIds[i]));
            SendMessageW(g.tooltip, TTM_ADDTOOLW, 0, (LPARAM)&ti);
        }
    }

    layoutBar();

    RECT barRect = {};
    GetWindowRect(g.bar, &barRect);
    const int winW = barRect.right - barRect.left;
    const int winH = barRect.bottom - barRect.top;
    const UINT dpi = barDpi();
    int x = 0;
    int y = 0;
    RECT work = {};
    bool useSaved = false;
    if (config && config->hasBarPosition) {
        const RECT saved = {config->barX, config->barY, config->barX + winW, config->barY + winH};
        HMONITOR savedMon = MonitorFromRect(&saved, MONITOR_DEFAULTTONULL);
        MONITORINFO mi = {};
        mi.cbSize = sizeof(mi);
        RECT inter = {};
        if (savedMon && GetMonitorInfoW(savedMon, &mi) && IntersectRect(&inter, &saved, &mi.rcWork)) {
            x = config->barX;
            y = config->barY;
            work = mi.rcWork;
            useSaved = true;
        }
    }
    if (!useSaved) {
        HMONITOR curMon = MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi = {};
        mi.cbSize = sizeof(mi);
        if (curMon && GetMonitorInfoW(curMon, &mi)) {
            work = mi.rcWork;
        } else {
            work = RECT{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
        }
        const int margin = barScale(dpi, 16);
        x = work.left + margin;
        y = work.top + margin;
    }
    RECT place = {x, y, x + winW, y + winH};
    board::clampRectInto(&place, work);
    SetWindowPos(g.bar, nullptr, place.left, place.top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    return true;
}

// 显示器布局变了（拔了、插了、改了分辨率）：把画布换成盖住 desk 的一块新位图，笔画按表重画（设计文档 21.1）。
// 窗口句柄不变，定时器、叠放、点穿的样式都照旧。分不出新的位图就保持原样——笔画一笔不丢，只是画布的大小
// 不对了——仍然把工具条挪回屏幕上。返回假就是这种情况
bool rebuildCanvasTo(const RECT& desk) {
    if (!g.window) return false;
    const int width = desk.right - desk.left;
    const int height = desk.bottom - desk.top;
    if (width <= 0 || height <= 0) return false;
    if (desk.left == g.left && desk.top == g.top && width == g.width && height == g.height) return true;  // 没变（只改了缩放之类）
    const int oldLeft = g.left;
    const int oldTop = g.top;
    const int oldWidth = g.width;
    const int oldHeight = g.height;
    // 正在画的那一笔先画完（正在擦就结束这一次擦除）；文字框开着就先落字
    endStroke();
    commitText();
    // 欠着的重画不要了：下面整张都要重画
    KillTimer(g.window, kTimerRepaint);
    g.repaintScheduled = false;
    g.owed = RECT{0, 0, 0, 0};
    // 先分新的位图，旧的先留着
    BITMAPINFO info = {};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    HDC dc = CreateCompatibleDC(nullptr);
    HBITMAP bitmap = nullptr;
    unsigned char* bits = nullptr;
    if (dc) bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, reinterpret_cast<void**>(&bits), nullptr, 0);
    HGDIOBJ oldBitmap = bitmap ? SelectObject(dc, bitmap) : nullptr;
    if (!dc || !bitmap || !bits || !oldBitmap) {
        logBoardFailure("rebuilding canvas (old canvas kept)");  // 紧跟失败调用取错误码，清理在后面
        if (oldBitmap) SelectObject(dc, oldBitmap);
        if (bitmap) DeleteObject(bitmap);
        if (dc) DeleteDC(dc);
        keepBarOnScreen();
        return false;
    }
    // 换位图并挪窗口（先换好成员再挪窗口，避免中途状态不一致）
    SelectObject(g.dc, g.oldBitmap);
    DeleteDC(g.dc);
    DeleteObject(g.bitmap);
    g.dc = dc;
    g.bitmap = bitmap;
    g.bits = bits;
    g.oldBitmap = oldBitmap;
    g.left = desk.left;
    g.top = desk.top;
    g.width = width;
    g.height = height;
    SetWindowPos(g.window, nullptr, desk.left, desk.top, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
    // 铺底、按表重画（落到屏幕外的笔画被 repaint 开头的夹取裁掉），整张贴上屏幕
    board::fillBottom(g.bits, g.width * 4, g.width, g.height, RECT{0, 0, g.width, g.height});
    repaint(RECT{g.left, g.top, g.left + g.width, g.top + g.height});
    keepBarOnScreen();
    char line[180] = {};
    snprintf(line, sizeof(line), "board: display changed, canvas %dx%d at (%d, %d) -> %dx%d at (%d, %d)", oldWidth,
             oldHeight, oldLeft, oldTop, width, height, desk.left, desk.top);
    util::logPrint(line);
    return true;
}

LRESULT CALLBACK canvasProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    switch (message) {
    case WM_NCHITTEST:
        return HTCLIENT;   // 不点穿的时候一律是客户区（设计文档 5.4）
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;   // 点它不激活、不抢别人的焦点
    case WM_SETCURSOR:
        if (LOWORD(lParam) == HTCLIENT) {
            POINT p = {};
            GetCursorPos(&p);
            g.toolCursor.show(g.tool, dpiAt(p), g.widths, g.color);
            return TRUE;
        }
        break;
    case WM_ERASEBKGND:
        return 1;   // 画布没有 WM_PAINT：位图整张交给系统贴，别刷底
    case WM_PRINTCLIENT:
        // 整张位图贴到 (0, 0)：调用方挪视口原点取哪一块都行（单元测试、以后的复制）
        if (g.dc) BitBlt((HDC)wParam, 0, 0, g.width, g.height, g.dc, 0, 0, SRCCOPY);
        return 0;
    case WM_TIMER:
        if (wParam == kTimerRepaint) {
            runOwedRepaint();
            return 0;
        }
        if (wParam == kTimerPoll) {
            // 鼠标按着的一笔画到一半不改样式：这一笔从按下到松开，画布一直接得住。松开以后下一个节拍
            // 再按当时的键状态切回去
            const bool pass = !modifierHeld() && g.current < 0 && !g.erasing;
            if (pass != g.passThrough) {
                g.passThrough = pass;
                // 切了立刻生效，不用补 SetWindowPos(SWP_FRAMECHANGED)（设计文档 3.1 量过）
                const LONG_PTR ex = GetWindowLongPtrW(window, GWL_EXSTYLE);
                SetWindowLongPtrW(window, GWL_EXSTYLE,
                                  pass ? (ex | WS_EX_TRANSPARENT) : (ex & ~WS_EX_TRANSPARENT));
                if (pass) g.toolCursor.reset();
                else boardui::refreshCursor(window);
            }
            return 0;
        }
        break;
    case WM_DISPLAYCHANGE:
        // 显示器的布局变了（拔了、插了、改了分辨率）：画布按新的虚拟桌面重建（设计文档 21.1）。
        // 只改缩放时矩形没变，rebuildCanvasTo 什么都不做；工具条的 WM_DPICHANGED 它自己处理
        rebuildCanvasTo(desktopRect());
        return 0;
    case WM_LBUTTONDOWN: {
        if (g.passThrough || g.current >= 0 || g.erasing) return 0;   // 点穿时按理收不到，保险
        const POINT p = screenPoint(lParam);
        if (g.textWindow) {
            // 设计文档 6.4：文字框开着时再按住键点别处，工具仍是文字就沿用原前台窗口落前一条并开新框，
            // 否则落字并把焦点还给原前台窗口；画布不接开始一笔
            if (g.tool == board::Tool::Text) {
                openTextBox(p);
            } else {
                closeTextBox(true, true);
            }
            return 0;
        }
        if (g.tool == board::Tool::Text) {
            openTextBox(p);
            return 0;
        }
        if (g.tool == board::Tool::Eraser) {
            g.erasing = true;
            g.eraseCount = 0;
            g.last = p;
            SetCapture(window);
            eraseAlong(p, p);
        } else {
            beginStroke(p);
        }
        return 0;
    }
    case WM_MOUSEMOVE:
        if (g.erasing) {
            const POINT p = screenPoint(lParam);
            eraseAlong(g.last, p);
            g.last = p;
        } else if (g.current >= 0) {
            moveTo(screenPoint(lParam));
        }
        return 0;
    case WM_LBUTTONUP:
        if (g.current >= 0 && g.table.at(g.current).tool == board::Tool::Mosaic) moveTo(screenPoint(lParam));
        [[fallthrough]];
    case WM_CAPTURECHANGED:
    case WM_CANCELMODE:
        // 鼠标松开，或者抓取被别的窗口拿走了：这一笔画完
        endStroke();
        return 0;
    case WM_RBUTTONDOWN:
        // 撤销上一步。左键按着的时候右键不算（设计文档 5.5）
        if (!g.passThrough) undo();
        return 0;
    case WM_RBUTTONUP:
        return 0;   // 这一下不给底下的窗口
    case WM_MOUSEWHEEL:
        // 只有按住画图键、画布不点穿时才收得到；万一键刚松开的那 10 毫秒里来了一个，也不理
        if (!g.passThrough) turnWheel(GET_WHEEL_DELTA_WPARAM(wParam));
        return 0;   // 画布收下不处理；松开键照常滚底下的窗口
    case WM_NCDESTROY:
        // 窗口没了（close，或者主窗口没了被连带销毁）：先取消文字框、清理工具条与提示，再放掉位图、蒙版、笔画，状态归零
        // （Table 能搬走，靠它的移动赋值）
        closeTextBox(false, false);
        if (g.tooltip) {
            const HWND tip = g.tooltip;
            g.tooltip = nullptr;
            if (IsWindow(tip)) DestroyWindow(tip);
        }
        if (g.bar) {
            const HWND bar = g.bar;
            g.bar = nullptr;
            if (IsWindow(bar)) DestroyWindow(bar);
        }
        g.toolCursor.reset();
        releaseObjects();
        g = Board();
        return 0;
    default:
        break;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

}  // namespace

bool begin(HWND owner, const Config* config) {
    if (g.window) return true;
    WNDCLASSW klass = {};
    klass.lpfnWndProc = canvasProc;
    klass.hInstance = GetModuleHandleW(nullptr);
    klass.hCursor = LoadCursorW(nullptr, IDC_CROSS);
    klass.lpszClassName = kCanvasClass;
    if (!RegisterClassW(&klass) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    g.owner = owner;
    if (config) {
        g.tool = validTool(config->preference.tool) ? config->preference.tool : board::Tool::Freehand;
        g.colorIndex = clampRange(config->preference.colorIndex, 0, kColorCount - 1);
        g.modifier = (config->modifier >= 0 && config->modifier <= 2) ? config->modifier : 0;
        g.color = board::kColors[g.colorIndex];
        g.widths = board::snapWidths(config->preference.widths);
    }
    const RECT desk = desktopRect();
    g.left = desk.left;
    g.top = desk.top;
    g.width = desk.right - desk.left;
    g.height = desk.bottom - desk.top;
    // 不激活、置顶、点穿。不设「排除出抓屏」：白板要入镜
    g.window = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT, kCanvasClass, L"",
        WS_POPUP, g.left, g.top, g.width, g.height, owner, nullptr, klass.hInstance, nullptr);
    if (!g.window) {
        g = Board();
        return false;
    }
    // 画布的位图：自上而下的 32 位 DIB，预乘的
    BITMAPINFO info = {};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = g.width;
    info.bmiHeader.biHeight = -g.height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    g.dc = CreateCompatibleDC(nullptr);
    if (g.dc) {
        g.bitmap = CreateDIBSection(g.dc, &info, DIB_RGB_COLORS, reinterpret_cast<void**>(&g.bits), nullptr, 0);
    }
    if (g.bitmap) g.oldBitmap = SelectObject(g.dc, g.bitmap);
    if (!g.oldBitmap || !g.bits) {
        close();   // 分不出位图就什么都不留
        return false;
    }
    board::fillBottom(g.bits, g.width * 4, g.width, g.height, RECT{0, 0, g.width, g.height});
    upload(RECT{g.left, g.top, g.left + g.width, g.top + g.height});
    if (!createBar(config)) {
        close();   // 工具条建不出来就把画布一并收干净，什么都不留
        return false;
    }
    ShowWindow(g.window, SW_SHOWNOACTIVATE);
    applyBarExclusion();
    if (!g.barHiddenForCapture) {
        ShowWindow(g.bar, SW_SHOWNOACTIVATE);
    }
    placeWindows();
    if (!g.barHiddenForCapture) refreshBar();
    SetTimer(g.window, kTimerPoll, kPollMs, nullptr);   // 开着就一直看键；close() 里已经 KillTimer 了
    return true;
}

void close() {
    g_snapshotExcluded = false;
    if (!g.window && !g.bar) return;
    closeTextBox(false, false);   // 收白板时文字框开着直接取消，不落字
    if (g.bar) {
        KillTimer(g.bar, kTimerFeedback);
        g.barPressed = -1;
        if (GetCapture() == g.bar) ReleaseCapture();
    }
    if (g.tooltip) {
        const HWND tip = g.tooltip;
        g.tooltip = nullptr;
        if (IsWindow(tip)) DestroyWindow(tip);
    }
    if (g.bar) {
        const HWND bar = g.bar;
        g.bar = nullptr;
        if (IsWindow(bar)) DestroyWindow(bar);
    }
    if (g.window) {
        KillTimer(g.window, kTimerRepaint);
        KillTimer(g.window, kTimerPoll);
        // 先清绘制与擦除状态，防止 ReleaseCapture 同步触发 WM_CAPTURECHANGED 重入 endStroke
        g.current = -1;
        g.erasing = false;
        g.eraseCount = 0;
        releaseMosaicCapture();
        if (GetCapture() == g.window) ReleaseCapture();
        DestroyWindow(g.window);   // 东西在 WM_NCDESTROY 里放
    } else {
        g.toolCursor.reset();
        releaseObjects();
        g = Board();
    }
}

bool isOpen() { return g.window != nullptr; }

void undo() {
    if (!g.window || g.current >= 0 || g.erasing) return;
    RECT dirty = {0, 0, 0, 0};
    if (g.table.undo(&dirty)) owe(dirty);
    refreshBar();
}

void redo() {
    if (!g.window || g.current >= 0 || g.erasing) return;
    RECT dirty = {0, 0, 0, 0};
    if (g.table.redo(&dirty)) owe(dirty);
    refreshBar();
}

void clear() {
    if (!g.window || g.current >= 0 || g.erasing) return;
    RECT dirty = {0, 0, 0, 0};
    if (g.table.clear(&dirty)) owe(dirty);
    refreshBar();
}

void commitText() { closeTextBox(true, true); }

void flushRepaint() {
    // 欠着的重画平时合在定时器里（kRepaintMs）；复制、保存抄屏幕之前得先把它做掉，抄到的才是现在画布上的样子。
    // 投递来的 WM_COMMAND 比 WM_TIMER 先处理：不先做掉，文字框刚落下的那行字就漏了
    if (g.window) runOwedRepaint();
}

void setModifier(int modifier) {
    g.modifier = (modifier >= 0 && modifier <= 2) ? modifier : 0;
    refreshBar();
}

void setRecordingExcluded(bool active) {
    if (g_recordingExcluded == active) return;
    g_recordingExcluded = active;
    applyBarExclusion();
}

bool beginSnapshotExclusion() {
    const bool wasExcluded = wantBarExcluded();
    g_snapshotExcluded = true;
    if (!wasExcluded && g.bar) {
        applyBarExclusion();
        return true;
    }
    return false;
}

void endSnapshotExclusion() {
    if (!g_snapshotExcluded) return;
    g_snapshotExcluded = false;
    if (!wantBarExcluded()) applyBarExclusion();
}

Preference preference() {
    return Preference{g.tool, g.colorIndex, g.widths};
}

bool barPosition(POINT* out) {
    if (!out || !g.bar) return false;
    RECT rect = {};
    if (!GetWindowRect(g.bar, &rect)) return false;
    out->x = rect.left;
    out->y = rect.top;
    return true;
}

bool monitorRect(RECT* out) {
    if (!out || !g.bar) return false;
    RECT rect = {};
    if (!GetWindowRect(g.bar, &rect)) return false;
    MONITORINFO info = {};
    if (!util::monitorFromRect(rect, &info)) return false;
    *out = info.rcMonitor;
    return true;
}

void setCopyFeedback(int state) {
    if (!g.bar) return;
    g.copyFeedback = (state == 1 || state == 2) ? state : 0;
    if (g.copyFeedback != 0) {
        g.saveFeedback = 0;
        g.widthFeedbackValue = 0;  // 工具条右下角现在归「已复制」
        SetTimer(g.bar, kTimerFeedback, kFeedbackMs, nullptr);
    } else if (g.saveFeedback == 0 && g.widthFeedbackValue == 0) {
        KillTimer(g.bar, kTimerFeedback);
    }
    refreshBar();
}

void setSaveFeedback(int state) {
    if (!g.bar) return;
    g.saveFeedback = (state == 1 || state == 2) ? state : 0;
    if (g.saveFeedback != 0) {
        g.copyFeedback = 0;
        g.widthFeedbackValue = 0;
        SetTimer(g.bar, kTimerFeedback, kFeedbackMs, nullptr);
    } else if (g.copyFeedback == 0 && g.widthFeedbackValue == 0) {
        KillTimer(g.bar, kTimerFeedback);
    }
    refreshBar();
}

// 语言切换后的热刷新：换掉全部 21 个按钮的悬停提示文字（uId = i + 1，和登记时一致），右下角的提示文字
// 下一次重画自然换新。工具条正在被排除抓屏临时隐藏时不重画（refreshBar 走分层提交，照画也看不见），
// 离开排除态的那条路自己会调 refreshBar。没开着就是无事
void refreshLanguage() {
    if (!g.bar) return;
    if (g.tooltip) {
        for (int i = 0; i < kBarButtonCount; ++i) {
            TTTOOLINFOW ti = {};
            ti.cbSize = sizeof(ti);
            ti.hwnd = g.bar;
            ti.uId = (UINT_PTR)(i + 1);
            ti.lpszText = const_cast<wchar_t*>(i18n::tr(kButtonTipIds[i]));
            SendMessageW(g.tooltip, TTM_UPDATETIPTEXTW, 0, (LPARAM)&ti);
        }
    }
    if (!g.barHiddenForCapture) refreshBar();
}

namespace detail {

void setModifierReader(ModifierReader reader) { g_modifier = reader; }

void setConstraintReader(ModifierReader reader) { g_constraint = reader; }

int constraintKey(int modifier) { return modifier == 1 ? VK_CONTROL : VK_SHIFT; }

int modifier() { return g.modifier; }

bool repaintPending() { return g.repaintScheduled; }

void setRenderer(bool enabled) { g_render = enabled; }

void setTool(board::Tool tool) {
    if (validTool(tool)) {
        g.tool = tool;
        refreshBar();
    }
}

void setColor(int colorIndex) {
    if (colorIndex < 0 || colorIndex >= kColorCount) return;
    g.colorIndex = colorIndex;
    g.color = board::kColors[colorIndex];
    refreshBar();
}

void setWidths(const board::Widths& widths) {
    g.widths = board::snapWidths(widths);
    refreshBar();
}

board::Widths widths() { return g.widths; }

int lastStrokeWidth96() {
    const int index = g.table.lastOnCanvas();
    return index >= 0 ? g.table.at(index).width96 : -1;
}

const wchar_t* barHint() {
    COLORREF color = 0;
    return barHintText(theme::colors(), &color);
}

bool addTextStroke(COLORREF color, int size96, UINT dpi, RECT bounds, const wchar_t* text,
                   const unsigned char* coverage) {
    if (!g.window) return false;
    const int index = g.table.addText(color, size96, dpi, bounds, text, coverage);
    if (index < 0) return false;
    g.table.pushAdd(index);
    owe(g.table.at(index).bounds);
    refreshBar();
    return true;
}

void setArea(int left, int top, int width, int height) {
    g_area = width > 0 && height > 0 ? RECT{left, top, left + width, top + height} : RECT{0, 0, 0, 0};
}

bool rebuildCanvas(int left, int top, int width, int height) {
    if (width <= 0 || height <= 0) return false;
    return rebuildCanvasTo(RECT{left, top, left + width, top + height});
}

HWND window() { return g.window; }

HWND barWindow() { return g.bar; }

bool barButtonRect(int index, RECT* out) {
    if (!out || !g.bar || index < 0 || index >= kBarButtonCount) return false;
    *out = g.barButtons[index];
    return true;
}

bool barButtonEnabled(int index) { return isButtonEnabled(index); }

bool barLayered() { return g.bar && g.barLayered; }

HWND textWindow() { return g.textWindow; }

HWND editWindow() { return g.textEdit; }

}  // namespace detail

}  // namespace whiteboard
