#include "tray.h"

#include <shellapi.h>
#include <string.h>

#include "util.h"

#pragma comment(lib, "shell32.lib")

namespace tray {

struct Icon {
    NOTIFYICONDATAW data = {};  // hWnd / uID / 回调消息固定不变；hIcon 和 szTip 会被更新
    HICON idle = nullptr;
    HICON recording = nullptr;
    bool added = false;
};

namespace {

constexpr UINT kIconId = 1;

// 设计文档「托盘图标」：括号和程序图标同一个颜色，中心点空闲时是灰的，录制中整个变红
constexpr COLORREF kInk = RGB(43, 48, 56);      // #2B3038 石板黑
constexpr COLORREF kIdleDot = RGB(80, 80, 86);
constexpr COLORREF kRed = RGB(232, 40, 40);     // #E82828

// 取景框加粗版的画面判定（设计文档「图形规格」里的 16×16 网格）。坐标放大到 1/80 像素，
// 一格是 5s（s = size），1.6、3.2、6.4 这些坐标在任何 size 下都是整数。
// 返回 0（透明）、1（括号）或 2（中心点）。
int hitTest(int x, int y, int s) {
    const int center = 40 * s;  // 画布中心 (8, 8)
    const int dx = x - center, dy = y - center;
    const int dotRadius = 16 * s;  // 中心点半径 3.2
    if (dx * dx + dy * dy <= dotRadius * dotRadius) return 2;
    // 四段括号对称：先折到竖直、水平两条中线的左上侧（u、v 是到中线的距离），再按对角线折一次，
    // 横臂和竖臂就成了同一个式子。左上角的括号（线宽 2）是三块的并集：
    //   臂：从 (3.2, 1.6) 到 (6.4, 1.6) 的粗线，末端 (6.4, 1.6) 上再扣一个半径 1 的圆头；
    //   圆角：圆心 (3.2, 3.2)、中心线半径 1.6 的四分之一圆（半径 0.6 到 2.6），只在左上这个象限里。
    const int u = center - (dx < 0 ? -dx : dx);
    const int v = center - (dy < 0 ? -dy : dy);
    int a = u, b = v;
    if (a < b) { a = v; b = u; }  // a 沿着臂，b 垂直于臂
    const int capA = a - 32 * s, capB = b - 8 * s;   // 相对臂末端圆头的圆心 (6.4, 1.6)
    const int arcA = a - 16 * s, arcB = b - 16 * s;  // 相对圆角的圆心 (3.2, 3.2)
    const int arc = arcA * arcA + arcB * arcB;
    return (capA * capA + capB * capB <= 25 * s * s) ||
           (a >= 16 * s && a <= 32 * s && b >= 3 * s && b <= 13 * s) ||
           (u <= 16 * s && v <= 16 * s && arc >= 9 * s * s && arc <= 169 * s * s);
}

}  // namespace

// 画一张托盘图标（透明底，边缘抗锯齿）。size 是像素边长，一般是系统的「小图标」尺寸，
// 已经按 DPI 放大过。每个像素取 4×4 个采样点，全程整数运算。
HICON makeIcon(int size, bool recording) {
    if (size <= 0) return nullptr;
    HDC screenDc = GetDC(nullptr);
    HDC dc = CreateCompatibleDC(screenDc);
    BITMAPINFO info = {};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = size;
    info.bmiHeader.biHeight = -size;  // 负数表示自上而下
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    void* bits = nullptr;
    HBITMAP colorBitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, screenDc);
    // 图标还要一张同样大小的单色掩码。带 alpha 的图标不看它的内容，全 0 即可
    //（系统不保证新建的位图是全 0，所以下面显式清一遍）
    info.bmiHeader.biBitCount = 1;
    void* maskBits = nullptr;
    HBITMAP maskBitmap =
        colorBitmap && bits ? CreateDIBSection(dc, &info, DIB_RGB_COLORS, &maskBits, nullptr, 0) : nullptr;
    if (maskBitmap && maskBits) {  // 单色位图每行按 2 字节对齐
        memset(maskBits, 0, (size_t)((size + 15) / 16) * 2 * size);
    }
    HICON icon = nullptr;
    if (colorBitmap && maskBitmap) {
        HGDIOBJ oldBitmap = SelectObject(dc, colorBitmap);
        memset(bits, 0, (size_t)size * size * 4);
        const COLORREF ink = recording ? kRed : kInk;          // 括号
        const COLORREF dotColor = recording ? kRed : kIdleDot;  // 中心点
        unsigned char* pixels = (unsigned char*)bits;
        for (int y = 0; y < size; ++y) {
            for (int x = 0; x < size; ++x) {
                int bracket = 0, dot = 0;  // 16 个采样点里落在括号、中心点里的各有几个
                for (int j = 0; j < 4; ++j) {
                    for (int i = 0; i < 4; ++i) {
                        const int hit = hitTest(x * 80 + 10 + i * 20, y * 80 + 10 + j * 20, size);
                        bracket += hit == 1;
                        dot += hit == 2;
                    }
                }
                if (!bracket && !dot) continue;  // 透明
                unsigned char* px = pixels + ((size_t)y * size + x) * 4;  // 预乘 BGRA
                // 每个采样点占 1/16：颜色是盖住的采样点的平均，再按盖住的比例乘上透明度
                px[0] = (unsigned char)((bracket * GetBValue(ink) + dot * GetBValue(dotColor) + 8) / 16);
                px[1] = (unsigned char)((bracket * GetGValue(ink) + dot * GetGValue(dotColor) + 8) / 16);
                px[2] = (unsigned char)((bracket * GetRValue(ink) + dot * GetRValue(dotColor) + 8) / 16);
                px[3] = (unsigned char)((bracket + dot) * 255 / 16);
            }
        }
        SelectObject(dc, oldBitmap);
        ICONINFO iconInfo = {};
        iconInfo.fIcon = TRUE;
        iconInfo.hbmColor = colorBitmap;
        iconInfo.hbmMask = maskBitmap;
        icon = CreateIconIndirect(&iconInfo);  // 图标会自己拷贝一份位图
    }
    if (colorBitmap) DeleteObject(colorBitmap);
    if (maskBitmap) DeleteObject(maskBitmap);
    DeleteDC(dc);
    return icon;
}

Icon* create(HWND window, UINT message) {
    Icon* icon = util::construct<Icon>();
    if (!icon) return nullptr;
    const int size = GetSystemMetrics(SM_CXSMICON);
    icon->idle = makeIcon(size, false);       // 空闲
    icon->recording = makeIcon(size, true);   // 录制中
    if (!icon->idle || !icon->recording) {
        destroy(icon);
        return nullptr;
    }
    icon->data.cbSize = sizeof(icon->data);
    icon->data.hWnd = window;
    icon->data.uID = kIconId;
    icon->data.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    icon->data.uCallbackMessage = message;
    icon->data.hIcon = icon->idle;
    lstrcpynW(icon->data.szTip, L"XRec", 128);
    if (!Shell_NotifyIconW(NIM_ADD, &icon->data)) {  // 托盘不可用（例如资源管理器没起来）
        destroy(icon);
        return nullptr;
    }
    icon->added = true;
    return icon;
}

void destroy(Icon* icon) {
    if (!icon) return;
    if (icon->added) Shell_NotifyIconW(NIM_DELETE, &icon->data);
    if (icon->idle) DestroyIcon(icon->idle);
    if (icon->recording) DestroyIcon(icon->recording);
    util::destroy(icon);
}

bool readd(Icon* icon) {
    if (!icon || !icon->added) return false;
    // 资源管理器没重启过时图标还在：直接改就行；重启过就重新加
    if (Shell_NotifyIconW(NIM_MODIFY, &icon->data)) return true;
    return Shell_NotifyIconW(NIM_ADD, &icon->data) != FALSE;
}

void setRecording(Icon* icon, bool recording) {
    if (!icon || !icon->added) return;
    icon->data.hIcon = recording ? icon->recording : icon->idle;
    Shell_NotifyIconW(NIM_MODIFY, &icon->data);
}

void setTooltip(Icon* icon, const wchar_t* text) {
    if (!icon || !icon->added) return;
    lstrcpynW(icon->data.szTip, text ? text : L"", 128);
    Shell_NotifyIconW(NIM_MODIFY, &icon->data);
}

void showBalloon(Icon* icon, const wchar_t* title, const wchar_t* text) {
    if (!icon || !icon->added) return;
    NOTIFYICONDATAW data = icon->data;
    data.uFlags = NIF_INFO;
    lstrcpynW(data.szInfo, text ? text : L"", 256);
    lstrcpynW(data.szInfoTitle, title ? title : L"", 64);
    data.dwInfoFlags = NIIF_INFO;
    Shell_NotifyIconW(NIM_MODIFY, &data);
}

}  // namespace tray
