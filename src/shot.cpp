// 定格选区截图与原图标注。
// 独立管理全屏定格窗口 xrec_Shot、浮动工具条 xrec_ShotBar、原地文字框 xrec_ShotText、
// 窗口快照选区、9 种标注工具（含马赛克）与最终选区合成回传。
#include "shot.h"

#include <commctrl.h>
#include <dwmapi.h>
#include <shellscalingapi.h>
#include <windowsx.h>

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "board.h"
#include "boardui.h"
#include "capture.h"
#include "clipboard.h"
#include "i18n.h"
#include "theme.h"
#include "util.h"

#pragma comment(lib, "dwmapi.lib")

namespace shot {
namespace {

constexpr wchar_t kCanvasClass[] = L"xrec_Shot";
constexpr wchar_t kBarClass[] = L"xrec_ShotBar";
constexpr wchar_t kTextClass[] = L"xrec_ShotText";
constexpr UINT_PTR kTimerRepaint = 1;
constexpr UINT kRepaintMs = 12;
constexpr UINT_PTR kTimerWidthHint = 2;  // 工具条右下角的粗细数值显示两秒后换回原来那句
constexpr UINT kWidthHintMs = 2000;
constexpr int kMinSelection = 16;
constexpr int kMoveThreshold = 4;
constexpr int kEdgeTolerance = 6;
constexpr int kMaxCandidates = 64;
constexpr int kMaxErased = 128;
constexpr int kMaxTextChars = 200;
constexpr int kTextMinWidth96 = 120;
constexpr int kTextRightPad96 = 4;
constexpr int kShadowReach = 10;
constexpr int kShadowBelow = 13;

// ---- 放大镜（xrec_ShotLens）----
constexpr wchar_t kLensClass[] = L"xrec_ShotLens";
constexpr UINT_PTR kTimerLens = 3;   // 和 kTimerRepaint / kTimerWidthHint 并排的第三个定时器
constexpr UINT kLensHoldMs = 300;    // 松手之后还留多久；也是它的定时器周期
constexpr UINT_PTR kTimerLensRefresh = 4;  // 拖动中合并放大镜刷新的第四个定时器
constexpr UINT kLensRefreshMs = 10;  // 合并的周期；系统 WM_TIMER 的粒度约 15.6 毫秒，实际最多每 15.6 毫秒刷一次
constexpr int kLensCells = 9;        // 9 × 9 个像素
constexpr int kLensCell96 = 10;      // 每格 10 像素（96 DPI）
constexpr int kLensGap96 = 24;       // 卡片离光标多远
constexpr int kLensPad96 = 8;        // 卡片内容的边距
constexpr int kLensRow96 = 18;       // 色块、坐标、色值那一行的高
constexpr int kLensSwatch96 = 12;    // 色块的边长
constexpr int kLensFlashMs = 200;    // 复制成功后边框闪多久
constexpr int kLensNoteMs = 1200;    // 「已复制 / 复制失败」显示多久
constexpr int kLensNoteChars = 48;   // 多语言的「复制失败」等说明够放（原来是 12，只按中文估的）

// 工具条卡片在 96 DPI 下为 550 × 80。第一行有 16 个按钮和两道分隔线，「贴图」排在「清空」后面。
// 第二行有 5 个颜色按钮和 1 个粗细菜单，两行共 22 个按钮。
constexpr int kToolCount = 9;
constexpr int kUndoBtn = 9;
constexpr int kRedoBtn = 10;
constexpr int kClearBtn = 11;
constexpr int kPinBtn = 12;
constexpr int kSaveBtn = 13;
constexpr int kCopyBtn = 14;
constexpr int kCloseBtn = 15;
constexpr int kColorFirst = 16;
constexpr int kWidthBtn = 21;
constexpr int kBarButtonCount = kWidthBtn + 1;
constexpr int kColorCount = (int)(sizeof(board::kColors) / sizeof(board::kColors[0]));

// 避免在 EDIT 回调栈内同步销毁自身
constexpr UINT kMsgTextCommit = WM_APP + 1;  // wParam != 0 恢复焦点到 xrec_Shot
constexpr UINT kMsgTextCancel = WM_APP + 2;

// 工具条前 9 个按钮对应的标注工具（下标 7 马赛克、下标 8 橡皮）
constexpr board::Tool kBarTools[kToolCount] = {
    board::Tool::Freehand,    board::Tool::Line, board::Tool::Arrow,  board::Tool::Rect,
    board::Tool::Ellipse,     board::Tool::Highlighter, board::Tool::Text, board::Tool::Mosaic,
    board::Tool::Eraser,
};

// 22 个按钮的悬停提示词条（词条在 i18n 词表里，跟随语言）：0..8 工具、9..15 操作、16..20 颜色、21 粗细
constexpr i18n::Id kButtonTipIds[kBarButtonCount] = {
    i18n::Id::ToolFreehand, i18n::Id::ToolLine,       i18n::Id::ToolArrow,  i18n::Id::ToolRect,
    i18n::Id::ToolEllipse,  i18n::Id::ToolHighlighter, i18n::Id::ToolText,  i18n::Id::ToolMosaic,
    i18n::Id::ToolEraser,
    i18n::Id::ShotTipUndo,  i18n::Id::ShotTipRedo,     i18n::Id::ToolClear,  i18n::Id::ShotTipPin,
    i18n::Id::ShotTipSavePng, i18n::Id::ShotTipCopy,   i18n::Id::ShotTipCancel,
    i18n::Id::ColorRed,     i18n::Id::ColorOrange,     i18n::Id::ColorGreen, i18n::Id::ColorBlue,
    i18n::Id::ColorPurple,
    i18n::Id::WidthPicker,
};

enum class Phase { Selecting, Editing };

struct SnapWindow {
    RECT rect;
    bool desktop;
};

RECT g_area = {0, 0, 0, 0};  // 测试限定区域；空矩形代表整个虚拟桌面
bool (*g_constraint)() = nullptr;  // 空：按 GetKeyState 问（见 constraintHeld）
bool (*g_control)() = nullptr;     // 空：按 GetKeyState 问（见 controlHeld）
bool (*g_alt)() = nullptr;         // 空：按 GetAsyncKeyState 问（见 altHeld）

struct Session {
    HWND owner = nullptr;
    HWND previousForeground = nullptr;
    HWND window = nullptr;
    HWND bar = nullptr;
    HWND tooltip = nullptr;
    bool barLayered = false;
    bool placingBar = false;
    RECT barCard = {0, 0, 0, 0};
    RECT barDivider = {0, 0, 0, 0};
    RECT barDivider2 = {0, 0, 0, 0};  // 第一行「撤销 重做 清空」和后面的操作按钮之间的第二道竖线
    RECT barHint = {0, 0, 0, 0};
    RECT barButtons[kBarButtonCount] = {};
    int barHover = -1;
    int barPressed = -1;
    bool barTracking = false;

    // 定格底图与展示 DIB（32 位自上而下 BGRX，alpha 均为 255）
    RECT screen = {0, 0, 0, 0};
    int left = 0;
    int top = 0;
    int width = 0;
    int height = 0;
    unsigned char* origBits = nullptr;
    HDC viewDc = nullptr;
    HBITMAP viewBitmap = nullptr;
    HGDIOBJ viewOld = nullptr;
    unsigned char* viewBits = nullptr;

    // 建窗前拍下的顶层窗口快照
    SnapWindow windows[kMaxCandidates] = {};
    int windowCount = 0;

    // 阶段与选区状态
    Phase phase = Phase::Selecting;
    RECT selection = {0, 0, 0, 0};
    RECT paintedSelection = {0, 0, 0, 0};
    RECT paintedLabel = {0, 0, 0, 0};
    int paintedReach = util::kOverlayBorder;
    RECT owed = {0, 0, 0, 0};
    bool repaintScheduled = false;
    bool selectionDirty = false;

    // 鼠标拖拽交互状态
    POINT anchor = {0, 0};
    int moveThreshold = kMoveThreshold;
    int edgeTolerance = kEdgeTolerance;
    bool selectingDrag = false;
    bool dragMoved = false;
    int resizing = 0;
    RECT resizeStart = {0, 0, 0, 0};
    bool moving = false;
    RECT moveStart = {0, 0, 0, 0};
    bool rightDown = false;

    // 标注工具状态：activeTool == -1 表示选区调整态；0..8 对应 kBarTools[activeTool]
    int activeTool = -1;
    int colorIndex = 0;
    board::Widths widths;             // 四类各记各的粗细（滚轮设计文档 4.2）
    boardui::ToolCursor toolCursor;
    int widthCarry = 0;          // 调粗细的滚轮没攒够一格（120）的余数
    int widthFeedbackValue = 0;  // 工具条右下角正显示着的粗细数值（0：没在显示）
    board::WidthKind widthFeedbackKind = board::WidthKind::Line;
    COLORREF color = board::kColors[0];
    board::Table table;
    int current = -1;  // 正在画或移动的笔画，两种操作都要挡住撤销、滚轮和选区微调
    board::DragPart dragPart = board::DragPart::None;
    POINT endpointStart = {};  // 抓在端点附近时保留鼠标和端点的相对位置
    bool erasing = false;
    POINT last = {0, 0};
    int erased[kMaxErased] = {};
    int eraseCount = 0;

    // 原地文字框
    HWND textWindow = nullptr;
    HWND textEdit = nullptr;
    RECT textRect = {0, 0, 0, 0};
    UINT textDpi = 96;
    int textSize96 = 24;
    COLORREF textColor = 0;
    HBITMAP textBackdropBitmap = nullptr;
    unsigned char* textBackdropBits = nullptr;
    HBRUSH textBackdropBrush = nullptr;
    bool closingText = false;

    // GDI 兜底用笔画蒙版
    HDC maskDc = nullptr;
    HBITMAP maskBitmap = nullptr;
    HGDIOBJ maskOld = nullptr;
    unsigned char* maskBits = nullptr;
    int maskWidth = 0;
    int maskHeight = 0;

    // 放大镜（xrec_ShotLens）
    bool lensEnabled = false;  // 这次会话开不开放大镜（设置里的开关，begin 传入；默认关）
    HWND lens = nullptr;
    bool lensLayered = false;
    bool lensOn = false;
    POINT lensAt = {0, 0};        // 取样取的就是这一点（最近一次的光标位置）
    bool lensRefreshScheduled = false;  // kTimerLensRefresh 现在挂着吗（欠着没欠着由它表达：挂着就欠着）
    int lensRefreshes = 0;        // 测试口（lensRefreshCount）：refreshLens 真正画了几次
    ULONGLONG lensHoldUntil = 0;  // 拖动停了之后留到这个时刻
    bool colorHex = true;
    ULONGLONG lensFlashUntil = 0;
    ULONGLONG lensNoteUntil = 0;
    wchar_t lensNote[kLensNoteChars] = {};
    bool lensNoteError = false;   // lensNote 是「复制失败」那一类（决定说明文字画红还是画绿；不再和中文原文比对）
    bool shiftTap = false;  // 单按 Shift（切色值格式用，设计文档 5.1）

    bool finishing = false;
};

Session g;

void refreshBar();
void layoutBar();
void placeBarWindow();
void closeTextBox(bool commit, bool restoreFocus);
void finish(Action action);
void flushOwedRepaint();

// 工具条上的粗细按钮、落笔时用的是哪一类的值：没选工具或选着橡皮（它没有粗细）时按线的算
board::WidthKind barWidthKind() {
    board::WidthKind kind = board::WidthKind::Line;
    if (g.activeTool >= 0 && g.activeTool < kToolCount) board::kindOf(kBarTools[g.activeTool], &kind);
    return kind;
}

bool empty(const RECT& r) { return r.right <= r.left || r.bottom <= r.top; }

int apart(int a, int b) { return a > b ? a - b : b - a; }

int clampRange(int value, int low, int high) {
    if (value < low) return low;
    if (value > high) return high;
    return value;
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

RECT inflatedRect(RECT r, int by) {
    r.left -= by;
    r.top -= by;
    r.right += by;
    r.bottom += by;
    return r;
}

bool beyond(POINT a, POINT b, int threshold) {
    return apart(a.x, b.x) > threshold || apart(a.y, b.y) > threshold;
}

RECT desktopRect() {
    if (!empty(g_area)) return g_area;
    const int left = GetSystemMetrics(SM_XVIRTUALSCREEN);
    const int top = GetSystemMetrics(SM_YVIRTUALSCREEN);
    return RECT{left, top, left + GetSystemMetrics(SM_CXVIRTUALSCREEN), top + GetSystemMetrics(SM_CYVIRTUALSCREEN)};
}

UINT dpiAt(POINT screen) {
    UINT x = 96, y = 96;
    if (FAILED(GetDpiForMonitor(MonitorFromPoint(screen, MONITOR_DEFAULTTONEAREST), MDT_EFFECTIVE_DPI, &x, &y))) {
        return 96;
    }
    return x ? x : 96;
}

POINT screenPoint(LPARAM lParam) {
    return POINT{GET_X_LPARAM(lParam) + g.left, GET_Y_LPARAM(lParam) + g.top};
}

POINT clampPointToSelection(POINT p) {
    if (empty(g.selection)) return p;
    p.x = clampRange(p.x, g.selection.left, g.selection.right - 1);
    p.y = clampRange(p.y, g.selection.top, g.selection.bottom - 1);
    return p;
}

void logShotFailure(const char* what) {
    char line[160] = {};
    snprintf(line, sizeof(line), "shot: %s FAILED (GetLastError=%lu)", what, GetLastError());
    util::logPrint(line);
}

// 「约束键（Shift）按着吗」只从这里读
bool constraintHeld() {
    if (g_constraint) return g_constraint();
    return (GetKeyState(VK_SHIFT) & 0x8000) != 0;
}

// 「Ctrl 按着吗」只从这里读：键盘快捷键走它，测试能换读法
bool controlHeld() {
    if (g_control) return g_control();
    return (GetKeyState(VK_CONTROL) & 0x8000) != 0;
}

// kTimerLens 通过这里判断 Alt 是否按住。按住时保持显示放大镜，松开后允许收起。
// Alt 的按下和松开走消息（WM_SYSKEYDOWN / UP），只有定时器
// 这一处读真键状态——测试里的 Alt 是合成消息，真键看不见，读法换成测试自己说了算的
bool altHeld() {
    if (g_alt) return g_alt();
    return (GetAsyncKeyState(VK_MENU) & 0x8000) != 0;
}

// ---- 顶层窗口快照与选区点选 ----

struct SnapshotCollector {
    DWORD ownProcess = 0;
    HWND infoDialog = nullptr;
    RECT screen = {0, 0, 0, 0};
};

BOOL CALLBACK collectSnapshotWindow(HWND window, LPARAM param) {
    if (g.windowCount >= kMaxCandidates) return FALSE;
    const SnapshotCollector* col = reinterpret_cast<const SnapshotCollector*>(param);
    DWORD pid = 0;
    GetWindowThreadProcessId(window, &pid);
    if (pid == col->ownProcess && window != col->infoDialog) return TRUE;
    if (!IsWindowVisible(window) || IsIconic(window)) return TRUE;
    if (GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_TRANSPARENT) return TRUE;
    wchar_t className[64] = {};
    GetClassNameW(window, className, 64);
    if (util::isAuxiliaryClass(className)) return TRUE;
    DWORD cloaked = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked) {
        return TRUE;
    }
    RECT bounds = {};
    if (FAILED(DwmGetWindowAttribute(window, DWMWA_EXTENDED_FRAME_BOUNDS, &bounds, sizeof(bounds)))) {
        if (!GetWindowRect(window, &bounds)) return TRUE;
    }
    RECT clipped = {};
    if (!util::normalizeRegion(bounds.left, bounds.top, bounds.right, bounds.bottom, col->screen, kMinSelection,
                               &clipped)) {
        return TRUE;
    }
    g.windows[g.windowCount++] = SnapWindow{clipped, util::isDesktopClass(className)};
    return TRUE;
}

void captureWindowSnapshot(HWND infoDialog) {
    g.windowCount = 0;
    SnapshotCollector col;
    col.ownProcess = GetCurrentProcessId();
    col.infoDialog = infoDialog;
    col.screen = g.screen;
    EnumWindows(collectSnapshotWindow, reinterpret_cast<LPARAM>(&col));
}

bool pickAt(POINT p, RECT* out) {
    if (!out) return false;
    RECT monitor = {};
    if (!util::monitorRectAt(p, &monitor)) monitor = g.screen;
    RECT candidates[kMaxCandidates] = {};
    int candCount = 0;
    bool foundTop = false;
    bool onDesktop = false;
    for (int i = 0; i < g.windowCount; ++i) {
        if (!PtInRect(&g.windows[i].rect, p)) continue;
        if (!foundTop) {
            foundTop = true;
            if (g.windows[i].desktop) onDesktop = true;
        }
        if (!g.windows[i].desktop && candCount < kMaxCandidates) {
            candidates[candCount++] = g.windows[i].rect;
        }
    }
    return util::pickRegion(candidates, candCount, p, onDesktop, g.screen, monitor, kMinSelection, out);
}

// ---- 笔画绘制（展示 DIB 与导出 DIB 共用同一套渲染路径）----

bool isFreehand(board::Tool tool) {
    return tool == board::Tool::Freehand || tool == board::Tool::Highlighter;
}

unsigned char alphaOf(const board::Stroke& stroke) {
    return stroke.tool == board::Tool::Highlighter ? board::kHighlighterAlpha : 255;
}

bool drawable(const board::Stroke& stroke) {
    if (!stroke.alive) return false;
    if (stroke.tool == board::Tool::Text) return stroke.coverage != nullptr && !empty(stroke.textBounds);
    if (stroke.tool == board::Tool::Mosaic) return stroke.cellCount > 0 && stroke.mosaicBlock > 0;
    return stroke.pointCount >= (isFreehand(stroke.tool) ? 1 : 2);
}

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

void drawStrokeRangeD2D(theme::Canvas& canvas, const RECT& area, int fromIndex, int toIndex) {
    for (int i = fromIndex; i < toIndex; ++i) {
        const board::Stroke& stroke = g.table.at(i);
        RECT overlap = {};
        if (!drawable(stroke) || stroke.tool == board::Tool::Text
            || !IntersectRect(&overlap, &stroke.bounds, &area)) {
            continue;
        }
        const int width = board::widthOf(stroke);
        if (stroke.tool == board::Tool::Mosaic) {
            const int block = stroke.mosaicBlock;
            for (int c = 0; c < stroke.cellCount; ++c) {
                const board::MosaicCell& cell = stroke.cells[c];
                const RECT r = {cell.gx * block, cell.gy * block, (cell.gx + 1) * block, (cell.gy + 1) * block};
                RECT cellOv = {};
                if (IntersectRect(&cellOv, &r, &area)) {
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
            canvas.strokePath(stroke.points, stroke.pointCount, width, stroke.color, alphaOf(stroke));
        }
    }
}

void blendTextStrokeOn(unsigned char* bits, int stride, int originX, int originY, const board::Stroke& stroke,
                       const RECT& clipScreen) {
    RECT overlap = {};
    if (!IntersectRect(&overlap, &stroke.textBounds, &clipScreen)) return;
    const int textWidth = stroke.textBounds.right - stroke.textBounds.left;
    const int srcX = overlap.left - stroke.textBounds.left;
    const int srcY = overlap.top - stroke.textBounds.top;
    const unsigned char* mask = stroke.coverage + (size_t)srcY * textWidth + srcX;
    board::blendMask(bits, stride, mask, textWidth, overlap.right - overlap.left, overlap.bottom - overlap.top,
                     overlap.left - originX, overlap.top - originY, stroke.color, 255);
}

void ensureMask(int width, int height) {
    if (g.maskDc && g.maskWidth >= width && g.maskHeight >= height) return;
    const int nextWidth = width > g.maskWidth ? width : g.maskWidth;
    const int nextHeight = height > g.maskHeight ? height : g.maskHeight;
    if (g.maskDc) {
        if (g.maskOld) SelectObject(g.maskDc, g.maskOld);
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

void drawPlainStrokeOn(unsigned char* bits, int bmpStride, const board::Stroke& stroke, const RECT& local, int width,
                       int height) {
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
    GdiFlush();
    for (int y = 0; y < height; ++y) {
        unsigned char* row = g.maskBits + (size_t)y * maskStride;
        for (int x = 0; x < width; ++x) row[x] = row[x * 4];
    }
    board::blendMask(bits, bmpStride, g.maskBits, maskStride, width, height, local.left, local.top, stroke.color,
                     alphaOf(stroke));
    SelectObject(g.maskDc, oldPen);
    DeleteObject(pen);
}

void drawPlainMosaicOn(unsigned char* bits, int bmpStride, int originX, int originY, const board::Stroke& stroke,
                       const RECT& clipScreen) {
    const int block = stroke.mosaicBlock;
    for (int c = 0; c < stroke.cellCount; ++c) {
        const board::MosaicCell& cell = stroke.cells[c];
        const RECT r = {cell.gx * block, cell.gy * block, (cell.gx + 1) * block, (cell.gy + 1) * block};
        RECT ov = {};
        if (!IntersectRect(&ov, &r, &clipScreen)) continue;
        const unsigned char b = (unsigned char)((cell.color >> 16) & 0xFF);
        const unsigned char gr = (unsigned char)((cell.color >> 8) & 0xFF);
        const unsigned char red = (unsigned char)(cell.color & 0xFF);
        for (int y = ov.top; y < ov.bottom; ++y) {
            unsigned char* row = bits + (size_t)(y - originY) * bmpStride;
            for (int x = ov.left; x < ov.right; ++x) {
                unsigned char* px = row + (size_t)(x - originX) * 4;
                px[0] = b;
                px[1] = gr;
                px[2] = red;
                px[3] = 255;
            }
        }
    }
}

void copyOrigRectTo(unsigned char* dstBits, int dstStride, int dstOriginX, int dstOriginY, const RECT& screenArea) {
    if (!g.origBits || !dstBits) return;
    RECT clipped = {};
    if (!IntersectRect(&clipped, &screenArea, &g.screen)) return;
    const int srcStride = g.width * 4;
    const int wBytes = (clipped.right - clipped.left) * 4;
    for (int y = clipped.top; y < clipped.bottom; ++y) {
        const unsigned char* src = g.origBits + (size_t)(y - g.top) * srcStride + (size_t)(clipped.left - g.left) * 4;
        unsigned char* dst = dstBits + (size_t)(y - dstOriginY) * dstStride + (size_t)(clipped.left - dstOriginX) * 4;
        memcpy(dst, src, (size_t)wBytes);
    }
}

void drawPlainOn(unsigned char* bits, int bmpStride, int originX, int originY, const RECT& local,
                 const RECT& clipScreen) {
    const int width = local.right - local.left;
    const int height = local.bottom - local.top;
    bool maskReady = false;
    HGDIOBJ oldBrush = nullptr;
    for (int i = 0; i < g.table.count(); ++i) {
        const board::Stroke& stroke = g.table.at(i);
        RECT overlap = {};
        if (!drawable(stroke) || !IntersectRect(&overlap, &stroke.bounds, &clipScreen)) continue;
        if (stroke.tool == board::Tool::Text) {
            blendTextStrokeOn(bits, bmpStride, originX, originY, stroke, clipScreen);
            continue;
        }
        if (stroke.tool == board::Tool::Mosaic) {
            drawPlainMosaicOn(bits, bmpStride, originX, originY, stroke, clipScreen);
            continue;
        }
        if (!maskReady) {
            ensureMask(width, height);
            if (!g.maskDc) continue;
            SetViewportOrgEx(g.maskDc, -clipScreen.left, -clipScreen.top, nullptr);
            oldBrush = SelectObject(g.maskDc, GetStockObject(NULL_BRUSH));
            maskReady = true;
        }
        drawPlainStrokeOn(bits, bmpStride, stroke, local, width, height);
    }
    if (maskReady) {
        SelectObject(g.maskDc, oldBrush);
        SetViewportOrgEx(g.maskDc, 0, 0, nullptr);
    }
}

// 在目标 DIB（原点为屏幕坐标 originX, originY）的 clipScreen 区域上按表顺序叠加全部存活笔画
void renderStrokesOnDib(HDC dc, unsigned char* bits, int bmpW, int originX, int originY, const RECT& clipScreen) {
    const int count = g.table.count();
    bool any = false;
    for (int i = 0; i < count; ++i) {
        const board::Stroke& stroke = g.table.at(i);
        RECT overlap = {};
        if (drawable(stroke) && IntersectRect(&overlap, &stroke.bounds, &clipScreen)) {
            any = true;
            break;
        }
    }
    if (!any) return;
    const RECT local = {clipScreen.left - originX, clipScreen.top - originY, clipScreen.right - originX,
                        clipScreen.bottom - originY};
    const int bmpStride = bmpW * 4;
    bool d2dFailed = false;
    if (theme::available()) {
        int runStart = -1;
        int runEnd = -1;
        auto flushRun = [&]() -> bool {
            if (runStart < 0) return true;
            const int start = runStart;
            const int end = runEnd;
            runStart = -1;
            runEnd = -1;
            return theme::paintDib(dc, local, 96, [&](theme::Canvas& canvas) {
                canvas.setOrigin(clipScreen.left, clipScreen.top);
                drawStrokeRangeD2D(canvas, clipScreen, start, end);
            });
        };
        for (int i = 0; i < count; ++i) {
            const board::Stroke& stroke = g.table.at(i);
            RECT overlap = {};
            if (!drawable(stroke) || !IntersectRect(&overlap, &stroke.bounds, &clipScreen)) continue;
            if (stroke.tool == board::Tool::Text) {
                if (!flushRun()) {
                    d2dFailed = true;
                    break;
                }
                blendTextStrokeOn(bits, bmpStride, originX, originY, stroke, clipScreen);
            } else {
                if (runStart < 0) runStart = i;
                runEnd = i + 1;
            }
        }
        if (!d2dFailed && !flushRun()) d2dFailed = true;
    } else {
        d2dFailed = true;
    }
    if (d2dFailed) {
        // Direct2D 中途失败时先恢复底图再走 GDI 兜底，避免残留半截笔画
        copyOrigRectTo(bits, bmpStride, originX, originY, clipScreen);
        drawPlainOn(bits, bmpStride, originX, originY, local, clipScreen);
    }
}

// ---- 展示视图渲染（压暗遮罩 + 原图选区 + 标注 + 边框 + 取景框 + 尺寸徽章）----

void formatSizeText(const RECT& sel, wchar_t* buf, size_t bufChars) {
    _snwprintf_s(buf, bufChars, _TRUNCATE, L"%ld × %ld", (long)(sel.right - sel.left), (long)(sel.bottom - sel.top));
}

RECT sizeBadgeScreenRect(const RECT& sel, UINT dpi) {
    if (empty(sel)) return RECT{0, 0, 0, 0};
    wchar_t text[48] = {};
    formatSizeText(sel, text, 48);
    const theme::Extent ext = theme::measure(text, -1, theme::Font::Body, dpi);
    const int padX = theme::scale(dpi, 8);
    const int padY = theme::scale(dpi, 4);
    const int gap = theme::scale(dpi, 6);
    const int w = ext.width + padX * 2;
    const int h = ext.height + padY * 2;
    int x = sel.left;
    int y = sel.top - gap - h;
    if (y < g.screen.top + 2) {
        x = sel.left + theme::scale(dpi, 8);
        y = sel.top + theme::scale(dpi, 8);
    }
    RECT badge = {x, y, x + w, y + h};
    board::clampRectInto(&badge, g.screen);
    return badge;
}

void fillSolidPixels(unsigned char* bits, int stride, const RECT& localArea, COLORREF color) {
    if (empty(localArea)) return;
    const unsigned char b = (unsigned char)((color >> 16) & 0xFF);
    const unsigned char gr = (unsigned char)((color >> 8) & 0xFF);
    const unsigned char r = (unsigned char)(color & 0xFF);
    for (int y = localArea.top; y < localArea.bottom; ++y) {
        unsigned char* row = bits + (size_t)y * stride + (size_t)localArea.left * 4;
        for (int x = localArea.left; x < localArea.right; ++x, row += 4) {
            row[0] = b;
            row[1] = gr;
            row[2] = r;
            row[3] = 255;
        }
    }
}

void drawSelectionBorderOnView(const RECT& clippedScreen) {
    if (empty(g.selection)) return;
    const int borderW = util::kOverlayBorder;
    const RECT outer = inflatedRect(g.selection, borderW);
    const RECT strips[4] = {
        {outer.left, outer.top, outer.right, g.selection.top},
        {outer.left, g.selection.bottom, outer.right, outer.bottom},
        {outer.left, g.selection.top, g.selection.left, g.selection.bottom},
        {g.selection.right, g.selection.top, outer.right, g.selection.bottom},
    };
    const COLORREF accent = theme::colors().accent;
    const int stride = g.width * 4;
    for (int i = 0; i < 4; ++i) {
        RECT ov = {};
        if (!IntersectRect(&ov, &strips[i], &clippedScreen)) continue;
        const RECT local = {ov.left - g.left, ov.top - g.top, ov.right - g.left, ov.bottom - g.top};
        fillSolidPixels(g.viewBits, stride, local, accent);
    }
}

int drawViewfinderOnView(const RECT& clippedScreen) {
    if (empty(g.selection)) return 0;
    const UINT dpi = dpiAt(POINT{g.selection.left, g.selection.top});
    const int arm = theme::scale(dpi, util::kViewfinderArm);
    const int bw = theme::scale(dpi, util::kViewfinderWidth);
    const int radius = theme::scale(dpi, util::kViewfinderRadius);
    RECT selLocal = g.selection;
    OffsetRect(&selLocal, -g.left, -g.top);
    RECT corners[4] = {};
    if (!util::viewfinderCorners(selLocal, arm, bw, corners)) return 0;

    RECT vfScreen = inflatedRect(g.selection, bw);
    RECT ovScreen = {};
    if (!IntersectRect(&ovScreen, &vfScreen, &clippedScreen)) return bw;
    const RECT ovLocal = {ovScreen.left - g.left, ovScreen.top - g.top, ovScreen.right - g.left,
                          ovScreen.bottom - g.top};
    const COLORREF accent = theme::colors().accent;
    const theme::Corner sides[4] = {theme::Corner::TopLeft, theme::Corner::TopRight, theme::Corner::BottomRight,
                                    theme::Corner::BottomLeft};
    const bool painted = theme::paintDib(g.viewDc, ovLocal, dpi, [&](theme::Canvas& canvas) {
        canvas.setOrigin(ovLocal.left, ovLocal.top);
        for (int i = 0; i < 4; ++i) canvas.bracket(corners[i], bw, radius, sides[i], accent);
    });
    if (!painted) {
        // GDI 兜底：每个角画横竖两条 L 形臂
        const int stride = g.width * 4;
        for (int i = 0; i < 4; ++i) {
            const RECT& c = corners[i];
            RECT horiz = {};
            RECT vert = {};
            if (i == 0) {
                horiz = {c.left, c.top, c.right, c.top + bw};
                vert = {c.left, c.top, c.left + bw, c.bottom};
            } else if (i == 1) {
                horiz = {c.left, c.top, c.right, c.top + bw};
                vert = {c.right - bw, c.top, c.right, c.bottom};
            } else if (i == 2) {
                horiz = {c.left, c.bottom - bw, c.right, c.bottom};
                vert = {c.right - bw, c.top, c.right, c.bottom};
            } else {
                horiz = {c.left, c.bottom - bw, c.right, c.bottom};
                vert = {c.left, c.top, c.left + bw, c.bottom};
            }
            RECT hClip = {};
            RECT vClip = {};
            if (IntersectRect(&hClip, &horiz, &ovLocal)) fillSolidPixels(g.viewBits, stride, hClip, accent);
            if (IntersectRect(&vClip, &vert, &ovLocal)) fillSolidPixels(g.viewBits, stride, vClip, accent);
        }
    }
    return bw;
}

void drawSizeBadgeOnView(const RECT& badgeScreen, UINT dpi) {
    if (empty(badgeScreen)) return;
    wchar_t text[48] = {};
    formatSizeText(g.selection, text, 48);
    RECT local = badgeScreen;
    OffsetRect(&local, -g.left, -g.top);
    const theme::Palette& palette = theme::colors();
    const int radius = theme::scale(dpi, 6);
    const int unit = theme::scale(dpi, 1) > 1 ? theme::scale(dpi, 1) : 1;
    const bool painted = theme::paint(g.viewDc, local, dpi, [&](theme::Canvas& canvas) {
        const RECT box = {0, 0, local.right - local.left, local.bottom - local.top};
        canvas.fillRound(box, radius, palette.card);
        canvas.strokeRound(box, radius, unit, palette.floatLine);
        canvas.text(text, -1, box, theme::Font::Body, palette.ink, theme::Align::Center);
    });
    if (!painted) {
        FillRect(g.viewDc, &local, theme::solidBrush(palette.card));
        FrameRect(g.viewDc, &local, theme::solidBrush(palette.floatLine));
        const HFONT font = util::messageFont(dpi);
        const HGDIOBJ oldFont = font ? SelectObject(g.viewDc, font) : nullptr;
        SetBkMode(g.viewDc, TRANSPARENT);
        SetTextColor(g.viewDc, palette.ink);
        RECT box = local;
        DrawTextW(g.viewDc, text, -1, &box, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        if (oldFont) SelectObject(g.viewDc, oldFont);
    }
}

void renderAreaToView(const RECT& areaScreen) {
    if (!g.origBits || !g.viewBits || !g.viewDc) return;
    RECT clipped = {};
    if (!IntersectRect(&clipped, &areaScreen, &g.screen)) return;
    const UINT selDpi = !empty(g.selection) ? dpiAt(POINT{g.selection.left, g.selection.top}) : 96;
    const RECT badgeScreen = sizeBadgeScreenRect(g.selection, selDpi);
    // 若重画区触及尺寸徽章，扩进整个徽章矩形，避免圆角边框被裁断
    RECT badgeOv = {};
    if (!empty(badgeScreen) && IntersectRect(&badgeOv, &badgeScreen, &clipped)) {
        unite(&clipped, badgeScreen);
        IntersectRect(&clipped, &clipped, &g.screen);
    }

    const int stride = g.width * 4;
    const int keep = 255 - util::kOverlayAlpha;
    const int lx0 = clipped.left - g.left;
    const int ly0 = clipped.top - g.top;
    const int lx1 = clipped.right - g.left;
    const int ly1 = clipped.bottom - g.top;

    // 1. 先铺压暗的定格底图
    for (int y = ly0; y < ly1; ++y) {
        const unsigned char* src = g.origBits + (size_t)y * stride + (size_t)lx0 * 4;
        unsigned char* dst = g.viewBits + (size_t)y * stride + (size_t)lx0 * 4;
        for (int x = lx0; x < lx1; ++x, src += 4, dst += 4) {
            dst[0] = (unsigned char)((src[0] * keep + 127) / 255);
            dst[1] = (unsigned char)((src[1] * keep + 127) / 255);
            dst[2] = (unsigned char)((src[2] * keep + 127) / 255);
            dst[3] = 255;
        }
    }

    // 2. 选区内恢复原图并叠加全部存活笔画
    int vfReach = 0;
    if (!empty(g.selection)) {
        RECT selOverlap = {};
        if (IntersectRect(&selOverlap, &clipped, &g.selection)) {
            copyOrigRectTo(g.viewBits, stride, g.left, g.top, selOverlap);
            renderStrokesOnDib(g.viewDc, g.viewBits, g.width, g.left, g.top, selOverlap);
        }
        // 3. 选区 2px 强调色外框与四角取景框
        drawSelectionBorderOnView(clipped);
        vfReach = drawViewfinderOnView(clipped);
        // 4. 尺寸徽章
        if (!empty(badgeScreen) && IntersectRect(&badgeOv, &badgeScreen, &clipped)) {
            drawSizeBadgeOnView(badgeScreen, selDpi);
        }
    }

    g.paintedSelection = g.selection;
    g.paintedLabel = badgeScreen;
    g.paintedReach = vfReach > util::kOverlayBorder ? vfReach : util::kOverlayBorder;

    if (g.window) {
        const RECT invalidLocal = {lx0, ly0, lx1, ly1};
        InvalidateRect(g.window, &invalidLocal, FALSE);
    }
}

void owe(const RECT& rect) {
    if (empty(rect)) return;
    unite(&g.owed, rect);
    if (g.repaintScheduled || !g.window) return;
    g.repaintScheduled = SetTimer(g.window, kTimerRepaint, kRepaintMs, nullptr) != 0;
    if (!g.repaintScheduled) flushOwedRepaint();
}

void oweSelectionChange() {
    g.selectionDirty = true;
    if (g.repaintScheduled || !g.window) return;
    g.repaintScheduled = SetTimer(g.window, kTimerRepaint, kRepaintMs, nullptr) != 0;
    if (!g.repaintScheduled) flushOwedRepaint();
}

void flushOwedRepaint() {
    if (g.window) KillTimer(g.window, kTimerRepaint);
    g.repaintScheduled = false;
    RECT dirty = g.owed;
    g.owed = RECT{0, 0, 0, 0};
    const bool selChanged = g.selectionDirty;
    if (g.selectionDirty) {
        g.selectionDirty = false;
        if (!empty(g.paintedSelection)) unite(&dirty, inflatedRect(g.paintedSelection, g.paintedReach));
        if (!empty(g.paintedLabel)) unite(&dirty, g.paintedLabel);
        if (!empty(g.selection)) {
            const UINT dpi = dpiAt(POINT{g.selection.left, g.selection.top});
            const int bw = theme::scale(dpi, util::kViewfinderWidth);
            const int reach = bw > util::kOverlayBorder ? bw : util::kOverlayBorder;
            unite(&dirty, inflatedRect(g.selection, reach));
            unite(&dirty, sizeBadgeScreenRect(g.selection, dpi));
        }
    }
    if (!empty(dirty)) {
        renderAreaToView(dirty);
        if (selChanged && g.phase == Phase::Editing && g.bar && IsWindowVisible(g.bar)) {
            placeBarWindow();
        }
    }
}

// ---- 标注绘制交互（9 种工具）----

RECT segmentBox(POINT a, POINT b, int reach) {
    RECT box = {0, 0, 0, 0};
    const POINT both[2] = {a, b};
    board::polylineBounds(both, 2, reach, &box);
    return box;
}

// 移动、改色和粗细只认当前工具画的最后一笔。取消选中工具时仍可调选区或预设下一笔。
int editTarget() {
    if (g.activeTool < 0 || g.activeTool >= kToolCount) return -1;
    return board::widthTarget(g.table, kBarTools[g.activeTool]);
}

board::DragPart strokePartAt(int index, POINT p) {
    if (index < 0 || g.textWindow || g.current >= 0 || constraintHeld() || !PtInRect(&g.selection, p))
        return board::DragPart::None;
    const board::Stroke& stroke = g.table.at(index);
    const RECT around = inflatedRect(stroke.bounds, board::scaleFor(stroke.dpi, board::kEraserReach));
    return PtInRect(&around, p) ? board::dragPartAt(stroke, p) : board::DragPart::None;
}

void dragStrokeTo(POINT p) {
    const POINT delta = {p.x - g.anchor.x, p.y - g.anchor.y};
    RECT dirty = {};
    if (g.dragPart == board::DragPart::Body) {
        if (g.table.moveStroke(g.current, g.moveStart, delta, g.selection, &dirty)) owe(dirty);
    } else {
        const POINT point = {g.endpointStart.x + delta.x, g.endpointStart.y + delta.y};
        if (g.table.moveEndpoint(g.current, g.dragPart, clampPointToSelection(point), &dirty)) owe(dirty);
    }
}

void beginStroke(POINT p) {
    if (g.activeTool < 0 || g.activeTool >= kToolCount) return;
    const board::Tool tool = kBarTools[g.activeTool];
    if (tool == board::Tool::Mosaic) {
        const UINT dpi = dpiAt(p);
        int blockPx = board::scaleFor(dpi, board::kMosaicBlock);
        if (blockPx < 4) blockPx = 4;
        g.current = g.table.addMosaic(g.widths.value[(int)board::WidthKind::Mosaic], dpi, blockPx);
        if (g.current < 0) return;
        g.last = p;
        SetCapture(g.window);
        RECT dirty = {0, 0, 0, 0};
        g.table.paintMosaic(g.current, p, p, g.origBits, g.screen, g.selection, &dirty);
        owe(dirty);
        return;
    }
    g.current = g.table.add(tool, g.color, g.widths.value[(int)barWidthKind()], dpiAt(p));
    if (g.current < 0) return;
    if (!g.table.appendPoint(g.current, p)) {
        g.table.discard(g.current);
        g.current = -1;
        return;
    }
    g.last = p;
    SetCapture(g.window);
    if (isFreehand(tool)) owe(g.table.at(g.current).bounds);
}

void moveStrokeTo(POINT p) {
    const board::Stroke& stroke = g.table.at(g.current);
    if (stroke.tool == board::Tool::Mosaic) {
        if (p.x == g.last.x && p.y == g.last.y) return;
        RECT dirty = {};
        g.table.paintMosaic(g.current, g.last, p, g.origBits, g.screen, g.selection, &dirty);
        owe(dirty);
        g.last = p;
        return;
    }
    if (isFreehand(stroke.tool)) {
        if (p.x == g.last.x && p.y == g.last.y) return;
        const RECT added = segmentBox(g.last, p, board::reachOf(stroke));
        if (g.table.appendPoint(g.current, p)) {
            owe(added);
            g.last = p;
        }
    } else {
        const RECT previous = stroke.bounds;
        // 约束键按着时终点先吸附
        const POINT target =
            constraintHeld() ? board::constrainPoint(stroke.tool, stroke.points[0], p) : p;
        if (g.table.moveLastPoint(g.current, target)) {
            RECT dirty = previous;
            unite(&dirty, g.table.at(g.current).bounds);
            owe(dirty);
            g.last = p;
        }
    }
}

void eraseAlong(POINT from, POINT to) {
    const int reach = board::scaleFor(dpiAt(to), board::kEraserReach);
    const int dx = to.x - from.x;
    const int dy = to.y - from.y;
    const int length = apart(to.x, from.x) > apart(to.y, from.y) ? apart(to.x, from.x) : apart(to.y, from.y);
    const int step = reach / 2 > 0 ? reach / 2 : 1;
    RECT dirty = {0, 0, 0, 0};
    for (int at = 0; at <= length; at += step) {
        const int t = at + step > length ? length : at;
        const POINT p = {from.x + dx * t / (length > 0 ? length : 1), from.y + dy * t / (length > 0 ? length : 1)};
        for (int i = 0; i < g.table.count(); ++i) {
            const board::Stroke& stroke = g.table.at(i);
            if (!drawable(stroke)) continue;
            RECT around = stroke.bounds;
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

void endStroke() {
    if (g.dragPart != board::DragPart::None) {
        // 这笔已经入栈，不能再当新笔提交。先清状态再释放捕获。
        g.dragPart = board::DragPart::None;
        g.current = -1;
        flushOwedRepaint();
    }
    if (g.erasing) {
        g.erasing = false;
        if (g.eraseCount > 0) g.table.pushRemove(g.erased, g.eraseCount);
        g.eraseCount = 0;
    }
    if (g.current >= 0) {
        const board::Stroke& stroke = g.table.at(g.current);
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
            g.table.pushAdd(g.current);
        }
        g.current = -1;
    }
    if (g.window && GetCapture() == g.window) ReleaseCapture();
    refreshBar();
}

void undo() {
    if (!g.window || g.current >= 0 || g.erasing) return;
    closeTextBox(true, true);
    RECT dirty = {0, 0, 0, 0};
    if (g.table.undo(&dirty)) {
        owe(dirty);
        refreshBar();
    }
}

void redo() {
    if (!g.window || g.current >= 0 || g.erasing) return;
    closeTextBox(true, true);
    RECT dirty = {0, 0, 0, 0};
    if (g.table.redo(&dirty)) {
        owe(dirty);
        refreshBar();
    }
}

void clearAnnotations() {
    if (!g.window || g.current >= 0 || g.erasing) return;
    closeTextBox(true, true);
    RECT dirty = {0, 0, 0, 0};
    if (g.table.clear(&dirty)) {
        owe(dirty);
        refreshBar();
    }
}

// ---- 原地文字框（xrec_ShotText：直接从定格底图裁透明背景）----

bool isTextSpace(wchar_t ch) {
    return ch == L' ' || ch == L'\t' || ch == L'\r' || ch == L'\n';
}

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

void closeTextBox(bool commit, bool restoreFocus) {
    if (!g.textWindow || g.closingText) return;
    g.closingText = true;

    if (commit && g.textEdit && g.textBackdropBits) {
        wchar_t buf[kMaxTextChars + 4] = {};
        int len = GetWindowTextW(g.textEdit, buf, kMaxTextChars + 4);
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
                        util::detail::freeObject(coverage);
                    }
                    DeleteObject(bmp);
                    DeleteDC(dc);
                    if (index >= 0) {
                        g.table.pushAdd(index);
                        renderAreaToView(bounds);
                        if (g.window) UpdateWindow(g.window);
                    }
                } else {
                    logShotFailure("drawing text onto backdrop");
                    if (bmp) DeleteObject(bmp);
                    if (dc) DeleteDC(dc);
                }
            }
        }
    }

    const HWND tw = g.textWindow;
    g.textWindow = nullptr;
    g.textEdit = nullptr;
    DestroyWindow(tw);
    releaseTextResources();
    g.closingText = false;

    if (restoreFocus && g.window && IsWindow(g.window)) {
        SetFocus(g.window);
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
            releaseTextResources();
        }
        return 0;
    default:
        break;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

void openTextBox(POINT p) {
    if (empty(g.selection) || !g.origBits) return;
    if (g.textWindow) closeTextBox(true, false);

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
    const int selRightLimit = g.selection.right - rightPad > g.selection.left + 16 ? g.selection.right - rightPad
                                                                                   : g.selection.right;
    int x = p.x;
    if (selRightLimit - x < minW) x = selRightLimit - minW;
    if (x < g.selection.left) x = g.selection.left;
    int y = p.y;
    if (y + lineH > g.selection.bottom) y = g.selection.bottom - lineH;
    if (y < g.selection.top) y = g.selection.top;
    const int w = selRightLimit - x;
    const int h = (y + lineH <= g.selection.bottom) ? lineH : (g.selection.bottom - y);
    if (w < 8 || h < 4) return;

    // 直接从定格底图 origBits 裁出编辑框底图做成图案刷子（无需二次抓屏）
    BITMAPINFO info = {};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = w;
    info.bmiHeader.biHeight = -h;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    g.textBackdropBitmap =
        CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, reinterpret_cast<void**>(&g.textBackdropBits), nullptr, 0);
    if (!g.textBackdropBitmap || !g.textBackdropBits) {
        logShotFailure("creating text box backdrop DIB");
        releaseTextResources();
        return;
    }
    const RECT stripScreen = {x, y, x + w, y + h};
    copyOrigRectTo(g.textBackdropBits, w * 4, x, y, stripScreen);
    g.textBackdropBrush = CreatePatternBrush(g.textBackdropBitmap);
    if (!g.textBackdropBrush) {
        logShotFailure("creating text box backdrop brush");
        releaseTextResources();
        return;
    }

    const HINSTANCE hInst = GetModuleHandleW(nullptr);
    WNDCLASSW klass = {};
    klass.lpfnWndProc = textProc;
    klass.hInstance = hInst;
    klass.hCursor = LoadCursorW(nullptr, IDC_IBEAM);
    klass.lpszClassName = kTextClass;
    if (!RegisterClassW(&klass) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        logShotFailure("registering text box window class");
        releaseTextResources();
        return;
    }

    g.textRect = stripScreen;
    g.textDpi = dpi;
    g.textSize96 = size96;
    g.textColor = g.color;

    g.textWindow = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, kTextClass, L"", WS_POPUP, x, y, w, h, g.window,
                                   nullptr, hInst, nullptr);
    if (!g.textWindow) {
        logShotFailure("creating text box window");
        releaseTextResources();
        return;
    }
    g.textEdit = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_LEFT | ES_AUTOHSCROLL, 0, 0, w, h,
                                 g.textWindow, nullptr, hInst, nullptr);
    if (!g.textEdit) {
        logShotFailure("creating text box edit control");
        g.closingText = true;
        const HWND tw = g.textWindow;
        g.textWindow = nullptr;
        DestroyWindow(tw);
        releaseTextResources();
        g.closingText = false;
        return;
    }
    if (font) SendMessageW(g.textEdit, WM_SETFONT, (WPARAM)font, FALSE);
    SendMessageW(g.textEdit, EM_SETLIMITTEXT, kMaxTextChars, 0);
    // EM_SETMARGINS 必须在 WM_SETFONT 之后发
    SendMessageW(g.textEdit, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(0, 0));
    if (!SetWindowSubclass(g.textEdit, editSubclassProc, 1, 0)) {
        logShotFailure("subclassing text box edit control");
        g.closingText = true;
        const HWND tw = g.textWindow;
        g.textWindow = nullptr;
        g.textEdit = nullptr;
        DestroyWindow(tw);
        releaseTextResources();
        g.closingText = false;
        return;
    }

    ShowWindow(g.textWindow, SW_SHOW);
    SetFocus(g.textEdit);
}

// ---- 浮动工具条（xrec_ShotBar，固定两行 22 按钮，96 DPI 550 × 80）----

int barScale(UINT dpi, int value96) {
    return theme::scale(dpi ? dpi : 96, value96);
}

UINT barDpi() {
    const UINT dpi = g.bar ? GetDpiForWindow(g.bar) : 96;
    return dpi ? dpi : 96;
}

bool isBarButtonEnabled(int index) {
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

void barButtonStyle(int index, const theme::Palette& palette, bool* hasFillOut, COLORREF* fillOut, COLORREF* iconOut) {
    const bool enabled = isBarButtonEnabled(index);
    const bool hover = enabled && g.barHover == index;
    const bool pressed = enabled && g.barPressed == index;
    const bool selected = (index >= 0 && index < kToolCount && g.activeTool == index);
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

void drawBarIconD2D(theme::Canvas& canvas, int index, const RECT& box, UINT dpi, COLORREF color) {
    const int lineW = barScale(dpi, 2) > 1 ? barScale(dpi, 2) : 1;
    const int thinW = barScale(dpi, 1) > 1 ? barScale(dpi, 1) : 1;
    auto pt = [&](int x, int y) { return iconPoint(box, x, y); };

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
    case kSaveBtn: {  // 存成 PNG
        const POINT stem[2] = {pt(8, 2), pt(8, 10)};
        const POINT head[3] = {pt(5, 7), pt(8, 10), pt(11, 7)};
        const POINT tray[4] = {pt(3, 10), pt(3, 13), pt(13, 13), pt(13, 10)};
        canvas.strokePath(stem, 2, lineW, color, 255);
        canvas.strokePath(head, 3, lineW, color, 255);
        canvas.strokePath(tray, 4, thinW, color, 255);
        break;
    }
    case kCopyBtn: {  // 复制（完成）
        const POINT back[3] = {pt(6, 2), pt(13, 2), pt(13, 10)};
        const POINT tl = pt(3, 5);
        const POINT br = pt(10, 14);
        canvas.strokePath(back, 3, thinW, color, 255);
        canvas.strokeRound(RECT{tl.x, tl.y, br.x, br.y}, barScale(dpi, 1), thinW, color);
        break;
    }
    case kCloseBtn: {  // 关闭 ×
        const POINT diagA[2] = {pt(4, 4), pt(12, 12)};
        const POINT diagB[2] = {pt(12, 4), pt(4, 12)};
        canvas.strokePath(diagA, 2, lineW, color, 255);
        canvas.strokePath(diagB, 2, lineW, color, 255);
        break;
    }
    case kPinBtn: {  // 贴图（图钉：圆头 + 一小段锥体 + 针）
        canvas.fillEllipse(RECT{pt(4, 2).x, pt(4, 2).y, pt(12, 8).x, pt(12, 8).y}, color);
        canvas.fillTriangle(pt(5, 8), pt(11, 8), pt(8, 12), color);
        const POINT needle[2] = {pt(8, 12), pt(8, 15)};
        canvas.strokePath(needle, 2, lineW, color, 255);
        break;
    }
    default:
        break;
    }
}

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

void paintBarIconPlain(HDC dc, int index, const RECT& box, UINT dpi, COLORREF color) {
    const int lineW = barScale(dpi, 2) > 1 ? barScale(dpi, 2) : 1;
    const int thinW = barScale(dpi, 1) > 1 ? barScale(dpi, 1) : 1;
    auto pt = [&](int x, int y) { return iconPoint(box, x, y); };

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
    case 7: {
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
    case kSaveBtn: {
        const POINT stem[2] = {pt(8, 2), pt(8, 10)};
        const POINT head[3] = {pt(5, 7), pt(8, 10), pt(11, 7)};
        const POINT tray[4] = {pt(3, 10), pt(3, 13), pt(13, 13), pt(13, 10)};
        gdiStrokePolyline(dc, stem, 2, lineW, color);
        gdiStrokePolyline(dc, head, 3, lineW, color);
        gdiStrokePolyline(dc, tray, 4, thinW, color);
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
    case kCloseBtn: {
        const POINT diagA[2] = {pt(4, 4), pt(12, 12)};
        const POINT diagB[2] = {pt(12, 4), pt(4, 12)};
        gdiStrokePolyline(dc, diagA, 2, lineW, color);
        gdiStrokePolyline(dc, diagB, 2, lineW, color);
        break;
    }
    case kPinBtn: {  // 贴图（图钉）
        const HGDIOBJ oldPen = SelectObject(dc, GetStockObject(NULL_PEN));
        const COLORREF oldBrushColor = SetDCBrushColor(dc, color);
        const HGDIOBJ oldBrush = SelectObject(dc, GetStockObject(DC_BRUSH));
        const POINT headTl = pt(4, 2);
        const POINT headBr = pt(12, 8);
        Ellipse(dc, headTl.x, headTl.y, headBr.x + 1, headBr.y + 1);
        SelectObject(dc, oldBrush);
        SetDCBrushColor(dc, oldBrushColor);
        SelectObject(dc, oldPen);
        gdiFillTriangle(dc, pt(5, 8), pt(11, 8), pt(8, 12), color);
        const POINT needle[2] = {pt(8, 12), pt(8, 15)};
        gdiStrokePolyline(dc, needle, 2, lineW, color);
        break;
    }
    default:
        break;
    }
}

// 工具条右下角的提示：刚滚过或点过粗细按钮的两秒里是「线宽 8 像素」，不然是原来那句（文案走 i18n，跟随语言）
const wchar_t* barHintText() {
    if (g.widthFeedbackValue > 0) {
        static wchar_t hint[64] = {};
        board::describeWidth(g.widthFeedbackKind, g.widthFeedbackValue, hint, 64);
        return hint;
    }
    return i18n::tr(i18n::Id::ShotBarHint);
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
        barButtonStyle(i, palette, &hasFill, &fillColor, &iconColor);
        if (hasFill) canvas.fillRound(btn, btnRadius, fillColor);

        if (i < kColorFirst) {
            drawBarIconD2D(canvas, i, iconBox(btn, dpi), dpi, iconColor);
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

    canvas.text(barHintText(), -1, g.barHint, theme::Font::Caption, palette.ink2, theme::Align::Right);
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
        barButtonStyle(i, palette, &hasFill, &fillColor, &iconColor);
        if (hasFill) FillRect(dc, &btn, theme::solidBrush(fillColor));

        if (i < kColorFirst) {
            paintBarIconPlain(dc, i, iconBox(btn, dpi), dpi, iconColor);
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

    const HFONT captionFont = util::messageFont(dpi, 11, false);
    const HGDIOBJ oldFont = captionFont ? SelectObject(dc, captionFont) : nullptr;
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, palette.ink2);
    RECT hintRect = g.barHint;
    DrawTextW(dc, barHintText(), -1, &hintRect,
              DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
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
    for (int i = kPinBtn; i <= kCloseBtn; ++i) {
        g.barButtons[i] = RECT{x, y1, x + btnW, y1 + btnH};
        x += btnW + (i < kCloseBtn ? gap : 0);
    }
    const int cardW = (x + pad) - shadowSide;
    const int cardH = pad + btnH + rowGap + btnH + pad;
    g.barCard = RECT{shadowSide, shadowSide, shadowSide + cardW, shadowSide + cardH};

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
        SetWindowLongPtrW(g.bar, GWL_EXSTYLE, GetWindowLongPtrW(g.bar, GWL_EXSTYLE) & ~WS_EX_LAYERED);
        g.barLayered = false;
        layoutBar();
    }
    InvalidateRect(g.bar, nullptr, FALSE);
}

void placeBarWindow() {
    if (!g.bar || empty(g.selection) || g.placingBar) return;
    g.placingBar = true;
    RECT barRect = {};
    GetWindowRect(g.bar, &barRect);
    const int winW = barRect.right - barRect.left;
    const int winH = barRect.bottom - barRect.top;
    const UINT dpi = barDpi();
    RECT work = g.screen;
    MONITORINFO mi = {};
    if (util::monitorFromRect(g.selection, &mi)) {
        work = mi.rcWork;
    }
    // 分层窗口带 10px 阴影留白，间距取 2px 使卡片视觉间距约 8-12px；无阴影时取 8px
    const int gap = g.barLayered ? barScale(dpi, 2) : barScale(dpi, 8);
    const POINT pos = detail::placeBar(g.selection, winW, winH, gap, work);
    SetWindowPos(g.bar, HWND_TOPMOST, pos.x, pos.y, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
    g.placingBar = false;
}

void relayTooltip(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    if (!g.tooltip) return;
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

void showWidthHint(board::WidthKind kind, int value) {
    g.widthFeedbackKind = kind;
    g.widthFeedbackValue = value;
    if (g.window) SetTimer(g.window, kTimerWidthHint, kWidthHintMs, nullptr);
    refreshBar();
}

// 把粗细报给宿主记进设置（kMsgShotWidths）：四个值带着来，宿主不用回头问
void postWidths() {
    if (g.owner) PostMessageW(g.owner, kMsgShotWidths, 0, board::packWidths(g.widths));
}

// 把 kind 这一类的粗细设成 value（设计文档 4.3）：记着的值变；画布上的最后一笔是用当前工具画的、而且能改，
// 它跟着变。这一笔跟不上时（重排不出来）只改记着的值，下一笔用它
void applyWidth(board::WidthKind kind, int value) {
    g.widths.value[(int)kind] = value;
    const int target = editTarget();
    // 最后一笔跟不跟着变，看的是它现在的粗细，不是记着的值：取消选中后选过粗细、再选回来点同一档，它也要跟上
    if (target >= 0 && g.table.at(target).width96 != value) {
        RECT dirty = {0, 0, 0, 0};
        if (board::applyToStroke(g.table, target, value, &dirty)) {
            owe(dirty);
        } else {
            util::logPrint("shot: changing the width of the last stroke FAILED");
        }
    }
    if (kind == board::WidthKind::Mosaic || kind == board::WidthKind::Highlighter) boardui::refreshCursor(g.window);
    showWidthHint(kind, value);
    postWidths();
}

// 画布上要有可调的工具，直接指着粗细按钮时也可以预设下一笔线宽。
void turnWheel(short delta, bool onPicker = false) {
    if (g.phase != Phase::Editing) return;
    if (g.current >= 0 || g.erasing || g.textWindow || g.resizing || g.moving || g.selectingDrag) return;
    if (!onPicker && (g.activeTool < 0 || g.activeTool >= kToolCount || kBarTools[g.activeTool] == board::Tool::Eraser))
        return;
    const board::WidthKind kind = barWidthKind();
    const int notches = board::wheelSteps(&g.widthCarry, delta);
    if (notches == 0) return;
    // 从这一笔现在的粗细出发走
    const int target = editTarget();
    const int from = target >= 0 ? g.table.at(target).width96 : g.widths.value[(int)kind];
    applyWidth(kind, board::stepWidth(kind, from, notches));
}

void clickBarButton(int index) {
    if (!g.bar) return;
    if (index == kPinBtn) {
        finish(Action::Pin);
        return;
    }
    if (index == kSaveBtn) {
        finish(Action::Save);
        return;
    }
    if (index == kCopyBtn) {
        finish(Action::Copy);
        return;
    }
    if (index == kCloseBtn) {
        finish(Action::Cancel);
        return;
    }
    closeTextBox(true, true);
    if (!g.bar) return;
    if (index >= 0 && index < kToolCount) {
        // 再点一次当前已选工具则取消选中，回到选区调整态
        g.activeTool = (g.activeTool == index) ? -1 : index;
        refreshBar();
        return;
    }
    if (index >= kColorFirst && index < kColorFirst + kColorCount) {
        g.colorIndex = index - kColorFirst;
        g.color = board::kColors[g.colorIndex];
        if (barWidthKind() == board::WidthKind::Highlighter) boardui::refreshCursor(g.window);
        // Shift 点色块只给下一笔换色，方便连续用同一工具画不同颜色。
        const int target = editTarget();
        if (!constraintHeld() && g.table.setColor(target, g.color)) owe(g.table.at(target).bounds);
        refreshBar();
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
        clearAnnotations();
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
        if (g.barLayered && theme::paint(dc, client, barDpi(), [](theme::Canvas& canvas) { drawBar(canvas); })) {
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
        const int nextHover = (idx >= 0 && isBarButtonEnabled(idx)) ? idx : -1;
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
        g.shiftTap = false;  // Shift 点色块预设下一笔，不切换放大镜的色值格式
        relayTooltip(window, message, wParam, lParam);
        const POINT pt = {GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        const int idx = barButtonAt(pt);
        if (idx >= 0 && isBarButtonEnabled(idx)) {
            g.barPressed = idx;
            SetCapture(window);
            refreshBar();
        }
        return 0;
    }
    case WM_LBUTTONUP: {
        g.shiftTap = false;
        relayTooltip(window, message, wParam, lParam);
        if (g.barPressed < 0) return 0;
        const int idx = g.barPressed;
        const RECT rect = g.barButtons[idx];
        const POINT pt = {GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        g.barPressed = -1;
        if (GetCapture() == window) ReleaseCapture();
        refreshBar();
        if (PtInRect(&rect, pt) && isBarButtonEnabled(idx)) {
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
    case WM_DPICHANGED:
        layoutBar();
        if (!g.placingBar) placeBarWindow();
        refreshBar();
        return 0;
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

bool createBar() {
    if (g.bar) return true;
    const HINSTANCE hInst = GetModuleHandleW(nullptr);
    WNDCLASSW klass = {};
    klass.lpfnWndProc = barProc;
    klass.hInstance = hInst;
    klass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    klass.lpszClassName = kBarClass;
    if (!RegisterClassW(&klass) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        logShotFailure("registering toolbar window class");
        return false;
    }
    g.barLayered = theme::available();
    int initX = g.selection.left;
    int initY = g.selection.bottom;
    MONITORINFO mi = {};
    if (util::monitorFromRect(g.selection, &mi)) {
        initX = mi.rcWork.left;
        initY = mi.rcWork.top;
    }
    const DWORD exStyle = WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE | (g.barLayered ? WS_EX_LAYERED : 0);
    g.bar = CreateWindowExW(exStyle, kBarClass, L"", WS_POPUP, initX, initY, 0, 0, g.window, nullptr, hInst, nullptr);
    if (!g.bar) {
        logShotFailure("creating toolbar window");
        return false;
    }
    INITCOMMONCONTROLSEX icc = {sizeof(icc), ICC_WIN95_CLASSES};
    InitCommonControlsEx(&icc);
    g.tooltip = CreateWindowExW(WS_EX_TOPMOST | WS_EX_NOACTIVATE, TOOLTIPS_CLASSW, nullptr,
                                WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX, CW_USEDEFAULT, CW_USEDEFAULT,
                                CW_USEDEFAULT, CW_USEDEFAULT, g.bar, nullptr, hInst, nullptr);
    if (g.tooltip) {
        for (int i = 0; i < kBarButtonCount; ++i) {
            TTTOOLINFOW ti = {};
            ti.cbSize = sizeof(ti);
            ti.hwnd = g.bar;
            ti.uId = (UINT_PTR)(i + 1);
            // 文字指向 i18n 的静态词表（永不失效）。截图会话是一次性的：语言切换后下一次截图自然用新词，
            // 不做会话内的提示刷新
            ti.lpszText = const_cast<wchar_t*>(i18n::tr(kButtonTipIds[i]));
            SendMessageW(g.tooltip, TTM_ADDTOOLW, 0, (LPARAM)&ti);
        }
    }
    layoutBar();
    return true;
}

// ---- 放大镜（xrec_ShotLens：光标旁边跟着的取色卡片）----

LRESULT CALLBACK lensProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam);

// 格与格之间的线宽（1 像素，高 DPI 下至少 1）
int lensUnit(UINT dpi) {
    const int unit = barScale(dpi, 1);
    return unit > 1 ? unit : 1;
}

// 格子块的一边：9 格 × 每格 10 + 8 条线。96 DPI 下 98
int lensGrid96(UINT dpi) {
    return kLensCells * barScale(dpi, kLensCell96) + (kLensCells - 1) * lensUnit(dpi);
}

// 卡片的尺寸：宽 max(格子块, 那一行的宽) + 左右各 8；高 8 + 格子块 + 8 + 18 + 8。96 DPI 下高 140。
// 有说明文字（「已复制 / 复制失败」）时把它的宽也算进那一行
SIZE lensCardSize(UINT dpi, const wchar_t* coordText, const wchar_t* colorText, const wchar_t* noteText) {
    const int pad = barScale(dpi, kLensPad96);
    const int grid = lensGrid96(dpi);
    int row = barScale(dpi, kLensSwatch96) + barScale(dpi, 4);
    row += theme::measure(coordText, -1, theme::Font::Body, dpi).width;
    row += barScale(dpi, 8);
    row += theme::measure(colorText, -1, theme::Font::Body, dpi).width;
    if (noteText && noteText[0]) {
        row += barScale(dpi, 8);
        row += theme::measure(noteText, -1, theme::Font::Body, dpi).width;
    }
    const int width = (grid > row ? grid : row) + pad * 2;
    const int height = pad + grid + pad + barScale(dpi, kLensRow96) + pad;
    return SIZE{width, height};
}

// 放大镜显示的三样数据：坐标文字、色值文字、采到的颜色。都从定格底图上来（不是现在的屏幕）
void lensSample(wchar_t* coordText, size_t coordChars, wchar_t* colorText, size_t colorChars, COLORREF* colorOut) {
    const COLORREF color = detail::origPixelAt(g.lensAt.x, g.lensAt.y);
    _snwprintf_s(coordText, coordChars, _TRUNCATE, L"%ld, %ld", (long)g.lensAt.x, (long)g.lensAt.y);
    detail::formatColorText(color, g.colorHex, colorText, colorChars);  // 它在文件末尾的 detail 里，要带名字空间
    *colorOut = color;
}

void drawLens(theme::Canvas& canvas, UINT dpi, const RECT& card, COLORREF color, const wchar_t* coordText,
              const wchar_t* colorText) {
    const theme::Palette& palette = theme::colors();
    const int radius = barScale(dpi, 6);
    const int unit = lensUnit(dpi);
    const bool flash = GetTickCount64() < g.lensFlashUntil;
    if (g.lensLayered) canvas.shadow(card, radius);
    canvas.fillRound(card, radius, palette.card);
    canvas.strokeRound(card, radius, flash ? unit * 2 : unit, flash ? palette.accent : palette.floatLine);
    // 9 × 9 的格子：底下一块浅灰，格子画在里侧，格与格露出 1 像素的线；正中那一格用强调色描一圈
    const int pad = barScale(dpi, kLensPad96);
    const int cell = barScale(dpi, kLensCell96);
    const int grid = lensGrid96(dpi);
    const RECT gridRect = {card.left + pad, card.top + pad, card.left + pad + grid, card.top + pad + grid};
    canvas.fillRect(gridRect, palette.line);
    for (int cy = 0; cy < kLensCells; ++cy) {
        for (int cx = 0; cx < kLensCells; ++cx) {
            const int x0 = gridRect.left + cx * (cell + unit);
            const int y0 = gridRect.top + cy * (cell + unit);
            const RECT cellRect = {x0, y0, x0 + cell, y0 + cell};
            canvas.fillRect(cellRect, detail::origPixelAt(g.lensAt.x + cx - 4, g.lensAt.y + cy - 4));
            if (cx == 4 && cy == 4) canvas.strokeRound(cellRect, unit, unit, palette.accent);
        }
    }
    // 色块、坐标（ink3）、色值（ink），说明文字在色值后面（成功 accentText、失败 recText）
    const int rowTop = gridRect.bottom + pad;
    const int rowBottom = rowTop + barScale(dpi, kLensRow96);
    const int swatch = barScale(dpi, kLensSwatch96);
    const int rowMiddle = (rowTop + rowBottom) / 2;
    const RECT swatchRect = {card.left + pad, rowMiddle - swatch / 2, card.left + pad + swatch,
                             rowMiddle - swatch / 2 + swatch};
    canvas.fillRect(swatchRect, color);
    canvas.strokeRound(swatchRect, unit, unit, palette.floatLine);
    const int textLeft = swatchRect.right + barScale(dpi, 4);
    const theme::Extent coordExt = theme::measure(coordText, -1, theme::Font::Body, dpi);
    const RECT coordRect = {textLeft, rowTop, textLeft + coordExt.width, rowBottom};
    canvas.text(coordText, -1, coordRect, theme::Font::Body, palette.ink3, theme::Align::Left);
    const int valueLeft = coordRect.right + barScale(dpi, 8);
    const theme::Extent valueExt = theme::measure(colorText, -1, theme::Font::Body, dpi);
    const RECT valueRect = {valueLeft, rowTop, valueLeft + valueExt.width, rowBottom};
    canvas.text(colorText, -1, valueRect, theme::Font::Body, palette.ink, theme::Align::Left);
    if (g.lensNote[0]) {
        const RECT noteRect = {valueRect.right + barScale(dpi, 8), rowTop, card.right - pad, rowBottom};
        canvas.text(g.lensNote, -1, noteRect, theme::Font::Body,
                    g.lensNoteError ? palette.recText : palette.accentText,
                    theme::Align::Left);
    }
}

// Direct2D 用不了时的实底（没有投影，窗口正好是卡片那么大）。全是 GDI：填卡片、描边框、
// 铺浅灰的格子底、`DC_BRUSH` 加 `SetDCBrushColor` 逐格填色、正中一格描强调色圈、一行字
void paintLensPlain(HWND window, HDC dc) {
    if (!dc) return;
    RECT client = {};
    GetClientRect(window, &client);
    const UINT dpi = dpiAt(g.lensAt);
    wchar_t coordText[32] = {};
    wchar_t colorText[32] = {};
    COLORREF color = 0;
    lensSample(coordText, 32, colorText, 32, &color);
    const theme::Palette& palette = theme::colors();
    const bool flash = GetTickCount64() < g.lensFlashUntil;
    FillRect(dc, &client, theme::solidBrush(palette.card));
    FrameRect(dc, &client, theme::solidBrush(flash ? palette.accent : palette.floatLine));
    const int pad = barScale(dpi, kLensPad96);
    const int unit = lensUnit(dpi);
    const int cell = barScale(dpi, kLensCell96);
    const int grid = lensGrid96(dpi);
    const RECT gridRect = {client.left + pad, client.top + pad, client.left + pad + grid,
                           client.top + pad + grid};
    FillRect(dc, &gridRect, theme::solidBrush(palette.line));
    const HGDIOBJ oldBrush = SelectObject(dc, GetStockObject(DC_BRUSH));
    for (int cy = 0; cy < kLensCells; ++cy) {
        for (int cx = 0; cx < kLensCells; ++cx) {
            const COLORREF cellColor = detail::origPixelAt(g.lensAt.x + cx - 4, g.lensAt.y + cy - 4);
            const RECT cellRect = {gridRect.left + cx * (cell + unit), gridRect.top + cy * (cell + unit),
                                   gridRect.left + cx * (cell + unit) + cell,
                                   gridRect.top + cy * (cell + unit) + cell};
            SetDCBrushColor(dc, cellColor);
            FillRect(dc, &cellRect, (HBRUSH)GetStockObject(DC_BRUSH));
            if (cx == 4 && cy == 4) {  // 正中那一格用强调色描一圈
                SetDCBrushColor(dc, palette.accent);
                FrameRect(dc, &cellRect, (HBRUSH)GetStockObject(DC_BRUSH));
            }
        }
    }
    SelectObject(dc, oldBrush);
    const int rowTop = gridRect.bottom + pad;
    const int rowBottom = rowTop + barScale(dpi, kLensRow96);
    const int swatch = barScale(dpi, kLensSwatch96);
    const int rowMiddle = (rowTop + rowBottom) / 2;
    const RECT swatchRect = {client.left + pad, rowMiddle - swatch / 2, client.left + pad + swatch,
                             rowMiddle - swatch / 2 + swatch};
    FillRect(dc, &swatchRect, theme::solidBrush(color));
    FrameRect(dc, &swatchRect, theme::solidBrush(palette.floatLine));
    const HFONT font = util::messageFont(dpi, 12, false);
    const HGDIOBJ oldFont = font ? SelectObject(dc, font) : nullptr;
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, palette.ink2);
    wchar_t line[80] = {};
    if (g.lensNote[0]) {
        _snwprintf_s(line, 80, _TRUNCATE, L"%s   %s   %s", coordText, colorText, g.lensNote);
    } else {
        _snwprintf_s(line, 80, _TRUNCATE, L"%s   %s", coordText, colorText);
    }
    RECT lineRect = {swatchRect.right + barScale(dpi, 4), rowTop, client.right - pad, rowBottom};
    DrawTextW(dc, line, -1, &lineRect, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    if (oldFont) SelectObject(dc, oldFont);
}

bool createLens() {
    if (g.lens) return true;
    const HINSTANCE hInst = GetModuleHandleW(nullptr);
    WNDCLASSW klass = {};
    klass.lpfnWndProc = lensProc;
    klass.hInstance = hInst;
    klass.lpszClassName = kLensClass;
    if (!RegisterClassW(&klass) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        logShotFailure("registering lens window class");
        return false;
    }
    g.lensLayered = theme::available();
    const DWORD exStyle =
        WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE | (g.lensLayered ? WS_EX_LAYERED : 0);
    g.lens = CreateWindowExW(exStyle, kLensClass, L"", WS_POPUP, 0, 0, 0, 0, g.window, nullptr, hInst, nullptr);
    if (!g.lens) {
        logShotFailure("creating lens window");
        return false;
    }
    return true;
}

void hideLens() {
    if (g.window) {
        KillTimer(g.window, kTimerLens);
        KillTimer(g.window, kTimerLensRefresh);
    }
    g.lensRefreshScheduled = false;
    if (g.lens) ShowWindow(g.lens, SW_HIDE);
    g.lensOn = false;
}

void refreshLens() {
    if (!g.lensOn || !g.lens || !g.origBits) return;
    ++g.lensRefreshes;  // 测试口（lensRefreshCount）数的就是这一步：真走到画面才算一次
    // 说明文字过期了就清掉
    const ULONGLONG now = GetTickCount64();
    if (g.lensNote[0] && now >= g.lensNoteUntil) {
        g.lensNote[0] = 0;
        g.lensNoteError = false;
    }
    const UINT dpi = dpiAt(g.lensAt);
    wchar_t coordText[32] = {};
    wchar_t colorText[32] = {};
    COLORREF color = 0;
    lensSample(coordText, 32, colorText, 32, &color);
    const SIZE cardSize = lensCardSize(dpi, coordText, colorText, g.lensNote);
    // 钳回的是光标所在显示器的整块矩形（现成的 util::monitorRectAt 给的就是它，参数是 RECT*；放大镜是置顶的
    // 小窗，压到任务栏上无妨）。问不到时按整个定格的屏幕算
    RECT monitorRect = {};
    if (!util::monitorRectAt(g.lensAt, &monitorRect)) monitorRect = g.screen;
    const RECT card = detail::lensCardRect(g.lensAt, cardSize, barScale(dpi, kLensGap96), monitorRect);
    if (g.lensLayered) {
        const int side = barScale(dpi, kShadowReach);
        const int below = barScale(dpi, kShadowBelow);
        const int winW = cardSize.cx + side * 2;
        const int winH = cardSize.cy + side + below;
        // 位置、尺寸、画面经 UpdateLayeredWindow 一次交齐（theme::paintLayered 的带目标点重载）。先
        // SetWindowPos 挪窗、再贴画面是两步走，中间会有一帧旧画面摆在新位置上——贴图那边量过的
        // 「连续滚动会抖」就是这种两步走
        if (theme::paintLayered(g.lens, winW, winH, dpi, POINT{card.left - side, card.top - side},
                                [&](theme::Canvas& canvas) {
                                    drawLens(canvas, dpi,
                                             RECT{side, side, side + cardSize.cx, side + cardSize.cy}, color,
                                             coordText, colorText);
                                })) {
            return;
        }
        // Direct2D 用不了：退回实底（去掉分层、窗口正好是卡片那么大）
        SetWindowLongPtrW(g.lens, GWL_EXSTYLE, GetWindowLongPtrW(g.lens, GWL_EXSTYLE) & ~WS_EX_LAYERED);
        g.lensLayered = false;
    }
    SetWindowPos(g.lens, nullptr, card.left, card.top, cardSize.cx, cardSize.cy, SWP_NOZORDER | SWP_NOACTIVATE);
    InvalidateRect(g.lens, nullptr, FALSE);
}

void showLens() {
    if (!g.lensEnabled) return;  // 开关关着：整段不进（窗口不建、定时器不设）
    if (!g.window || g.finishing) return;
    if (!g.lens && !createLens()) return;
    g.lensOn = true;
    refreshLens();
    // 分层窗口首次提交画面后要显式显示，且不抢焦点。
    ShowWindow(g.lens, SW_SHOWNOACTIVATE);
    SetTimer(g.window, kTimerLens, kLensHoldMs, nullptr);
}

// 把欠着的放大镜刷新补上：kill 定时器、清标志、画一次（画的是 g.lensAt，最后一条消息的取样点）
void flushLensRefresh() {
    if (g.window) KillTimer(g.window, kTimerLensRefresh);
    g.lensRefreshScheduled = false;
    refreshLens();
}

// 合并拖动期间的放大镜刷新，避免鼠标消息积压。
// WM_MOUSEMOVE 的几个出口每条消息只记取样点、欠一次刷新，重画合并到 kTimerLensRefresh，每个 tick
// 最多一次。一次 refreshLens 平均约 3 毫秒（地板在 theme::paintLayered 的固定管线上，与画多少无关），
// 每条消息直画一两次的话，125 Hz 的鼠标消息界面线程处理不过来、消息积压，把选区的重画也拖后——
// 选区跟不上光标。SetTimer 失败当场刷一次兜底（照 owe() 的写法）
void oweLensRefresh() {
    if (!g.lensOn || !g.window) return;
    if (g.lensRefreshScheduled) return;
    g.lensRefreshScheduled = SetTimer(g.window, kTimerLensRefresh, kLensRefreshMs, nullptr) != 0;
    if (!g.lensRefreshScheduled) flushLensRefresh();
}

// 拖框、拖边角、平移的 WM_MOUSEMOVE 里调：取样点已经在 g.lensAt 上（WM_MOUSEMOVE 的开头统一放进去），
// 续 300 毫秒、显示（设计文档 5.1）。已显示时只欠一次刷新，不再每条消息直画（见 oweLensRefresh）
void lensTrackCursor() {
    if (!g.lensEnabled) return;  // 开关关着：不续时、不叫出（WM_MOUSEMOVE 里记的取样点只是个坐标，无害）
    g.lensHoldUntil = GetTickCount64() + kLensHoldMs;
    if (!g.lensOn) {
        showLens();  // 第一次出现照旧立刻刷，不等一个 tick
    } else {
        oweLensRefresh();
    }
    if (g.window) SetTimer(g.window, kTimerLens, kLensHoldMs, nullptr);
}

LRESULT CALLBACK lensProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    switch (message) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps = {};
        HDC dc = BeginPaint(window, &ps);
        if (!g.lensLayered) paintLensPlain(window, dc);  // 分层的画面由 refreshLens 交，WM_PAINT 不画
        EndPaint(window, &ps);
        return 0;
    }
    case WM_PRINTCLIENT:
        if (!g.lensLayered) paintLensPlain(window, (HDC)wParam);
        return 0;
    case WM_NCHITTEST:
        return HTTRANSPARENT;  // 穿透：卡片底下是截图窗自己（同一条线程），点得到
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_NCDESTROY:
        if (g.lens == window) g.lens = nullptr;
        return 0;
    default:
        break;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

// ---- 阶段切换与清理 ----

void enterEditing() {
    g.phase = Phase::Editing;
    g.activeTool = -1;
    g.selectingDrag = false;
    g.dragMoved = false;
    g.resizing = 0;
    g.moving = false;
    g.selectionDirty = true;
    flushOwedRepaint();
    if (createBar()) {
        placeBarWindow();
        ShowWindow(g.bar, SW_SHOWNOACTIVATE);
        refreshBar();
    }
    if (g.window) SetFocus(g.window);
}

void returnToSelecting(POINT cursor) {
    closeTextBox(false, false);
    endStroke();
    g.table.wipe();
    g.activeTool = -1;
    g.resizing = 0;
    g.moving = false;
    g.phase = Phase::Selecting;
    if (g.bar) ShowWindow(g.bar, SW_HIDE);
    RECT picked = {};
    g.selection = pickAt(cursor, &picked) ? picked : RECT{0, 0, 0, 0};
    g.selectionDirty = true;
    flushOwedRepaint();
}

void releaseObjects() {
    releaseTextResources();
    if (g.maskDc) {
        if (g.maskOld) SelectObject(g.maskDc, g.maskOld);
        DeleteDC(g.maskDc);
    }
    if (g.maskBitmap) DeleteObject(g.maskBitmap);
    if (g.viewDc) {
        if (g.viewOld) SelectObject(g.viewDc, g.viewOld);
        DeleteDC(g.viewDc);
    }
    if (g.viewBitmap) DeleteObject(g.viewBitmap);
    if (g.origBits) util::detail::freeObject(g.origBits);
    g.maskDc = nullptr;
    g.maskBitmap = nullptr;
    g.maskOld = nullptr;
    g.maskBits = nullptr;
    g.maskWidth = 0;
    g.maskHeight = 0;
    g.viewDc = nullptr;
    g.viewBitmap = nullptr;
    g.viewOld = nullptr;
    g.viewBits = nullptr;
    g.origBits = nullptr;
}

void closeInternal() {
    g.toolCursor.reset();
    if (!g.window && !g.bar && !g.origBits && !g.viewDc) return;
    // 先清拖拽/绘制标志再 ReleaseCapture，避免 WM_CAPTURECHANGED 重入
    g.current = -1;
    g.dragPart = board::DragPart::None;
    g.erasing = false;
    g.eraseCount = 0;
    g.resizing = 0;
    g.moving = false;
    g.selectingDrag = false;
    g.dragMoved = false;
    g.rightDown = false;
    if (g.window) {
        KillTimer(g.window, kTimerRepaint);
        KillTimer(g.window, kTimerLens);
        KillTimer(g.window, kTimerLensRefresh);
        if (GetCapture() == g.window) ReleaseCapture();
    }
    if (g.bar) {
        g.barPressed = -1;
        if (GetCapture() == g.bar) ReleaseCapture();
    }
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
    if (g.lens) {
        const HWND lens = g.lens;
        g.lens = nullptr;
        if (IsWindow(lens)) DestroyWindow(lens);
    }
    if (g.window) {
        const HWND win = g.window;
        g.window = nullptr;
        if (IsWindow(win)) DestroyWindow(win);
    }
    releaseObjects();
    g.table.wipe();
    g = Session();
}

void finish(Action action) {
    if (!g.window || g.finishing) return;
    g.finishing = true;
    endStroke();
    closeTextBox(action != Action::Cancel, false);

    Result res = {};
    res.action = action;

    // 在销毁会话之前先在本地 DIB 里合成最终选区像素，销毁全屏顶层窗后再同步通知宿主
    // （避免全屏置顶窗盖住宿主可能弹出的「另存为」或提示框）
    HDC exportDc = nullptr;
    HBITMAP exportBmp = nullptr;
    HGDIOBJ exportOld = nullptr;
    unsigned char* exportBits = nullptr;
    if (action != Action::Cancel && !empty(g.selection) && g.origBits) {
        const int selW = g.selection.right - g.selection.left;
        const int selH = g.selection.bottom - g.selection.top;
        BITMAPINFO info = {};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = selW;
        info.bmiHeader.biHeight = -selH;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        exportDc = CreateCompatibleDC(nullptr);
        if (exportDc) {
            exportBmp = CreateDIBSection(exportDc, &info, DIB_RGB_COLORS, reinterpret_cast<void**>(&exportBits),
                                         nullptr, 0);
        }
        if (exportDc && exportBmp && exportBits) {
            exportOld = SelectObject(exportDc, exportBmp);
            copyOrigRectTo(exportBits, selW * 4, g.selection.left, g.selection.top, g.selection);
            renderStrokesOnDib(exportDc, exportBits, selW, g.selection.left, g.selection.top, g.selection);
            GdiFlush();
            res.bgrx = exportBits;
            res.width = selW;
            res.height = selH;
            // 选区在屏幕上的位置：会话里 g.selection 本来就存屏幕坐标（画到底图上时才减去 left/top 换成局部），
            // 原样交出去即可（贴图设计文档 3.1）
            res.screen = g.selection;
        } else {
            logShotFailure("allocating export DIB");
            res.action = Action::Cancel;
        }
    } else if (action != Action::Cancel) {
        res.action = Action::Cancel;
    }

    const HWND owner = g.owner;
    const HWND prevFg = g.previousForeground;
    closeInternal();

    if (res.action == Action::Cancel && prevFg && IsWindow(prevFg)) {
        DWORD pid = 0;
        GetWindowThreadProcessId(prevFg, &pid);
        if (pid != GetCurrentProcessId()) SetForegroundWindow(prevFg);
    }
    if (owner && IsWindow(owner)) {
        SendMessageW(owner, kMsgShotFinished, (WPARAM)res.action, (LPARAM)&res);
    }

    if (exportDc) {
        if (exportOld) SelectObject(exportDc, exportOld);
        DeleteDC(exportDc);
    }
    if (exportBmp) DeleteObject(exportBmp);
}

// ---- 全屏定格窗口消息处理（xrec_Shot）----

void handleLeftDown(HWND window, POINT p) {
    if (g.phase == Phase::Selecting) {
        if (g.selectingDrag) return;
        g.anchor = p;
        g.selectingDrag = true;
        g.dragMoved = false;
        SetCapture(window);
        return;
    }
    // Phase::Editing
    if (g.activeTool < 0) {
        const int edges = util::edgesUnderCursor(g.selection, p, g.edgeTolerance);
        if (edges) {
            g.resizing = edges;
            g.resizeStart = g.selection;
            g.anchor = p;
            SetCapture(window);
            return;
        }
        if (PtInRect(&g.selection, p)) {
            g.moving = true;
            g.moveStart = g.selection;
            g.anchor = p;
            SetCapture(window);
        }
        return;
    }
    // 标注工具激活态
    if (g.current >= 0 || g.erasing) return;
    const board::Tool tool = kBarTools[g.activeTool];
    if (g.textWindow) {
        if (tool == board::Tool::Text && PtInRect(&g.selection, p)) {
            openTextBox(p);
        } else {
            closeTextBox(true, true);
        }
        return;
    }
    if (!PtInRect(&g.selection, p)) return;
    const int target = editTarget();
    g.dragPart = strokePartAt(target, p);
    if (g.dragPart != board::DragPart::None) {
        g.current = target;
        const board::Stroke& stroke = g.table.at(target);
        if (g.dragPart == board::DragPart::Body) g.moveStart = stroke.bounds;
        else g.endpointStart = stroke.points[g.dragPart == board::DragPart::Start ? 0 : 1];
        g.anchor = p;
        SetCapture(window);
        return;
    }
    if (tool == board::Tool::Text) {
        openTextBox(p);
        return;
    }
    if (tool == board::Tool::Eraser) {
        g.erasing = true;
        g.eraseCount = 0;
        g.last = p;
        SetCapture(window);
        eraseAlong(p, p);
        return;
    }
    beginStroke(p);
}

LRESULT CALLBACK canvasProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    // Alt 按着的时候别的键来的是 WM_SYSKEYDOWN / WM_SYSKEYUP。放大镜是按住 Alt 叫出来的，这时单按 Shift 切格式、
    // 按 C 取色、按方向键微调都要照常能用：这几样当成普通按键交给下面的 switch。Tab、空格、F4、Esc、回车这些
    // 系统自己有用途的（切窗口、系统菜单、关窗口）不拦，照旧留给系统
    if (message == WM_SYSKEYDOWN || message == WM_SYSKEYUP) {
        const bool ours = wParam == VK_SHIFT || wParam == 'C' || (wParam >= VK_LEFT && wParam <= VK_DOWN);
        if (ours) message = message == WM_SYSKEYDOWN ? WM_KEYDOWN : WM_KEYUP;
    }
    switch (message) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps = {};
        HDC dc = BeginPaint(window, &ps);
        const int w = ps.rcPaint.right - ps.rcPaint.left;
        const int h = ps.rcPaint.bottom - ps.rcPaint.top;
        if (g.viewDc && w > 0 && h > 0) {
            BitBlt(dc, ps.rcPaint.left, ps.rcPaint.top, w, h, g.viewDc, ps.rcPaint.left, ps.rcPaint.top, SRCCOPY);
        }
        EndPaint(window, &ps);
        return 0;
    }
    case WM_PRINTCLIENT:
        if (g.viewDc) BitBlt((HDC)wParam, 0, 0, g.width, g.height, g.viewDc, 0, 0, SRCCOPY);
        return 0;
    case WM_SETCURSOR: {
        if (LOWORD(lParam) != HTCLIENT) break;
        const wchar_t* shape = IDC_CROSS;
        POINT cursor = {};
        GetCursorPos(&cursor);
        if (g.phase == Phase::Editing) {
            if (g.activeTool < 0) {
                if (g.resizing) {
                    shape = util::resizeCursor(g.resizing);
                } else if (g.moving) {
                    shape = IDC_SIZEALL;
                } else {
                    const int edges = util::edgesUnderCursor(g.selection, cursor, g.edgeTolerance);
                    if (edges) {
                        shape = util::resizeCursor(edges);
                    } else if (PtInRect(&g.selection, cursor)) {
                        shape = IDC_SIZEALL;
                    } else {
                        shape = IDC_ARROW;
                    }
                }
            } else {
                const auto part = g.dragPart != board::DragPart::None ? g.dragPart : strokePartAt(editTarget(), cursor);
                if (part == board::DragPart::Start || part == board::DragPart::End) {
                    shape = IDC_HAND;
                } else if (part == board::DragPart::Body) {
                    shape = IDC_SIZEALL;
                } else if (PtInRect(&g.selection, cursor)) {
                    g.toolCursor.show(kBarTools[g.activeTool], dpiAt(cursor), g.widths, g.color);
                    return TRUE;
                } else {
                    shape = IDC_ARROW;
                }
            }
        }
        SetCursor(LoadCursorW(nullptr, shape));
        return TRUE;
    }
    case WM_LBUTTONDOWN:
        g.shiftTap = false;  // 按着 Shift 拖框 / 画正方形不算单按（设计文档 5.1 的清除清单）
        handleLeftDown(window, screenPoint(lParam));
        return 0;
    case WM_LBUTTONDBLCLK: {
        const POINT p = screenPoint(lParam);
        if (g.phase == Phase::Editing && g.activeTool < 0 && PtInRect(&g.selection, p)
            && util::edgesUnderCursor(g.selection, p, g.edgeTolerance) == 0) {
            finish(Action::Copy);
            return 0;
        }
        handleLeftDown(window, p);
        return 0;
    }
    case WM_MOUSEMOVE: {
        const POINT p = screenPoint(lParam);
        g.lensAt = p;  // 取样点就是最近一次鼠标的那一点（设计文档 5.1）。放大镜还没显示时也要记：第一下拖动就叫出它，
                       // 那时取的就是这一点
        if (g.phase == Phase::Selecting) {
            if (g.selectingDrag) {
                if (!g.dragMoved && beyond(p, g.anchor, g.moveThreshold)) g.dragMoved = true;
                if (g.dragMoved) {
                    RECT norm = {};
                    g.selection = util::normalizeRegion(g.anchor.x, g.anchor.y, p.x, p.y, g.screen, 1, &norm)
                                      ? norm
                                      : RECT{0, 0, 0, 0};
                    oweSelectionChange();
                    lensTrackCursor();
                }
            } else {
                RECT picked = {};
                if (!pickAt(p, &picked)) picked = RECT{0, 0, 0, 0};
                if (!EqualRect(&picked, &g.selection)) {
                    g.selection = picked;
                    oweSelectionChange();
                }
            }
            oweLensRefresh();  // 拖框、悬停选窗：只欠一次刷新（lensTrackCursor 已欠过这里也无害）
            return 0;
        }
        // Phase::Editing
        if (g.resizing) {
            g.selection = util::resizeRegion(g.resizeStart, g.resizing, POINT{p.x - g.anchor.x, p.y - g.anchor.y},
                                             g.screen, kMinSelection);
            oweSelectionChange();
            lensTrackCursor();
            return 0;
        }
        if (g.moving) {
            g.selection = detail::moveSelection(g.moveStart, p.x - g.anchor.x, p.y - g.anchor.y, g.screen);
            oweSelectionChange();
            lensTrackCursor();
            return 0;
        }
        if (g.dragPart != board::DragPart::None) {
            dragStrokeTo(p);
        } else if (g.erasing) {
            const POINT cp = clampPointToSelection(p);
            eraseAlong(g.last, cp);
            g.last = cp;
        } else if (g.current >= 0) {
            moveStrokeTo(clampPointToSelection(p));
        }
        oweLensRefresh();  // 画着 / 擦着的那支同上：只欠一次刷新
        return 0;
    }
    case WM_LBUTTONUP: {
        g.shiftTap = false;  // 同按下：按着 Shift 的那一下松开也不是单按
        const POINT p = screenPoint(lParam);
        if (g.phase == Phase::Selecting && g.selectingDrag) {
            const bool dragged = g.dragMoved;
            g.selectingDrag = false;
            g.dragMoved = false;
            if (GetCapture() == window) ReleaseCapture();
            if (dragged) {
                RECT norm = {};
                if (util::normalizeRegion(g.anchor.x, g.anchor.y, p.x, p.y, g.screen, kMinSelection, &norm)) {
                    g.selection = norm;
                    enterEditing();
                } else {
                    RECT picked = {};
                    g.selection = pickAt(p, &picked) ? picked : RECT{0, 0, 0, 0};
                    oweSelectionChange();
                }
            } else {
                RECT picked = {};
                if (pickAt(p, &picked)) {
                    g.selection = picked;
                    enterEditing();
                }
            }
            return 0;
        }
        if (g.resizing || g.moving) {
            g.resizing = 0;
            g.moving = false;
            if (GetCapture() == window) ReleaseCapture();
            flushOwedRepaint();
            return 0;
        }
        if (g.current >= 0 || g.erasing) {
            if (g.dragPart != board::DragPart::None) dragStrokeTo(p);
            else if (g.current >= 0 && g.table.at(g.current).tool == board::Tool::Mosaic)
                moveStrokeTo(clampPointToSelection(p));
            endStroke();
            return 0;
        }
        return 0;
    }
    case WM_CAPTURECHANGED:
    case WM_CANCELMODE:
        g.selectingDrag = false;
        g.dragMoved = false;
        g.resizing = 0;
        g.moving = false;
        g.rightDown = false;
        if (g.current >= 0 || g.erasing) endStroke();
        return 0;
    case WM_RBUTTONDOWN:
        g.shiftTap = false;  // 右键也是按了鼠标：按着 Shift 右键撤销、再松开 Shift 不该切色值格式
        if (!g.selectingDrag && !g.resizing && !g.moving && g.current < 0 && !g.erasing) {
            g.rightDown = true;
        }
        return 0;
    case WM_RBUTTONUP: {
        g.shiftTap = false;  // 同按下：按着 Shift 的右键松开也不是单按
        if (!g.rightDown) return 0;
        g.rightDown = false;
        if (g.phase == Phase::Selecting) {
            finish(Action::Cancel);
            return 0;
        }
        if (g.activeTool < 0) {
            returnToSelecting(screenPoint(lParam));
            return 0;
        }
        if (g.textWindow) {
            closeTextBox(false, true);
        } else {
            undo();
        }
        return 0;
    }
    case WM_SYSKEYDOWN:
        if (wParam == VK_MENU) {
            // 按住 Alt 随时叫出放大镜（设计文档 4.1）。取样点先用真的光标
            POINT cursor = {};
            if (GetCursorPos(&cursor) && PtInRect(&g.screen, cursor)) g.lensAt = cursor;
            showLens();
            return 0;
        }
        break;
    case WM_SYSKEYUP:
        if (wParam == VK_MENU) {
            hideLens();
            return 0;
        }
        break;
    case WM_SYSCOMMAND:
        if ((wParam & 0xFFF0) == SC_KEYMENU) return 0;  // 单按 Alt 松开时系统会来这一下
        break;
    case WM_KEYDOWN: {
        // 单按一下 Shift 才切色值格式（设计文档 5.1）：Shift 按下时记下，中间按了别的键就作废
        // （Shift 按住时系统重复发的也是 VK_SHIFT，照样记着）
        g.shiftTap = wParam == VK_SHIFT;
        if (wParam == VK_ESCAPE) {
            if (g.textWindow) {
                closeTextBox(false, true);
            } else {
                finish(Action::Cancel);
            }
            return 0;
        }
        if (g.phase == Phase::Editing) {
            if (wParam == VK_RETURN) {
                finish(Action::Copy);
                return 0;
            }
            if (controlHeld()) {
                if (wParam == 'C') {
                    finish(Action::Copy);
                    return 0;
                }
                if (wParam == 'S') {
                    finish(Action::Save);
                    return 0;
                }
                if (wParam == 'Y') {
                    redo();
                    return 0;
                }
                if (wParam == 'Z') {
                    // Ctrl+Z 撤销、Ctrl+Shift+Z 重做；Shift 走约束键的
                    // 读法（constraintHeld），测试能换成自己说了算的（不去真按键盘）
                    if (constraintHeld()) redo();
                    else undo();
                    return 0;
                }
                if (wParam == 'T') {
                    finish(Action::Pin);
                    return 0;
                }
            }
            // 键盘微调选区：方向键挪 1 像素，
            // Ctrl+方向键那一侧往外扩 1，Shift+方向键往里收 1。拿着工具正在画、正在擦、文字框开着时不做
            if (g.current < 0 && !g.erasing && !g.textWindow) {
                int dx = 0;
                int dy = 0;
                int edge = 0;
                switch (wParam) {
                case VK_LEFT: dx = -1; edge = util::kEdgeLeft; break;
                case VK_RIGHT: dx = 1; edge = util::kEdgeRight; break;
                case VK_UP: dy = -1; edge = util::kEdgeTop; break;
                case VK_DOWN: dy = 1; edge = util::kEdgeBottom; break;
                default: break;
                }
                if (dx != 0 || dy != 0) {
                    if (controlHeld()) {
                        g.selection = util::resizeRegion(g.selection, edge, POINT{dx, dy}, g.screen, kMinSelection);
                    } else if (constraintHeld()) {
                        g.selection = util::resizeRegion(g.selection, edge, POINT{-dx, -dy}, g.screen, kMinSelection);
                    } else {
                        g.selection = detail::moveSelection(g.selection, dx, dy, g.screen);
                    }
                    oweSelectionChange();
                }
            }
        }
        // 放大镜显示着的时候按没有修饰键的 C：复制色值（设计文档 4.1）。Ctrl+C 是复制截图，
        // 在上面 Editing 那一支里已经 return 了
        if (wParam == 'C' && g.lensOn && !controlHeld() && !constraintHeld()) {
            wchar_t coord[32] = {};
            wchar_t colorText[32] = {};
            COLORREF color = 0;
            lensSample(coord, 32, colorText, 32, &color);
            wchar_t error[64] = {};
            if (clipboard::copyText(colorText, error, 64)) {
                g.lensFlashUntil = GetTickCount64() + kLensFlashMs;
                g.lensNoteError = false;
                wcsncpy_s(g.lensNote, kLensNoteChars, i18n::tr(i18n::Id::ShotLensCopied), _TRUNCATE);
            } else {
                g.lensNoteError = true;
                wcsncpy_s(g.lensNote, kLensNoteChars, i18n::tr(i18n::Id::ShotLensCopyFailed), _TRUNCATE);
                util::logPrint("shot: copying the colour FAILED");
            }
            g.lensNoteUntil = GetTickCount64() + kLensNoteMs;
            refreshLens();
            return 0;
        }
        // W A S D 挪光标（设计文档 4.2）：选区阶段也有效（挪的是光标，底下的窗口预选跟着变）。
        // SetCursorPos 会让系统把 WM_MOUSEMOVE 发给光标底下的窗口——就是截图窗自己（拖动的时候还拿着捕获），
        // 正在拖的边角跟着动；光标没动（已经在屏幕角上）系统不发消息，正好
        if (g.current < 0 && !g.erasing && !g.textWindow) {
            int dx = 0;
            int dy = 0;
            switch (wParam) {
            case 'A': dx = -1; break;
            case 'D': dx = 1; break;
            case 'W': dy = -1; break;
            case 'S': dy = 1; break;
            default: break;
            }
            if (dx != 0 || dy != 0) {
                POINT cursor = {};
                if (GetCursorPos(&cursor)) SetCursorPos(cursor.x + dx, cursor.y + dy);
            }
        }
        return 0;
    }
    case WM_KEYUP:
        if (wParam == VK_SHIFT) {
            // 单按一下 Shift（按下去到松开没按别的键、没按鼠标）切色值格式（设计文档 4.1、5.1）
            if (g.shiftTap && g.lensOn) {
                g.colorHex = !g.colorHex;
                refreshLens();
            }
            g.shiftTap = false;
            return 0;
        }
        break;
    case WM_MOUSEWHEEL:
        turnWheel(GET_WHEEL_DELTA_WPARAM(wParam));
        return 0;
    case WM_TIMER:
        if (wParam == kTimerRepaint) {
            flushOwedRepaint();
            return 0;
        }
        if (wParam == kTimerWidthHint) {
            KillTimer(window, kTimerWidthHint);
            g.widthFeedbackValue = 0;
            refreshBar();
            return 0;
        }
        if (wParam == kTimerLens) {
            const ULONGLONG now = GetTickCount64();
            if (!g.lensOn) {
                KillTimer(window, kTimerLens);
            } else if (altHeld() || g.selectingDrag || g.resizing != 0 || g.moving) {
                SetTimer(window, kTimerLens, kLensHoldMs, nullptr);  // Alt 还按着、或者在拖：留着
            } else if (now < g.lensHoldUntil) {
                SetTimer(window, kTimerLens, (UINT)(g.lensHoldUntil - now) + 1, nullptr);
            } else {
                hideLens();
            }
            if (g.lensOn && g.lensNote[0] && now >= g.lensNoteUntil) {
                g.lensNote[0] = 0;
                g.lensNoteError = false;
                refreshLens();
            }
            return 0;
        }
        if (wParam == kTimerLensRefresh) {
            flushLensRefresh();  // 拖动中欠着的放大镜刷新：一个 tick 补一次（里面先 kill 自己）
            return 0;
        }
        break;
    case WM_NCDESTROY:
        if (g.window == window) {
            g.window = nullptr;
            closeInternal();
        }
        return 0;
    default:
        break;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

}  // namespace

// ---- 对外接口 ----

bool begin(HWND owner, const whiteboard::Preference* preference, bool lens, HWND infoDialog) {
    if (g.window) return true;
    const RECT desk = desktopRect();
    const int width = desk.right - desk.left;
    const int height = desk.bottom - desk.top;
    if (width <= 0 || height <= 0) return false;

    const HINSTANCE hInst = GetModuleHandleW(nullptr);
    WNDCLASSW klass = {};
    klass.style = CS_DBLCLKS;
    klass.lpfnWndProc = canvasProc;
    klass.hInstance = hInst;
    klass.hCursor = LoadCursorW(nullptr, IDC_CROSS);
    klass.lpszClassName = kCanvasClass;
    if (!RegisterClassW(&klass) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        logShotFailure("registering shot window class");
        return false;
    }

    g = Session();
    g.owner = owner;
    g.lensEnabled = lens;
    g.previousForeground = GetForegroundWindow();
    g.screen = desk;
    g.left = desk.left;
    g.top = desk.top;
    g.width = width;
    g.height = height;
    if (preference) {
        g.colorIndex = clampRange(preference->colorIndex, 0, kColorCount - 1);
        g.color = board::kColors[g.colorIndex];
        g.widths = board::snapWidths(preference->widths);
    }

    // 1. 建窗口前先拍顶层窗口快照，再无指针抓取整块区域定格底图
    captureWindowSnapshot(infoDialog);
    ScreenCapture capture;
    wchar_t capErr[128] = {};
    if (!capture.begin(desk, capErr, 128)) {
        util::logPrint("shot: ScreenCapture::begin FAILED");
        g = Session();
        return false;
    }
    const unsigned char* raw = capture.grabWithoutPointer(100);
    if (!raw || capture.width() != width || capture.height() != height) {
        capture.end();
        util::logPrint("shot: grabWithoutPointer FAILED");
        g = Session();
        return false;
    }
    const size_t pixelCount = (size_t)width * (size_t)height;
    const size_t totalBytes = pixelCount * 4;
    g.origBits = static_cast<unsigned char*>(util::detail::allocObject(totalBytes));
    if (!g.origBits) {
        capture.end();
        util::logPrint("shot: allocating frozen screen buffer FAILED");
        g = Session();
        return false;
    }
    memcpy(g.origBits, raw, totalBytes);
    for (size_t i = 0; i < pixelCount; ++i) g.origBits[i * 4 + 3] = 255;
    capture.end();

    // 2. 建展示用 32 位 DIB
    BITMAPINFO info = {};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    g.viewDc = CreateCompatibleDC(nullptr);
    if (g.viewDc) {
        g.viewBitmap =
            CreateDIBSection(g.viewDc, &info, DIB_RGB_COLORS, reinterpret_cast<void**>(&g.viewBits), nullptr, 0);
    }
    if (g.viewBitmap) g.viewOld = SelectObject(g.viewDc, g.viewBitmap);
    if (!g.viewDc || !g.viewBitmap || !g.viewBits || !g.viewOld) {
        logShotFailure("creating view DIB");
        closeInternal();
        return false;
    }

    // 3. 创建全屏普通顶层窗口 xrec_Shot（不加 WS_EX_LAYERED，拿键盘焦点）
    g.window = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, kCanvasClass, L"", WS_POPUP, g.left, g.top, g.width,
                               g.height, infoDialog ? infoDialog : owner, nullptr, hInst, nullptr);
    if (!g.window) {
        logShotFailure("creating shot window");
        closeInternal();
        return false;
    }

    const UINT winDpi = GetDpiForWindow(g.window);
    g.moveThreshold = MulDiv(kMoveThreshold, (int)(winDpi ? winDpi : 96), 96);
    g.edgeTolerance = MulDiv(kEdgeTolerance, (int)(winDpi ? winDpi : 96), 96);

    POINT cursor = {};
    if (GetCursorPos(&cursor) && PtInRect(&g.screen, cursor)) {
        RECT picked = {};
        if (pickAt(cursor, &picked)) g.selection = picked;
    }
    renderAreaToView(g.screen);

    ShowWindow(g.window, SW_SHOW);
    UpdateWindow(g.window);
    SetForegroundWindow(g.window);
    SetFocus(g.window);
    return true;
}

void close() {
    closeInternal();
}

bool isOpen() {
    return g.window != nullptr;
}

namespace detail {

POINT placeBar(RECT selection, int barW, int barH, int gap, RECT monitorWork) {
    if (barW < 0) barW = 0;
    if (barH < 0) barH = 0;
    if (gap < 0) gap = 0;
    int x = selection.right - barW;
    int y = selection.bottom + gap;
    if (y + barH > monitorWork.bottom) {
        const int above = selection.top - gap - barH;
        if (above >= monitorWork.top) {
            y = above;
        } else {
            const int insideBottom = selection.bottom < monitorWork.bottom ? selection.bottom : monitorWork.bottom;
            y = insideBottom - gap - barH;
        }
    }
    if (x + barW > monitorWork.right) x = monitorWork.right - barW;
    if (x < monitorWork.left) x = monitorWork.left;
    if (y + barH > monitorWork.bottom) y = monitorWork.bottom - barH;
    if (y < monitorWork.top) y = monitorWork.top;
    return POINT{x, y};
}

RECT moveSelection(RECT selection, int dx, int dy, RECT screen) {
    if (empty(selection)) return selection;
    RECT r = selection;
    OffsetRect(&r, dx, dy);
    board::clampRectInto(&r, screen);
    return r;
}

HWND window() {
    return g.window;
}

HWND barWindow() {
    return g.bar;
}

bool barButtonRect(int index, RECT* out) {
    if (!g.bar || !out || index < 0 || index >= kBarButtonCount) return false;
    *out = g.barButtons[index];
    return true;
}

void setArea(int left, int top, int width, int height) {
    if (width > 0 && height > 0) {
        g_area = RECT{left, top, left + width, top + height};
    } else {
        g_area = RECT{0, 0, 0, 0};
    }
}

board::Widths widths() { return g.widths; }

int lastStrokeWidth96() {
    const int index = g.table.lastOnCanvas();
    return index >= 0 ? g.table.at(index).width96 : -1;
}

const wchar_t* barHint() { return barHintText(); }

RECT lensCardRect(POINT cursor, SIZE card, int gap, const RECT& monitorWork) {
    if (card.cx < 0) card.cx = 0;
    if (card.cy < 0) card.cy = 0;
    if (gap < 0) gap = 0;
    int x = cursor.x + gap;
    int y = cursor.y + gap;
    if (x + card.cx > monitorWork.right) x = cursor.x - gap - card.cx;
    if (y + card.cy > monitorWork.bottom) y = cursor.y - gap - card.cy;
    // 翻完还放不下（卡片比工作区还宽，不会发生；防御）才钳：先贴右边、再贴左边——
    // 这个顺序卡片比工作区宽时停在左上，不会被推回右边外面
    if (x + card.cx > monitorWork.right) x = monitorWork.right - card.cx;
    if (x < monitorWork.left) x = monitorWork.left;
    if (y + card.cy > monitorWork.bottom) y = monitorWork.bottom - card.cy;
    if (y < monitorWork.top) y = monitorWork.top;
    return RECT{x, y, x + card.cx, y + card.cy};
}

void formatColorText(COLORREF color, bool hex, wchar_t* out, size_t cap) {
    if (!out || cap == 0) return;
    const int r = (int)(color & 0xFF);
    const int gr = (int)((color >> 8) & 0xFF);
    const int b = (int)((color >> 16) & 0xFF);
    if (hex) {
        _snwprintf_s(out, cap, _TRUNCATE, L"#%02X%02X%02X", r, gr, b);
    } else {
        _snwprintf_s(out, cap, _TRUNCATE, L"rgb(%d, %d, %d)", r, gr, b);
    }
}

COLORREF origPixelAt(int x, int y) {
    if (!g.origBits || g.width <= 0 || g.height <= 0) return 0;
    x = clampRange(x, g.screen.left, g.screen.right - 1);
    y = clampRange(y, g.screen.top, g.screen.bottom - 1);
    const unsigned char* px = g.origBits + ((size_t)(y - g.top) * g.width + (size_t)(x - g.left)) * 4;
    return RGB(px[2], px[1], px[0]);
}

void setConstraintReader(bool (*reader)()) { g_constraint = reader; }

void setControlKeyReader(bool (*reader)()) { g_control = reader; }

void setAltKeyReader(bool (*reader)()) { g_alt = reader; }

bool barButtonEnabled(int index) { return isBarButtonEnabled(index); }

bool lensVisible() { return g.lensOn && g.lens != nullptr && IsWindowVisible(g.lens) != FALSE; }

bool lensRect(RECT* out) {
    if (!g.lens || !out || !IsWindowVisible(g.lens)) return false;
    return GetWindowRect(g.lens, out) != FALSE;
}

bool lensSamplePoint(POINT* out) {
    if (!out || !g.window) return false;
    *out = g.lensAt;
    return true;
}

int lensRefreshCount() { return g.lensRefreshes; }

const wchar_t* lensColorText() {
    static wchar_t text[32] = {};
    if (!g.lensOn || !g.origBits) return L"";
    wchar_t coord[32] = {};
    COLORREF color = 0;
    lensSample(coord, 32, text, 32, &color);
    return text;
}

const wchar_t* lensCoordText() {
    static wchar_t text[32] = {};
    if (!g.lensOn || !g.origBits) return L"";
    wchar_t colorText[32] = {};
    COLORREF color = 0;
    lensSample(text, 32, colorText, 32, &color);
    return text;
}

const wchar_t* lensNote() { return g.lensNote; }

bool selection(RECT* out) {
    if (!out || empty(g.selection)) return false;
    *out = g.selection;
    return true;
}

}  // namespace detail

}  // namespace shot
