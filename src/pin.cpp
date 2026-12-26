// 悬浮贴图与按需标注。
// 独立管理无边框永远置顶窗口 xrec_Pin、按需展开的浮动工具条 xrec_PinBar 与原地文字框 xrec_PinText，
// 支持左键拖动、滚轮缩放、右键菜单、9 种标注工具（含马赛克与文字）及原图分辨率合成回传。
#include "pin.h"

#include <commctrl.h>
#include <windowsx.h>

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "board.h"
#include "boardui.h"
#include "i18n.h"
#include "theme.h"
#include "util.h"

namespace pin {
namespace {

constexpr wchar_t kPinClass[] = L"xrec_Pin";
constexpr wchar_t kBarClass[] = L"xrec_PinBar";
constexpr wchar_t kTextClass[] = L"xrec_PinText";
constexpr UINT_PTR kTimerRepaint = 1;
constexpr UINT kRepaintMs = 12;
constexpr UINT_PTR kTimerWidthHint = 2;  // 工具条右下角的粗细数值显示两秒后换回原来那句
constexpr UINT kWidthHintMs = 2000;
constexpr int kMinScalePercent = 25;
constexpr int kMaxScalePercent = 400;
constexpr int kScaleStep = 10;
constexpr int kMinOpacityPercent = 20;  // 不透明度的下限
constexpr int kOpacityStep = 10;        // 一格 10%
constexpr int kMinSidePx = 48;
constexpr int kMaxErased = 128;
constexpr int kMaxTextChars = 200;
constexpr int kTextMinWidth96 = 120;
constexpr int kTextRightPad96 = 4;
constexpr int kShadowReach = 10;
constexpr int kShadowBelow = 13;

// 工具条第一行共 15 按钮（两道竖分隔线）+ 第二行 5 色 + 1 个粗细菜单 = 21 按钮（96 DPI 卡片 518 × 80）
constexpr int kToolCount = 9;
constexpr int kUndoBtn = 9;
constexpr int kRedoBtn = 10;
constexpr int kClearBtn = 11;
constexpr int kSaveBtn = 12;
constexpr int kCopyBtn = 13;
constexpr int kCloseBtn = 14;
constexpr int kColorFirst = 15;
constexpr int kWidthBtn = 20;
constexpr int kBarButtonCount = kWidthBtn + 1;
constexpr int kColorCount = (int)(sizeof(board::kColors) / sizeof(board::kColors[0]));

// 避免在 EDIT 回调栈内同步销毁自身
constexpr UINT kMsgTextCommit = WM_APP + 1;  // wParam != 0 恢复焦点到 xrec_Pin
constexpr UINT kMsgTextCancel = WM_APP + 2;

// 右键菜单命令 ID
enum MenuId : UINT {
    IdMenuAnnotate = 1001,
    IdMenuCopy = 1002,
    IdMenuSave = 1003,
    IdMenuResetSize = 1004,
    IdMenuClose = 1005,
    IdMenuOpacity = 1006,  // 1006..1010：不透明度子菜单的 100 / 80 / 60 / 40 / 20%
};

constexpr board::Tool kBarTools[kToolCount] = {
    board::Tool::Freehand,    board::Tool::Line, board::Tool::Arrow,  board::Tool::Rect,
    board::Tool::Ellipse,     board::Tool::Highlighter, board::Tool::Text, board::Tool::Mosaic,
    board::Tool::Eraser,
};

// 21 个按钮的悬停提示词条（词条在 i18n 词表里，跟随语言）：0..8 工具、9..14 操作、15..19 颜色、20 粗细
constexpr i18n::Id kButtonTipIds[kBarButtonCount] = {
    i18n::Id::ToolFreehand, i18n::Id::ToolLine,       i18n::Id::ToolArrow,  i18n::Id::ToolRect,
    i18n::Id::ToolEllipse,  i18n::Id::ToolHighlighter, i18n::Id::ToolText,  i18n::Id::ToolMosaic,
    i18n::Id::ToolEraser,
    i18n::Id::ShotTipUndo,  i18n::Id::ShotTipRedo,     i18n::Id::ToolClear,  i18n::Id::ShotTipSavePng,
    i18n::Id::PinTipCopy,   i18n::Id::PinTipHideBar,
    i18n::Id::ColorRed,     i18n::Id::ColorOrange,     i18n::Id::ColorGreen, i18n::Id::ColorBlue,
    i18n::Id::ColorPurple,
    i18n::Id::WidthPicker,
};

struct Session {
    Session* next = nullptr;  // 会话链表，新的在最前
    int id = 0;               // 宿主给这张图的编号
    HWND owner = nullptr;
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

    // 原图与合成 DIB（原图分辨率，32 位自上而下 BGRX，alpha = 255）
    int imgW = 0;
    int imgH = 0;
    unsigned char* origBits = nullptr;
    HDC compDc = nullptr;
    HBITMAP compBitmap = nullptr;
    HGDIOBJ compOld = nullptr;
    unsigned char* compBits = nullptr;

    // 当前贴图显示尺寸、缩放比例与稳定中心点（避免奇偶尺寸缩放时中心 1px 漂移）
    int scalePercent = 100;
    int viewW = 0;
    int viewH = 0;
    int centerX = 0;
    int centerY = 0;
    int wheelCarry = 0;  // 滚轮没攒够一格（120）的余数
    int opacityPercent = 100;  // 整窗不透明度（显示层）：20–100，只影响交画面那一层的 SourceConstantAlpha
    int opacityCarry = 0;      // Ctrl + 滚轮没攒够一格（120）的余数（缩放的 wheelCarry、粗细的 widthCarry 各用各的）
    // 窗口四周留给投影的边（像素，按窗口所在显示器的 DPI 算；96 DPI 下左右上 10、下 13）。
    // 贴图的「位置」一律指图画的位置：窗口矩形去掉这些边
    int marginX = 0;  // 左、右
    int marginTop = 0;
    int marginBottom = 0;
    bool annotating = false;
    bool selected = false;  // 有键盘焦点：选中的，四周带阴影（设计文档 5.1）
    bool draggingWindow = false;
    POINT dragStartScreen = {0, 0};
    RECT dragWinStart = {0, 0, 0, 0};

    // 重画合并队列（原图坐标）
    RECT owed = {0, 0, 0, 0};
    bool repaintScheduled = false;

    // 标注工具状态：activeTool == -1 表示未选中工具（左键仍可拖动贴图）
    int activeTool = -1;
    int colorIndex = 0;
    board::Widths widths;             // 四类各记各的粗细（滚轮设计文档 4.2）
    boardui::ToolCursor toolCursor;
    int widthCarry = 0;          // 调粗细的滚轮没攒够一格（120）的余数（缩放的余数是 wheelCarry，各用各的）
    int widthFeedbackValue = 0;  // 工具条右下角正显示着的粗细数值（0：没在显示）
    board::WidthKind widthFeedbackKind = board::WidthKind::Line;
    int opacityFeedback = 0;  // 工具条右下角正显示着的不透明度数值（0：没在显示）
    COLORREF color = board::kColors[0];
    board::Table table;
    int current = -1;
    bool erasing = false;
    POINT last = {0, 0};
    int erased[kMaxErased] = {};
    int eraseCount = 0;

    // 原地文字框（xrec_PinText）
    HWND textWindow = nullptr;
    HWND textEdit = nullptr;
    RECT textImgRect = {0, 0, 0, 0};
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

    bool exporting = false;
};

Session* g_list = nullptr;  // 开着的贴图，新的在最前
Session* g = nullptr;       // 当前会话：窗口过程和对外接口一进来就把它指到自己那一份上（Bind）
bool g_shadowsSuspended = false;  // 截图定格的那一瞬不画阴影（setShadowsSuspended）
bool (*g_constraint)() = nullptr;  // 空：按 GetKeyState 问（见 constraintHeld）
bool (*g_control)() = nullptr;     // 空：按 GetKeyState 问（见 controlHeld）；这两个和会话无关

// 这个窗口属于哪张贴图：贴图窗、它的工具条、它的文字框或文字框里的控件。不是任何一张的返回空。
// 在链表里按句柄找，不用 GWLP_USERDATA：贴图窗的所属窗口（宿主）自己的 GWLP_USERDATA 放的是宿主的东西
Session* sessionOf(HWND window) {
    if (!window) return nullptr;
    for (Session* s = g_list; s; s = s->next) {
        if (s->window == window || s->bar == window || s->textWindow == window || s->textEdit == window) return s;
        if (s->textWindow && IsChild(s->textWindow, window)) return s;
    }
    return nullptr;
}

// 把 g 指到 session 上，离开作用域时还原成进来之前的那一个。
// 必须是 RAII，不能只在窗口过程的入口赋值：A 贴图处理消息时调 SetFocus，系统会同步把 WM_KILLFOCUS 发给原来
// 有焦点的 B 贴图，B 的窗口过程把 g 换成了自己；不还原的话，回到 A 的处理函数时 g 还是 B，后面动的全是 B
struct Bind {
    Session* prev;
    explicit Bind(Session* session) : prev(g) { g = session; }
    ~Bind() { g = prev; }
    Bind(const Bind&) = delete;
    Bind& operator=(const Bind&) = delete;
};

// 这张贴图还在链表上吗（只比指针的值，不解引用）：往宿主发同步消息的那段时间里，它可能已经被关掉了
bool alive(Session* session) {
    for (Session* s = g_list; s; s = s->next) {
        if (s == session) return true;
    }
    return false;
}

void refreshBar();
void layoutBar();
void placeBarWindow();
void closeTextBox(bool commit, bool restoreFocus);
void flushOwedRepaint();
void commitPinLayered(int x, int y, int newW, int newH);
void refreshPinWindow();
void setAnnotating(bool enabled);
void exportImage(ExportAction action);

// 焦点在这张贴图自己身上，或者在它的文字框里
bool ownsFocus() {
    const HWND focus = GetFocus();
    if (!focus) return false;
    if (focus == g->window) return true;
    return g->textWindow && (focus == g->textWindow || IsChild(g->textWindow, focus));
}

// 选中的贴图带阴影：状态变了就重新交一次画面
void setSelected(bool selected) {
    if (g->selected == selected) return;
    g->selected = selected;
    refreshPinWindow();
}

// 按现在的焦点对一遍选中的状态
void syncSelected() { setSelected(ownsFocus()); }

// 工具条上的粗细按钮、落笔时用的是哪一类的值：没选工具或选着橡皮（它没有粗细）时按线的算
board::WidthKind barWidthKind() {
    board::WidthKind kind = board::WidthKind::Line;
    if (g->activeTool >= 0 && g->activeTool < kToolCount) board::kindOf(kBarTools[g->activeTool], &kind);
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

void logPinFailure(const char* what) {
    char line[160] = {};
    snprintf(line, sizeof(line), "pin: %s FAILED (GetLastError=%lu)", what, GetLastError());
    util::logPrint(line);
}

// 「约束键（Shift）按着吗」只从这里读。吸附在原图坐标里做：
// 放到 150%、250% 看还是正方形、正圆、45 度
bool constraintHeld() {
    if (g_constraint) return g_constraint();
    return (GetKeyState(VK_SHIFT) & 0x8000) != 0;
}

// 「Ctrl 按着吗」只从这里读：键盘快捷键走它，测试能换读法
bool controlHeld() {
    if (g_control) return g_control();
    return (GetKeyState(VK_CONTROL) & 0x8000) != 0;
}

UINT pinDpi() {
    const UINT dpi = g->window ? GetDpiForWindow(g->window) : 96;
    return dpi ? dpi : 96;
}

// 四周留给投影的边按窗口所在显示器的 DPI 算（数由 theme 给：96 DPI 下左右上 10、下 13）
void updateMargins() {
    int bottom = 0;
    theme::shadowMargins(pinDpi(), &g->marginX, &bottom);
    g->marginTop = g->marginX;
    g->marginBottom = bottom;
}

// 图画在屏幕上的矩形：窗口矩形去掉四周的边
void pictureRect(RECT* out) {
    RECT wr = {};
    GetWindowRect(g->window, &wr);
    wr.left += g->marginX;
    wr.top += g->marginTop;
    wr.right -= g->marginX;
    wr.bottom -= g->marginBottom;
    *out = wr;
}

// 鼠标消息的客户区坐标换成图画上的坐标（去掉左、上的边）
POINT imagePoint(LPARAM lParam) {
    return POINT{GET_X_LPARAM(lParam) - g->marginX, GET_Y_LPARAM(lParam) - g->marginTop};
}

// 这一点在图画上吗（落在四周的边上就不在）
bool onPicture(POINT imagePt) {
    return imagePt.x >= 0 && imagePt.y >= 0 && imagePt.x < g->viewW && imagePt.y < g->viewH;
}

RECT imageBounds() { return RECT{0, 0, g->imgW, g->imgH}; }

// 按缩放百分比计算窗口客户区尺寸，保持宽高比且最小边不低于 48px（原图本身小于 48px 时不强行放大）
void viewSizeForScale(int imgW, int imgH, int scalePercent, int* outW, int* outH) {
    const int pct = detail::clampScalePercent(scalePercent);
    int w = MulDiv(imgW, pct, 100);
    int h = MulDiv(imgH, pct, 100);
    const int minImg = imgW < imgH ? imgW : imgH;
    const int minLimit = minImg < kMinSidePx ? minImg : kMinSidePx;
    const int curMin = w < h ? w : h;
    if (curMin < minLimit && minImg > 0) {
        if (imgW <= imgH) {
            w = minLimit;
            h = MulDiv(imgH, minLimit, imgW);
        } else {
            h = minLimit;
            w = MulDiv(imgW, minLimit, imgH);
        }
    }
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    *outW = w;
    *outH = h;
}

// ---- 笔画渲染（全部使用原图坐标，合成到 compDc / compBits）----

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

void copyOrigRectTo(unsigned char* dstBits, int dstStride, int dstOriginX, int dstOriginY, const RECT& imgArea) {
    if (!g->origBits || !dstBits) return;
    const RECT full = imageBounds();
    RECT clipped = {};
    if (!IntersectRect(&clipped, &imgArea, &full)) return;
    const int srcStride = g->imgW * 4;
    const int wBytes = (clipped.right - clipped.left) * 4;
    for (int y = clipped.top; y < clipped.bottom; ++y) {
        const unsigned char* src = g->origBits + (size_t)y * srcStride + (size_t)clipped.left * 4;
        unsigned char* dst = dstBits + (size_t)(y - dstOriginY) * dstStride + (size_t)(clipped.left - dstOriginX) * 4;
        memcpy(dst, src, (size_t)wBytes);
    }
}

void drawStrokeRangeD2D(theme::Canvas& canvas, const RECT& area, int fromIndex, int toIndex) {
    for (int i = fromIndex; i < toIndex; ++i) {
        const board::Stroke& stroke = g->table.at(i);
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

void blendTextStrokeOn(unsigned char* bits, int stride, const board::Stroke& stroke, const RECT& clipImg) {
    RECT overlap = {};
    if (!IntersectRect(&overlap, &stroke.textBounds, &clipImg)) return;
    const int textWidth = stroke.textBounds.right - stroke.textBounds.left;
    const int srcX = overlap.left - stroke.textBounds.left;
    const int srcY = overlap.top - stroke.textBounds.top;
    const unsigned char* mask = stroke.coverage + (size_t)srcY * textWidth + srcX;
    board::blendMask(bits, stride, mask, textWidth, overlap.right - overlap.left, overlap.bottom - overlap.top,
                     overlap.left, overlap.top, stroke.color, 255);
}

void ensureMask(int width, int height) {
    if (g->maskDc && g->maskWidth >= width && g->maskHeight >= height) return;
    const int nextWidth = width > g->maskWidth ? width : g->maskWidth;
    const int nextHeight = height > g->maskHeight ? height : g->maskHeight;
    if (g->maskDc) {
        if (g->maskOld) SelectObject(g->maskDc, g->maskOld);
        DeleteDC(g->maskDc);
        DeleteObject(g->maskBitmap);
        g->maskDc = nullptr;
        g->maskBitmap = nullptr;
        g->maskOld = nullptr;
        g->maskBits = nullptr;
        g->maskWidth = 0;
        g->maskHeight = 0;
    }
    BITMAPINFO info = {};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = nextWidth;
    info.bmiHeader.biHeight = -nextHeight;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    g->maskBitmap = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, reinterpret_cast<void**>(&g->maskBits), nullptr, 0);
    if (!g->maskBitmap) return;
    g->maskDc = CreateCompatibleDC(nullptr);
    if (!g->maskDc) {
        DeleteObject(g->maskBitmap);
        g->maskBitmap = nullptr;
        g->maskBits = nullptr;
        return;
    }
    g->maskOld = SelectObject(g->maskDc, g->maskBitmap);
    g->maskWidth = nextWidth;
    g->maskHeight = nextHeight;
}

void drawPlainStrokeOn(unsigned char* bits, int bmpStride, const board::Stroke& stroke, const RECT& clipImg, int width,
                       int height) {
    const int maskStride = g->maskWidth * 4;
    LOGBRUSH brush = {};
    brush.lbStyle = BS_SOLID;
    brush.lbColor = RGB(255, 255, 255);
    const int penWidth = board::widthOf(stroke);
    HPEN pen = ExtCreatePen(PS_GEOMETRIC | PS_SOLID | PS_ENDCAP_ROUND | PS_JOIN_ROUND, (DWORD)penWidth, &brush, 0,
                            nullptr);
    if (!pen) return;
    const HGDIOBJ oldPen = SelectObject(g->maskDc, pen);
    for (int y = 0; y < height; ++y) memset(g->maskBits + (size_t)y * maskStride, 0, (size_t)width * 4);
    if (stroke.tool == board::Tool::Rect || stroke.tool == board::Tool::Ellipse) {
        const RECT frame = board::frameOf(stroke);
        if (stroke.tool == board::Tool::Rect) {
            Rectangle(g->maskDc, frame.left, frame.top, frame.right, frame.bottom);
        } else {
            Ellipse(g->maskDc, frame.left, frame.top, frame.right, frame.bottom);
        }
    } else if (stroke.tool == board::Tool::Arrow) {
        const POINT from = stroke.points[0];
        const POINT to = stroke.points[stroke.pointCount - 1];
        POINT shaft[2] = {};
        if (arrowShaft(from, to, penWidth, stroke.dpi, shaft)) {
            Polyline(g->maskDc, shaft, 2);
        }
        POINT tri[3] = {};
        if (board::arrowHead(from, to, penWidth, stroke.dpi, tri)) {
            const HGDIOBJ prevBrush = SelectObject(g->maskDc, GetStockObject(WHITE_BRUSH));
            const HGDIOBJ prevPen = SelectObject(g->maskDc, GetStockObject(NULL_PEN));
            Polygon(g->maskDc, tri, 3);
            SelectObject(g->maskDc, prevPen);
            SelectObject(g->maskDc, prevBrush);
        }
    } else if (stroke.pointCount == 1) {
        const POINT p = stroke.points[0];
        const int radius = penWidth / 2;
        const HGDIOBJ prevBrush = SelectObject(g->maskDc, GetStockObject(WHITE_BRUSH));
        const HGDIOBJ prevPen = SelectObject(g->maskDc, GetStockObject(NULL_PEN));
        Ellipse(g->maskDc, p.x - radius, p.y - radius, p.x - radius + penWidth + 1, p.y - radius + penWidth + 1);
        SelectObject(g->maskDc, prevPen);
        SelectObject(g->maskDc, prevBrush);
    } else {
        Polyline(g->maskDc, stroke.points, stroke.pointCount);
    }
    GdiFlush();
    for (int y = 0; y < height; ++y) {
        unsigned char* row = g->maskBits + (size_t)y * maskStride;
        for (int x = 0; x < width; ++x) row[x] = row[x * 4];
    }
    board::blendMask(bits, bmpStride, g->maskBits, maskStride, width, height, clipImg.left, clipImg.top, stroke.color,
                     alphaOf(stroke));
    SelectObject(g->maskDc, oldPen);
    DeleteObject(pen);
}

void drawPlainMosaicOn(unsigned char* bits, int bmpStride, const board::Stroke& stroke, const RECT& clipImg) {
    const int block = stroke.mosaicBlock;
    for (int c = 0; c < stroke.cellCount; ++c) {
        const board::MosaicCell& cell = stroke.cells[c];
        const RECT r = {cell.gx * block, cell.gy * block, (cell.gx + 1) * block, (cell.gy + 1) * block};
        RECT ov = {};
        if (!IntersectRect(&ov, &r, &clipImg)) continue;
        const unsigned char b = (unsigned char)((cell.color >> 16) & 0xFF);
        const unsigned char gr = (unsigned char)((cell.color >> 8) & 0xFF);
        const unsigned char red = (unsigned char)(cell.color & 0xFF);
        for (int y = ov.top; y < ov.bottom; ++y) {
            unsigned char* row = bits + (size_t)y * bmpStride;
            for (int x = ov.left; x < ov.right; ++x) {
                unsigned char* px = row + (size_t)x * 4;
                px[0] = b;
                px[1] = gr;
                px[2] = red;
                px[3] = 255;
            }
        }
    }
}

void drawPlainOn(unsigned char* bits, int bmpStride, const RECT& clipImg) {
    const int width = clipImg.right - clipImg.left;
    const int height = clipImg.bottom - clipImg.top;
    bool maskReady = false;
    HGDIOBJ oldBrush = nullptr;
    for (int i = 0; i < g->table.count(); ++i) {
        const board::Stroke& stroke = g->table.at(i);
        RECT overlap = {};
        if (!drawable(stroke) || !IntersectRect(&overlap, &stroke.bounds, &clipImg)) continue;
        if (stroke.tool == board::Tool::Text) {
            blendTextStrokeOn(bits, bmpStride, stroke, clipImg);
            continue;
        }
        if (stroke.tool == board::Tool::Mosaic) {
            drawPlainMosaicOn(bits, bmpStride, stroke, clipImg);
            continue;
        }
        if (!maskReady) {
            ensureMask(width, height);
            if (!g->maskDc) continue;
            SetViewportOrgEx(g->maskDc, -clipImg.left, -clipImg.top, nullptr);
            oldBrush = SelectObject(g->maskDc, GetStockObject(NULL_BRUSH));
            maskReady = true;
        }
        drawPlainStrokeOn(bits, bmpStride, stroke, clipImg, width, height);
    }
    if (maskReady) {
        SelectObject(g->maskDc, oldBrush);
        SetViewportOrgEx(g->maskDc, 0, 0, nullptr);
    }
}

void renderAreaToComp(const RECT& imgArea) {
    if (!g->origBits || !g->compBits || !g->compDc) return;
    const RECT full = imageBounds();
    RECT clipped = {};
    if (!IntersectRect(&clipped, &imgArea, &full)) return;
    const int stride = g->imgW * 4;
    copyOrigRectTo(g->compBits, stride, 0, 0, clipped);

    const int count = g->table.count();
    bool any = false;
    for (int i = 0; i < count; ++i) {
        const board::Stroke& stroke = g->table.at(i);
        RECT overlap = {};
        if (drawable(stroke) && IntersectRect(&overlap, &stroke.bounds, &clipped)) {
            any = true;
            break;
        }
    }
    if (any) {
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
                return theme::paintDib(g->compDc, clipped, 96, [&](theme::Canvas& canvas) {
                    canvas.setOrigin(clipped.left, clipped.top);
                    drawStrokeRangeD2D(canvas, clipped, start, end);
                });
            };
            for (int i = 0; i < count; ++i) {
                const board::Stroke& stroke = g->table.at(i);
                RECT overlap = {};
                if (!drawable(stroke) || !IntersectRect(&overlap, &stroke.bounds, &clipped)) continue;
                if (stroke.tool == board::Tool::Text) {
                    if (!flushRun()) {
                        d2dFailed = true;
                        break;
                    }
                    blendTextStrokeOn(g->compBits, stride, stroke, clipped);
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
            copyOrigRectTo(g->compBits, stride, 0, 0, clipped);
            drawPlainOn(g->compBits, stride, clipped);
        }
    }

    if (g->window) refreshPinWindow();
}

void owe(const RECT& imgRect) {
    if (empty(imgRect)) return;
    unite(&g->owed, imgRect);
    if (g->repaintScheduled || !g->window) return;
    g->repaintScheduled = SetTimer(g->window, kTimerRepaint, kRepaintMs, nullptr) != 0;
    if (!g->repaintScheduled) flushOwedRepaint();
}

void flushOwedRepaint() {
    if (g->window) KillTimer(g->window, kTimerRepaint);
    g->repaintScheduled = false;
    const RECT dirty = g->owed;
    g->owed = RECT{0, 0, 0, 0};
    if (!empty(dirty)) {
        renderAreaToComp(dirty);
    }
}

// ---- 标注绘制交互（9 种工具，坐标均为原图坐标）----

RECT segmentBox(POINT a, POINT b, int reach) {
    RECT box = {0, 0, 0, 0};
    const POINT both[2] = {a, b};
    board::polylineBounds(both, 2, reach, &box);
    return box;
}

void beginStroke(POINT imgPt) {
    if (g->activeTool < 0 || g->activeTool >= kToolCount) return;
    const board::Tool tool = kBarTools[g->activeTool];
    const UINT dpi = pinDpi();
    if (tool == board::Tool::Mosaic) {
        int blockPx = board::scaleFor(dpi, board::kMosaicBlock);
        if (blockPx < 4) blockPx = 4;
        g->current = g->table.addMosaic(g->widths.value[(int)board::WidthKind::Mosaic], dpi, blockPx);
        if (g->current < 0) return;
        g->last = imgPt;
        SetCapture(g->window);
        RECT dirty = {0, 0, 0, 0};
        g->table.paintMosaic(g->current, imgPt, imgPt, g->origBits, imageBounds(), imageBounds(), &dirty);
        owe(dirty);
        return;
    }
    g->current = g->table.add(tool, g->color, g->widths.value[(int)barWidthKind()], dpi);
    if (g->current < 0) return;
    if (!g->table.appendPoint(g->current, imgPt)) {
        g->table.discard(g->current);
        g->current = -1;
        return;
    }
    g->last = imgPt;
    SetCapture(g->window);
    if (isFreehand(tool)) owe(g->table.at(g->current).bounds);
}

void moveStrokeTo(POINT imgPt) {
    const board::Stroke& stroke = g->table.at(g->current);
    if (stroke.tool == board::Tool::Mosaic) {
        if (imgPt.x == g->last.x && imgPt.y == g->last.y) return;
        RECT dirty = {};
        g->table.paintMosaic(g->current, g->last, imgPt, g->origBits, imageBounds(), imageBounds(), &dirty);
        owe(dirty);
        g->last = imgPt;
        return;
    }
    if (isFreehand(stroke.tool)) {
        if (imgPt.x == g->last.x && imgPt.y == g->last.y) return;
        const RECT added = segmentBox(g->last, imgPt, board::reachOf(stroke));
        if (g->table.appendPoint(g->current, imgPt)) {
            owe(added);
            g->last = imgPt;
        }
    } else {
        const RECT previous = stroke.bounds;
        // 约束键按着时终点先吸附：在原图坐标里吸
        const POINT target =
            constraintHeld() ? board::constrainPoint(stroke.tool, stroke.points[0], imgPt) : imgPt;
        if (g->table.moveLastPoint(g->current, target)) {
            RECT dirty = previous;
            unite(&dirty, g->table.at(g->current).bounds);
            owe(dirty);
            g->last = imgPt;
        }
    }
}

void eraseAlong(POINT from, POINT to) {
    const int reach = board::scaleFor(pinDpi(), board::kEraserReach);
    const int dx = to.x - from.x;
    const int dy = to.y - from.y;
    const int length = apart(to.x, from.x) > apart(to.y, from.y) ? apart(to.x, from.x) : apart(to.y, from.y);
    const int step = reach / 2 > 0 ? reach / 2 : 1;
    RECT dirty = {0, 0, 0, 0};
    for (int at = 0; at <= length; at += step) {
        const int t = at + step > length ? length : at;
        const POINT p = {from.x + dx * t / (length > 0 ? length : 1), from.y + dy * t / (length > 0 ? length : 1)};
        for (int i = 0; i < g->table.count(); ++i) {
            const board::Stroke& stroke = g->table.at(i);
            if (!drawable(stroke)) continue;
            RECT around = stroke.bounds;
            const int margin = board::scaleFor(stroke.dpi, board::kEraserReach);
            InflateRect(&around, margin, margin);
            if (!PtInRect(&around, p) || !board::strokeHit(stroke, p)) continue;
            g->table.setAlive(i, false);
            unite(&dirty, stroke.bounds);
            if (g->eraseCount < kMaxErased) g->erased[g->eraseCount++] = i;
        }
    }
    owe(dirty);
}

void endStroke() {
    if (g->erasing) {
        g->erasing = false;
        if (g->eraseCount > 0) g->table.pushRemove(g->erased, g->eraseCount);
        g->eraseCount = 0;
    }
    if (g->current >= 0) {
        const board::Stroke& stroke = g->table.at(g->current);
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
            g->table.discard(g->current);
            owe(dirty);
        } else {
            g->table.pushAdd(g->current);
        }
        g->current = -1;
    }
    if (g->window && GetCapture() == g->window) ReleaseCapture();
    refreshBar();
}

void undo() {
    if (!g->window || g->current >= 0 || g->erasing) return;
    closeTextBox(true, true);
    RECT dirty = {0, 0, 0, 0};
    if (g->table.undo(&dirty)) {
        owe(dirty);
        refreshBar();
    }
}

void redo() {
    if (!g->window || g->current >= 0 || g->erasing) return;
    closeTextBox(true, true);
    RECT dirty = {0, 0, 0, 0};
    if (g->table.redo(&dirty)) {
        owe(dirty);
        refreshBar();
    }
}

void clearAnnotations() {
    if (!g->window || g->current >= 0 || g->erasing) return;
    closeTextBox(true, true);
    RECT dirty = {0, 0, 0, 0};
    if (g->table.clear(&dirty)) {
        owe(dirty);
        refreshBar();
    }
}

// ---- 原地文字框（xrec_PinText：直接从 origBits 裁背景做透明 EDIT）----

bool isTextSpace(wchar_t ch) {
    return ch == L' ' || ch == L'\t' || ch == L'\r' || ch == L'\n';
}

void releaseTextResources() {
    if (g->textBackdropBrush) {
        DeleteObject(g->textBackdropBrush);
        g->textBackdropBrush = nullptr;
    }
    if (g->textBackdropBitmap) {
        DeleteObject(g->textBackdropBitmap);
        g->textBackdropBitmap = nullptr;
    }
    g->textBackdropBits = nullptr;
}

void closeTextBox(bool commit, bool restoreFocus) {
    if (!g->textWindow || g->closingText) return;
    g->closingText = true;

    if (commit && g->textEdit && g->origBits) {
        wchar_t buf[kMaxTextChars + 4] = {};
        int len = GetWindowTextW(g->textEdit, buf, kMaxTextChars + 4);
        while (len > 0 && isTextSpace(buf[len - 1])) --len;
        buf[len] = 0;
        if (len > 0) {
            const int stripW = g->textImgRect.right - g->textImgRect.left;
            const int stripH = g->textImgRect.bottom - g->textImgRect.top;
            if (stripW > 0 && stripH > 0) {
                const size_t stripBytes = (size_t)stripW * (size_t)stripH * 4;
                unsigned char* origStrip = static_cast<unsigned char*>(util::detail::allocObject(stripBytes));
                BITMAPINFO info = {};
                info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
                info.bmiHeader.biWidth = stripW;
                info.bmiHeader.biHeight = -stripH;
                info.bmiHeader.biPlanes = 1;
                info.bmiHeader.biBitCount = 32;
                unsigned char* drawnBits = nullptr;
                HDC dc = CreateCompatibleDC(nullptr);
                HBITMAP bmp = (dc && origStrip)
                                  ? CreateDIBSection(dc, &info, DIB_RGB_COLORS,
                                                     reinterpret_cast<void**>(&drawnBits), nullptr, 0)
                                  : nullptr;
                if (origStrip && dc && bmp && drawnBits) {
                    copyOrigRectTo(origStrip, stripW * 4, g->textImgRect.left, g->textImgRect.top, g->textImgRect);
                    const HGDIOBJ oldBmp = SelectObject(dc, bmp);
                    memcpy(drawnBits, origStrip, stripBytes);
                    const HFONT font = util::messageFont(g->textDpi, g->textSize96, false, true);
                    const HGDIOBJ oldFont = font ? SelectObject(dc, font) : nullptr;
                    SIZE ext = {};
                    GetTextExtentPoint32W(dc, buf, len, &ext);
                    int textW = ext.cx + 2;
                    if (textW < 1) textW = 1;
                    if (textW > stripW) textW = stripW;
                    SetBkMode(dc, TRANSPARENT);
                    SetTextColor(dc, g->textColor);
                    const RECT clip = {0, 0, textW, stripH};
                    ExtTextOutW(dc, 0, 0, ETO_CLIPPED, &clip, buf, (UINT)len, nullptr);
                    GdiFlush();
                    if (oldFont) SelectObject(dc, oldFont);
                    SelectObject(dc, oldBmp);

                    unsigned char* coverage =
                        static_cast<unsigned char*>(util::detail::allocObject((size_t)textW * (size_t)stripH));
                    int index = -1;
                    const RECT bounds = {g->textImgRect.left, g->textImgRect.top, g->textImgRect.left + textW,
                                         g->textImgRect.top + stripH};
                    if (coverage) {
                        board::coverageOf(drawnBits, origStrip, stripW * 4, textW, stripH, g->textColor, coverage);
                        index = g->table.addText(g->textColor, g->textSize96, g->textDpi, bounds, buf, coverage);
                        util::detail::freeObject(coverage);
                    }
                    DeleteObject(bmp);
                    DeleteDC(dc);
                    util::detail::freeObject(origStrip);
                    if (index >= 0) {
                        g->table.pushAdd(index);
                        renderAreaToComp(bounds);
                        if (g->window) UpdateWindow(g->window);
                    }
                } else {
                    logPinFailure("drawing text onto backdrop");
                    if (bmp) DeleteObject(bmp);
                    if (dc) DeleteDC(dc);
                    if (origStrip) util::detail::freeObject(origStrip);
                }
            }
        }
    }

    const HWND tw = g->textWindow;
    g->textWindow = nullptr;
    g->textEdit = nullptr;
    DestroyWindow(tw);
    releaseTextResources();
    g->closingText = false;

    if (restoreFocus && g->window && IsWindow(g->window)) {
        SetFocus(g->window);
    }
    refreshBar();
    syncSelected();  // 焦点可能在文字框里去了别的窗口，贴图自己收不到焦点消息：按现在的焦点对一遍
}

LRESULT CALLBACK editSubclassProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam, UINT_PTR uIdSubclass,
                                  DWORD_PTR dwRefData) {
    (void)dwRefData;
    if (message == WM_NCDESTROY) RemoveWindowSubclass(hwnd, editSubclassProc, uIdSubclass);
    Bind bind(sessionOf(hwnd));
    if (!g) return DefSubclassProc(hwnd, message, wParam, lParam);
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
        if (!g->closingText && g->textWindow) {
            PostMessageW(GetParent(hwnd), kMsgTextCommit, 0, 0);
        }
        break;
    default:
        break;
    }
    return DefSubclassProc(hwnd, message, wParam, lParam);
}

LRESULT CALLBACK textProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    Bind bind(sessionOf(window));
    if (!g) return DefWindowProcW(window, message, wParam, lParam);
    switch (message) {
    case WM_ERASEBKGND:
        return 1;
    case WM_CTLCOLOREDIT: {
        HDC dc = (HDC)wParam;
        SetTextColor(dc, g->textColor);
        SetBkMode(dc, TRANSPARENT);
        SetBrushOrgEx(dc, 0, 0, nullptr);
        return (LRESULT)g->textBackdropBrush;
    }
    case kMsgTextCommit:
        closeTextBox(true, wParam != 0);
        return 0;
    case kMsgTextCancel:
        closeTextBox(false, wParam != 0);
        return 0;
    case WM_NCDESTROY:
        if (g->textWindow == window) {
            g->textWindow = nullptr;
            g->textEdit = nullptr;
            releaseTextResources();
        }
        return 0;
    default:
        break;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

void openTextBox(POINT imgPt) {
    if (!g->window || !g->origBits || g->imgW <= 0 || g->imgH <= 0) return;
    if (g->textWindow) closeTextBox(true, false);

    const UINT dpi = pinDpi();
    const int size96 = g->widths.value[(int)board::WidthKind::Text];
    const HFONT imgFont = util::messageFont(dpi, size96, false, true);
    int imgLineH = board::scaleFor(dpi, size96 + 7);
    HDC measureDc = CreateCompatibleDC(nullptr);
    if (measureDc) {
        const HGDIOBJ oldFont = imgFont ? SelectObject(measureDc, imgFont) : nullptr;
        TEXTMETRICW tm = {};
        if (GetTextMetricsW(measureDc, &tm) && tm.tmHeight > 0) imgLineH = tm.tmHeight;
        if (oldFont) SelectObject(measureDc, oldFont);
        DeleteDC(measureDc);
    }

    const int minW = board::scaleFor(dpi, kTextMinWidth96);
    const int rightPad = board::scaleFor(dpi, kTextRightPad96);
    const int rightLimit = g->imgW - rightPad > 16 ? g->imgW - rightPad : g->imgW;
    int imgX = imgPt.x;
    if (rightLimit - imgX < minW) imgX = rightLimit - minW;
    if (imgX < 0) imgX = 0;
    int imgY = imgPt.y;
    if (imgY + imgLineH > g->imgH) imgY = g->imgH - imgLineH;
    if (imgY < 0) imgY = 0;
    const int stripImgW = rightLimit - imgX;
    const int stripImgH = (imgY + imgLineH <= g->imgH) ? imgLineH : (g->imgH - imgY);
    if (stripImgW < 8 || stripImgH < 4) return;

    RECT winRect = {};
    pictureRect(&winRect);  // 图画的矩形（不含四周的边）
    const int editX = winRect.left + MulDiv(imgX, g->viewW, g->imgW);
    const int editY = winRect.top + MulDiv(imgY, g->viewH, g->imgH);
    int editW = MulDiv(stripImgW, g->viewW, g->imgW);
    int editH = MulDiv(stripImgH, g->viewH, g->imgH);
    if (editW < 8) editW = 8;
    if (editH < 4) editH = 4;

    // 从 origBits 裁出编辑框底图做成图案刷子（缩放时等比贴入）
    BITMAPINFO info = {};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = editW;
    info.bmiHeader.biHeight = -editH;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    g->textBackdropBitmap =
        CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, reinterpret_cast<void**>(&g->textBackdropBits), nullptr, 0);
    if (!g->textBackdropBitmap || !g->textBackdropBits) {
        logPinFailure("creating text box backdrop DIB");
        releaseTextResources();
        return;
    }
    const RECT stripImg = {imgX, imgY, imgX + stripImgW, imgY + stripImgH};
    if (editW == stripImgW && editH == stripImgH) {
        copyOrigRectTo(g->textBackdropBits, editW * 4, imgX, imgY, stripImg);
    } else {
        HDC backDc = CreateCompatibleDC(nullptr);
        if (backDc) {
            const HGDIOBJ oldBmp = SelectObject(backDc, g->textBackdropBitmap);
            BITMAPINFO srcInfo = {};
            srcInfo.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
            srcInfo.bmiHeader.biWidth = g->imgW;
            srcInfo.bmiHeader.biHeight = -g->imgH;
            srcInfo.bmiHeader.biPlanes = 1;
            srcInfo.bmiHeader.biBitCount = 32;
            SetStretchBltMode(backDc, HALFTONE);
            SetBrushOrgEx(backDc, 0, 0, nullptr);
            // StretchDIBits 源 Y 在自上而下位图上仍以底边为原点：ySrc = imgH - (imgY + stripImgH)
            StretchDIBits(backDc, 0, 0, editW, editH, imgX, g->imgH - (imgY + stripImgH), stripImgW, stripImgH,
                          g->origBits, &srcInfo, DIB_RGB_COLORS, SRCCOPY);
            GdiFlush();
            SelectObject(backDc, oldBmp);
            DeleteDC(backDc);
        }
    }
    g->textBackdropBrush = CreatePatternBrush(g->textBackdropBitmap);
    if (!g->textBackdropBrush) {
        logPinFailure("creating text box backdrop brush");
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
        logPinFailure("registering text box window class");
        releaseTextResources();
        return;
    }

    g->textImgRect = stripImg;
    g->textDpi = dpi;
    g->textSize96 = size96;
    g->textColor = g->color;

    g->textWindow = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, kTextClass, L"", WS_POPUP, editX, editY, editW,
                                   editH, g->window, nullptr, hInst, nullptr);
    if (!g->textWindow) {
        logPinFailure("creating text box window");
        releaseTextResources();
        return;
    }
    g->textEdit = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_LEFT | ES_AUTOHSCROLL, 0, 0, editW, editH,
                                 g->textWindow, nullptr, hInst, nullptr);
    if (!g->textEdit) {
        logPinFailure("creating text box edit control");
        g->closingText = true;
        const HWND tw = g->textWindow;
        g->textWindow = nullptr;
        DestroyWindow(tw);
        releaseTextResources();
        g->closingText = false;
        return;
    }
    const int editSize96 = clampRange(MulDiv(size96, g->viewH, g->imgH), 8, 128);
    const HFONT editFont = util::messageFont(dpi, editSize96, false, true);
    if (editFont) SendMessageW(g->textEdit, WM_SETFONT, (WPARAM)editFont, FALSE);
    SendMessageW(g->textEdit, EM_SETLIMITTEXT, kMaxTextChars, 0);
    // EM_SETMARGINS 必须在 WM_SETFONT 之后发
    SendMessageW(g->textEdit, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(0, 0));
    if (!SetWindowSubclass(g->textEdit, editSubclassProc, 1, 0)) {
        logPinFailure("subclassing text box edit control");
        g->closingText = true;
        const HWND tw = g->textWindow;
        g->textWindow = nullptr;
        g->textEdit = nullptr;
        DestroyWindow(tw);
        releaseTextResources();
        g->closingText = false;
        return;
    }

    ShowWindow(g->textWindow, SW_SHOW);
    SetFocus(g->textEdit);
}

// ---- 浮动工具条（xrec_PinBar，固定两行 21 按钮，96 DPI 518 × 80）----

int barScale(UINT dpi, int value96) { return theme::scale(dpi ? dpi : 96, value96); }

UINT barDpi() {
    const UINT dpi = g->bar ? GetDpiForWindow(g->bar) : 96;
    return dpi ? dpi : 96;
}

bool isBarButtonEnabled(int index) {
    if (!g->bar || index < 0 || index >= kBarButtonCount) return false;
    if (index == kUndoBtn) return g->table.undoCount() > 0;
    if (index == kRedoBtn) return g->table.redoCount() > 0;
    if (index == kClearBtn) return g->table.hasAlive();
    return true;
}

int barButtonAt(POINT pt) {
    for (int i = 0; i < kBarButtonCount; ++i) {
        if (PtInRect(&g->barButtons[i], pt)) return i;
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
    const bool hover = enabled && g->barHover == index;
    const bool pressed = enabled && g->barPressed == index;
    const bool selected = (index >= 0 && index < kToolCount && g->activeTool == index);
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
    case kCopyBtn: {  // 复制
        const POINT back[3] = {pt(6, 2), pt(13, 2), pt(13, 10)};
        const POINT tl = pt(3, 5);
        const POINT br = pt(10, 14);
        canvas.strokePath(back, 3, thinW, color, 255);
        canvas.strokeRound(RECT{tl.x, tl.y, br.x, br.y}, barScale(dpi, 1), thinW, color);
        break;
    }
    case kCloseBtn: {  // 收起工具条 ×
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
    default:
        break;
    }
}

// 工具条右下角的提示：刚滚过或点过粗细按钮的两秒里是「线宽 8 像素」，滚过不透明度是「不透明度 90%」，
// 不然是原来那句（文案走 i18n，跟随语言）
const wchar_t* barHintText() {
    if (g->opacityFeedback > 0) {
        static wchar_t hint[64] = {};
        i18n::format(hint, 64, i18n::Id::PinHintOpacity, i18n::Arg(g->opacityFeedback));
        return hint;
    }
    if (g->widthFeedbackValue > 0) {
        static wchar_t hint[64] = {};
        board::describeWidth(g->widthFeedbackKind, g->widthFeedbackValue, hint, 64);
        return hint;
    }
    return i18n::tr(i18n::Id::PinBarHint);
}

void drawBar(theme::Canvas& canvas) {
    if (!g->bar) return;
    const UINT dpi = barDpi();
    const theme::Palette& palette = theme::colors();
    const int cardRadius = barScale(dpi, 12);
    const int btnRadius = barScale(dpi, 6);
    const int unit = barScale(dpi, 1) > 1 ? barScale(dpi, 1) : 1;

    if (g->barLayered) canvas.shadow(g->barCard, cardRadius);
    canvas.fillRound(g->barCard, cardRadius, palette.card);
    canvas.strokeRound(g->barCard, cardRadius, unit, palette.floatLine);
    canvas.fillRect(g->barDivider, palette.line);
    canvas.fillRect(g->barDivider2, palette.line);

    for (int i = 0; i < kBarButtonCount; ++i) {
        const RECT& btn = g->barButtons[i];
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
            if (g->colorIndex == i - kColorFirst) {
                const int ring = barScale(dpi, 20);
                const int ringW = barScale(dpi, 2) > 1 ? barScale(dpi, 2) : 1;
                const RECT ringRect = {cx - ring / 2, cy - ring / 2, cx - ring / 2 + ring, cy - ring / 2 + ring};
                canvas.strokeEllipse(ringRect, ringW, palette.accent);
            }
            canvas.fillEllipse(dotRect, board::kColors[i - kColorFirst]);
        } else {
            const board::WidthKind kind = barWidthKind();
            boardui::drawWidth(&canvas, nullptr, btn, dpi, kind, g->widths.value[(int)kind], iconColor);
        }
    }

    canvas.text(barHintText(), -1, g->barHint, theme::Font::Caption, palette.ink2, theme::Align::Right);
}

void paintBarPlain(HDC dc) {
    if (!g->bar || !dc) return;
    const UINT dpi = barDpi();
    const theme::Palette& palette = theme::colors();

    FillRect(dc, &g->barCard, theme::solidBrush(palette.card));
    FrameRect(dc, &g->barCard, theme::solidBrush(palette.floatLine));
    FillRect(dc, &g->barDivider, theme::solidBrush(palette.line));
    FillRect(dc, &g->barDivider2, theme::solidBrush(palette.line));

    for (int i = 0; i < kBarButtonCount; ++i) {
        const RECT& btn = g->barButtons[i];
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
            if (g->colorIndex == i - kColorFirst) {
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
            boardui::drawWidth(nullptr, dc, btn, dpi, kind, g->widths.value[(int)kind], iconColor);
        }
    }

    const HFONT captionFont = util::messageFont(dpi, 11, false);
    const HGDIOBJ oldFont = captionFont ? SelectObject(dc, captionFont) : nullptr;
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, palette.ink2);
    RECT hintRect = g->barHint;
    DrawTextW(dc, barHintText(), -1, &hintRect,
              DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    if (oldFont) SelectObject(dc, oldFont);
}

void layoutBar() {
    if (!g->bar) return;
    const UINT dpi = barDpi();
    const int shadowSide = g->barLayered ? barScale(dpi, kShadowReach) : 0;
    const int shadowBottom = g->barLayered ? barScale(dpi, kShadowBelow) : 0;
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
        g->barButtons[i] = RECT{x, y1, x + btnW, y1 + btnH};
        x += btnW + (i < kToolCount - 1 ? gap : 0);
    }
    x += divPad;
    g->barDivider = RECT{x, y1 + divInset, x + divW, y1 + btnH - divInset};
    x += divW + divPad;
    // 撤销、重做、清空
    for (int i = kUndoBtn; i <= kClearBtn; ++i) {
        g->barButtons[i] = RECT{x, y1, x + btnW, y1 + btnH};
        x += btnW + (i < kClearBtn ? gap : 0);
    }
    x += divPad;
    g->barDivider2 = RECT{x, y1 + divInset, x + divW, y1 + btnH - divInset};
    x += divW + divPad;
    for (int i = kSaveBtn; i <= kCloseBtn; ++i) {
        g->barButtons[i] = RECT{x, y1, x + btnW, y1 + btnH};
        x += btnW + (i < kCloseBtn ? gap : 0);
    }
    const int cardW = (x + pad) - shadowSide;
    const int cardH = pad + btnH + rowGap + btnH + pad;
    g->barCard = RECT{shadowSide, shadowSide, shadowSide + cardW, shadowSide + cardH};

    const int y2 = y1 + btnH + rowGap;
    x = g->barCard.left + pad;
    for (int i = kColorFirst; i < kColorFirst + kColorCount; ++i) {
        g->barButtons[i] = RECT{x, y2, x + colorW, y2 + btnH};
        x += colorW + (i < kColorFirst + kColorCount - 1 ? gap : 0);
    }
    x += groupGap;
    const int picker = barScale(dpi, boardui::kPickerWidth);
    g->barButtons[kWidthBtn] = RECT{x, y2, x + picker, y2 + btnH};
    x += picker;
    g->barHint = RECT{x + barScale(dpi, 8), y2, g->barCard.right - pad, y2 + btnH};

    const int winW = cardW + shadowSide * 2;
    const int winH = cardH + shadowSide + shadowBottom;
    SetWindowPos(g->bar, nullptr, 0, 0, winW, winH, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);

    if (g->tooltip) {
        for (int i = 0; i < kBarButtonCount; ++i) {
            TTTOOLINFOW ti = {};
            ti.cbSize = sizeof(ti);
            ti.hwnd = g->bar;
            ti.uId = (UINT_PTR)(i + 1);
            ti.rect = g->barButtons[i];
            SendMessageW(g->tooltip, TTM_NEWTOOLRECTW, 0, (LPARAM)&ti);
        }
    }
    g->barHover = -1;
}

void refreshBar() {
    if (!g->bar) return;
    if (g->barLayered) {
        RECT client = {};
        GetClientRect(g->bar, &client);
        if (client.right > 0 && client.bottom > 0
            && theme::paintLayered(g->bar, client.right, client.bottom, barDpi(),
                                   [](theme::Canvas& canvas) { drawBar(canvas); })) {
            return;
        }
        SetWindowLongPtrW(g->bar, GWL_EXSTYLE, GetWindowLongPtrW(g->bar, GWL_EXSTYLE) & ~WS_EX_LAYERED);
        g->barLayered = false;
        layoutBar();
    }
    InvalidateRect(g->bar, nullptr, FALSE);
}

void placeBarWindow() {
    if (!g->bar || !g->window || g->placingBar) return;
    g->placingBar = true;
    RECT pinRect = {};  // 图画的矩形：工具条贴着图画摆
    RECT barRect = {};
    pictureRect(&pinRect);
    GetWindowRect(g->bar, &barRect);
    const int winW = barRect.right - barRect.left;
    const int winH = barRect.bottom - barRect.top;
    const UINT dpi = barDpi();
    RECT work = {0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    MONITORINFO mi = {};
    if (util::monitorFromRect(pinRect, &mi)) {
        work = mi.rcWork;
    }
    const int gap = g->barLayered ? barScale(dpi, 2) : barScale(dpi, 8);
    int x = pinRect.left + ((pinRect.right - pinRect.left) - winW) / 2;
    int y = pinRect.bottom + gap;
    if (y + winH > work.bottom) {
        const int above = pinRect.top - gap - winH;
        if (above >= work.top) {
            y = above;
        } else {
            y = work.bottom - winH;
        }
    }
    if (x + winW > work.right) x = work.right - winW;
    if (x < work.left) x = work.left;
    if (y < work.top) y = work.top;
    SetWindowPos(g->bar, HWND_TOPMOST, x, y, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
    g->placingBar = false;
}

void relayTooltip(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    if (!g->tooltip) return;
    MSG msg = {};
    msg.hwnd = window;
    msg.message = message;
    msg.wParam = wParam;
    msg.lParam = lParam;
    msg.time = GetMessageTime();
    const DWORD pos = GetMessagePos();
    msg.pt.x = GET_X_LPARAM(pos);
    msg.pt.y = GET_Y_LPARAM(pos);
    SendMessageW(g->tooltip, TTM_RELAYEVENT, 0, (LPARAM)&msg);
}

void showWidthHint(board::WidthKind kind, int value) {
    g->widthFeedbackKind = kind;
    g->widthFeedbackValue = value;
    // 「谁最后发生显示谁」：粗细的提示出现时，还挂着的不透明度提示一并清掉
    //（showOpacityHint 清 widthFeedbackValue 是对称的那一半）
    g->opacityFeedback = 0;
    if (g->window) SetTimer(g->window, kTimerWidthHint, kWidthHintMs, nullptr);
    refreshBar();
}

// 工具条右下角显示两秒「不透明度 N%」：和调粗细的提示同一个定时器（kTimerWidthHint），谁最后发生显示谁
void showOpacityHint(int percent) {
    g->opacityFeedback = percent;
    g->widthFeedbackValue = 0;
    if (g->window) SetTimer(g->window, kTimerWidthHint, kWidthHintMs, nullptr);
    refreshBar();
}

// 把粗细报给宿主记进设置（kMsgPinWidths）
void postWidths() {
    if (g->owner) PostMessageW(g->owner, kMsgPinWidths, 0, board::packWidths(g->widths));
}

// 把 kind 这一类的粗细设成 value（设计文档 4.3）。这一笔跟不上时只改记着的值，下一笔用它
void applyWidth(board::WidthKind kind, int value) {
    g->widths.value[(int)kind] = value;
    // 没选工具（或选着橡皮）时没有能跟着变的
    const board::Tool tool = (g->annotating && g->activeTool >= 0 && g->activeTool < kToolCount)
                                 ? kBarTools[g->activeTool]
                                 : board::Tool::Eraser;
    const int target = board::widthTarget(g->table, tool);
    // 最后一笔跟不跟着变，看的是它现在的粗细，不是记着的值：取消选中后选过粗细、再选回来点同一档，它也要跟上
    if (target >= 0 && g->table.at(target).width96 != value) {
        RECT dirty = {0, 0, 0, 0};  // 原图坐标
        if (board::applyToStroke(g->table, target, value, &dirty)) {
            owe(dirty);
        } else {
            util::logPrint("pin: changing the width of the last stroke FAILED");
        }
    }
    if (kind == board::WidthKind::Mosaic || kind == board::WidthKind::Highlighter) boardui::refreshCursor(g->window);
    showWidthHint(kind, value);
    postWidths();
}

// 滚轮调粗细（设计文档 4.1、4.3）：没选工具时轮不到它（那条路是缩放）；拖着、擦着、文字框开着、选着橡皮时不理
void turnWheel(short delta, bool onPicker = false) {
    if (!g->annotating) return;
    if (g->current >= 0 || g->erasing || g->textWindow || g->draggingWindow) return;
    const board::Tool tool = (g->activeTool >= 0 && g->activeTool < kToolCount) ? kBarTools[g->activeTool]
                                                                               : board::Tool::Eraser;
    board::WidthKind kind = board::WidthKind::Line;
    if (!board::kindOf(tool, &kind) && !onPicker) return;
    const int notches = board::wheelSteps(&g->widthCarry, delta);
    if (notches == 0) return;
    // 从这一笔现在的粗细出发走
    const int target = board::widthTarget(g->table, tool);
    const int from = target >= 0 ? g->table.at(target).width96 : g->widths.value[(int)kind];
    applyWidth(kind, board::stepWidth(kind, from, notches));
}

void clickBarButton(int index) {
    if (!g->bar) return;
    if (index == kSaveBtn) {
        exportImage(ExportAction::Save);
        return;
    }
    if (index == kCopyBtn) {
        exportImage(ExportAction::Copy);
        return;
    }
    if (index == kCloseBtn) {
        setAnnotating(false);
        return;
    }
    closeTextBox(true, true);
    if (!g->bar) return;
    if (index >= 0 && index < kToolCount) {
        g->activeTool = (g->activeTool == index) ? -1 : index;
        refreshBar();
        return;
    }
    if (index >= kColorFirst && index < kColorFirst + kColorCount) {
        g->colorIndex = index - kColorFirst;
        g->color = board::kColors[g->colorIndex];
        if (barWidthKind() == board::WidthKind::Highlighter) boardui::refreshCursor(g->window);
        refreshBar();
        return;
    }
    if (index == kWidthBtn) {
        const HWND bar = g->bar;
        const board::WidthKind kind = barWidthKind();
        const int value = boardui::chooseWidth(bar, g->barButtons[index], kind, g->widths.value[(int)kind]);
        // 菜单有自己的消息循环，期间窗口可能已经关掉。
        if (value && alive(g) && g->bar == bar && barWidthKind() == kind) applyWidth(kind, value);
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
    Bind bind(sessionOf(window));
    if (!g) return DefWindowProcW(window, message, wParam, lParam);
    switch (message) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps = {};
        HDC dc = BeginPaint(window, &ps);
        if (g->barLayered) {
            RECT client = {};
            GetClientRect(window, &client);
            if (client.right <= 0 || client.bottom <= 0
                || !theme::paintLayered(window, client.right, client.bottom, barDpi(),
                                        [](theme::Canvas& canvas) { drawBar(canvas); })) {
                SetWindowLongPtrW(window, GWL_EXSTYLE, GetWindowLongPtrW(window, GWL_EXSTYLE) & ~WS_EX_LAYERED);
                g->barLayered = false;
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
        if (g->barLayered && theme::paint(dc, client, barDpi(), [](theme::Canvas& canvas) { drawBar(canvas); })) {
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
        if (PtInRect(&g->barCard, pt)) return HTCAPTION;
        return HTTRANSPARENT;
    }
    case WM_MOUSEMOVE: {
        relayTooltip(window, message, wParam, lParam);
        const POINT pt = {GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        const int idx = barButtonAt(pt);
        const int nextHover = (idx >= 0 && isBarButtonEnabled(idx)) ? idx : -1;
        if (nextHover != g->barHover) {
            g->barHover = nextHover;
            refreshBar();
        }
        if (!g->barTracking) {
            TRACKMOUSEEVENT tme = {};
            tme.cbSize = sizeof(tme);
            tme.dwFlags = TME_LEAVE;
            tme.hwndTrack = window;
            g->barTracking = TrackMouseEvent(&tme) != FALSE;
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
        g->barTracking = false;
        if (g->barHover >= 0) {
            g->barHover = -1;
            refreshBar();
        }
        return 0;
    case WM_LBUTTONDOWN: {
        relayTooltip(window, message, wParam, lParam);
        const POINT pt = {GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        const int idx = barButtonAt(pt);
        if (idx >= 0 && isBarButtonEnabled(idx)) {
            g->barPressed = idx;
            SetCapture(window);
            refreshBar();
        }
        return 0;
    }
    case WM_LBUTTONUP: {
        relayTooltip(window, message, wParam, lParam);
        if (g->barPressed < 0) return 0;
        const int idx = g->barPressed;
        const RECT rect = g->barButtons[idx];
        const POINT pt = {GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        g->barPressed = -1;
        if (GetCapture() == window) ReleaseCapture();
        refreshBar();
        if (PtInRect(&rect, pt) && isBarButtonEnabled(idx)) {
            clickBarButton(idx);
        }
        return 0;
    }
    case WM_CAPTURECHANGED:
        if (g->barPressed >= 0) {
            g->barPressed = -1;
            refreshBar();
        }
        return 0;
    case WM_DPICHANGED:
        layoutBar();
        if (!g->placingBar) placeBarWindow();
        refreshBar();
        return 0;
    case WM_NCDESTROY:
        if (g->bar == window) {
            g->bar = nullptr;
            g->tooltip = nullptr;
        }
        return 0;
    default:
        break;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

bool createBar() {
    if (g->bar) return true;
    const HINSTANCE hInst = GetModuleHandleW(nullptr);
    WNDCLASSW klass = {};
    klass.lpfnWndProc = barProc;
    klass.hInstance = hInst;
    klass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    klass.lpszClassName = kBarClass;
    if (!RegisterClassW(&klass) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        logPinFailure("registering pin toolbar window class");
        return false;
    }
    g->barLayered = theme::available();
    RECT pinRect = {};
    if (g->window) pictureRect(&pinRect);
    int initX = pinRect.left;
    int initY = pinRect.bottom;
    MONITORINFO mi = {};
    if (util::monitorFromRect(pinRect, &mi)) {
        initX = mi.rcWork.left;
        initY = mi.rcWork.top;
    }
    const DWORD exStyle = WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE | (g->barLayered ? WS_EX_LAYERED : 0);
    g->bar = CreateWindowExW(exStyle, kBarClass, L"", WS_POPUP, initX, initY, 0, 0, g->window, nullptr, hInst, nullptr);
    if (!g->bar) {
        logPinFailure("creating pin toolbar window");
        return false;
    }
    INITCOMMONCONTROLSEX icc = {sizeof(icc), ICC_WIN95_CLASSES};
    InitCommonControlsEx(&icc);
    g->tooltip = CreateWindowExW(WS_EX_TOPMOST | WS_EX_NOACTIVATE, TOOLTIPS_CLASSW, nullptr,
                                WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX, CW_USEDEFAULT, CW_USEDEFAULT,
                                CW_USEDEFAULT, CW_USEDEFAULT, g->bar, nullptr, hInst, nullptr);
    if (g->tooltip) {
        for (int i = 0; i < kBarButtonCount; ++i) {
            TTTOOLINFOW ti = {};
            ti.cbSize = sizeof(ti);
            ti.hwnd = g->bar;
            ti.uId = (UINT_PTR)(i + 1);
            // 文字指向 i18n 的静态词表（永不失效）；语言切换由 pin::refreshLanguage 用 TTM_UPDATETIPTEXTW 换
            ti.lpszText = const_cast<wchar_t*>(i18n::tr(kButtonTipIds[i]));
            SendMessageW(g->tooltip, TTM_ADDTOOLW, 0, (LPARAM)&ti);
        }
    }
    layoutBar();
    return true;
}

void setAnnotating(bool enabled) {
    if (!g->window || g->annotating == enabled) return;
    endStroke();
    closeTextBox(true, true);
    g->annotating = enabled;
    if (enabled) {
        if (createBar()) {
            placeBarWindow();
            ShowWindow(g->bar, SW_SHOWNOACTIVATE);
            refreshBar();
        }
    } else {
        g->activeTool = -1;
        if (g->bar) ShowWindow(g->bar, SW_HIDE);
    }
}

// 交画面：图画（newW × newH）的左上角在屏幕上的 (x, y)。窗口是图画加上四周的边；边上没选中时是全透明的
// （alpha 为 0 的像素鼠标穿得过去）。位置、尺寸、画面一次交齐，缩放不抖
void commitPinLayered(int x, int y, int newW, int newH) {
    if (!g->window || !g->compBits || g->imgW <= 0 || g->imgH <= 0 || newW <= 0 || newH <= 0) return;
    const int winW = newW + g->marginX * 2;
    const int winH = newH + g->marginTop + g->marginBottom;

    BITMAPINFO dstInfo = {};
    dstInfo.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    dstInfo.bmiHeader.biWidth = winW;
    dstInfo.bmiHeader.biHeight = -winH;
    dstInfo.bmiHeader.biPlanes = 1;
    dstInfo.bmiHeader.biBitCount = 32;

    HDC memDc = CreateCompatibleDC(nullptr);
    unsigned char* dstBits = nullptr;
    HBITMAP memBmp =
        memDc ? CreateDIBSection(memDc, &dstInfo, DIB_RGB_COLORS, reinterpret_cast<void**>(&dstBits), nullptr, 0)
              : nullptr;
    HGDIOBJ oldBmp = (memDc && memBmp) ? SelectObject(memDc, memBmp) : nullptr;
    if (!memDc || !memBmp || !dstBits || !oldBmp) {
        if (memDc && oldBmp) SelectObject(memDc, oldBmp);
        if (memBmp) DeleteObject(memBmp);
        if (memDc) DeleteDC(memDc);
        return;
    }

    // 四周的边先清成全透明（新建的 DIB 里是什么不确定）
    memset(dstBits, 0, (size_t)winW * (size_t)winH * 4);
    const RECT image = {g->marginX, g->marginTop, g->marginX + newW, g->marginTop + newH};
    if (newW == g->imgW && newH == g->imgH) {
        BitBlt(memDc, image.left, image.top, newW, newH, g->compDc, 0, 0, SRCCOPY);
    } else {
        BITMAPINFO srcInfo = {};
        srcInfo.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        srcInfo.bmiHeader.biWidth = g->imgW;
        srcInfo.bmiHeader.biHeight = -g->imgH;
        srcInfo.bmiHeader.biPlanes = 1;
        srcInfo.bmiHeader.biBitCount = 32;
        SetStretchBltMode(memDc, HALFTONE);
        SetBrushOrgEx(memDc, 0, 0, nullptr);
        StretchDIBits(memDc, image.left, image.top, newW, newH, 0, 0, g->imgW, g->imgH, g->compBits, &srcInfo,
                      DIB_RGB_COLORS, SRCCOPY);
    }
    FrameRect(memDc, &image, theme::solidBrush(theme::colors().floatLine));
    GdiFlush();

    // GDI 写的像素不带 alpha：图画那一块置成不透明
    for (int row = image.top; row < image.bottom; ++row) {
        unsigned char* line = dstBits + ((size_t)row * winW + image.left) * 4;
        for (int column = 0; column < newW; ++column) line[column * 4 + 3] = 255;
    }

    // 选中的贴图四周画投影（设计文档 5.2）。截图定格的那一瞬和高对比度下不画
    if (g->selected && !g_shadowsSuspended && !theme::highContrast()) {
        theme::paintShadowRing(dstBits, winW * 4, winW, winH, image, pinDpi());
    }

    POINT ptDst = {x - g->marginX, y - g->marginTop};
    POINT ptSrc = {0, 0};
    SIZE sz = {winW, winH};
    BLENDFUNCTION blend = {};
    blend.BlendOp = AC_SRC_OVER;
    // 整窗不透明度：和逐像素的 alpha 相乘——变淡只影响显示，
    // 四周 alpha 0 的透明边照样看不见、照样点得穿（设计文档第 4 节量过）
    blend.SourceConstantAlpha = (BYTE)(g->opacityPercent * 255 / 100);
    blend.AlphaFormat = AC_SRC_ALPHA;
    UpdateLayeredWindow(g->window, nullptr, &ptDst, &sz, memDc, &ptSrc, 0, &blend, ULW_ALPHA);

    SelectObject(memDc, oldBmp);
    DeleteObject(memBmp);
    DeleteDC(memDc);
}

void refreshPinWindow() {
    if (!g->window) return;
    RECT picture = {};
    pictureRect(&picture);
    commitPinLayered(picture.left, picture.top, g->viewW, g->viewH);
}

// 用户拖动 / 缩放了这张贴图：把现在的位置和缩放报给宿主（设计文档 3.3）。同步发，宿主只记几个数
void reportPlaced() {
    if (!g->window || !g->owner || !IsWindow(g->owner)) return;
    Placed placed = {};
    placed.topLeft = POINT{g->centerX - g->viewW / 2, g->centerY - g->viewH / 2};
    placed.scalePercent = g->scalePercent;
    SendMessageW(g->owner, kMsgPinPlaced, (WPARAM)g->id, (LPARAM)&placed);
}

// 拔了显示器或改了分辨率之后把贴图挪回最近那块显示器的工作区里（尺寸不变，移动最少）。
// 不挪的话它可能整个落在屏幕外面：看不见，而热键因为「贴图已经开着」不再开新的，就找不回来了
void clampPinIntoWorkArea() {
    if (!g->window) return;
    RECT picture = {};  // 钳回工作区的是图画；窗口四周的边可以伸到工作区外面（那一部分本来就看不见）
    pictureRect(&picture);
    MONITORINFO mi = {};
    mi.cbSize = sizeof(mi);
    if (!util::monitorFromRect(picture, &mi)) return;
    const RECT before = picture;
    board::clampRectInto(&picture, mi.rcWork);
    if (picture.left == before.left && picture.top == before.top) return;
    g->centerX = picture.left + g->viewW / 2;
    g->centerY = picture.top + g->viewH / 2;
    SetWindowPos(g->window, nullptr, picture.left - g->marginX, picture.top - g->marginTop, 0, 0,
                 SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    reportPlaced();  // 被挪回来了：报新的位置
    if (g->annotating && g->bar && IsWindowVisible(g->bar)) placeBarWindow();
}

void applyScalePercent(int targetPercent) {
    if (!g->window || g->imgW <= 0 || g->imgH <= 0) return;
    closeTextBox(true, true);
    const int clamped = detail::clampScalePercent(targetPercent);
    int newW = 0;
    int newH = 0;
    viewSizeForScale(g->imgW, g->imgH, clamped, &newW, &newH);
    if (newW == g->viewW && newH == g->viewH && clamped != 100) return;

    const int x = g->centerX - newW / 2;
    const int y = g->centerY - newH / 2;
    g->scalePercent = clamped;
    g->viewW = newW;
    g->viewH = newH;
    commitPinLayered(x, y, newW, newH);
    reportPlaced();  // 缩放了：把放到了哪、缩放多少报给宿主
    if (g->annotating && g->bar && IsWindowVisible(g->bar)) {
        placeBarWindow();
    }
}

// 右键菜单「还原大小（100%）」：缩放回到 100%，中心点不动
void restoreFullSize() { applyScalePercent(100); }

// 不透明度只影响显示（commitPinLayered 的整窗 SourceConstantAlpha）：标注、导出、拖动、缩放都不变。
// 不报给宿主（kMsgPinPlaced 不发）、不记设置；这张截图再贴一次还是 100%。
// 交不出位图（内存不足）时这一次不变，下一次交画面再带新的值
void setOpacity(int percent) {
    if (!g->window) return;
    const int clamped = clampRange(percent, kMinOpacityPercent, 100);
    if (clamped == g->opacityPercent) return;
    g->opacityPercent = clamped;
    RECT picture = {};
    pictureRect(&picture);
    commitPinLayered(picture.left, picture.top, g->viewW, g->viewH);
    showOpacityHint(clamped);
}

void exportImage(ExportAction action) {
    if (!g->window || !g->compBits || g->imgW <= 0 || g->imgH <= 0 || g->exporting) return;
    g->exporting = true;
    endStroke();
    closeTextBox(true, true);
    flushOwedRepaint();
    GdiFlush();

    const size_t totalBytes = (size_t)g->imgW * (size_t)g->imgH * 4;
    unsigned char* snapshot = static_cast<unsigned char*>(util::detail::allocObject(totalBytes));
    if (!snapshot) {
        logPinFailure("allocating export snapshot");
        g->exporting = false;
        return;
    }
    memcpy(snapshot, g->compBits, totalBytes);

    ExportResult res = {};
    res.action = action;
    res.bgrx = snapshot;
    res.width = g->imgW;
    res.height = g->imgH;

    const HWND owner = g->owner;
    // 宿主处理这条消息时可能弹出模态的「另存为」：那段时间里这张贴图可能已经被关掉了（会话放掉了），
    // 回来之后先问一句它还在不在
    Session* self = g;
    if (owner && IsWindow(owner)) {
        SendMessageW(owner, kMsgPinExport, (WPARAM)action, (LPARAM)&res);
    }
    util::detail::freeObject(snapshot);
    if (alive(self)) g->exporting = false;
}

void releaseObjects() {
    releaseTextResources();
    if (g->maskDc) {
        if (g->maskOld) SelectObject(g->maskDc, g->maskOld);
        DeleteDC(g->maskDc);
    }
    if (g->maskBitmap) DeleteObject(g->maskBitmap);
    if (g->compDc) {
        if (g->compOld) SelectObject(g->compDc, g->compOld);
        DeleteDC(g->compDc);
    }
    if (g->compBitmap) DeleteObject(g->compBitmap);
    if (g->origBits) util::detail::freeObject(g->origBits);
    g->maskDc = nullptr;
    g->maskBitmap = nullptr;
    g->maskOld = nullptr;
    g->maskBits = nullptr;
    g->maskWidth = 0;
    g->maskHeight = 0;
    g->compDc = nullptr;
    g->compBitmap = nullptr;
    g->compOld = nullptr;
    g->compBits = nullptr;
    g->origBits = nullptr;
}

// 关掉当前这一张：工具条、文字框、贴图窗和全部内存，最后把会话从链表上摘下来放掉。
// **调用它返回之后不许再碰 g**（会话已经放掉了，g 悬空着，要等绑定的守卫把它还原）。
// 调它的几处——Esc、右键「关闭」、WM_NCDESTROY、pin::close()、show() 失败的路——都是紧跟着就返回
void closeSession() {
    g->toolCursor.reset();
    // 先清交互状态再 ReleaseCapture，防止 WM_CAPTURECHANGED 重入
    g->current = -1;
    g->erasing = false;
    g->eraseCount = 0;
    g->draggingWindow = false;
    if (g->window) {
        KillTimer(g->window, kTimerRepaint);
        if (GetCapture() == g->window) ReleaseCapture();
    }
    if (g->bar) {
        g->barPressed = -1;
        if (GetCapture() == g->bar) ReleaseCapture();
    }
    closeTextBox(false, false);
    if (g->tooltip) {
        const HWND tip = g->tooltip;
        g->tooltip = nullptr;
        if (IsWindow(tip)) DestroyWindow(tip);
    }
    if (g->bar) {
        const HWND bar = g->bar;
        g->bar = nullptr;
        if (IsWindow(bar)) DestroyWindow(bar);
    }
    if (g->window) {
        const HWND win = g->window;
        g->window = nullptr;
        if (IsWindow(win)) DestroyWindow(win);
    }
    releaseObjects();
    g->table.wipe();
    // 从链表上摘下来、放掉
    Session** link = &g_list;
    while (*link && *link != g) link = &(*link)->next;
    if (*link) *link = g->next;
    util::destroy(g);
}

// ---- 贴图主窗口绘制与消息处理（xrec_Pin）----

void paintPin(HDC dc) {
    // 只画图画和它的细线，四周的边上什么都不画
    if (!g->window || !g->compDc || !g->compBits) return;
    const RECT image = {g->marginX, g->marginTop, g->marginX + g->viewW, g->marginTop + g->viewH};
    BITMAPINFO info = {};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = g->imgW;
    info.bmiHeader.biHeight = -g->imgH;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    SetStretchBltMode(dc, HALFTONE);
    SetBrushOrgEx(dc, 0, 0, nullptr);
    StretchDIBits(dc, image.left, image.top, g->viewW, g->viewH, 0, 0, g->imgW, g->imgH, g->compBits, &info,
                  DIB_RGB_COLORS, SRCCOPY);
    FrameRect(dc, &image, theme::solidBrush(theme::colors().floatLine));
}

void showContextMenu(HWND window, int screenX, int screenY) {
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    AppendMenuW(menu, MF_STRING | (g->annotating ? MF_CHECKED : MF_UNCHECKED), IdMenuAnnotate,
                i18n::tr(i18n::Id::PinMenuAnnotate));
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, IdMenuCopy, i18n::tr(i18n::Id::PinMenuCopy));
    AppendMenuW(menu, MF_STRING, IdMenuSave, i18n::tr(i18n::Id::PinMenuSave));
    AppendMenuW(menu, MF_STRING, IdMenuResetSize, i18n::tr(i18n::Id::PinMenuResetSize));
    // 「不透明度」子菜单：五档，当前的那一档打点。
    // DestroyMenu(menu) 会连子菜单一起放掉
    HMENU opacity = CreatePopupMenu();
    if (opacity) {
        static const int kOpacitySteps[5] = {100, 80, 60, 40, 20};
        for (int i = 0; i < 5; ++i) {
            wchar_t label[16] = {};
            _snwprintf_s(label, 16, _TRUNCATE, L"%d%%", kOpacitySteps[i]);
            AppendMenuW(opacity, MF_STRING | (g->opacityPercent == kOpacitySteps[i] ? MF_CHECKED : MF_UNCHECKED),
                        IdMenuOpacity + (UINT)i, label);
        }
        AppendMenuW(menu, MF_POPUP, (UINT_PTR)opacity, i18n::tr(i18n::Id::PinMenuOpacity));
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, IdMenuClose, i18n::tr(i18n::Id::PinMenuClose));

    if (screenX == -1 && screenY == -1) {
        RECT wr = {};
        pictureRect(&wr);  // 图画的中心，不含四周的边
        screenX = (wr.left + wr.right) / 2;
        screenY = (wr.top + wr.bottom) / 2;
    }
    SetForegroundWindow(window);
    Session* self = g;
    const UINT cmd =
        TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, screenX, screenY, 0, window, nullptr);
    DestroyMenu(menu);
    // 菜单开着的那段时间是个消息循环：这一张可能已经被关掉了（会话放掉了），焦点也可能变过。
    // 回来之后 g 还是进来时的那一张（绑定是 RAII 的，中途换过的都还原了）：先问它还在不在，再把选中的状态对一遍。
    // 不按窗口句柄重新找会话——窗口销毁之后它的句柄可能被紧接着新开的窗口原样接着用
    if (!alive(self)) return;
    if (!g->window) return;
    syncSelected();
    switch (cmd) {
    case IdMenuAnnotate:
        setAnnotating(!g->annotating);
        break;
    case IdMenuCopy:
        exportImage(ExportAction::Copy);
        break;
    case IdMenuSave:
        exportImage(ExportAction::Save);
        break;
    case IdMenuResetSize:
        restoreFullSize();
        break;
    case IdMenuClose:
        closeSession();
        break;
    default:
        // 不透明度的五档（alive(self) 在 switch 之前已经问过）
        if (cmd >= IdMenuOpacity && cmd <= IdMenuOpacity + 4) {
            setOpacity(100 - (int)(cmd - IdMenuOpacity) * 20);
        }
        break;
    }
}

LRESULT CALLBACK pinProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    Bind bind(sessionOf(window));  // 没绑上（建窗口时那几条消息、会话已经放掉了）就走默认处理
    if (!g) return DefWindowProcW(window, message, wParam, lParam);
    switch (message) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        // 分层窗口的画面只由 UpdateLayeredWindow 提交（commitPinLayered）：位置、尺寸和画面一次交齐。
        // WM_PAINT 只把区域确认掉——在屏幕 DC 上画了也不显示，白占时间
        PAINTSTRUCT ps = {};
        BeginPaint(window, &ps);
        EndPaint(window, &ps);
        return 0;
    }
    case WM_PRINTCLIENT:
        paintPin((HDC)wParam);
        return 0;
    case WM_SETCURSOR: {
        if (LOWORD(lParam) != HTCLIENT) break;
        const wchar_t* shape = IDC_ARROW;
        if (g->annotating && g->activeTool >= 0) {
            g->toolCursor.show(kBarTools[g->activeTool], pinDpi(), g->widths, g->color, g->viewW, g->imgW);
            return TRUE;
        } else if (g->draggingWindow) {
            shape = IDC_SIZEALL;
        }
        SetCursor(LoadCursorW(nullptr, shape));
        return TRUE;
    }
    case WM_LBUTTONDOWN: {
        SetFocus(window);
        const POINT imagePt = imagePoint(lParam);  // 去掉四周的边
        if (g->annotating && g->activeTool >= 0) {
            if (g->current >= 0 || g->erasing) return 0;
            if (!onPicture(imagePt)) return 0;  // 点在四周的边上：不落笔
            const POINT imgPt = detail::mapClientToImage(imagePt, g->viewW, g->viewH, g->imgW, g->imgH);
            const board::Tool tool = kBarTools[g->activeTool];
            if (g->textWindow) {
                if (tool == board::Tool::Text) {
                    openTextBox(imgPt);
                } else {
                    closeTextBox(true, true);
                }
                return 0;
            }
            if (tool == board::Tool::Text) {
                openTextBox(imgPt);
                return 0;
            }
            if (tool == board::Tool::Eraser) {
                g->erasing = true;
                g->eraseCount = 0;
                g->last = imgPt;
                SetCapture(window);
                eraseAlong(imgPt, imgPt);
                return 0;
            }
            beginStroke(imgPt);
            return 0;
        }
        // 纯贴图态或标注态未选工具：左键拖动整窗移动。这里要用原来的客户区坐标，不减去边的偏移
        if (g->textWindow) closeTextBox(true, true);
        POINT screenPt = {GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        ClientToScreen(window, &screenPt);
        GetWindowRect(window, &g->dragWinStart);
        g->dragStartScreen = screenPt;
        g->draggingWindow = true;
        SetCapture(window);
        return 0;
    }
    case WM_MOUSEMOVE: {
        const POINT imagePt = imagePoint(lParam);  // 去掉四周的边
        if (g->draggingWindow) {
            POINT screenPt = {GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            ClientToScreen(window, &screenPt);
            const int dx = screenPt.x - g->dragStartScreen.x;
            const int dy = screenPt.y - g->dragStartScreen.y;
            const int nx = g->dragWinStart.left + dx;
            const int ny = g->dragWinStart.top + dy;
            // 图画的左上角 = 窗口的左上角 + 左、上的边
            g->centerX = nx + g->marginX + g->viewW / 2;
            g->centerY = ny + g->marginTop + g->viewH / 2;
            SetWindowPos(window, HWND_TOPMOST, nx, ny, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
            if (g->annotating && g->bar && IsWindowVisible(g->bar)) {
                placeBarWindow();
            }
            return 0;
        }
        if (g->erasing) {
            const POINT imgPt = detail::mapClientToImage(imagePt, g->viewW, g->viewH, g->imgW, g->imgH);
            eraseAlong(g->last, imgPt);
            g->last = imgPt;
            return 0;
        }
        if (g->current >= 0) {
            const POINT imgPt = detail::mapClientToImage(imagePt, g->viewW, g->viewH, g->imgW, g->imgH);
            moveStrokeTo(imgPt);
            return 0;
        }
        return 0;
    }
    case WM_LBUTTONUP: {
        if (g->draggingWindow) {
            g->draggingWindow = false;
            if (GetCapture() == window) ReleaseCapture();
            reportPlaced();  // 拖动松手：把放到了哪报给宿主
            return 0;
        }
        if (g->current >= 0 || g->erasing) {
            if (g->current >= 0 && g->table.at(g->current).tool == board::Tool::Mosaic)
                moveStrokeTo(detail::mapClientToImage(imagePoint(lParam), g->viewW, g->viewH, g->imgW, g->imgH));
            endStroke();
            return 0;
        }
        return 0;
    }
    case WM_CAPTURECHANGED:
    case WM_CANCELMODE:
        g->draggingWindow = false;
        if (g->current >= 0 || g->erasing) endStroke();
        return 0;
    case WM_MOUSEWHEEL: {
        if (g->current >= 0 || g->erasing || g->draggingWindow) return 0;
        const short delta = GET_WHEEL_DELTA_WPARAM(wParam);
        if (delta == 0) return 0;
        // Ctrl + 滚轮调不透明度：选着工具也是它，不和缩放、调粗细抢
        if (controlHeld()) {
            const int notches = board::wheelSteps(&g->opacityCarry, delta);
            if (notches != 0) setOpacity(g->opacityPercent + notches * kOpacityStep);
            return 0;
        }
        // 选着工具：滚轮调粗细，不缩放（设计文档 4.1）
        if (g->annotating && g->activeTool >= 0) {
            turnWheel(delta);
            return 0;
        }
        // 高分辨率滚轮一格分成几次报、每次只有几十格：攒够一格才缩一档。不攒的话每一步都当成「一格」，
        // 物理上转一格连跳好几档（以前就是这样的）
        g->wheelCarry += delta;
        int steps = g->wheelCarry / WHEEL_DELTA;
        g->wheelCarry -= steps * WHEEL_DELTA;
        if (steps == 0) return 0;
        applyScalePercent(g->scalePercent + steps * kScaleStep);
        return 0;
    }
    case WM_RBUTTONUP:
        if (g->current >= 0 || g->erasing || g->draggingWindow) return 0;
        break;  // 交给 DefWindowProcW 派发 WM_CONTEXTMENU
    case WM_CONTEXTMENU:
        if (g->current >= 0 || g->erasing || g->draggingWindow) return 0;
        showContextMenu(window, GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
        return 0;
    case WM_KEYDOWN: {
        if (wParam == VK_ESCAPE) {
            if (g->textWindow) {
                closeTextBox(false, true);
            } else if (ownsFocus()) {
                closeSession();  // 只关有焦点的这一张（设计文档 5.4）；别的贴图不动
            }
            return 0;
        }
        const bool ctrl = controlHeld();
        const bool alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
        if (ctrl && !alt) {
            if (wParam == 'C') {
                exportImage(ExportAction::Copy);
                return 0;
            }
            if (wParam == 'S') {
                exportImage(ExportAction::Save);
                return 0;
            }
            if (wParam == 'Y') {
                redo();
                return 0;
            }
            if (wParam == 'Z') {
                undo();
                return 0;
            }
            if (wParam == VK_ADD || wParam == VK_OEM_PLUS) {
                setOpacity(g->opacityPercent + kOpacityStep);
                return 0;
            }
            if (wParam == VK_SUBTRACT || wParam == VK_OEM_MINUS) {
                setOpacity(g->opacityPercent - kOpacityStep);
                return 0;
            }
        } else if (!ctrl && !alt && wParam == 'E') {
            setAnnotating(!g->annotating);
            return 0;
        }
        return 0;
    }
    case WM_SETFOCUS:
        syncSelected();  // 有键盘焦点的贴图是选中的（设计文档 5.1）
        return 0;
    case WM_KILLFOCUS: {
        // 这时 GetFocus() 还是旧的那个，不能问它，看焦点去了哪：去了自己的文字框（或它里面的控件）还算是
        // 这张贴图的，去了别的窗口就不再选中
        const HWND to = (HWND)wParam;
        setSelected(to && g->textWindow && (to == g->textWindow || IsChild(g->textWindow, to)));
        return 0;
    }
    case WM_TIMER:
        if (wParam == kTimerRepaint) {
            flushOwedRepaint();
            return 0;
        }
        if (wParam == kTimerWidthHint) {
            KillTimer(window, kTimerWidthHint);
            g->widthFeedbackValue = 0;
            g->opacityFeedback = 0;
            refreshBar();
            return 0;
        }
        break;
    case WM_MOVE:
        if (g->annotating && g->bar && IsWindowVisible(g->bar) && !g->placingBar) {
            placeBarWindow();
        }
        return 0;
    case WM_DPICHANGED: {
        // 被拖到 DPI 不同的显示器上：边按新的 DPI 重算，图画的位置和大小不动。
        // 拖动是按窗口矩形算的，起点也跟着挪，拖起来的手感才连续
        const int oldX = g->marginX;
        const int oldTop = g->marginTop;
        RECT picture = {};
        pictureRect(&picture);
        updateMargins();
        g->dragWinStart.left += oldX - g->marginX;
        g->dragWinStart.top += oldTop - g->marginTop;
        commitPinLayered(picture.left, picture.top, g->viewW, g->viewH);
        if (g->annotating && g->bar && IsWindowVisible(g->bar)) placeBarWindow();
        return 0;
    }
    case WM_DISPLAYCHANGE:
        clampPinIntoWorkArea();
        return 0;
    case WM_NCDESTROY:
        if (g->window == window) {
            g->window = nullptr;
            closeSession();
        }
        return 0;
    default:
        break;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

// 贴图要开的那一块整个落在所有显示器之外（截图时所在的显示器后来拔了）：挪进最近那块显示器的工作区，
// 尺寸不变。至少有一部分在屏幕上的不动。返回真：挪过
bool keepOnScreen(RECT* image) {
    if (!image) return false;
    if (MonitorFromRect(image, MONITOR_DEFAULTTONULL)) return false;
    MONITORINFO mi = {};
    if (!util::monitorFromRect(*image, &mi)) return false;
    const RECT before = *image;
    board::clampRectInto(image, mi.rcWork);
    return image->left != before.left || image->top != before.top;
}

}  // namespace

bool show(HWND owner, const unsigned char* bgrx, int width, int height, const Placement& placement, int id,
          const whiteboard::Preference* preference) {
    if (!bgrx || width <= 0 || height <= 0) return false;
    if ((size_t)width > ((size_t)-1 / 4) / (size_t)height) return false;

    const HINSTANCE hInst = GetModuleHandleW(nullptr);
    WNDCLASSW klass = {};
    klass.lpfnWndProc = pinProc;
    klass.hInstance = hInst;
    klass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    klass.lpszClassName = kPinClass;
    if (!RegisterClassW(&klass) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        logPinFailure("registering pin window class");
        return false;
    }

    // 每张贴图一份会话，放在堆上，挂到链表最前面；后面哪一条路失败了都由 closeSession 收尾（它会摘链、放掉）
    Session* session = util::construct<Session>();
    if (!session) {
        logPinFailure("allocating pin session");
        return false;
    }
    session->next = g_list;
    g_list = session;
    Bind bind(session);
    g->owner = owner;
    g->id = id;
    g->imgW = width;
    g->imgH = height;
    if (preference) {
        g->colorIndex = clampRange(preference->colorIndex, 0, kColorCount - 1);
        g->color = board::kColors[g->colorIndex];
        g->widths = board::snapWidths(preference->widths);
    }

    const size_t pixelCount = (size_t)width * (size_t)height;
    const size_t totalBytes = pixelCount * 4;
    g->origBits = static_cast<unsigned char*>(util::detail::allocObject(totalBytes));
    if (!g->origBits) {
        logPinFailure("allocating pin orig buffer");
        closeSession();
        return false;
    }
    memcpy(g->origBits, bgrx, totalBytes);
    for (size_t i = 0; i < pixelCount; ++i) g->origBits[i * 4 + 3] = 255;

    BITMAPINFO info = {};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    g->compDc = CreateCompatibleDC(nullptr);
    if (g->compDc) {
        g->compBitmap =
            CreateDIBSection(g->compDc, &info, DIB_RGB_COLORS, reinterpret_cast<void**>(&g->compBits), nullptr, 0);
    }
    if (g->compBitmap) g->compOld = SelectObject(g->compDc, g->compBitmap);
    if (!g->compDc || !g->compBitmap || !g->compBits || !g->compOld) {
        logPinFailure("creating pin composite DIB");
        closeSession();
        return false;
    }
    memcpy(g->compBits, g->origBits, totalBytes);

    // 开在哪（设计文档 3.2–3.4）：截图时的位置、原大小，不缩小；用户挪过的按记下的位置和缩放。
    // 那一块整个落在屏幕之外时钳回最近显示器的工作区
    RECT image = {};
    g->scalePercent = detail::wantedRect(placement, width, height, &image);
    keepOnScreen(&image);
    g->viewW = image.right - image.left;
    g->viewH = image.bottom - image.top;
    g->centerX = image.left + g->viewW / 2;
    g->centerY = image.top + g->viewH / 2;
    g->window = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW, kPinClass, L"", WS_POPUP, image.left,
                               image.top, g->viewW, g->viewH, owner, nullptr, hInst, nullptr);
    if (!g->window) {
        logPinFailure("creating pin window");
        closeSession();
        return false;
    }

    updateMargins();  // 窗口建出来了，边按它所在显示器的 DPI 算；下面这一次交画面把窗口的矩形也定下来
    commitPinLayered(image.left, image.top, g->viewW, g->viewH);
    ShowWindow(g->window, SW_SHOW);
    SetForegroundWindow(g->window);
    SetFocus(g->window);
    return true;
}

void close() {
    // 关全部。会话是在 closeSession 里放掉的，所以每关一张都要重新从链表头拿
    while (g_list) {
        Bind bind(g_list);
        closeSession();
    }
}

bool isOpen() { return g_list != nullptr; }

bool isShowing(int id) {
    for (Session* s = g_list; s; s = s->next) {
        if (s->id == id) return true;
    }
    return false;
}

int count() {
    int total = 0;
    for (Session* s = g_list; s; s = s->next) ++total;
    return total;
}

bool setShadowsSuspended(bool suspended) {
    if (g_shadowsSuspended == suspended) return false;
    g_shadowsSuspended = suspended;
    bool redrawn = false;
    Session* s = g_list;
    while (s) {
        Session* next = s->next;  // 重画会同步发消息，先把下一张记下来
        if (s->selected && s->window && !theme::highContrast()) {
            Bind bind(s);
            refreshPinWindow();
            redrawn = true;
        }
        s = next;
    }
    return redrawn;
}

// 语言切换后的热刷新：遍历每一张开着的贴图，换掉它工具条全部 21 个按钮的悬停提示文字并重画工具条。
// 每张都要用 Bind 把 g 绑到自己那一份上（refreshBar 动的是「当前会话」）；工具条没开着的那张直接跳过。
// 右下角的提示文字和右键菜单都是查表拿的，下一次显示自然就是新语言。没开着贴图就是无事
void refreshLanguage() {
    Session* s = g_list;
    while (s) {
        Session* next = s->next;  // refreshBar 里可能同步发消息（宿主回话），先把下一张记下来
        Bind bind(s);
        if (g->bar) {
            if (g->tooltip) {
                for (int i = 0; i < kBarButtonCount; ++i) {
                    TTTOOLINFOW ti = {};
                    ti.cbSize = sizeof(ti);
                    ti.hwnd = g->bar;
                    ti.uId = (UINT_PTR)(i + 1);
                    ti.lpszText = const_cast<wchar_t*>(i18n::tr(kButtonTipIds[i]));
                    SendMessageW(g->tooltip, TTM_UPDATETIPTEXTW, 0, (LPARAM)&ti);
                }
            }
            refreshBar();
        }
        s = next;
    }
}

namespace detail {

int clampScalePercent(int percent) { return clampRange(percent, kMinScalePercent, kMaxScalePercent); }

int wantedRect(const Placement& placement, int imgW, int imgH, RECT* out) {
    if (!out) return 100;
    const int percent = placement.adjusted ? clampScalePercent(placement.scalePercent) : 100;
    int w = 0;
    int h = 0;
    viewSizeForScale(imgW, imgH, percent, &w, &h);
    const POINT topLeft =
        placement.adjusted ? placement.topLeft : POINT{placement.screen.left, placement.screen.top};
    *out = RECT{topLeft.x, topLeft.y, topLeft.x + w, topLeft.y + h};
    return percent;
}

POINT mapClientToImage(POINT client, int viewW, int viewH, int imgW, int imgH) {
    if (viewW <= 0 || viewH <= 0 || imgW <= 0 || imgH <= 0) return POINT{0, 0};
    int ix = 0;
    if (client.x <= 0) {
        ix = 0;
    } else if (client.x >= viewW) {
        ix = imgW - 1;
    } else {
        ix = (int)((long long)client.x * imgW / viewW);
        if (ix >= imgW) ix = imgW - 1;
    }
    int iy = 0;
    if (client.y <= 0) {
        iy = 0;
    } else if (client.y >= viewH) {
        iy = imgH - 1;
    } else {
        iy = (int)((long long)client.y * imgH / viewH);
        if (iy >= imgH) iy = imgH - 1;
    }
    return POINT{ix, iy};
}

// 指明了 pin 就是那一张的；没指明是最新的那张。没有返回空
Session* sessionFor(HWND pin) {
    if (pin) return sessionOf(pin);
    return g_list && g_list->window ? g_list : nullptr;
}

HWND window() {
    Session* s = sessionFor(nullptr);
    return s ? s->window : nullptr;
}

HWND barWindow(HWND pin) {
    Session* s = sessionFor(pin);
    return s ? s->bar : nullptr;
}

HWND textWindow(HWND pin) {
    Session* s = sessionFor(pin);
    return s ? s->textWindow : nullptr;
}

HWND editWindow(HWND pin) {
    Session* s = sessionFor(pin);
    return s ? s->textEdit : nullptr;
}

bool barButtonRect(int index, RECT* out, HWND pin) {
    Session* s = sessionFor(pin);
    if (!s || !s->bar || !out || index < 0 || index >= kBarButtonCount) return false;
    *out = s->barButtons[index];
    return true;
}

board::Widths widths(HWND pin) {
    Session* s = sessionFor(pin);
    return s ? s->widths : board::Widths();
}

int lastStrokeWidth96(HWND pin) {
    Session* s = sessionFor(pin);
    if (!s) return -1;
    const int index = s->table.lastOnCanvas();
    return index >= 0 ? s->table.at(index).width96 : -1;
}

const wchar_t* barHint(HWND pin) {
    Session* s = sessionFor(pin);
    if (!s) return L"";
    Bind bind(s);  // barHintText() 读的是当前会话
    return barHintText();
}

const wchar_t* opacityMenuLabel() {
    // 词条在 i18n 词表里：制表符后面是快捷键（Ctrl+滚轮），Windows 菜单把它靠右对齐显示；
    // 实时查表，语言切换后马上是新语言的那一句
    return i18n::tr(i18n::Id::PinMenuOpacity);
}

void setConstraintReader(bool (*reader)()) { g_constraint = reader; }

void setControlKeyReader(bool (*reader)()) { g_control = reader; }

bool barButtonEnabled(int index, HWND pin) {
    Session* s = sessionFor(pin);
    if (!s) return false;
    Bind bind(s);  // isBarButtonEnabled 读的是当前会话的 g->
    return isBarButtonEnabled(index);
}

bool imageRect(HWND pin, RECT* out) {
    Session* s = sessionFor(pin);
    if (!s || !s->window || !out) return false;
    Bind bind(s);
    pictureRect(out);  // 和模块里用的是同一个换算
    return true;
}

bool margins(HWND pin, int* side, int* bottom) {
    Session* s = sessionFor(pin);
    if (!s || !s->window) return false;
    if (side) *side = s->marginX;
    if (bottom) *bottom = s->marginBottom;
    return true;
}

bool isSelected(HWND pin) {
    Session* s = sessionFor(pin);
    return s && s->selected;
}

void resetSize(HWND pin) {
    Session* s = sessionFor(pin);
    if (!s || !s->window) return;
    Bind bind(s);
    restoreFullSize();
}

int scalePercent(HWND pin) {
    Session* s = sessionFor(pin);
    return s ? s->scalePercent : 0;
}

int opacityPercent(HWND pin) {
    Session* s = sessionFor(pin);
    return s ? s->opacityPercent : 0;
}

}  // namespace detail

}  // namespace pin
