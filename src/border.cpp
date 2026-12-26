#include "border.h"

#include "theme.h"
#include "util.h"

namespace border {

struct Border {
    // 前 4 个是上、下、左、右四条细线；后 4 个是左上、右上、右下、左下四个角的角标（没有角标时是空）
    HWND windows[8] = {};
    bool cornersShown = false;   // 选区足够大时角标处于可显示状态
    bool hidden[8] = {};         // 因系统不支持排除抓屏而临时隐藏的窗口
};

namespace {

constexpr wchar_t kBorderClass[] = L"xrec_Border";
constexpr wchar_t kCornerClass[] = L"xrec_BorderCorner";
constexpr int kWidth = 2;    // 细线的宽度（96 DPI 下的像素）
constexpr int kLines = 4;    // 细线的窗口数
constexpr int kCorners = 4;  // 角标的窗口数
// 第 i 个角标是哪一个角：顺序同 util::viewfinderCorners 给出的四个正方形
constexpr theme::Corner kSides[4] = {theme::Corner::TopLeft, theme::Corner::TopRight,
                                     theme::Corner::BottomRight, theme::Corner::BottomLeft};

// 一条细线：整个客户区涂成强调色。颜色每次都问 theme：开着高对比度时跟着色板走
void paintLine(HWND window, HDC dc) {
    RECT client = {};
    GetClientRect(window, &client);
    FillRect(dc, &client, theme::solidBrush(theme::colors().accent));
}

// 一个角标：边长等于臂长的正方形里画一个 L 形，和选区器画取景框是同一个画法。
// dc 非空时画到它上面（WM_PRINTCLIENT，测试用）；为空时画成分层窗口的图直接贴上去，窗口的大小由这张图决定。
// dpi 是这一圈框统一的 DPI（离选区右下角最近的那块显示器）
bool paintCorner(HWND window, HDC dc, UINT dpi) {
    const int index = (int)GetWindowLongPtrW(window, GWLP_USERDATA);  // 第几个角
    const int arm = MulDiv(util::kViewfinderArm, (int)dpi, 96);
    const RECT box = {0, 0, arm, arm};
    const theme::Corner side = kSides[index & 3];
    const COLORREF accent = theme::colors().accent;
    const auto draw = [&](theme::Canvas& canvas) {
        canvas.bracket(box, MulDiv(util::kViewfinderWidth, (int)dpi, 96), MulDiv(util::kViewfinderRadius, (int)dpi, 96),
                        side, accent);
    };
    if (dc) {
        RECT client = {};
        GetClientRect(window, &client);
        return theme::paint(dc, client, dpi, draw);
    }
    return theme::paintLayered(window, arm, arm, dpi, draw);
}

LRESULT CALLBACK borderProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_NCHITTEST:
            return HTTRANSPARENT;  // 点击穿到下面的窗口
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;
        case WM_ERASEBKGND:
            return 1;  // 不单独刷底色：整条线就是 WM_PAINT 里的那一下 FillRect
        case WM_PRINTCLIENT:  // 测试要它把自己画到给定的 DC 上
            paintLine(hwnd, (HDC)wParam);
            return 0;
        case WM_PAINT: {
            PAINTSTRUCT paint = {};
            HDC dc = BeginPaint(hwnd, &paint);
            paintLine(hwnd, dc);
            EndPaint(hwnd, &paint);
            return 0;
        }
        case WM_DPICHANGED:  // 位置和大小由我们自己定，不按系统的建议改
            return 0;
        default:
            return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
}

LRESULT CALLBACK cornerProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_NCHITTEST:
            return HTTRANSPARENT;  // 点击穿到下面的窗口
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;
        case WM_ERASEBKGND:
            return 1;  // 分层窗口的内容是一张带透明度的图，没有底色可刷
        case WM_PRINTCLIENT:  // 测试要它把自己画到给定的 DC 上：按窗口自己现在的 DPI
            paintCorner(hwnd, (HDC)wParam, GetDpiForWindow(hwnd));
            return 0;
        case WM_DPICHANGED:  // 位置、大小、画法用的 DPI 都是 show() 定好的，不按系统的建议改
            return 0;
        default:
            return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
}

void registerClasses() {
    const auto registerOne = [](const wchar_t* className, WNDPROC procedure) {
        WNDCLASSW existing = {};
        if (GetClassInfoW(GetModuleHandleW(nullptr), className, &existing)) return;
        WNDCLASSW cls = {};
        cls.lpfnWndProc = procedure;
        cls.hInstance = GetModuleHandleW(nullptr);
        cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        // 没有背景刷子：细线自己画（颜色要跟着色板走），角标是逐像素透明的分层窗口
        cls.lpszClassName = className;
        RegisterClassW(&cls);
    };
    registerOne(kBorderClass, &borderProc);
    registerOne(kCornerClass, &cornerProc);
}

// 建一个录制框的窗口（先在 at 那个位置，大小是 0）
HWND createFrameWindow(const wchar_t* className, DWORD extendedStyle, const RECT& at) {
    return CreateWindowExW(extendedStyle, className, nullptr, WS_POPUP, at.left, at.top, 0, 0, nullptr,
                           nullptr, GetModuleHandleW(nullptr), nullptr);
}

// 第 index 条边的矩形。细线画在选区外侧：上、下两条比选区两头各长出一个宽度，四个角才接得上
RECT edgeRect(int index, RECT region, int width) {
    switch (index) {
        case 0: return RECT{region.left - width, region.top - width, region.right + width, region.top};
        case 1: return RECT{region.left - width, region.bottom, region.right + width, region.bottom + width};
        case 2: return RECT{region.left - width, region.top, region.left, region.bottom};
        default: return RECT{region.right, region.top, region.right + width, region.bottom};
    }
}

void position(HWND window, int index, RECT region) {
    const RECT rect = edgeRect(index, region, MulDiv(kWidth, (int)GetDpiForWindow(window), 96));
    SetWindowPos(window, HWND_TOPMOST, rect.left, rect.top, rect.right - rect.left,
                 rect.bottom - rect.top, SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

}  // namespace

Border* show(RECT region) {
    Border* border = util::construct<Border>();
    if (!border) return nullptr;
    registerClasses();
    const DWORD extendedStyle =
        WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE;
    for (int i = 0; i < kLines; ++i) {
        // 先在各自的位置上建出空窗口：之后才知道所在显示器的 DPI、线该多宽
        const RECT at = edgeRect(i, region, 0);
        border->windows[i] = createFrameWindow(kBorderClass, extendedStyle, at);
        // 细线有一个建不出来就算失败：
        // 全部销毁，这次连细线也不显示。角标不算数——Direct2D 用不了时本来就不建，只是没有角标
        if (!border->windows[i]) {
            util::logPrint("border: a frame window could not be created; no frame this time");
            destroy(border);
            return nullptr;
        }
    }
    // 角标要 Direct2D 才画得出。尺寸按离选区右下角最近的那块显示器的 DPI 算（和选区器一样）：
    // 四个窗口先建在右下角，知道 DPI 之后再挪到各自的角上
    HWND* corners = border->windows + kLines;
    if (theme::available()) {
        const RECT at = {region.right - 1, region.bottom - 1, region.right, region.bottom};
        for (int i = 0; i < kCorners; ++i) {
            corners[i] = createFrameWindow(kCornerClass, extendedStyle | WS_EX_LAYERED, at);
        }
    }
    // 角标要么四个都有、要么一个都不要：有一个没建出来就把已建的销掉、全部置空，结果是没有角标、只有细线。
    // 以前这里把没建的角标也当成失败，Direct2D 用不了时整段录制连细线都没有，和契约相悖
    for (int i = 0; i < kCorners; ++i) {
        if (corners[i]) continue;
        for (int j = 0; j < kCorners; ++j) {
            if (corners[j]) DestroyWindow(corners[j]);  // createFrameWindow 只会给出有效窗口或空
            corners[j] = nullptr;
        }
        break;
    }
    // 四个角标都建好了才摆位、作画
    if (corners[0] && corners[1] && corners[2] && corners[3]) {
        const UINT dpi = GetDpiForWindow(corners[0]);
        const int arm = MulDiv(util::kViewfinderArm, (int)dpi, 96);
        RECT squares[4] = {};
        // 选区有一条边短于臂长的 3 倍时放不下（返回 0）：角标的窗口留着不显示，只有细线
        if (util::viewfinderCorners(region, arm, MulDiv(util::kViewfinderWidth, (int)dpi, 96), squares)) {
            border->cornersShown = true;
            for (int i = 0; i < kCorners; ++i) {
                SetWindowLongPtrW(corners[i], GWLP_USERDATA, (LONG_PTR)i);
                SetWindowPos(corners[i], HWND_TOPMOST, squares[i].left, squares[i].top, 0, 0,
                             SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
                if (!paintCorner(corners[i], nullptr, dpi)) {
                    util::logPrint("border: a corner bracket could not be painted");
                }
            }
        }
    }
    for (int i = 0; i < kLines; ++i) position(border->windows[i], i, region);
    return border;
}

void setCaptureExcluded(Border* border, bool excluded) {
    if (!border) return;
    if (excluded) {
        bool linesOk = true;
        for (int i = 0; i < kLines; ++i) {
            if (border->windows[i] && !util::setCaptureExcluded(border->windows[i], true)) {
                linesOk = false;
            }
        }
        if (!linesOk) {
            // 任一条细线排除失败：整框先恢复 WDA_NONE 并隐藏，免得入镜
            for (int i = 0; i < kLines + kCorners; ++i) {
                HWND w = border->windows[i];
                if (!w) continue;
                util::setCaptureExcluded(w, false);
                if (IsWindowVisible(w)) {
                    ShowWindow(w, SW_HIDE);
                    border->hidden[i] = true;
                }
            }
            return;
        }
        for (int i = kLines; i < kLines + kCorners; ++i) {
            HWND w = border->windows[i];
            if (!w) continue;
            if (!util::setCaptureExcluded(w, true) && IsWindowVisible(w)) {
                ShowWindow(w, SW_HIDE);
                border->hidden[i] = true;
            }
        }
    } else {
        for (int i = 0; i < kLines + kCorners; ++i) {
            HWND w = border->windows[i];
            if (!w) continue;
            util::setCaptureExcluded(w, false);
            if (border->hidden[i]) {
                border->hidden[i] = false;
                if (i < kLines || border->cornersShown) {
                    ShowWindow(w, SW_SHOWNOACTIVATE);
                }
            }
        }
    }
}

void destroy(Border* border) {
    if (!border) return;
    for (HWND window : border->windows) {
        if (window && IsWindow(window)) DestroyWindow(window);
    }
    util::destroy(border);
}

}  // namespace border
