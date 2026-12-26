#include "selector.h"

#include <dwmapi.h>
#include <stdio.h>
#include <windowsx.h>

#include "i18n.h"
#include "theme.h"
#include "util.h"

#pragma comment(lib, "dwmapi.lib")

namespace selector {
namespace {

constexpr wchar_t kOverlayClass[] = L"xrec_Overlay";
constexpr wchar_t kTipClass[] = L"xrec_Tip";
constexpr wchar_t kControlClass[] = L"xrec_StartControl";
constexpr wchar_t kStartButtonClass[] = L"xrec_StartButton";
constexpr int kMinSelection = 16;      // 比这更小的拖拽当作误点
constexpr int kMoveThreshold = 4;      // 鼠标挪动超过这么多像素（96 DPI 下）才算「动过」
constexpr int kEdgeTolerance = 6;      // 光标离选区的边多远以内（96 DPI 下，里外都算）算在边上，可以拖着调整
constexpr int kControlMargin = 8;      // 控制块和选区边缘之间的距离
constexpr int kCardHeight = 32;        // 控制块（尺寸卡片）的高度
constexpr int kStartSize = 32;         // ▶ 的直径
constexpr int kTitleLimit = 48;        // 预选标签里最多显示多少个字符的窗口标题
constexpr int kMaxCandidates = 64;
constexpr UINT_PTR kTimerRepaint = 1;
constexpr int kEscHotkeyId = 2;        // 选区打开期间 Esc 注册成的热键
constexpr UINT kNoModifiers = 0x4000;  // MOD_NOREPEAT：按住不放只触发一次
constexpr UINT kMsgStartClicked = WM_APP + 21;  // 控制块 → 遮罩：点了 ▶

struct Overlay {
    HWND owner = nullptr;
    HWND window = nullptr;
    HWND hintTip = nullptr;  // 顶部的操作提示
    HWND infoTip = nullptr;  // 预选时显示窗口标题和尺寸的标签
    HDC memoryDc = nullptr;
    HBITMAP bitmap = nullptr;
    HGDIOBJ oldBitmap = nullptr;
    unsigned char* pixels = nullptr;  // 预乘 BGRA，每行 width*4 字节
    int left = 0;                     // 遮罩左上角在虚拟屏幕里的位置
    int top = 0;
    int width = 0;
    int height = 0;
    RECT screen = {};                  // 虚拟屏幕
    RECT hintMonitor = {};             // 顶部提示所在的显示器
    HWND previousForeground = nullptr; // 打开之前的前台窗口
    POINT origin = {};                 // 打开那一刻的鼠标位置
    POINT anchor = {};                 // 鼠标按下的位置（虚拟屏幕坐标）
    int moveThreshold = kMoveThreshold;
    bool masked = false;         // 鼠标动过之后才显示遮罩
    bool maskPainted = false;    // 位图当前铺的是不是遮罩底色
    bool pressed = false;        // 左键按着
    bool dragging = false;       // 按住并拖出了矩形
    bool confirmed = false;      // 选区已经确认（之后还能拖着边、角调整）
    bool isWindowPick = false;   // 预选 / 确认的是不是某个窗口
    HWND pickedWindow = nullptr;
    RECT selection = {};         // 当前高亮的矩形（虚拟屏幕坐标）；宽为 0 表示没有
    RECT painted = {};           // 位图上已经画着的矩形（位图坐标）；宽为 0 表示没有
    int paintedReach = util::kOverlayBorder;  // painted 连边框、取景框向外伸出多远：增量重画时要恢复这么宽
    int resizing = 0;            // 正在拖着调整：被拖的边（util::Edge 的位）；0 表示没有
    RECT resizeStart = {};       // 开始拖的时候的选区
    int edgeTolerance = kEdgeTolerance;       // kEdgeTolerance 按 DPI 放大之后
    wchar_t infoText[160] = {};  // 预选标签现在的文字和位置（换了 DPI 要重排）
    int infoX = 0;
    int infoY = 0;
    bool repaintScheduled = false;
};

// 确认选区后右下角的控制块：写「宽 × 高」（窗口文字）的白卡片，只是一行字。它对鼠标穿透（见 createControl）。
// ▶ 是它拥有的一个顶层小窗口，放在选区正中
struct Control {
    HWND window = nullptr;
    HWND button = nullptr;
    Overlay* overlay = nullptr;
    int labelWidth = 0;
    int buttonSize = 0;
    bool pressed = false;
};

Overlay* g_overlay = nullptr;  // 同一时刻最多只有一个选区器
Control* g_control = nullptr;
bool g_perPixel = false;  // Direct2D 能用：提示条、控制块、▶ 是逐像素 alpha 的分层窗口

LRESULT CALLBACK overlayProc(HWND, UINT, WPARAM, LPARAM);
LRESULT CALLBACK tipProc(HWND, UINT, WPARAM, LPARAM);
LRESULT CALLBACK controlProc(HWND, UINT, WPARAM, LPARAM);
LRESULT CALLBACK startButtonProc(HWND, UINT, WPARAM, LPARAM);
void paintStartButton(HWND button, Control* control, HDC dc);

int scaledFor(HWND window, int value) {
    return MulDiv(value, (int)GetDpiForWindow(window), 96);
}

void registerClasses() {
    HINSTANCE instance = GetModuleHandleW(nullptr);
    // 提示条、控制块、▶ 能不能做成逐像素 alpha 的分层窗口（卡片圆角以外、投影是半透明的）
    g_perPixel = theme::available();

    WNDCLASSW overlay = {};
    overlay.style = CS_DBLCLKS;  // 把双击拆成两次单击，避免拖拽被打断
    overlay.lpfnWndProc = &overlayProc;
    overlay.hInstance = instance;
    overlay.hCursor = LoadCursorW(nullptr, IDC_CROSS);
    overlay.lpszClassName = kOverlayClass;
    RegisterClassW(&overlay);  // 已经注册过会返回 0，无所谓

    WNDCLASSW tip = {};
    tip.lpfnWndProc = &tipProc;
    tip.hInstance = instance;
    tip.lpszClassName = kTipClass;
    RegisterClassW(&tip);

    WNDCLASSW control = {};
    control.lpfnWndProc = &controlProc;
    control.hInstance = instance;
    control.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    control.lpszClassName = kControlClass;
    RegisterClassW(&control);

    WNDCLASSW start = {};
    start.lpfnWndProc = &startButtonProc;
    start.hInstance = instance;
    start.hCursor = LoadCursorW(nullptr, IDC_HAND);
    start.lpszClassName = kStartButtonClass;
    RegisterClassW(&start);
}

// ---- 控制块 ----
//
// 控制块、▶ 和下面的提示标签都是逐像素 alpha 的分层窗口：白卡片的圆角外面、投影的外围是透明的。
// 卡片的投影向外伸出 10 像素（向下 13），所以窗口比卡片大一圈，卡片在窗口里的位置见 cardIn()。
// Direct2D 用不了时它们是整体不透明的普通分层窗口，画法退回朴素的 GDI（没有圆角和投影），
// ▶ 圆外的部分用透明色抠掉。

constexpr int kShadowReach = 10;  // 卡片的投影向外伸出这么多
constexpr int kShadowBelow = 13;  // 向下伸出这么多（投影往下挪了 3）
constexpr COLORREF kColorKey = RGB(255, 0, 255);  // 不用 Direct2D 时 ▶ 圆外的透明色

// 卡片在窗口里的位置：离外框的上、左、右各 kShadowReach，下面 kShadowBelow
RECT cardIn(HWND window) {
    RECT card = {};
    GetClientRect(window, &card);
    const int side = scaledFor(window, kShadowReach);
    card.left += side;
    card.top += side;
    card.right -= side;
    card.bottom -= scaledFor(window, kShadowBelow);
    return card;
}

// 带投影的白卡片：先画投影，再画卡片（白底、floatLine 的细边框、圆角）。text 画在 textBox 里
void drawCard(const RECT& card, int radius, theme::Canvas& canvas, const wchar_t* text, int length,
              const RECT& textBox, theme::Align align) {
    const theme::Palette& palette = theme::colors();
    canvas.shadow(card, radius);
    canvas.fillRound(card, radius, palette.card);
    canvas.strokeRound(card, radius, theme::scale(canvas.dpi(), 1), palette.floatLine);
    canvas.text(text, length, textBox, theme::Font::Body, palette.ink, align);
}

// Direct2D 用不了的时候：平涂的白底加一行字
void paintCardPlain(HWND window, HDC dc, const RECT& card, const wchar_t* text, int length, int leftPadding) {
    RECT client = {};
    GetClientRect(window, &client);
    FillRect(dc, &client, theme::solidBrush(theme::colors().card));
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, theme::colors().ink);
    HGDIOBJ oldFont = nullptr;
    const HFONT font = util::messageFont(GetDpiForWindow(window));
    if (font) oldFont = SelectObject(dc, font);
    RECT label = card;
    label.left += leftPadding;
    const UINT align = leftPadding ? DT_LEFT : DT_CENTER;
    DrawTextW(dc, text, length, &label, align | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    if (oldFont) SelectObject(dc, oldFont);
}

void drawControl(HWND window, theme::Canvas& canvas, const wchar_t* text, int length) {
    const RECT card = cardIn(window);
    // 文字从卡片的左内边距 14 起，右边也留 14
    const RECT label = RECT{card.left + scaledFor(window, 14), card.top, card.right - scaledFor(window, 14),
                            card.bottom};
    drawCard(card, scaledFor(window, 12), canvas, text, length, label, theme::Align::Left);
}

// 控制块的整张图先在内存里画好，再一次交给分层窗口。dc 只在不走分层的时候用
void paintControl(HWND window, HDC dc) {
    wchar_t text[64] = {};
    const int length = GetWindowTextW(window, text, 64);
    RECT client = {};
    GetClientRect(window, &client);
    if (g_perPixel) {
        theme::paintLayered(window, client.right, client.bottom, GetDpiForWindow(window), [&](theme::Canvas& canvas) {
            drawControl(window, canvas, text, length);
        });
        return;
    }
    if (!dc) return;
    paintCardPlain(window, dc, cardIn(window), text, length, scaledFor(window, 14));
}

// 调用方（测试）要把它画到自己给的 DC 上
void printControl(HWND window, HDC dc) {
    wchar_t text[64] = {};
    const int length = GetWindowTextW(window, text, 64);
    RECT client = {};
    GetClientRect(window, &client);
    if (g_perPixel &&
        theme::paint(dc, client, GetDpiForWindow(window), [&](theme::Canvas& canvas) {
            drawControl(window, canvas, text, length);
        })) {
        return;
    }
    paintCardPlain(window, dc, cardIn(window), text, length, scaledFor(window, 14));
}

// 控制块上的文字：「宽 × 高」
void describeSelection(const RECT& selection, wchar_t* text, size_t textChars) {
    _snwprintf_s(text, textChars, _TRUNCATE, L"%ld × %ld", (long)(selection.right - selection.left),
                 (long)(selection.bottom - selection.top));
}

// ▶ 的窗口中心放在选区正中，大小按它自己所在显示器的 DPI。正中间不属于任何显示器时（虚拟桌面只是个包围盒），
// 整块夹到离它最近的那块显示器里：不然看不见也点不到。
// ▶ 刚建出来的时候还不在选区上，按那儿的 DPI 算的大小可能不对：挪过去之后它自己会收到 WM_DPICHANGED，
// 在那里再放一次
void placeStartButton(Control* c) {
    const RECT& selection = c->overlay->selection;
    const int size = scaledFor(c->button, kStartSize);
    c->buttonSize = size;
    int x = selection.left + (selection.right - selection.left) / 2 - size / 2;
    int y = selection.top + (selection.bottom - selection.top) / 2 - size / 2;
    const POINT centre = {x + size / 2, y + size / 2};
    MONITORINFO monitor = {};
    if (util::monitorFromRect(RECT{centre.x, centre.y, centre.x, centre.y}, &monitor)) {
        if (x < monitor.rcMonitor.left) x = monitor.rcMonitor.left;
        if (y < monitor.rcMonitor.top) y = monitor.rcMonitor.top;
        if (x + size > monitor.rcMonitor.right) x = monitor.rcMonitor.right - size;
        if (y + size > monitor.rcMonitor.bottom) y = monitor.rcMonitor.bottom - size;
    }
    SetWindowPos(c->button, HWND_TOPMOST, x, y, size, size, SWP_NOACTIVATE);
}

void layoutControl(Control* c) {
    Overlay* o = c->overlay;
    const UINT dpi = GetDpiForWindow(c->window);
    const int side = scaledFor(c->window, kShadowReach);
    const int margin = scaledFor(c->window, kControlMargin);
    wchar_t text[64] = {};
    GetWindowTextW(c->window, text, 64);
    c->labelWidth = theme::measure(text, -1, theme::Font::Body, dpi).width;
    // 卡片：左内边距 14、文字、右内边距 14；高 32
    const int cardWidth = scaledFor(c->window, 14 + 14) + c->labelWidth;
    const int cardHeight = scaledFor(c->window, kCardHeight);
    // 贴着选区右下角的内侧；放不下就往里挪，保证整个控制块都在屏幕里。
    // 「屏幕」按离选区右下角最近的那块显示器算：多显示器的虚拟桌面只是个包围盒，几块屏的大小、位置
    // 不齐时盒子里有不属于任何显示器的地方，选区的角落在那里的话控制块会看不见也点不到
    RECT bounds = o->screen;
    MONITORINFO monitor = {};
    const POINT corner = {o->selection.right, o->selection.bottom};
    if (util::monitorFromRect(RECT{corner.x, corner.y, corner.x, corner.y}, &monitor)) {
        bounds = monitor.rcMonitor;
    }
    const POINT card = util::placeControlBlock(o->selection, cardWidth, cardHeight, margin, bounds);
    // 窗口是连投影的外框：它也要整块留在这块显示器里
    const int width = cardWidth + side * 2;
    const int height = cardHeight + side + scaledFor(c->window, kShadowBelow);
    int x = card.x - side;
    int y = card.y - side;
    if (x + width > bounds.right) x = bounds.right - width;
    if (y + height > bounds.bottom) y = bounds.bottom - height;
    if (x < bounds.left) x = bounds.left;
    if (y < bounds.top) y = bounds.top;
    SetWindowPos(c->window, nullptr, x, y, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
    placeStartButton(c);
}

void destroyControl() {
    Control* c = g_control;
    g_control = nullptr;
    if (!c) return;
    if (c->window) DestroyWindow(c->window);  // ▶ 是它拥有的窗口，会一起销毁
    util::destroy(c);
}

// 把建好、排好的控制块显示出来。带着选区打开时先建后显：取景框的粗细按控制块所在显示器的 DPI 算
// （drawViewfinder），控制块要在重画遮罩之前就建好；显示还是等遮罩出来、Esc 的热键注册之后（见 begin）
void showControl() {
    Control* c = g_control;
    if (!c) return;
    ShowWindow(c->window, SW_SHOWNOACTIVATE);
    SetWindowPos(c->window, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    ShowWindow(c->button, SW_SHOWNOACTIVATE);
    // 分层窗口刚显示出来的时候系统不发 WM_PAINT：先各画一次
    paintControl(c->window, nullptr);
    paintStartButton(c->button, c, nullptr);
}

void createControl(Overlay* o) {
    destroyControl();
    Control* c = util::construct<Control>();
    if (!c) return;
    c->overlay = o;
    HINSTANCE instance = GetModuleHandleW(nullptr);
    const DWORD extendedStyle = WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE;
    // 先在选区右下角那个位置建一个空窗口：之后才知道它所在显示器的 DPI、该画多大。
    // 卡片对鼠标穿透：它的投影盖住了选区右下角的边和角，不穿透的话那里拖不动；点击落到下面的遮罩上
    c->window = CreateWindowExW(extendedStyle | WS_EX_TRANSPARENT, kControlClass, nullptr, WS_POPUP,
                                o->selection.right, o->selection.bottom, 0, 0, o->window, nullptr, instance,
                                nullptr);
    if (c->window) {
        SetWindowLongPtrW(c->window, GWLP_USERDATA, (LONG_PTR)c);
        wchar_t text[64] = {};
        describeSelection(o->selection, text, 64);
        SetWindowTextW(c->window, text);
        // ▶ 自己是一个顶层小窗口（分层窗口上的子窗口画不出来），归控制块所有：跟着它销毁、始终盖在它上面
        c->button = CreateWindowExW(extendedStyle, kStartButtonClass, nullptr, WS_POPUP, 0, 0, 0, 0, c->window,
                                    nullptr, instance, nullptr);
    }
    if (!c->window || !c->button) {
        if (c->button) DestroyWindow(c->button);
        if (c->window) DestroyWindow(c->window);
        util::destroy(c);
        util::logPrint("selector: the size card or the start button could not be created; "
                       "the selection can still be resized or cancelled, but not started");
        return;
    }
    g_control = c;
    if (!g_perPixel) {
        SetLayeredWindowAttributes(c->window, 0, 255, LWA_ALPHA);
        SetLayeredWindowAttributes(c->button, kColorKey, 0, LWA_COLORKEY);
    }
    layoutControl(c);
    // 这里不显示：带着选区打开时要先建好再重画遮罩，显示得等遮罩出来之后（见 begin）。什么时候显示由调用方定
}

// 选区动了（拖着边、角调整）：控制块和 ▶ 跟着走。卡片上的字、它所在显示器的 DPI 都可能变，重排之后整个重画
void relayoutControl() {
    Control* c = g_control;
    if (!c) return;
    wchar_t text[64] = {};
    describeSelection(c->overlay->selection, text, 64);
    SetWindowTextW(c->window, text);
    layoutControl(c);
    paintControl(c->window, nullptr);
    paintStartButton(c->button, c, nullptr);
}

LRESULT CALLBACK controlProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    Control* c = (Control*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    switch (msg) {
        case WM_ERASEBKGND:
            if (g_perPixel) return 1;  // 整张卡片（连投影）在 WM_PAINT 里一次画完
            break;
        case WM_PAINT: {
            PAINTSTRUCT paint = {};
            HDC dc = BeginPaint(hwnd, &paint);
            paintControl(hwnd, dc);
            EndPaint(hwnd, &paint);
            return 0;
        }
        case WM_PRINTCLIENT:
            printControl(hwnd, (HDC)wParam);
            return 0;
        case WM_NCHITTEST:
            return HTTRANSPARENT;  // 整张卡片对鼠标穿透：光标和点击落到下面的遮罩上（和提示标签一样）
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;  // 不抢焦点：确认时已经把前台交给了目标窗口
        case WM_DPICHANGED:  // 显示器的缩放比例变了（比如在设置里改了）：按新的 DPI 重排，再整个重画一遍——
            // 分层窗口变了尺寸，系统不会替它重画，▶ 也要按新的尺寸画
            if (c) {
                layoutControl(c);
                paintControl(hwnd, nullptr);
                paintStartButton(c->button, c, nullptr);
            }
            return 0;
        default:
            return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

// ---- ▶ ----

// accentDeep 的圆面、白色的三角。按下时深一档
void drawStartButton(theme::Canvas& canvas, int size, bool pressed) {
    const theme::Look look = theme::lookFor(theme::colors(), theme::Kind::Primary, false, pressed, true, false);
    canvas.fillRound(RECT{0, 0, size, size}, size / 2, look.fill);
    // 三角的三个顶点（把直径分成 16 份）
    const POINT vertices[3] = {{size * 6 / 16, size * 5 / 16}, {size * 6 / 16, size * 11 / 16},
                               {size * 11 / 16, size * 8 / 16}};
    canvas.fillTriangle(vertices[0], vertices[1], vertices[2], theme::colors().onAccent);
}

// Direct2D 用不了的时候：圆外填成透明色（窗口按色键抠掉），圆面和三角用 GDI 画
void paintStartButtonPlain(HWND button, HDC dc, Control* c) {
    const theme::Look look =
        theme::lookFor(theme::colors(), theme::Kind::Primary, false, c && c->pressed, true, false);
    const int size = c ? c->buttonSize : 0;
    RECT client = {};
    GetClientRect(button, &client);
    FillRect(dc, &client, theme::solidBrush(kColorKey));
    // DC 默认的笔是黑色的：不换成空笔，圆面和三角会带一圈黑边
    HGDIOBJ oldPen = SelectObject(dc, GetStockObject(NULL_PEN));
    HGDIOBJ oldBrush = SelectObject(dc, theme::solidBrush(look.fill));
    Ellipse(dc, 0, 0, size + 1, size + 1);
    const POINT vertices[3] = {{size * 6 / 16, size * 5 / 16}, {size * 6 / 16, size * 11 / 16},
                               {size * 11 / 16, size * 8 / 16}};
    SelectObject(dc, theme::solidBrush(theme::colors().onAccent));
    Polygon(dc, vertices, 3);
    SelectObject(dc, oldBrush);
    SelectObject(dc, oldPen);
}

// ▶ 的整张图：逐像素 alpha 时先在内存里画好、再一次交给分层窗口（不用 dc）
void paintStartButton(HWND button, Control* c, HDC dc) {
    const int size = c ? c->buttonSize : 0;
    if (size <= 0) return;
    if (g_perPixel) {
        const bool pressed = c && c->pressed;
        theme::paintLayered(button, size, size, GetDpiForWindow(button), [&](theme::Canvas& canvas) {
            drawStartButton(canvas, size, pressed);
        });
        return;
    }
    // 没有 DC 可画（刚按下、刚松开、刚换了显示器）：让系统补一条 WM_PAINT。不能就这么返回——那样
    // 按下去不变深（倒计时的圆出过同一个毛病，countdown.cpp）
    if (!dc) {
        InvalidateRect(button, nullptr, FALSE);
        return;
    }
    paintStartButtonPlain(button, dc, c);
}

// ▶ 的样子变了（按下、松开）：马上重画。不走 InvalidateRect：这是分层窗口，直接画最省事也最确定
// （没有 Direct2D 时画不了，paintStartButton 会改成让系统补一条 WM_PAINT）
void repaintButton(HWND button) { paintStartButton(button, g_control, nullptr); }

LRESULT CALLBACK startButtonProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    Control* c = g_control;
    switch (msg) {
        case WM_ERASEBKGND:
            if (g_perPixel) return 1;  // 整个按钮都由自己画
            break;
        case WM_PAINT: {
            PAINTSTRUCT paint = {};
            HDC dc = BeginPaint(hwnd, &paint);
            paintStartButton(hwnd, c, dc);
            EndPaint(hwnd, &paint);
            return 0;
        }
        case WM_PRINTCLIENT:  // 调用方（测试）要把它画到自己给的 DC 上
            if (c && g_perPixel) {
                const int size = c->buttonSize;
                const bool pressed = c->pressed;
                theme::paint((HDC)wParam, RECT{0, 0, size, size}, GetDpiForWindow(hwnd),
                             [&](theme::Canvas& canvas) { drawStartButton(canvas, size, pressed); });
            } else {
                paintStartButtonPlain(hwnd, (HDC)wParam, c);
            }
            return 0;
        case WM_SETCURSOR:
            SetCursor(LoadCursorW(nullptr, IDC_HAND));
            return TRUE;
        case WM_LBUTTONDOWN:
            if (c && !c->pressed) {
                c->pressed = true;
                SetCapture(hwnd);
                repaintButton(hwnd);
            }
            return 0;
        case WM_LBUTTONUP: {
            Control* clicked = c;
            if (!clicked || !clicked->pressed) return 0;
            clicked->pressed = false;
            ReleaseCapture();  // 随之而来的 WM_CAPTURECHANGED 看到 pressed 已经复位，不会再画一遍
            repaintButton(hwnd);
            // 通知之后控制块可能已经被销毁：后面不要再碰任何状态
            SendMessageW(clicked->overlay->window, kMsgStartClicked, 0, 0);
            return 0;
        }
        case WM_DPICHANGED:  // 挪到了缩放比例不同的显示器上（刚放到选区正中，或者选区跨屏了）：按新的 DPI
            // 重新定大小和位置，再画一遍——分层窗口变了尺寸，系统不会替它重画
            if (c) {
                placeStartButton(c);
                paintStartButton(hwnd, c, nullptr);
            }
            return 0;
        case WM_CAPTURECHANGED:
            if (c && c->pressed) {
                c->pressed = false;
                repaintButton(hwnd);
            }
            return 0;
        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

// ---- 提示标签 ----
//
// 顶部的操作提示、跟着预选框走的标签，都是一张带投影的白卡片（圆角 8，上下内边距 3、左右 12）。
// 窗口比卡片大一圈（连投影）；鼠标一律穿透到下面的遮罩。

Overlay* overlayOfTip(HWND tip) {
    const HWND owner = (HWND)GetWindowLongPtrW(tip, GWLP_HWNDPARENT);
    return owner ? (Overlay*)GetWindowLongPtrW(owner, GWLP_USERDATA) : nullptr;
}

// 标签的整张图：逐像素 alpha 时先在内存里画好、再一次交给分层窗口（不用 dc）
void paintTip(HWND tip, HDC dc) {
    wchar_t text[160] = {};
    const int length = GetWindowTextW(tip, text, 160);
    RECT client = {};
    GetClientRect(tip, &client);
    if (g_perPixel) {
        theme::paintLayered(tip, client.right, client.bottom, GetDpiForWindow(tip), [&](theme::Canvas& canvas) {
            const RECT card = cardIn(tip);
            drawCard(card, scaledFor(tip, 8), canvas, text, length, card, theme::Align::Center);
        });
        return;
    }
    if (dc) paintCardPlain(tip, dc, cardIn(tip), text, length, 0);
}

// 把标签的卡片放到 (x, y)（卡片的左上角，虚拟屏幕坐标），放不下就往左、往上挪，连投影的外框始终留在
// 虚拟桌面内
void placeTip(Overlay* o, HWND tip, const wchar_t* text, int x, int y) {
    SetWindowTextW(tip, text);
    const UINT dpi = GetDpiForWindow(tip);
    const int side = scaledFor(tip, kShadowReach);
    const int lineHeight = theme::measure(L" ", 1, theme::Font::Body, dpi).height;
    const int width = theme::measure(text, -1, theme::Font::Body, dpi).width + scaledFor(tip, 24) + side * 2;
    const int height = lineHeight + scaledFor(tip, 6) + side + scaledFor(tip, kShadowBelow);
    x -= side;  // 换成外框的左上角
    y -= side;
    if (x + width > o->screen.right) x -= width + scaledFor(tip, 16);
    if (y + height > o->screen.bottom) y -= height + scaledFor(tip, 16);
    if (x < o->screen.left) x = o->screen.left;
    if (y < o->screen.top) y = o->screen.top;
    SetWindowPos(tip, HWND_TOPMOST, x, y, width, height, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    // 逐像素 alpha 的分层窗口刚显示出来的时候系统不发 WM_PAINT，得自己画一遍。Direct2D 用不了时它是普通分层窗口，
    // 照常收 WM_PAINT，这一次调用里什么都不画
    paintTip(tip, nullptr);
}

// 顶部提示：所在显示器顶部居中。文字取决于选区确认了没有
void updateHint(Overlay* o) {
    const wchar_t* const text =
        o->confirmed ? i18n::tr(i18n::Id::SelectorHintConfirmed) : i18n::tr(i18n::Id::SelectorHintBrowse);
    placeTip(o, o->hintTip, text, o->hintMonitor.left,
             o->hintMonitor.top + scaledFor(o->hintTip, 24));
    RECT tipRect = {};
    GetWindowRect(o->hintTip, &tipRect);
    const int centered = o->hintMonitor.left +
                         (o->hintMonitor.right - o->hintMonitor.left - (tipRect.right - tipRect.left)) / 2;
    SetWindowPos(o->hintTip, HWND_TOPMOST, centered, tipRect.top, 0, 0,
                 SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

// 预选标签：贴着预选区左上角的内侧
void placeInfoTip(Overlay* o, const wchar_t* text, int x, int y) {
    wcsncpy(o->infoText, text, 159);
    o->infoText[159] = 0;
    o->infoX = x;
    o->infoY = y;
    placeTip(o, o->infoTip, text, x, y);
}

LRESULT CALLBACK tipProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_ERASEBKGND:
            if (g_perPixel) return 1;  // 整张卡片（连投影）在 WM_PAINT 里一次画完
            break;
        case WM_PAINT: {
            PAINTSTRUCT paint = {};
            HDC dc = BeginPaint(hwnd, &paint);
            paintTip(hwnd, dc);
            EndPaint(hwnd, &paint);
            return 0;
        }
        case WM_PRINTCLIENT:  // 调用方（测试）要把它画到自己给的 DC 上
            if (g_perPixel) {
                wchar_t text[160] = {};
                const int length = GetWindowTextW(hwnd, text, 160);
                RECT client = {};
                GetClientRect(hwnd, &client);
                if (theme::paint((HDC)wParam, client, GetDpiForWindow(hwnd), [&](theme::Canvas& canvas) {
                        const RECT card = cardIn(hwnd);
                        drawCard(card, scaledFor(hwnd, 8), canvas, text, length, card, theme::Align::Center);
                    })) {
                    return 0;
                }
            }
            paintTip(hwnd, (HDC)wParam);
            return 0;
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;
        case WM_NCHITTEST:
            return HTTRANSPARENT;  // 鼠标事件穿透到下面的遮罩
        case WM_DPICHANGED: {  // 换了一块缩放比例不同的显示器：按新的字号重新量
            Overlay* o = overlayOfTip(hwnd);
            if (o) {
                if (hwnd == o->hintTip) {
                    updateHint(o);
                } else {
                    placeTip(o, hwnd, o->infoText, o->infoX, o->infoY);
                }
            }
            return 0;
        }
        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

// ---- 遮罩 ----

// 鼠标移动事件很密集，合并到每十几毫秒重绘一次
void scheduleRepaint(Overlay* o) {
    if (o->repaintScheduled) return;
    o->repaintScheduled = true;
    SetTimer(o->window, kTimerRepaint, 12, nullptr);
}

// 取景框：确认之后盖在选区边线上的四个 L 形角标（设计文档 4.1）。画进遮罩位图，只动选区四周那一圈；
// 贴着屏幕边的选区只画落在屏幕里的部分。selection 是位图坐标。
// Direct2D 用不了时没有取景框，只有边线。
// 返回角标向选区外面伸出多远（位图坐标；没画返回 0）。遮罩是增量重画的，选区挪动之后要把这一圈一起恢复成
// 遮罩底色（repaint 把它记在 paintedReach 里），不然留着旧角标的残影
int drawViewfinder(Overlay* o, const RECT& selection) {
    // 尺寸按离选区最近的那块显示器的 DPI 算：控制块就放在选区的右下角，用它所在显示器的
    const HWND closest = g_control && g_control->window ? g_control->window : o->window;
    const UINT dpi = GetDpiForWindow(closest);
    const int width = scaledFor(closest, util::kViewfinderWidth);
    RECT corners[4] = {};
    if (!util::viewfinderCorners(selection, scaledFor(closest, util::kViewfinderArm), width, corners)) return 0;
    RECT area = {selection.left - width, selection.top - width, selection.right + width, selection.bottom + width};
    const RECT bitmap = RECT{0, 0, o->width, o->height};  // 遮罩正好盖住虚拟屏幕：位图之外就是屏幕之外
    if (!IntersectRect(&area, &area, &bitmap)) return 0;
    const theme::Corner sides[4] = {theme::Corner::TopLeft, theme::Corner::TopRight, theme::Corner::BottomRight,
                                    theme::Corner::BottomLeft};
    const int radius = scaledFor(closest, util::kViewfinderRadius);
    const bool painted = theme::paintOver(o->memoryDc, area, dpi, [&](theme::Canvas& canvas) {
        canvas.setOrigin(area.left, area.top);
        canvas.clipTo(bitmap);
        for (int i = 0; i < 4; ++i) canvas.bracket(corners[i], width, radius, sides[i], theme::colors().accent);
    });
    return painted ? width : 0;
}

void repaint(Overlay* o) {
    // 遮罩底色变了（鼠标动过之后遮罩出现）：整张位图重铺，之前画的都不算数了
    if (o->masked != o->maskPainted) {
        util::clearOverlay(o->pixels, o->width, o->height, o->masked);
        o->maskPainted = o->masked;
        o->painted = RECT{};
    }
    const bool hasSelection = o->selection.right > o->selection.left;
    RECT current = o->selection;
    OffsetRect(&current, -o->left, -o->top);  // 虚拟屏幕坐标换成位图坐标
    // 旧的选区连同边框、取景框一起恢复成遮罩底色：恢复的那一圈有上一次画的角标伸出的那么宽
    util::paintOverlay(o->pixels, o->width, o->height, o->masked,
                       o->painted.right > o->painted.left ? &o->painted : nullptr,
                       hasSelection ? &current : nullptr, !o->confirmed, theme::colors().accent, o->paintedReach);
    o->painted = hasSelection ? current : RECT{};
    o->paintedReach = util::kOverlayBorder;
    if (hasSelection && o->confirmed) {
        const int reach = drawViewfinder(o, current);
        if (reach > o->paintedReach) o->paintedReach = reach;
    }

    POINT origin = {o->left, o->top};
    SIZE size = {o->width, o->height};
    POINT source = {0, 0};
    BLENDFUNCTION blend = {};
    blend.BlendOp = AC_SRC_OVER;
    blend.SourceConstantAlpha = 255;
    blend.AlphaFormat = AC_SRC_ALPHA;
    UpdateLayeredWindow(o->window, nullptr, &origin, &size, o->memoryDc, &source, 0, &blend, ULW_ALPHA);
    // 选区动了（拖着边、角调整）：控制块和 ▶ 跟着走。放在重画里做，和边线、角标同一拍更新
    if (hasSelection && o->confirmed) relayoutControl();
}

// 按 z 顺序（从上到下）收集光标下的候选窗口
struct CandidateSearch {
    POINT point;
    RECT screen;
    DWORD ownProcess = 0;
    RECT candidates[kMaxCandidates];
    int count = 0;
    HWND window = nullptr;   // 光标下最上层的那个可选窗口
    bool onDesktop = false;  // 光标下最上层的窗口是桌面或任务栏
    bool found = false;      // 已经找到过光标下的第一个窗口
};

BOOL CALLBACK collectWindow(HWND window, LPARAM parameter) {
    CandidateSearch* search = (CandidateSearch*)parameter;
    DWORD processId = 0;
    GetWindowThreadProcessId(window, &processId);
    if (processId == search->ownProcess) return TRUE;  // 本程序的窗口（遮罩、主窗口）不算
    if (!IsWindowVisible(window) || IsIconic(window)) return TRUE;
    if (GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_TRANSPARENT) return TRUE;  // 点击穿透的覆盖层
    wchar_t className[64] = {};
    GetClassNameW(window, className, 64);
    if (util::isAuxiliaryClass(className)) return TRUE;  // 提示、阴影
    // 先用便宜的窗口矩形粗筛：DWM 的范围不含看不见的边框，只会比它小，点不在里面就不用再问了
    RECT frame = {};
    if (!GetWindowRect(window, &frame) || !PtInRect(&frame, search->point)) return TRUE;
    DWORD cloaked = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked) {
        return TRUE;
    }
    // 窗口范围优先用 DWM 的（不含看不见的阴影和调整边框），再夹到虚拟屏幕里；夹完太小的不要
    RECT bounds = {};
    if (FAILED(DwmGetWindowAttribute(window, DWMWA_EXTENDED_FRAME_BOUNDS, &bounds, sizeof(bounds)))) {
        GetWindowRect(window, &bounds);
    }
    RECT clipped = {};
    if (!util::normalizeRegion(bounds.left, bounds.top, bounds.right, bounds.bottom, search->screen,
                               kMinSelection, &clipped)) {
        return TRUE;
    }
    const bool contains = PtInRect(&clipped, search->point) != FALSE;
    if (!search->found && contains) {  // z 顺序从上到下，这是光标下的第一个窗口
        search->found = true;
        if (util::isDesktopClass(className)) {
            search->onDesktop = true;
        } else {
            search->window = window;
        }
    }
    if (contains && search->count < kMaxCandidates) search->candidates[search->count++] = clipped;
    return TRUE;
}

// 光标 (x, y) 下该预选哪一块。选的是窗口时 *window 是它，否则为空
bool pickAt(Overlay* o, int x, int y, RECT* selection, HWND* window) {
    RECT monitor = {};
    if (!util::monitorRectAt(POINT{x, y}, &monitor)) return false;
    CandidateSearch search = {};
    search.point = POINT{x, y};
    search.screen = o->screen;
    search.ownProcess = GetCurrentProcessId();
    EnumWindows(&collectWindow, (LPARAM)&search);
    *window = search.window;
    return util::pickRegion(search.candidates, search.count, search.point, search.onDesktop, o->screen,
                            monitor, kMinSelection, selection);
}

// 预选标签的文字：窗口标题（截断）和尺寸；拖框时只有尺寸
void describePick(Overlay* o) {
    wchar_t text[160] = {};
    const long width = o->selection.right - o->selection.left;
    const long height = o->selection.bottom - o->selection.top;
    if (o->dragging) {
        _snwprintf_s(text, 160, _TRUNCATE, L"%ld × %ld", width, height);
    } else if (o->isWindowPick) {
        wchar_t title[kTitleLimit + 1] = {};
        GetWindowTextW(o->pickedWindow, title, kTitleLimit + 1);
        i18n::format(text, 160, i18n::Id::SelectorWindowInfo, title[0] ? title : i18n::tr(i18n::Id::SelectorUntitled),
                     width, height);
    } else {
        i18n::format(text, 160, i18n::Id::SelectorFullScreen, width, height);
    }
    placeInfoTip(o, text, o->selection.left + scaledFor(o->infoTip, 8),
                 o->selection.top + scaledFor(o->infoTip, 8));
}

// 浏览状态：光标下的窗口 / 显示器成为预选区
void updateHover(Overlay* o, int x, int y) {
    RECT selection = {};
    HWND window = nullptr;
    if (!pickAt(o, x, y, &selection, &window)) selection = RECT{};
    const bool unchanged =
        EqualRect(&selection, &o->selection) && window == o->pickedWindow && !o->dragging;
    o->dragging = false;
    o->selection = selection;
    o->pickedWindow = window;
    o->isWindowPick = window != nullptr;
    if (selection.right > selection.left) {
        describePick(o);
    } else {
        ShowWindow(o->infoTip, SW_HIDE);
    }
    if (!unchanged) scheduleRepaint(o);
}

bool beyond(POINT a, POINT b, int threshold) {
    const int dx = a.x > b.x ? a.x - b.x : b.x - a.x;
    const int dy = a.y > b.y ? a.y - b.y : b.y - a.y;
    return dx > threshold || dy > threshold;
}

void onMove(Overlay* o, int x, int y) {  // 虚拟屏幕坐标
    if (o->confirmed) {  // 选区已确认：只有正在拖着边、角的时候它才跟着变
        if (o->resizing) {
            o->selection = util::resizeRegion(o->resizeStart, o->resizing, POINT{x - o->anchor.x, y - o->anchor.y},
                                              o->screen, kMinSelection);
            scheduleRepaint(o);
        }
        return;
    }
    if (!o->masked) {
        if (!beyond(POINT{x, y}, o->origin, o->moveThreshold)) return;
        o->masked = true;  // 鼠标动起来了，遮罩出现
    }
    if (o->pressed && !o->dragging && beyond(POINT{x, y}, o->anchor, o->moveThreshold)) {
        o->dragging = true;  // 按住并且拖出了足够远：进入拖框
    }
    if (o->dragging) {
        RECT normalized = {};
        o->selection = util::normalizeRegion(o->anchor.x, o->anchor.y, x, y, o->screen, 1, &normalized)
                           ? normalized
                           : RECT{};
        o->pickedWindow = nullptr;
        o->isWindowPick = false;
        if (o->selection.right > o->selection.left) {
            describePick(o);
        } else {
            ShowWindow(o->infoTip, SW_HIDE);
        }
        scheduleRepaint(o);
        return;
    }
    updateHover(o, x, y);
}

// 把 window 带到前台（它还在、并且不是本程序的窗口时）
void activateWindow(HWND window) {
    if (!window || !IsWindow(window)) return;
    DWORD processId = 0;
    GetWindowThreadProcessId(window, &processId);
    if (processId == GetCurrentProcessId()) return;
    SetForegroundWindow(window);
}

// 在遮罩上按下左键
void onPress(Overlay* o, int x, int y) {  // 虚拟屏幕坐标
    if (o->confirmed) {  // 选区已确认：按在边或角上就开始调整大小；按在别处什么都不做
        const int edges = util::edgesUnderCursor(o->selection, POINT{x, y}, o->edgeTolerance);
        if (!edges) return;
        o->resizing = edges;
        o->resizeStart = o->selection;
        o->isWindowPick = false;  // 调整过它就只是一个矩形，不再是「选的某个窗口」
        o->anchor = POINT{x, y};
        SetCapture(o->window);
        return;
    }
    if (o->pressed) return;
    o->anchor = POINT{x, y};
    o->pressed = true;
    o->dragging = false;
    SetCapture(o->window);
}

// 确认选区：换成实线边框，右下角出现控制块；之后可以拖着边、角调整（见 onPress、onMove）
void confirm(Overlay* o) {
    o->confirmed = true;
    o->masked = true;
    o->pressed = false;
    o->dragging = false;
    if (GetCapture() == o->window) ReleaseCapture();
    ShowWindow(o->infoTip, SW_HIDE);
    updateHint(o);
    createControl(o);
    showControl();
    // 选的是窗口：把它带到前台并激活，录的时候它已经是活动窗口、整个露在外面。
    // 选的是拖框或显示器：把前台还给打开选区器之前的那个窗口。
    activateWindow(o->isWindowPick ? o->pickedWindow : o->previousForeground);
    scheduleRepaint(o);
}

void onButtonUp(Overlay* o, int x, int y) {
    if (o->resizing) {  // 拖着边、角调整：松手即定
        o->resizing = 0;
        ReleaseCapture();  // 随之而来的 WM_CAPTURECHANGED 看到 resizing 已经复位
        return;
    }
    const bool wasDragging = o->dragging;
    o->pressed = false;
    o->dragging = false;
    ReleaseCapture();  // 会带来一条 WM_CAPTURECHANGED，那时 pressed 已经复位了
    if (o->confirmed) return;  // 选区已锁定：在遮罩上单击不改变选区
    if (wasDragging) {
        if (o->selection.right - o->selection.left >= kMinSelection &&
            o->selection.bottom - o->selection.top >= kMinSelection) {
            confirm(o);
        } else {  // 太小，当作误点：清掉拖框，接着按光标下的窗口预选
            o->selection = RECT{};
            updateHover(o, x, y);
            scheduleRepaint(o);
        }
        return;
    }
    // 单击（按下到松开没有拖出矩形）：按点击点的窗口 / 显示器确认。事先没有移动过也可以。
    RECT selection = {};
    HWND window = nullptr;
    if (!pickAt(o, x, y, &selection, &window)) return;
    o->selection = selection;
    o->pickedWindow = window;
    o->isWindowPick = window != nullptr;
    confirm(o);
}

void destroy(Overlay* o) {
    g_overlay = nullptr;  // 先摘下来：销毁窗口时收到的 WM_NCDESTROY 靠它认出这是本模块自己在收尾
    if (o->window) UnregisterHotKey(o->window, kEscHotkeyId);
    destroyControl();  // 控制块是独立的顶层窗口，要单独销毁
    if (o->window) DestroyWindow(o->window);  // 两个标签是它拥有的窗口，会一起销毁
    if (o->oldBitmap && o->memoryDc) SelectObject(o->memoryDc, o->oldBitmap);
    if (o->bitmap) DeleteObject(o->bitmap);
    if (o->memoryDc) DeleteDC(o->memoryDc);
    util::destroy(o);
}

void finish(Overlay* o, bool ok) {
    RECT result = o->selection;
    const HWND owner = o->owner;
    const HWND previous = o->previousForeground;
    destroy(o);
    // 取消时把前台还给打开选区器之前的那个窗口（它还在、且不是本程序的窗口时）
    if (!ok && previous && IsWindow(previous)) {
        DWORD processId = 0;
        GetWindowThreadProcessId(previous, &processId);
        if (processId != GetCurrentProcessId()) SetForegroundWindow(previous);
    }
    SendMessageW(owner, kMsgRegionSelected, ok ? 1 : 0, ok ? (LPARAM)&result : 0);
}

LRESULT CALLBACK overlayProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    Overlay* o = (Overlay*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    switch (msg) {
        case WM_SETCURSOR: {
            // 选区确认之后，光标在边、角上（或者正拖着边、角）变成调整大小的箭头
            const wchar_t* shape = IDC_CROSS;
            if (o && o->confirmed) {
                POINT cursor = {};
                GetCursorPos(&cursor);
                const int edges = o->resizing
                                      ? o->resizing
                                      : util::edgesUnderCursor(o->selection, cursor, o->edgeTolerance);
                if (edges) shape = util::resizeCursor(edges);
            }
            SetCursor(LoadCursorW(nullptr, shape));
            return TRUE;
        }
        case WM_LBUTTONDOWN:
        case WM_LBUTTONDBLCLK:  // 双击的第二下也当成按下，免得要单击三次才有反应
            if (o) onPress(o, o->left + GET_X_LPARAM(lParam), o->top + GET_Y_LPARAM(lParam));
            return 0;
        case WM_MOUSEMOVE:
            if (o) onMove(o, o->left + GET_X_LPARAM(lParam), o->top + GET_Y_LPARAM(lParam));
            return 0;
        case WM_LBUTTONUP:
            if (o && (o->pressed || o->resizing))
                onButtonUp(o, o->left + GET_X_LPARAM(lParam), o->top + GET_Y_LPARAM(lParam));
            return 0;
        case WM_KEYDOWN:  // 遮罩还有焦点的时候（确认之前）Esc 走这里
            if (wParam == VK_ESCAPE && o) finish(o, false);
            return 0;
        case WM_HOTKEY:  // 确认之后焦点在目标窗口上，Esc 靠热键收
            if (wParam == kEscHotkeyId && o) finish(o, false);
            return 0;
        case kMsgStartClicked:
            if (o && o->confirmed) finish(o, true);
            return 0;
        case WM_TIMER:
            if (wParam == kTimerRepaint && o) {
                KillTimer(hwnd, (UINT_PTR)wParam);
                o->repaintScheduled = false;
                repaint(o);
            }
            return 0;
        case WM_PRINTCLIENT:  // 调用方（测试）要把它画到自己给的 DC 上：整张位图原样贴过去（连 alpha）
            if (o && o->memoryDc) BitBlt((HDC)wParam, 0, 0, o->width, o->height, o->memoryDc, 0, 0, SRCCOPY);
            return 0;
        case WM_NCDESTROY:
            // 遮罩没了，却不是本模块收的尾：owner 被别人销毁了（遮罩是它拥有的窗口，被连带销毁）。
            // 把状态收拾干净，下一次 begin() 才还能打开。结果消息就不发了：owner 已经不在
            if (o && g_overlay == o) {
                o->window = nullptr;  // 这个窗口已经在销毁，只收拾其余的东西
                destroy(o);
            }
            return 0;
        case WM_CAPTURECHANGED:  // 焦点被别的窗口抢走时放弃本次拖拽；调整大小则停在现在的大小
            if (o) {
                o->pressed = false;
                o->dragging = false;
                o->resizing = 0;
            }
            return 0;
        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

}  // namespace

void begin(HWND owner, const RECT* selection) {
    if (g_overlay) return;  // 已经开着了
    Overlay* o = util::construct<Overlay>();
    if (!o) {
        SendMessageW(owner, kMsgRegionSelected, 0, 0);
        return;
    }
    o->owner = owner;
    o->left = GetSystemMetrics(SM_XVIRTUALSCREEN);
    o->top = GetSystemMetrics(SM_YVIRTUALSCREEN);
    o->width = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    o->height = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    o->screen = RECT{o->left, o->top, o->left + o->width, o->top + o->height};
    o->previousForeground = GetForegroundWindow();
    if (!GetCursorPos(&o->origin)) o->origin = POINT{o->left, o->top};
    registerClasses();

    HINSTANCE instance = GetModuleHandleW(nullptr);
    const DWORD extendedStyle = WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_TOPMOST;
    o->window = CreateWindowExW(extendedStyle, kOverlayClass, nullptr, WS_POPUP, o->left, o->top,
                                o->width, o->height, owner, nullptr, instance, nullptr);
    if (o->window) {
        SetWindowLongPtrW(o->window, GWLP_USERDATA, (LONG_PTR)o);
        HDC screenDc = GetDC(nullptr);
        o->memoryDc = CreateCompatibleDC(screenDc);
        BITMAPINFO info = {};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = o->width;
        info.bmiHeader.biHeight = -o->height;  // 负数表示自上而下
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        o->bitmap = CreateDIBSection(o->memoryDc, &info, DIB_RGB_COLORS, (void**)&o->pixels, nullptr, 0);
        ReleaseDC(nullptr, screenDc);
        if (o->bitmap && o->pixels) {
            o->oldBitmap = SelectObject(o->memoryDc, o->bitmap);
            util::clearOverlay(o->pixels, o->width, o->height, false);  // 起初是透明的：屏幕不变暗
        }
        o->hintTip = CreateWindowExW(extendedStyle, kTipClass, nullptr, WS_POPUP, 0, 0, 0, 0, o->window,
                                     nullptr, instance, nullptr);
        o->infoTip = CreateWindowExW(extendedStyle, kTipClass, nullptr, WS_POPUP, 0, 0, 0, 0, o->window,
                                     nullptr, instance, nullptr);
    }
    if (!o->window || !o->pixels || !o->hintTip || !o->infoTip) {
        destroy(o);
        SendMessageW(owner, kMsgRegionSelected, 0, 0);
        return;
    }
    g_overlay = o;
    o->moveThreshold = MulDiv(kMoveThreshold, (int)GetDpiForWindow(o->window), 96);
    o->edgeTolerance = MulDiv(kEdgeTolerance, (int)GetDpiForWindow(o->window), 96);
    if (!g_perPixel) {  // 逐像素 alpha 的窗口不设整体透明度；用不了 Direct2D 时按整体不透明的普通分层窗口画
        SetLayeredWindowAttributes(o->hintTip, 0, 255, LWA_ALPHA);
        SetLayeredWindowAttributes(o->infoTip, 0, 255, LWA_ALPHA);
    }
    if (!util::monitorRectAt(o->origin, &o->hintMonitor)) util::primaryMonitorRect(&o->hintMonitor);
    // 带着选区打开：夹回虚拟桌面之后还够大，就直接是确认状态（遮罩、取景框、尺寸卡片、▶ 都在）；
    // 不够大就按普通的流程打开
    if (selection && util::normalizeRegion(selection->left, selection->top, selection->right, selection->bottom,
                                           o->screen, kMinSelection, &o->selection)) {
        o->confirmed = true;
        o->masked = true;
    }
    updateHint(o);  // 提示放在光标所在显示器的顶部居中

    // 带着选区打开时先建控制块：第一帧的取景框按控制块所在显示器的 DPI 算（drawViewfinder），
    // 控制块要在重画遮罩之前就建好，否则那一帧退回按遮罩窗口的 DPI 画，粗细不对（见 showControl）
    if (o->confirmed) createControl(o);
    repaint(o);
    ShowWindow(o->window, SW_SHOW);
    // 拿到键盘焦点，Esc 才能生效。确认之后焦点会让给目标窗口，所以同时把 Esc 注册成热键
    SetForegroundWindow(o->window);
    SetFocus(o->window);
    if (!RegisterHotKey(o->window, kEscHotkeyId, kNoModifiers, VK_ESCAPE)) {
        util::logPrint("selector: Esc is taken by another program; "
                       "Esc only works while the overlay has focus");
    }
    if (o->confirmed) showControl();  // 和 confirm() 的顺序一样：遮罩显示出来、Esc 的热键注册之后才有看得见的控制块
}

void cancel() {
    if (g_overlay) finish(g_overlay, false);
}

}  // namespace selector
