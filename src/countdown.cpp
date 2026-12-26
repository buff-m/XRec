#include "countdown.h"

#include "theme.h"
#include "util.h"

namespace countdown {

struct Countdown {
    HWND window = nullptr;  // 销毁时（包括连同 owner 一起被销毁）清成空
    RECT selection = {};    // 圆放在这块选区的正中（屏幕坐标）
    int digit = 0;          // 现在写着 3 / 2 / 1 里的哪一个
};

namespace {

constexpr wchar_t kClass[] = L"xrec_Countdown";
constexpr int kSize = 64;         // 圆的直径（96 DPI 下的像素；▶ 是 32）
constexpr int kDigitPixels = 36;  // 数字的字号（96 DPI 下的像素）
// 不用 Direct2D 时圆外的透明色。selector.cpp 里 ▶ 也用这一个，那边的常量在匿名命名空间里，这里自己定义一份
constexpr COLORREF kColorKey = RGB(255, 0, 255);

int scaledFor(HWND window, int value) { return MulDiv(value, (int)GetDpiForWindow(window), 96); }

wchar_t digitText(int digit) { return (wchar_t)(L'0' + digit); }

// 窗口中心放在选区正中，大小按它自己所在显示器的 DPI。正中间不属于任何显示器时（虚拟桌面只是个包围盒），
// 整块夹到离它最近的那块显示器里：不然看不见也点不到（照 ▶ 的做法）
void place(Countdown* c) {
    const int size = scaledFor(c->window, kSize);
    int x = c->selection.left + (c->selection.right - c->selection.left) / 2 - size / 2;
    int y = c->selection.top + (c->selection.bottom - c->selection.top) / 2 - size / 2;
    const POINT centre = {x + size / 2, y + size / 2};
    MONITORINFO monitor = {};
    if (util::monitorFromRect(RECT{centre.x, centre.y, centre.x, centre.y}, &monitor)) {
        if (x < monitor.rcMonitor.left) x = monitor.rcMonitor.left;
        if (y < monitor.rcMonitor.top) y = monitor.rcMonitor.top;
        if (x + size > monitor.rcMonitor.right) x = monitor.rcMonitor.right - size;
        if (y + size > monitor.rcMonitor.bottom) y = monitor.rcMonitor.bottom - size;
    }
    SetWindowPos(c->window, HWND_TOPMOST, x, y, size, size, SWP_NOACTIVATE);
}

// accentDeep 的圆面（高对比度下跟着色板走），中间一个粗体的数字
void drawDisc(theme::Canvas& canvas, int size, int digit) {
    const theme::Look look = theme::lookFor(theme::colors(), theme::Kind::Primary, false, false, true, false);
    canvas.fillRound(RECT{0, 0, size, size}, size / 2, look.fill);
    const wchar_t characters[2] = {digitText(digit), 0};
    canvas.text(characters, 1, RECT{0, 0, size, size}, theme::Font::Display, theme::colors().onAccent,
                theme::Align::Center);
}

// Direct2D 用不了的时候：圆外填成透明色（窗口按色键抠掉），圆面和数字用 GDI 画
void paintDiscPlain(HWND window, HDC dc, Countdown* c) {
    const theme::Look look = theme::lookFor(theme::colors(), theme::Kind::Primary, false, false, true, false);
    const int size = scaledFor(window, kSize);
    RECT client = {};
    GetClientRect(window, &client);
    FillRect(dc, &client, theme::solidBrush(kColorKey));
    // DC 默认的笔是黑色的：不换成空笔，圆面会带一圈黑边
    const HGDIOBJ oldPen = SelectObject(dc, GetStockObject(NULL_PEN));
    const HGDIOBJ oldBrush = SelectObject(dc, theme::solidBrush(look.fill));
    Ellipse(dc, 0, 0, size + 1, size + 1);
    SelectObject(dc, oldBrush);
    wchar_t digit[2] = {digitText(c ? c->digit : 0), 0};
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, theme::colors().onAccent);
    const HGDIOBJ oldFont = SelectObject(dc, util::messageFont(GetDpiForWindow(window), kDigitPixels, true));
    DrawTextW(dc, digit, 1, &client, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    if (oldFont) SelectObject(dc, oldFont);
    SelectObject(dc, oldPen);
}

// 圆的整张图：逐像素 alpha 时先在内存里画好、再一次交给分层窗口（不用 dc）；
// Direct2D 用不了时在 WM_PAINT 给的 DC 上用 GDI 画
void paintDisc(HWND window, HDC dc, Countdown* c) {
    const int size = scaledFor(window, kSize);
    if (size <= 0) return;
    if (theme::available()) {
        theme::paintLayered(window, size, size, GetDpiForWindow(window),
                            [&](theme::Canvas& canvas) { drawDisc(canvas, size, c ? c->digit : 0); });
        return;
    }
    // 没有 DC 可画（刚换过数字）：让系统补一条 WM_PAINT。不能就这么返回——那样数到 2、1 的时候
    // 屏幕上还停在 3（WM_PRINTCLIENT 读的是按需重画的图，单元测试看不出这个来）
    if (!dc) {
        InvalidateRect(window, nullptr, FALSE);
        return;
    }
    paintDiscPlain(window, dc, c);
}

void registerClass() {
    WNDCLASSW existing = {};
    if (GetClassInfoW(GetModuleHandleW(nullptr), kClass, &existing)) return;
    WNDCLASSW cls = {};
    cls.lpfnWndProc = [](HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) -> LRESULT {
        Countdown* c = (Countdown*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
        switch (msg) {
            case WM_NCHITTEST:
                return HTTRANSPARENT;  // 点击穿到下面的窗口：这 3 秒留给目标程序
            case WM_MOUSEACTIVATE:
                return MA_NOACTIVATE;  // 不抢焦点
            case WM_ERASEBKGND:
                return 1;  // 不单独刷底色：整张图在 WM_PAINT 里一次画完，免得先闪一下
            case WM_PAINT: {
                PAINTSTRUCT paint = {};
                HDC dc = BeginPaint(hwnd, &paint);
                paintDisc(hwnd, dc, c);
                EndPaint(hwnd, &paint);
                return 0;
            }
            case WM_PRINTCLIENT: {  // 测试要它把自己画到给定的 DC 上（照 ▶：逐像素时用 theme::paint，
                                    // 不走分层窗口；Direct2D 用不了时是 GDI 的画法）
                const int size = scaledFor(hwnd, kSize);
                if (c && theme::available()) {
                    theme::paint((HDC)wParam, RECT{0, 0, size, size}, GetDpiForWindow(hwnd),
                                 [&](theme::Canvas& canvas) { drawDisc(canvas, size, c->digit); });
                } else {
                    paintDiscPlain(hwnd, (HDC)wParam, c);
                }
                return 0;
            }
            case WM_DPICHANGED:  // 挪到了缩放比例不同的显示器上（刚放到选区正中）：重新定大小和位置，
                                 // 再画一遍——分层窗口变了尺寸，系统不会替它重画
                if (c) {
                    place(c);
                    paintDisc(hwnd, nullptr, c);
                }
                return 0;
            case WM_NCDESTROY:  // owner 被连带销毁：清掉句柄，destroy() 就不会再碰这个窗口
                if (c) c->window = nullptr;
                return 0;
            default:
                return DefWindowProcW(hwnd, msg, wParam, lParam);
        }
    };
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    // 没有背景刷子：圆自己画（颜色要跟着色板走）
    cls.lpszClassName = kClass;
    RegisterClassW(&cls);
}

}  // namespace

Countdown* show(HWND owner, RECT selection, int digit) {
    Countdown* c = util::construct<Countdown>();
    if (!c) return nullptr;
    c->selection = selection;
    c->digit = digit;
    registerClass();
    wchar_t text[2] = {digitText(digit), 0};
    const DWORD extendedStyle =
        WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT;
    // 先在选区正中建一个空窗口：之后才知道它所在显示器的 DPI、该画多大（照 ▶）
    const int centreX = selection.left + (selection.right - selection.left) / 2;
    const int centreY = selection.top + (selection.bottom - selection.top) / 2;
    c->window = CreateWindowExW(extendedStyle, kClass, text, WS_POPUP, centreX, centreY, 0, 0, owner, nullptr,
                                GetModuleHandleW(nullptr), nullptr);
    if (!c->window) {
        util::destroy(c);
        util::logPrint("countdown: the disc window could not be created; recording starts without it");
        return nullptr;
    }
    SetWindowLongPtrW(c->window, GWLP_USERDATA, (LONG_PTR)c);
    if (!theme::available()) SetLayeredWindowAttributes(c->window, kColorKey, 0, LWA_COLORKEY);
    place(c);
    ShowWindow(c->window, SW_SHOWNOACTIVATE);
    SetWindowPos(c->window, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    paintDisc(c->window, nullptr, c);  // 分层窗口刚显示出来的时候系统不发 WM_PAINT：先画一次
    return c;
}

void setDigit(Countdown* c, int digit) {
    if (!c || !c->window) return;
    c->digit = digit;
    wchar_t text[2] = {digitText(digit), 0};
    SetWindowTextW(c->window, text);
    paintDisc(c->window, nullptr, c);  // 分层窗口不走 InvalidateRect：直接画最省事也最确定
}

void destroy(Countdown* c) {
    if (!c) return;
    if (c->window && IsWindow(c->window)) DestroyWindow(c->window);
    util::destroy(c);
}

HWND window(const Countdown* c) {
    return c && c->window && IsWindow(c->window) ? c->window : nullptr;
}

}  // namespace countdown
