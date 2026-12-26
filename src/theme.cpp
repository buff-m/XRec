// 「清新风格」的实现：色板、圆角和投影（Direct2D）、文字（GDI）、系统按钮的外壳。
// Direct2D 只在这一个文件里出现，别的模块只包含 theme.h。
#include <windows.h>
#include <d2d1.h>
#include <commctrl.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "theme.h"
#include "util.h"

namespace theme {
namespace {

constexpr wchar_t kStyleProp[] = L"xrec_theme_style";  // 换过外观的按钮窗口上挂着 Style 的属性名
constexpr int kCache = 8;          // 投影图、刷子各缓存几份
constexpr int kShadowReach = 10;   // 投影向外伸出多少（96 DPI 像素）
constexpr int kShadowDrop = 3;     // 投影向下错开多少（96 DPI 像素）
constexpr COLORREF kShadowColor = RGB(0x0A, 0x12, 0x1A);

Palette freshPalette() {
    Palette palette = {};
    palette.window = RGB(0xF7, 0xF8, 0xFA);
    palette.card = RGB(0xFF, 0xFF, 0xFF);
    palette.line = RGB(0xD9, 0xDD, 0xE3);
    palette.floatLine = RGB(0xD4, 0xD9, 0xE0);
    palette.fieldLine = RGB(0xA9, 0xB3, 0xBF);
    palette.track = RGB(0xEC, 0xEF, 0xF3);
    palette.ink = RGB(0x2B, 0x30, 0x38);
    palette.ink2 = RGB(0x66, 0x70, 0x7F);
    palette.ink3 = RGB(0x9A, 0xA3, 0xAF);
    palette.rec = RGB(0xE8, 0x28, 0x28);
    palette.recText = RGB(0xC8, 0x1E, 0x1E);
    palette.accent = RGB(0x12, 0xB3, 0x9B);
    palette.accentDeep = RGB(0x0B, 0x84, 0x74);
    palette.accentSoft = RGB(0xE3, 0xF6, 0xF2);
    palette.accentText = RGB(0x0A, 0x6F, 0x60);
    palette.onAccent = RGB(0xFF, 0xFF, 0xFF);
    palette.hover = RGB(0xF3, 0xF5, 0xF7);
    palette.pressed = RGB(0xE2, 0xE6, 0xEA);
    palette.accentHover = RGB(0x0A, 0x79, 0x6B);
    palette.accentPressed = RGB(0x09, 0x6F, 0x61);
    palette.recHover = RGB(0xD4, 0x20, 0x20);
    palette.recPressed = RGB(0xC8, 0x1E, 0x1E);
    return palette;
}

// 高对比度：全部换成系统颜色，圆角照画。选中的东西用 COLOR_HIGHLIGHT，红色和强调色用 COLOR_HOTLIGHT
Palette systemPalette() {
    Palette palette = {};
    const COLORREF face = GetSysColor(COLOR_BTNFACE);
    const COLORREF text = GetSysColor(COLOR_WINDOWTEXT);
    const COLORREF hot = GetSysColor(COLOR_HOTLIGHT);
    palette.window = GetSysColor(COLOR_WINDOW);
    palette.card = face;
    palette.line = text;
    palette.floatLine = text;
    palette.fieldLine = text;
    palette.track = GetSysColor(COLOR_WINDOW);
    palette.ink = text;
    palette.ink2 = text;
    palette.ink3 = GetSysColor(COLOR_GRAYTEXT);
    palette.rec = hot;
    palette.recText = hot;
    palette.accent = hot;
    palette.accentDeep = GetSysColor(COLOR_HIGHLIGHT);
    palette.accentSoft = face;
    palette.accentText = text;
    palette.onAccent = GetSysColor(COLOR_HIGHLIGHTTEXT);
    palette.hover = GetSysColor(COLOR_WINDOW);
    palette.pressed = GetSysColor(COLOR_WINDOW);
    palette.accentHover = palette.accentDeep;
    palette.accentPressed = palette.accentDeep;
    palette.recHover = hot;
    palette.recPressed = hot;
    return palette;
}

bool highContrastOn() {
    HIGHCONTRASTW state = {};
    state.cbSize = sizeof(state);
    return SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(state), &state, 0) &&
           (state.dwFlags & HCF_HIGHCONTRASTON) != 0;
}

// Font 的字号（96 DPI 像素）和粗细。Display 是倒计时圆上的数字，HeroLabel / Caption 是大按钮上的两行
int fontPixels(Font font) {
    switch (font) {
        case Font::Display: return 36;
        case Font::Large:
        case Font::LargeBold: return 14;
        case Font::HeroLabel: return 13;
        case Font::Caption: return 11;
        default: return 12;
    }
}
bool fontBold(Font font) {
    return font == Font::BodyBold || font == Font::LargeBold || font == Font::Display || font == Font::HeroLabel;
}

// 一张做好的投影图
struct Shadow {
    int width = 0;
    int height = 0;
    int radius = 0;
    UINT dpi = 0;
    ID2D1Bitmap* bitmap = nullptr;
};

struct State {
    bool tried = false;  // 建过了（成功或失败）
    bool ok = false;     // 工厂、渲染目标、画刷都建好了
    bool busy = false;   // 正在一次 paint 里
    ID2D1Factory* factory = nullptr;
    ID2D1DCRenderTarget* target = nullptr;
    ID2D1SolidColorBrush* brush = nullptr;
    ID2D1StrokeStyle* roundStyle = nullptr;  // 圆头、圆角的描边样式（strokePath 用）
    // 公用的内存位图：capacity × capacity 的 32 位 DIB，按需换大的
    HDC dc = nullptr;
    HBITMAP bitmap = nullptr;
    unsigned char* bits = nullptr;
    int capacity = 0;
    HDC measureDc = nullptr;
    // 纯色的刷子（solidBrush），按颜色缓存
    HBRUSH brushes[kCache];
    COLORREF brushColors[kCache];
    int brushCount = 0;
    int brushNext = 0;
    // 投影图：按（宽、高、圆角、DPI）缓存
    Shadow shadows[kCache];
    int shadowCount = 0;
    int shadowNext = 0;  // 缓存满了以后，下一个被顶掉的位置
};

State g;

ID2D1SolidColorBrush* brushFor(COLORREF color, unsigned char alpha) {
    g.brush->SetColor(D2D1::ColorF(GetRValue(color) / 255.0f, GetGValue(color) / 255.0f, GetBValue(color) / 255.0f,
                                    alpha / 255.0f));
    return g.brush;
}

D2D1_RECT_F rectF(const RECT& rect) {
    return D2D1::RectF((FLOAT)rect.left, (FLOAT)rect.top, (FLOAT)rect.right, (FLOAT)rect.bottom);
}

void releaseAll() {
    for (int i = 0; i < g.brushCount; ++i) DeleteObject(g.brushes[i]);
    g.brushCount = 0;
    g.brushNext = 0;
    for (int i = 0; i < kCache; ++i) {
        if (g.shadows[i].bitmap) g.shadows[i].bitmap->Release();
        g.shadows[i] = Shadow();
    }
    g.shadowCount = 0;
    if (g.brush) g.brush->Release();
    if (g.roundStyle) g.roundStyle->Release();
    if (g.target) g.target->Release();
    if (g.factory) g.factory->Release();
    g.brush = nullptr;
    g.roundStyle = nullptr;
    g.target = nullptr;
    g.factory = nullptr;
    if (g.dc) DeleteDC(g.dc);
    if (g.bitmap) DeleteObject(g.bitmap);
    if (g.measureDc) DeleteDC(g.measureDc);
    g.dc = nullptr;
    g.bitmap = nullptr;
    g.bits = nullptr;
    g.capacity = 0;
    g.measureDc = nullptr;
}

// 建工厂、渲染目标、画刷。只建一次；失败记一条日志，之后 paint 都返回 false
bool ensure() {
    if (g.tried) return g.ok;
    g.tried = true;
    HRESULT result = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &g.factory);
    if (SUCCEEDED(result) && g.factory) {
        // DPI 固定成 96：画上去的坐标就是物理像素，不用再换算一遍
        const D2D1_RENDER_TARGET_PROPERTIES properties = D2D1::RenderTargetProperties(
            D2D1_RENDER_TARGET_TYPE_DEFAULT,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
        result = g.factory->CreateDCRenderTarget(&properties, &g.target);
    }
    if (SUCCEEDED(result) && g.target) {
        result = g.target->CreateSolidColorBrush(D2D1::ColorF(0.0f, 0.0f, 0.0f), &g.brush);
    }
    if (SUCCEEDED(result) && g.brush) {
        const D2D1_STROKE_STYLE_PROPERTIES style =
            D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND,
                                        D2D1_LINE_JOIN_ROUND);
        result = g.factory->CreateStrokeStyle(style, nullptr, 0, &g.roundStyle);
    }
    if (SUCCEEDED(result) && g.roundStyle) {
        g.ok = true;
        return true;
    }
    char line[128];
    snprintf(line, sizeof(line), "theme: Direct2D unavailable (0x%08lX), falling back to GDI", (unsigned long)result);
    util::logPrint(line);
    releaseAll();
    return false;
}

// 公用的内存位图够不够大；不够就换一张（正方形，按 256 的倍数往上加，免得每来一个大一点的区域就重建）
bool ensureScratch(int width, int height) {
    if (g.capacity >= width && g.capacity >= height) return true;
    const int capacity = ((width > height ? width : height) + 255) / 256 * 256;
    BITMAPINFO info = {};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = capacity;
    info.bmiHeader.biHeight = -capacity;  // 负数：自上而下
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HDC dc = CreateCompatibleDC(nullptr);
    HBITMAP bitmap = dc ? CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0) : nullptr;
    if (!bitmap || !bits) {
        if (bitmap) DeleteObject(bitmap);
        if (dc) DeleteDC(dc);
        return false;
    }
    DeleteObject(SelectObject(dc, bitmap));
    // 先让渲染目标松开旧的那张，再销毁它
    if (g.target && g.dc) {
        RECT one = {0, 0, 1, 1};
        g.target->BindDC(dc, &one);
    }
    if (g.dc) DeleteDC(g.dc);
    if (g.bitmap) DeleteObject(g.bitmap);
    g.dc = dc;
    g.bitmap = bitmap;
    g.bits = (unsigned char*)bits;
    g.capacity = capacity;
    return true;
}

// 一张卡片的投影形状：那张向下错开的卡片的中心和半个宽高（96 DPI 像素，相对原卡片左上角），减去圆角。
// shadowFor（Direct2D 用的投影图）和 paintShadowRing（贴图四周的那一圈）共用它，投影的样子只有一个地方定
struct ShadowShape {
    float cx = 0.0f;
    float cy = 0.0f;
    float hx = 0.0f;
    float hy = 0.0f;
    float corner = 0.0f;

    // 像素中心（px、py：相对卡片左上角的位置，96 DPI 像素）处的投影不透明度（0..255）
    int alphaAt(float px, float py) const {
        const float ax = px - cx;
        const float ay = py - cy;
        const float dx = (ax < 0.0f ? -ax : ax) - hx;
        const float dy = (ay < 0.0f ? -ay : ay) - hy;
        const float ox = dx > 0.0f ? dx : 0.0f;
        const float oy = dy > 0.0f ? dy : 0.0f;
        float distance = sqrtf(ox * ox + oy * oy) - corner;
        if (dx < 0.0f && dy < 0.0f) distance = (dx > dy ? dx : dy) - corner;
        return util::shadowAlpha((int)(distance * 16.0f));
    }
};

ShadowShape shadowShapeOf(int width, int height, int radius, UINT dpi) {
    // 卡片的圆角半径不能超过短边的一半
    const int shortest = width < height ? width : height;
    if (radius * 2 > shortest) radius = shortest / 2;
    const float unit = 96.0f / (FLOAT)dpi;  // 像素 → 96 DPI 像素
    ShadowShape shape;
    shape.cx = width * 0.5f * unit;
    shape.cy = (height * 0.5f + (FLOAT)kShadowDrop) * unit;
    shape.hx = width * 0.5f * unit - (FLOAT)radius * unit;
    shape.hy = height * 0.5f * unit - (FLOAT)radius * unit;
    shape.corner = (FLOAT)radius * unit;
    return shape;
}

// 投影的一个像素：预乘的颜色加不透明度。kShadowColor 是 COLORREF（0x00bbggrr）：低字节是红、高字节是蓝。
// shadowFor 原来把这两者写反了（投影一直渲染成 #1A120A，「清新风格」设计文档定的是 #0A121A），这里一并订正。
// 不走 GetRValue 这些宏：它们对常量做 (WORD) 强制转换，编译器会提醒截断
void putShadowPixel(unsigned char* pixel, int alpha) {
    const int red = (int)(kShadowColor & 0xff);
    const int green = (int)((kShadowColor >> 8) & 0xff);
    const int blue = (int)((kShadowColor >> 16) & 0xff);
    pixel[0] = (unsigned char)(blue * alpha / 255);
    pixel[1] = (unsigned char)(green * alpha / 255);
    pixel[2] = (unsigned char)(red * alpha / 255);
    pixel[3] = (unsigned char)alpha;
}

// 一张卡片专用的投影图：盖住卡片和它四周 reach 像素。投影是卡片向下错开 drop 像素的那张投出来的，
// 每个像素的不透明度按它离那张卡片的距离算（util::shadowAlpha）。投影是渐渐变淡的，所以不用多重采样。
// 同样尺寸的卡片反复出现（提示条、控制块），做好的留着用
ID2D1Bitmap* shadowFor(int width, int height, int radius, UINT dpi) {
    for (int i = 0; i < g.shadowCount; ++i) {
        const Shadow& cached = g.shadows[i];
        if (cached.width == width && cached.height == height && cached.radius == radius && cached.dpi == dpi) {
            return cached.bitmap;
        }
    }
    const int reach = scale(dpi, kShadowReach);
    const int columns = width + reach * 2;
    const int rows = height + reach * 2;
    static unsigned char smallPixels[512 * 128 * 4];  // 提示条、控制块直接用它，零堆分配
    unsigned char* heapPixels = nullptr;
    unsigned char* pixels = smallPixels;
    if (columns > 512 || rows > 128) {
        if (columns > 2048 || rows > 512) return nullptr;
        heapPixels = static_cast<unsigned char*>(util::detail::allocObject((size_t)columns * rows * 4));
        if (!heapPixels) return nullptr;
        pixels = heapPixels;
    }
    const ShadowShape shape = shadowShapeOf(width, height, radius, dpi);
    const float unit = 96.0f / (FLOAT)dpi;  // 像素 → 96 DPI 像素
    for (int y = 0; y < rows; ++y) {
        for (int x = 0; x < columns; ++x) {
            // 这个像素的中心相对卡片左上角的位置（96 DPI 像素）
            const float px = (x + 0.5f) * unit - reach * unit;
            const float py = (y + 0.5f) * unit - reach * unit;
            putShadowPixel(pixels + ((size_t)y * columns + x) * 4, shape.alphaAt(px, py));
        }
    }
    ID2D1Bitmap* bitmap = nullptr;
    const D2D1_BITMAP_PROPERTIES properties =
        D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    const HRESULT created = g.target->CreateBitmap(D2D1::SizeU((UINT32)columns, (UINT32)rows), pixels,
                                                   (UINT32)(columns * 4), properties, &bitmap);
    if (heapPixels) util::detail::freeObject(heapPixels);
    if (FAILED(created) || !bitmap) {
        return nullptr;
    }
    int slot = g.shadowCount;
    if (slot < kCache) {
        ++g.shadowCount;
    } else {
        slot = g.shadowNext;
        g.shadowNext = (g.shadowNext + 1) % kCache;
        g.shadows[slot].bitmap->Release();
    }
    g.shadows[slot] = {width, height, radius, dpi, bitmap};
    return bitmap;
}

// 一段折线。closed 为真时首尾相连、可以填满；否则留给自己描
ID2D1PathGeometry* polyline(const D2D1_POINT_2F* points, UINT count, bool closed) {
    ID2D1PathGeometry* geometry = nullptr;
    if (FAILED(g.factory->CreatePathGeometry(&geometry)) || !geometry) return nullptr;
    ID2D1GeometrySink* sink = nullptr;
    if (FAILED(geometry->Open(&sink)) || !sink) {
        geometry->Release();
        return nullptr;
    }
    sink->BeginFigure(points[0], closed ? D2D1_FIGURE_BEGIN_FILLED : D2D1_FIGURE_BEGIN_HOLLOW);
    sink->AddLines(points + 1, count - 1);
    sink->EndFigure(closed ? D2D1_FIGURE_END_CLOSED : D2D1_FIGURE_END_OPEN);
    const HRESULT result = sink->Close();
    sink->Release();
    if (FAILED(result)) {
        geometry->Release();
        return nullptr;
    }
    return geometry;
}

// ---- 系统按钮的外壳 ----

struct Style {
    Kind kind = Kind::Secondary;
    ButtonPainter painter = nullptr;
    void* context = nullptr;
    bool hover = false;  // 追踪到鼠标进来了（画的时候再核对一次鼠标确实还在上面）
};

Style* styleOf(HWND button) { return (Style*)GetPropW(button, kStyleProp); }

ButtonState buttonState(HWND window, const Style* style) {
    ButtonState state = {};
    state.pressed = (SendMessageW(window, BM_GETSTATE, 0, 0) & BST_PUSHED) != 0;
    state.enabled = IsWindowEnabled(window) != FALSE;
    state.focused = GetFocus() == window;
    state.selected = (SendMessageW(window, BM_GETCHECK, 0, 0) & BST_CHECKED) != 0;
    POINT cursor = {};
    RECT rect = {};
    state.hover = style->hover && GetCursorPos(&cursor) && GetWindowRect(window, &rect) && PtInRect(&rect, cursor);
    return state;
}

// 把按钮画到 dc 上（客户区的左上角在 dc 的 (0, 0)）。返回 false：这块画不了
bool drawButton(HWND window, Style* style, HDC dc) {
    RECT client = {};
    GetClientRect(window, &client);
    const ButtonState state = buttonState(window, style);
    const UINT dpi = GetDpiForWindow(window);
    wchar_t text[128];
    const int length = GetWindowTextW(window, text, 128);
    const Kind kind = style->kind;
    const ButtonPainter painter = style->painter;
    void* context = style->context;
    if (painter) {
        return paint(dc, client, dpi, [&](Canvas& canvas) { painter(canvas, client, state, context); });
    }
    return paint(dc, client, dpi, [&](Canvas& canvas) {
        // 这一块是从窗口上现有的像素画起的（见 beginPaint）。幽灵按钮和没选中的选项空闲时自己没有底：
        // 不先把底铺回去，上一次画的（悬停色、别的选项的白卡片和焦点圈）就一直留着
        if (kind == Kind::Segment || kind == Kind::Ghost) {
            canvas.fillRound(client, buttonRadius(client.bottom - client.top, dpi),
                             kind == Kind::Segment ? colors().track : colors().window);
        }
        drawStandardButton(canvas, client, kind, text, length, state, dpi);
    });
}

void paintButton(HWND window, Style* style) {
    PAINTSTRUCT ps = {};
    HDC dc = BeginPaint(window, &ps);
    if (!drawButton(window, style, dc)) {
        // 这块画不了（DC 是图元文件之类）：让系统按它自己的样子画一遍
        DefSubclassProc(window, WM_PRINTCLIENT, (WPARAM)dc, PRF_CLIENT);
    }
    EndPaint(window, &ps);
}

// WM_ENABLE 之后让屏幕归位。系统按钮自己的过程在 WM_ENABLE 里当场把禁用 / 恢复的样子画上屏幕
// （EnableWindow 里同步发来的，画的是整个矩形）：复选框把整个客户区铺满盖得住，别的按钮是圆角的，
// 主题重画只画圆角内——圆角外面那几个像素是父窗口的，按钮自己画不到，所以先让父窗口把按钮这一块
// 重画回去。RDW_ALLCHILDREN 显式要求系统把与失效区相交的子窗口（按钮）一起同步重画，不靠缺省行为；
// 返回 0 就当「父窗口那一步没做成」，走补画按钮的那条路。父窗口重画成了、按钮已经没有欠着的更新区
// （系统把它补画过了）时不再画第二遍——淡色的底（次要、主要按钮）多画一遍会叠得更纯，和首画的样子
// 对不上（探针量到 Secondary 32、Primary 48 个像素的差异）；父窗口没做成，或者按钮还有没清空的更新区
// （被父重画盖住、系统没把它补画回来）时才补画一遍
void repaintAfterEnable(HWND window) {
    HWND parent = GetParent(window);
    RECT rect = {};
    bool parentOk = false;
    if (parent && GetWindowRect(window, &rect)) {
        MapWindowPoints(nullptr, parent, (LPPOINT)&rect, 2);
        parentOk = RedrawWindow(parent, &rect, nullptr,
                                RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW) != 0;
    }
    RECT pending = {};
    if (!parentOk || GetUpdateRect(window, &pending, FALSE)) {
        // 父窗口那一步没做成（按钮都是子窗口，几乎到不了这里）：至少让主题归位，圆角外留着几个
        // 系统的像素也比整块系统样子强
        RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
    }
}

LRESULT CALLBACK shellProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam, UINT_PTR, DWORD_PTR) {
    Style* style = styleOf(window);
    switch (message) {
        case WM_ENABLE:
            // 系统按钮自己的过程收到 WM_ENABLE 会当场把禁用 / 恢复的样子直接画上屏幕：WM_ENABLE 是
            // EnableWindow 里同步发过来的，探针量到屏幕在它里面就变了，之后连泵消息我们的 WM_PAINT
            // 一条都不来——它画完顺手把更新区清掉了。先让它画完（WS_DISABLED 那些状态要它记），
            // 再让屏幕归位（repaintAfterEnable）；不重画的话灰色一直留在屏幕上
            DefSubclassProc(window, message, wParam, lParam);
            if (style && IsWindowVisible(window)) {
                repaintAfterEnable(window);
            }
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_MOUSELEAVE:
        case WM_MOUSEMOVE: {
            // 进来的时候登记「离开时通知我」。移动消息来得非常频繁：状态没变就什么都不做
            const bool inside = message == WM_MOUSEMOVE;
            if (style && style->hover != inside) {
                style->hover = inside;
                if (inside) {
                    TRACKMOUSEEVENT track = {};
                    track.cbSize = sizeof(track);
                    track.dwFlags = TME_LEAVE;
                    track.hwndTrack = window;
                    TrackMouseEvent(&track);
                }
                InvalidateRect(window, nullptr, FALSE);
            }
            break;
        }
        case WM_SETFOCUS:
        case WM_KILLFOCUS:
            if (style) InvalidateRect(window, nullptr, FALSE);
            break;
        case WM_PAINT:
            if (style) {
                paintButton(window, style);
                return 0;
            }
            break;
        case WM_PRINTCLIENT:
            // 父窗口（或测试）要按钮把自己画到它给的 DC 上
            if (style && drawButton(window, style, (HDC)wParam)) return 0;
            break;
        case WM_NCDESTROY:
            RemoveWindowSubclass(window, &shellProc, 1);
            RemovePropW(window, kStyleProp);
            util::destroy(style);
            break;
        default:
            break;
    }
    return DefSubclassProc(window, message, wParam, lParam);
}

}  // namespace

void paintShadowRing(unsigned char* bits, int stride, int width, int height, const RECT& card, UINT dpi) {
    if (!dpi) dpi = 96;  // 调用方给的 DPI 不该是 0，防的是换算时除出无穷大、再变成 NaN
    if (!bits || stride < width * 4 || width <= 0 || height <= 0) return;
    // 卡片伸出位图的那部分不算
    const RECT inside = {card.left > 0 ? card.left : 0, card.top > 0 ? card.top : 0,
                         card.right < width ? card.right : width, card.bottom < height ? card.bottom : height};
    const ShadowShape shape = shadowShapeOf(card.right - card.left, card.bottom - card.top, 0, dpi);
    const float unit = 96.0f / (FLOAT)dpi;  // 像素 → 96 DPI 像素
    auto paintPixel = [&](int x, int y) {
        // 这个像素的中心相对卡片左上角的位置（96 DPI 像素）
        const int alpha = shape.alphaAt((x - card.left + 0.5f) * unit, (y - card.top + 0.5f) * unit);
        putShadowPixel(bits + (size_t)y * stride + (size_t)x * 4, alpha);
    };
    for (int y = 0; y < height; ++y) {
        if (y >= inside.top && y < inside.bottom) {
            // 在卡片的高度范围里：只画卡片左右两边的
            for (int x = 0; x < inside.left; ++x) paintPixel(x, y);
            for (int x = inside.right; x < width; ++x) paintPixel(x, y);
        } else {
            for (int x = 0; x < width; ++x) paintPixel(x, y);
        }
    }
}

void shadowMargins(UINT dpi, int* side, int* bottom) {
    if (side) *side = scale(dpi, kShadowReach);
    if (bottom) *bottom = scale(dpi, kShadowReach + kShadowDrop);
}

// ---- 色板 ----

bool highContrast() { return highContrastOn(); }

Palette paletteFor(bool highContrast) { return highContrast ? systemPalette() : freshPalette(); }

const Palette& colors() {
    static Palette current;
    current = paletteFor(highContrastOn());
    return current;
}

int scale(UINT dpi, int value) { return MulDiv(value, (int)dpi, 96); }

HBRUSH solidBrush(COLORREF color) {
    for (int i = 0; i < g.brushCount; ++i) {
        if (g.brushColors[i] == color) return g.brushes[i];
    }
    HBRUSH brush = CreateSolidBrush(color);
    if (!brush) return nullptr;
    int slot = g.brushCount;
    if (slot < kCache) {
        ++g.brushCount;
    } else {  // 满了：换掉最早做的那把（比如切过高对比度之后，旧颜色的刷子用不上了）
        slot = g.brushNext;
        g.brushNext = (g.brushNext + 1) % kCache;
        DeleteObject(g.brushes[slot]);
    }
    g.brushes[slot] = brush;
    g.brushColors[slot] = color;
    return brush;
}

bool available() { return ensure(); }

bool startup() { return ensure(); }

void shutdown() {
    releaseAll();
    g.tried = false;
    g.ok = false;
    g.busy = false;
}

// ---- 文字 ----

Extent measure(const wchar_t* text, int length, Font font, UINT dpi) {
    if (length < 0) length = text ? lstrlenW(text) : 0;
    if (!g.measureDc) g.measureDc = CreateCompatibleDC(nullptr);
    HFONT handle = util::messageFont(dpi, fontPixels(font), fontBold(font));
    if (!g.measureDc || !handle) return {0, 0};
    HGDIOBJ old = SelectObject(g.measureDc, handle);
    TEXTMETRICW metric = {};
    GetTextMetricsW(g.measureDc, &metric);
    SIZE size = {};
    if (text && length > 0) GetTextExtentPoint32W(g.measureDc, text, length, &size);
    SelectObject(g.measureDc, old);
    return {size.cx, metric.tmHeight};
}

// ---- 按钮 ----

// 两种颜色对半混（amount 是 b 占的份数，256 份制：0 就是 a，256 就是 b）
COLORREF mixed(COLORREF a, COLORREF b, int amount) {
    const auto channel = [&](int shift) {
        const int x = (int)((a >> shift) & 0xff);
        const int y = (int)((b >> shift) & 0xff);
        return (x * (256 - amount) + y * amount) >> 8;
    };
    return (COLORREF)(channel(16) << 16 | channel(8) << 8 | channel(0));
}

Look lookFor(const Palette& palette, Kind kind, bool hover, bool pressed, bool enabled, bool selected) {
    Look look = {};
    switch (kind) {
        case Kind::Primary:
            if (!enabled) {
                look.fill = palette.accentSoft;
                look.text = palette.accentText;
            } else {
                look.fill = pressed ? palette.accentPressed : hover ? palette.accentHover : palette.accentDeep;
                look.text = palette.onAccent;
            }
            look.hasFill = true;
            break;
        case Kind::Secondary:
            look.fill = pressed ? palette.track : hover ? palette.hover : palette.card;
            look.border = palette.line;
            look.text = enabled ? palette.ink : palette.ink3;
            look.hasFill = true;
            look.hasBorder = true;
            break;
        case Kind::Ghost:
            look.fill = pressed ? palette.pressed : palette.hover;
            look.hasFill = hover || pressed;
            look.text = enabled ? palette.ink2 : palette.ink3;
            break;
        case Kind::Danger:
            if (!enabled) {
                look.fill = palette.track;
                look.text = palette.ink3;
            } else {
                look.fill = pressed ? palette.recPressed : hover ? palette.recHover : palette.rec;
                look.text = palette.onAccent;
            }
            look.hasFill = true;
            break;
        case Kind::Done:
            look.fill = palette.accentSoft;
            look.text = palette.accentText;
            look.hasFill = true;
            break;
        case Kind::Segment:
            if (selected) {
                look.fill = pressed ? palette.track : palette.card;
                look.border = palette.line;
                look.text = palette.ink;
                look.hasFill = true;
                look.hasBorder = true;
            } else {
                look.fill = pressed ? palette.pressed : palette.hover;
                look.hasFill = hover || pressed;
                look.text = enabled ? palette.ink2 : palette.ink3;
            }
            break;
        case Kind::Checkbox:
            look.fill = selected ? palette.accentDeep : palette.card;
            look.border = palette.fieldLine;
            look.text = enabled ? palette.ink : palette.ink3;
            look.hasFill = true;
            look.hasBorder = true;
            break;
        case Kind::Outline:  // 描边的大按钮：白底、强调色的细边、深绿的字；悬停淡薄荷底，按下底再深一档、边也深一档
            if (!enabled) {
                look.fill = palette.window;
                look.border = palette.line;
                look.text = palette.ink3;
            } else {
                look.fill = pressed ? mixed(palette.accentSoft, palette.line, 128)
                                  : hover ? palette.accentSoft : palette.card;
                look.border = pressed ? palette.accentDeep : palette.accent;
                look.text = pressed ? palette.accentText : palette.accentDeep;
            }
            look.hasFill = true;
            look.hasBorder = true;
            break;
    }
    return look;
}

int buttonRadius(int height, UINT dpi) {
    const int at96 = MulDiv(height, 96, (int)dpi);
    return scale(dpi, at96 >= 40 ? 10 : at96 >= 28 ? 8 : 7);
}

void drawStandardButton(Canvas& canvas, const RECT& client, Kind kind, const wchar_t* text, int length,
                        const ButtonState& state, UINT dpi) {
    const Palette& palette = colors();
    const Look look = lookFor(palette, kind, state.hover, state.pressed, state.enabled, state.selected);
    const int height = client.bottom - client.top;
    const int unit = scale(dpi, 1);  // 1 像素的线在 168 DPI 下是 2 像素
    if (kind == Kind::Checkbox) {
        // 这一块是从窗口上现有的像素画起的（见 drawButton）。字每次重画（跟着「录制鼠标指针」变灰、恢复、
        // 勾变了、焦点环来了）都直接压在上一次的字上。不先铺底，连续重画就会让
        // 「高亮圈」「指针放大」的文字出现重影。系统在 EnableWindow 里绘制的起点也和这里不一样。
        // 复选框底下永远是窗口的底色：主窗口 paintClient 先铺它，WM_CTLCOLORSTATIC 给控件的刷子也是它
        //（套主题的复选框只有 app.cpp 的 addControl 一处会造），高对比度下两边用的还是同一个色板
        canvas.fillRect(client, palette.window);
        const int box = scale(dpi, 16);
        const int top = (height - box) / 2;
        const RECT square = {0, top, box, top + box};
        canvas.fillRound(square, scale(dpi, 4), look.fill);
        if (state.selected) {
            canvas.tick(square);
        } else {
            canvas.strokeRound(square, scale(dpi, 4), unit, look.border);
        }
        canvas.text(text, length, RECT{box + scale(dpi, 7), 0, client.right, height}, Font::Body, look.text);
        if (state.focused) {
            // 焦点画在方框外面一圈，不压着字
            canvas.strokeRound(RECT{square.left - unit, square.top - unit, square.right + unit, square.bottom + unit},
                               scale(dpi, 5), unit, palette.ink);
        }
        return;
    }
    canvas.face(client, look, buttonRadius(height, dpi));
    canvas.text(text, length, client, Font::Body, look.text, Align::Center);
    if (state.focused) drawFocusRing(canvas, client);
}

void drawFocusRing(Canvas& canvas, const RECT& client) {
    const UINT dpi = canvas.dpi();
    const int unit = scale(dpi, 1);
    const RECT inner = {client.left + unit, client.top + unit, client.right - unit, client.bottom - unit};
    canvas.strokeRound(inner, buttonRadius(client.bottom - client.top, dpi) - unit, unit, colors().ink);
}

bool styleButton(HWND button, Kind kind, ButtonPainter painter, void* context) {
    if (!ensure()) return false;
    Style* style = util::construct<Style>();
    if (!style) return false;
    style->kind = kind;
    style->painter = painter;
    style->context = context;
    SetPropW(button, kStyleProp, (HANDLE)style);
    if (!SetWindowSubclass(button, &shellProc, 1, 0)) {
        RemovePropW(button, kStyleProp);
        util::destroy(style);
        return false;
    }
    InvalidateRect(button, nullptr, TRUE);
    return true;
}

void setButtonKind(HWND button, Kind kind) {
    Style* style = styleOf(button);
    if (!style) return;
    style->kind = kind;
    InvalidateRect(button, nullptr, FALSE);
}

// 样式的低四位各类窗口各有各的含义（BS_* 只对 BUTTON 有意义）：下拉框的 CBS_DROPDOWNLIST 和 BS_AUTOCHECKBOX
// 同为 3。只比较样式位会把「语言」下拉框画成带方框的复选框。
// 因此要同时检查窗口类和样式。
bool isAutoCheckbox(const wchar_t* className, DWORD style) {
    return className && !wcscmp(className, L"BUTTON") && (style & BS_TYPEMASK) == BS_AUTOCHECKBOX;
}

// ---- 一次绘制 ----

namespace detail {

bool beginPaint(HDC target, const RECT& rect, UINT dpi, Base base, Canvas& canvas) {
    const int width = rect.right - rect.left;
    const int height = rect.bottom - rect.top;
    if (width <= 0 || height <= 0) return false;
    if (!ensure() || g.busy) return false;
    if (target) {
        // 图元文件之类的 DC 不碰：先看类型，不指望 Direct2D 报错。这时什么都没写
        const DWORD type = GetObjectType(target);
        if (type != OBJ_DC && type != OBJ_MEMDC) return false;
    }
    if (!ensureScratch(width, height)) return false;
    g.busy = true;
    if (base == Base::Transparent) {
        // 分层窗口：从全透明开始
        for (int y = 0; y < height; ++y) {
            memset(g.bits + (size_t)y * g.capacity * 4, 0, (size_t)width * 4);
        }
    } else {
        if (!BitBlt(g.dc, 0, 0, width, height, target, rect.left, rect.top, SRCCOPY)) {
            g.busy = false;
            return false;
        }
        if (base == Base::Opaque) {
            // GDI 拷过来的像素不带 alpha（还是 0）：当成预乘数据交给 Direct2D 会出错，统一置成不透明
            for (int y = 0; y < height; ++y) {
                unsigned char* row = g.bits + (size_t)y * g.capacity * 4;
                for (int x = 0; x < width; ++x) row[x * 4 + 3] = 255;
            }
        }
    }
    RECT local = {0, 0, width, height};
    if (FAILED(g.target->BindDC(g.dc, &local))) {
        g.busy = false;
        return false;
    }
    canvas.target_ = g.target;
    canvas.dc_ = g.dc;
    canvas.width_ = width;
    canvas.height_ = height;
    canvas.dpi_ = dpi;
    canvas.active_ = true;
    canvas.fixAlpha_ = base != Base::Opaque;
    canvas.ok_ = true;
    canvas.opCount_ = 0;
    canvas.textUsed_ = 0;
    canvas.clipDepth_ = 0;
    canvas.origin_ = POINT{0, 0};
    canvas.beginDrawing();
    return true;
}

bool endPaint(HDC target, const RECT& rect, Canvas& canvas) {
    canvas.finish();  // 调用方没调 finish() 的（paintOver）在这里收尾
    g.busy = false;
    if (!canvas.ok_) return false;  // Direct2D 中途出错：目标原样没动
    return BitBlt(target, rect.left, rect.top, canvas.width_, canvas.height_, g.dc, 0, 0, SRCCOPY) != 0;
}

bool endLayered(HWND window, int width, int height, Canvas& canvas, const POINT* at) {
    canvas.finish();
    g.busy = false;
    if (!canvas.ok_) return false;
    SIZE size = {width, height};
    POINT destination = {0, 0};
    POINT* pptDst = nullptr;
    if (at) {
        destination = *at;
        pptDst = &destination;
    }
    POINT origin = {0, 0};
    BLENDFUNCTION blend = {};
    blend.BlendOp = AC_SRC_OVER;
    blend.SourceConstantAlpha = 255;
    blend.AlphaFormat = AC_SRC_ALPHA;
    return UpdateLayeredWindow(window, nullptr, pptDst, &size, g.dc, &origin, 0, &blend, ULW_ALPHA) != 0;
}

bool beginDib(HDC dc, const RECT& rect, UINT dpi, Canvas& canvas) {
    const int width = rect.right - rect.left;
    const int height = rect.bottom - rect.top;
    if (!dc || width <= 0 || height <= 0) return false;
    if (!ensure() || g.busy) return false;
    // 只要内存 DC 上选着的 32 位 DIB 段：别的位图 Direct2D 写进去的结果没有保证。
    // 别拿高度的正负去判断「自上而下」：GetObjectW 对 DIB 段给的高度永远是正的，分不出来（干跑时出过：
    // 这一句让 paintDib 永远返回假，三个用例静默跳过）。自下而上的 32 位 DIB 段 Direct2D 自己认
    if (GetObjectType(dc) != OBJ_MEMDC) return false;
    HGDIOBJ object = GetCurrentObject(dc, OBJ_BITMAP);
    DIBSECTION dib = {};
    if (!object || GetObjectW(object, sizeof(dib), &dib) != sizeof(dib) || dib.dsBm.bmBitsPixel != 32 ||
        !dib.dsBm.bmBits) {
        return false;
    }
    GdiFlush();  // GDI 攒着的画完，Direct2D 才看得到
    RECT area = rect;
    // 渲染目标只绑这一块：坐标以这一块的左上角为原点（设计文档 3.3 的探针里要平移 −dirty 才能用画布坐标，
    // 就是这个意思），所以 canvas 的坐标约定和 beginPaint 一样
    if (FAILED(g.target->BindDC(dc, &area))) return false;
    g.busy = true;
    canvas.target_ = g.target;
    canvas.dc_ = dc;
    canvas.width_ = width;
    canvas.height_ = height;
    canvas.dpi_ = dpi;
    canvas.active_ = true;
    canvas.fixAlpha_ = false;  // 上面不能画字；设成 false，万一被调用也不去摸公用位图的 g.bits
    canvas.ok_ = true;
    canvas.opCount_ = 0;
    canvas.textUsed_ = 0;
    canvas.clipDepth_ = 0;
    canvas.origin_ = POINT{0, 0};
    canvas.beginDrawing();
    return true;
}

bool endDib(Canvas& canvas) {
    canvas.finish();
    g.busy = false;
    return canvas.ok_;
}

}  // namespace detail

// ---- Canvas ----

void Canvas::setOrigin(int x, int y) {
    origin_.x = x;
    origin_.y = y;
    // 形状靠渲染目标的变换换算原点。调用方是在绘制回调里才设原点的，那时 Direct2D 这一段已经开始画了：
    // 变换要跟着改，不然之后画的形状都不扣原点（只重画某一块时全画到那块外面去了）
    if (drawing_) target_->SetTransform(D2D1::Matrix3x2F::Translation(-(FLOAT)x, -(FLOAT)y));
}

void Canvas::fillRect(const RECT& rect, COLORREF color, unsigned char alpha) {
    if (!active_) return;
    target_->FillRectangle(rectF(rect), brushFor(color, alpha));
}

void Canvas::fillRound(const RECT& rect, int radius, COLORREF color, unsigned char alpha) {
    if (!active_ || rect.right <= rect.left || rect.bottom <= rect.top) return;
    // 半径不能超过短边的一半
    const int shortest =
        rect.right - rect.left < rect.bottom - rect.top ? rect.right - rect.left : rect.bottom - rect.top;
    if (radius * 2 > shortest) radius = shortest / 2;
    if (radius <= 0) {
        fillRect(rect, color, alpha);
        return;
    }
    target_->FillRoundedRectangle(D2D1::RoundedRect(rectF(rect), (FLOAT)radius, (FLOAT)radius),
                                  brushFor(color, alpha));
}

void Canvas::strokeRect(const RECT& rect, int width, COLORREF color, unsigned char alpha) {
    if (!active_ || width <= 0) return;
    // 描在里侧：上、下、左、右四条
    fillRect(RECT{rect.left, rect.top, rect.right, rect.top + width}, color, alpha);
    fillRect(RECT{rect.left, rect.bottom - width, rect.right, rect.bottom}, color, alpha);
    fillRect(RECT{rect.left, rect.top + width, rect.left + width, rect.bottom - width}, color, alpha);
    fillRect(RECT{rect.right - width, rect.top + width, rect.right, rect.bottom - width}, color, alpha);
}

void Canvas::strokeRound(const RECT& rect, int radius, int width, COLORREF color, unsigned char alpha) {
    if (!active_ || width <= 0 || rect.right <= rect.left || rect.bottom <= rect.top) return;
    // Direct2D 的描边骑在轮廓上：把矩形向里收半个线宽，描边正好落在 rect 的里侧
    const float inset = width * 0.5f;
    const D2D1_RECT_F inner =
        D2D1::RectF(rect.left + inset, rect.top + inset, rect.right - inset, rect.bottom - inset);
    const float r = radius > inset ? (FLOAT)radius - inset : 0.0f;
    target_->DrawRoundedRectangle(D2D1::RoundedRect(inner, r, r), brushFor(color, alpha), (FLOAT)width);
}

void Canvas::fillEllipse(const RECT& bounds, COLORREF color) {
    if (!active_) return;
    const D2D1_ELLIPSE ellipse =
        D2D1::Ellipse(D2D1::Point2F((bounds.left + bounds.right) * 0.5f, (bounds.top + bounds.bottom) * 0.5f),
                      (bounds.right - bounds.left) * 0.5f, (bounds.bottom - bounds.top) * 0.5f);
    target_->FillEllipse(ellipse, brushFor(color, 255));
}

void Canvas::fillTriangle(POINT a, POINT b, POINT c, COLORREF color) {
    if (!active_) return;
    const D2D1_POINT_2F points[3] = {{(FLOAT)a.x, (FLOAT)a.y}, {(FLOAT)b.x, (FLOAT)b.y}, {(FLOAT)c.x, (FLOAT)c.y}};
    ID2D1PathGeometry* geometry = polyline(points, 3, true);
    if (!geometry) return;
    target_->FillGeometry(geometry, brushFor(color, 255));
    geometry->Release();
}

void Canvas::line(POINT from, POINT to, int width, COLORREF color) {
    if (!active_) return;
    target_->DrawLine(D2D1::Point2F((FLOAT)from.x, (FLOAT)from.y), D2D1::Point2F((FLOAT)to.x, (FLOAT)to.y),
                      brushFor(color, 255), (FLOAT)width);
}

void Canvas::strokePath(const POINT* points, int count, int width, COLORREF color, unsigned char alpha) {
    if (!active_ || !points || count <= 0 || width <= 0) return;
    if (count == 1) {
        // 只有一个点：路径画不出东西，填一个圆
        const float radius = width * 0.5f;
        target_->FillEllipse(
            D2D1::Ellipse(D2D1::Point2F((FLOAT)points[0].x, (FLOAT)points[0].y), radius, radius),
            brushFor(color, alpha));
        return;
    }
    // 短的放栈上；随手画拖长了（几千个点）才去堆上拿
    D2D1_POINT_2F stack[64];
    D2D1_POINT_2F* converted = stack;
    if (count > 64) converted = static_cast<D2D1_POINT_2F*>(util::detail::allocObject(sizeof(D2D1_POINT_2F) * count));
    if (!converted) return;
    for (int i = 0; i < count; ++i) converted[i] = D2D1::Point2F((FLOAT)points[i].x, (FLOAT)points[i].y);
    ID2D1PathGeometry* geometry = polyline(converted, count, false);
    if (converted != stack) util::detail::freeObject(converted);
    if (!geometry) return;
    target_->DrawGeometry(geometry, brushFor(color, alpha), (FLOAT)width, g.roundStyle);
    geometry->Release();
}

void Canvas::strokeEllipse(const RECT& bounds, int width, COLORREF color) {
    if (!active_ || width <= 0) return;
    if (bounds.right <= bounds.left || bounds.bottom <= bounds.top) return;
    const float half = width * 0.5f;
    // 描边画在里侧：轮廓往里收半个线宽，描边的外沿正好落在 bounds 上
    const float rx = (bounds.right - bounds.left) * 0.5f - half;
    const float ry = (bounds.bottom - bounds.top) * 0.5f - half;
    if (rx <= 0 || ry <= 0) {
        fillEllipse(bounds, color);
        return;
    }
    target_->DrawEllipse(
        D2D1::Ellipse(D2D1::Point2F((bounds.left + bounds.right) * 0.5f, (bounds.top + bounds.bottom) * 0.5f), rx, ry),
        brushFor(color, 255), (FLOAT)width);
}

void Canvas::strokePathF(const PointF* points, int count, bool closed, float width, COLORREF color) {
    if (!active_ || !points || count < 2 || count > 16 || width <= 0.0f) return;
    D2D1_POINT_2F converted[16];
    for (int i = 0; i < count; ++i) converted[i] = D2D1::Point2F(points[i].x, points[i].y);
    ID2D1PathGeometry* geometry = polyline(converted, count, closed);
    if (!geometry) return;
    target_->DrawGeometry(geometry, brushFor(color, 255), width, g.roundStyle);
    geometry->Release();
}

void Canvas::strokeRoundF(PointF a, PointF b, float radius, float width, COLORREF color) {
    if (!active_ || width <= 0.0f || radius <= 0.0f || b.x <= a.x || b.y <= a.y) return;
    target_->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(a.x, a.y, b.x, b.y), radius, radius),
                                  brushFor(color, 255), width);
}

void Canvas::strokeArcF(PointF center, float radius, float startDeg, float sweepDeg, float width, COLORREF color) {
    if (!active_ || width <= 0.0f || radius <= 0.0f || sweepDeg == 0.0f) return;
    const float radians = 3.14159265f / 180.0f;
    const auto onCircle = [&](float degrees) {
        const float angle = degrees * radians;
        return D2D1::Point2F(center.x + radius * cosf(angle), center.y + radius * sinf(angle));
    };
    ID2D1PathGeometry* geometry = nullptr;
    if (FAILED(g.factory->CreatePathGeometry(&geometry)) || !geometry) return;
    ID2D1GeometrySink* sink = nullptr;
    if (SUCCEEDED(geometry->Open(&sink)) && sink) {
        // y 轴朝下时角度增大就是屏幕上的顺时针：sweep 是正的走 CLOCKWISE；扫过 180 度以上才是大弧
        sink->BeginFigure(onCircle(startDeg), D2D1_FIGURE_BEGIN_HOLLOW);
        sink->AddArc(D2D1::ArcSegment(onCircle(startDeg + sweepDeg), D2D1::SizeF(radius, radius), 0.0f,
                                      sweepDeg > 0.0f ? D2D1_SWEEP_DIRECTION_CLOCKWISE
                                                     : D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE,
                                      fabsf(sweepDeg) > 180.0f ? D2D1_ARC_SIZE_LARGE : D2D1_ARC_SIZE_SMALL));
        sink->EndFigure(D2D1_FIGURE_END_OPEN);
        const HRESULT result = sink->Close();
        sink->Release();
        if (SUCCEEDED(result)) target_->DrawGeometry(geometry, brushFor(color, 255), width, g.roundStyle);
    }
    geometry->Release();
}

void Canvas::fillCircleF(PointF center, float radius, COLORREF color) {
    if (!active_ || radius <= 0.0f) return;
    target_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(center.x, center.y), radius, radius), brushFor(color, 255));
}

void Canvas::fillTriangleF(PointF a, PointF b, PointF c, COLORREF color) {
    if (!active_) return;
    const D2D1_POINT_2F points[3] = {{a.x, a.y}, {b.x, b.y}, {c.x, c.y}};
    ID2D1PathGeometry* geometry = polyline(points, 3, true);
    if (!geometry) return;
    target_->FillGeometry(geometry, brushFor(color, 255));
    geometry->Release();
}

void Canvas::text(const wchar_t* text, int length, const RECT& box, Font font, COLORREF color, Align align) {
    if (!active_ || !text || box.right <= box.left || box.bottom <= box.top) return;
    if (length < 0) length = lstrlenW(text);
    if (length <= 0) return;
    const Extent size = measure(text, length, font, dpi_);
    int x = box.left;
    if (align == Align::Center) {
        x += (box.right - box.left - size.width) / 2;
    } else if (align == Align::Right) {
        x = box.right - size.width;
    }
    // GDI 默认把参考点当成字格的顶：一行的顶在 box 里垂直居中
    const int top = box.top + (box.bottom - box.top - size.height) / 2;
    if (opCount_ == kTextOps) {
        // 排满了：先把这批字落下去，腾出位置
        endDrawing();
        drawQueuedText();
        beginDrawing();
    }
    TextOp& op = ops_[opCount_++];
    op.text = text;
    // 留一份副本：调用方多半把字放在自己栈上的缓冲区里，可这里要等 Direct2D 画完才用 GDI 画，到那时
    // 它的函数早返回了（主窗口大按钮上的字出过这个问题：画出来的是被盖掉的缓冲区里的乱码）。
    // 这一次绘制里放不下这么多字的时候，后面的只记指针
    if (textUsed_ + length + 1 <= kTextChars) {
        wchar_t* copy = text_ + textUsed_;
        memcpy(copy, text, (size_t)length * sizeof(wchar_t));
        copy[length] = L'\0';
        textUsed_ += length + 1;
        op.text = copy;
    }
    op.length = length;
    op.x = x - origin_.x;
    op.top = top - origin_.y;
    op.width = size.width;
    op.height = size.height;
    op.font = font;
    op.color = color;
    op.clipped = clipDepth_ > 0;
    op.clip = op.clipped ? clips_[clipDepth_ < kClips ? clipDepth_ - 1 : kClips - 1] : RECT{};
    OffsetRect(&op.clip, -origin_.x, -origin_.y);  // GDI 那边按画布的坐标裁
}

void Canvas::drawQueuedText() {
    for (int i = 0; i < opCount_; ++i) {
        const TextOp& op = ops_[i];
        HFONT handle = util::messageFont(dpi_, fontPixels(op.font), fontBold(op.font));
        if (!handle) continue;
        HGDIOBJ oldFont = SelectObject(dc_, handle);
        const COLORREF oldColor = SetTextColor(dc_, op.color);
        const int oldMode = SetBkMode(dc_, TRANSPARENT);
        ExtTextOutW(dc_, op.x, op.top, op.clipped ? ETO_CLIPPED : 0, op.clipped ? &op.clip : nullptr, op.text,
                    (UINT)op.length, nullptr);
        SetBkMode(dc_, oldMode);
        SetTextColor(dc_, oldColor);
        SelectObject(dc_, oldFont);
        if (fixAlpha_) {
            // GDI 写过的像素 alpha 被清成 0。字底下按约定是不透明的底：这一块（连边缘洇出的 1 个像素）
            // 整个改回不透明
            RECT area = {op.x - 1, op.top - 1, op.x + op.width + 1, op.top + op.height + 1};
            if (op.clipped) IntersectRect(&area, &area, &op.clip);
            RECT all = {0, 0, width_, height_};
            IntersectRect(&area, &area, &all);
            for (int y = area.top; y < area.bottom; ++y) {
                unsigned char* row = g.bits + (size_t)y * g.capacity * 4;
                for (int x = area.left; x < area.right; ++x) row[x * 4 + 3] = 255;
            }
        }
    }
    opCount_ = 0;
}

void Canvas::endDrawing() {
    if (!drawing_) return;
    // EndDraw 要求裁剪区都弹干净（推着就结束会报 D2DERR_PUSH_POP_UNBALANCED）
    while (pushed_ > 0) {
        target_->PopAxisAlignedClip();
        --pushed_;
    }
    if (FAILED(target_->EndDraw())) ok_ = false;
    drawing_ = false;
}

void Canvas::beginDrawing() {
    target_->BeginDraw();
    target_->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    // 形状靠渲染目标的变换换算原点；排队的字和裁剪区在记下的时候自己换算
    target_->SetTransform(D2D1::Matrix3x2F::Translation(-(FLOAT)origin_.x, -(FLOAT)origin_.y));
    drawing_ = true;
    // 上一段结束的时候裁剪区都弹掉了：现在还生效的每层重新推上去，之后调用方每 unclip() 一次弹掉一个
    pushed_ = 0;
    const int levels = clipDepth_ < kClips ? clipDepth_ : kClips;
    for (int i = 0; i < levels; ++i) {
        target_->PushAxisAlignedClip(rectF(clips_[i]), D2D1_ANTIALIAS_MODE_ALIASED);
        ++pushed_;
    }
}

void Canvas::shadow(const RECT& card, int radius) {
    if (!active_ || highContrastOn()) return;  // 高对比度下不画投影
    const int width = card.right - card.left;
    const int height = card.bottom - card.top;
    if (width <= 0 || height <= 0) return;
    ID2D1Bitmap* bitmap = shadowFor(width, height, radius, dpi_);
    if (!bitmap) return;
    const int reach = scale(dpi_, kShadowReach);
    // 投影图和卡片左上角对齐，四周各多出 reach 像素
    const D2D1_RECT_F destination =
        D2D1::RectF((FLOAT)(card.left - reach), (FLOAT)(card.top - reach), (FLOAT)(card.right + reach),
                    (FLOAT)(card.bottom + reach));
    const D2D1_RECT_F source = D2D1::RectF(0.0f, 0.0f, (FLOAT)(width + reach * 2), (FLOAT)(height + reach * 2));
    target_->DrawBitmap(bitmap, destination, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR, source);
}

void Canvas::clipTo(const RECT& rect) {
    if (!active_) return;
    // 记下它和外面几层的交集：之后排队的字也按这个裁剪。嵌套超过 kClips 层的并进最里面那一层
    RECT clip = rect;
    if (clipDepth_ > 0) {
        IntersectRect(&clip, &clip, &clips_[(clipDepth_ - 1) < kClips ? clipDepth_ - 1 : kClips - 1]);
    }
    if (clipDepth_ < kClips) {
        clips_[clipDepth_] = clip;
    } else {
        clips_[kClips - 1] = clip;
    }
    ++clipDepth_;
    target_->PushAxisAlignedClip(rectF(rect), D2D1_ANTIALIAS_MODE_ALIASED);
    ++pushed_;
}

void Canvas::unclip() {
    if (!active_ || clipDepth_ == 0) return;
    --clipDepth_;
    if (pushed_ > 0) {
        target_->PopAxisAlignedClip();
        --pushed_;
    }
}

void Canvas::face(const RECT& rect, const Look& look, int radius) {
    if (!active_) return;
    if (look.hasFill) fillRound(rect, radius, look.fill);
    if (look.hasBorder) strokeRound(rect, radius, scale(dpi_, 1), look.border);
}

void Canvas::tick(const RECT& box) {
    if (!active_) return;
    const float k = dpi_ / 96.0f;
    const float x = (FLOAT)box.left, y = (FLOAT)box.top;
    const D2D1_POINT_2F points[3] = {{x + 4.0f * k, y + 8.5f * k}, {x + 7.0f * k, y + 11.5f * k},
                                     {x + 12.5f * k, y + 5.5f * k}};
    ID2D1PathGeometry* geometry = polyline(points, 3, false);
    if (!geometry) return;
    target_->DrawGeometry(geometry, brushFor(colors().onAccent, 255), 2.0f * k);
    geometry->Release();
}

void Canvas::bracket(const RECT& box, int width, int radius, Corner corner, COLORREF color) {
    if (!active_ || width <= 0) return;
    const int across = box.right - box.left;  // 横臂的长
    const int down = box.bottom - box.top;    // 竖臂的长
    if (across <= 0 || down <= 0) return;
    // 线宽不能比臂长还长；外侧拐角的半径不能比线宽小（不然里侧的半径成了负的），也不能超过臂长的一半
    if (width > across) width = across;
    if (width > down) width = down;
    if (radius < width) radius = width;
    if (radius * 2 > across) radius = across / 2;
    if (radius * 2 > down) radius = down / 2;
    // 先按「拐角在左上角」想（局部坐标，从横臂的右端出发逆着走一圈）：其它的角是它沿着一条轴、
    // 或者两条轴镜像出来的
    const bool mirrorX = corner == Corner::TopRight || corner == Corner::BottomRight;
    const bool mirrorY = corner == Corner::BottomRight || corner == Corner::BottomLeft;
    const auto at = [&](float x, float y) {
        return D2D1::Point2F(mirrorX ? (FLOAT)box.right - x : (FLOAT)box.left + x,
                             mirrorY ? (FLOAT)box.bottom - y : (FLOAT)box.top + y);
    };
    // 只沿着一条轴镜像的时候，弧线的方向反过来
    const bool flipped = mirrorX != mirrorY;
    const D2D1_SWEEP_DIRECTION outward =
        flipped ? D2D1_SWEEP_DIRECTION_CLOCKWISE : D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE;
    const D2D1_SWEEP_DIRECTION inward =
        flipped ? D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE : D2D1_SWEEP_DIRECTION_CLOCKWISE;
    const float w = (FLOAT)width, r = (FLOAT)radius, x = (FLOAT)across, y = (FLOAT)down;
    ID2D1PathGeometry* geometry = nullptr;
    if (FAILED(g.factory->CreatePathGeometry(&geometry)) || !geometry) return;
    ID2D1GeometrySink* sink = nullptr;
    if (FAILED(geometry->Open(&sink)) || !sink) {
        geometry->Release();
        return;
    }
    sink->BeginFigure(at(x, 0), D2D1_FIGURE_BEGIN_FILLED);
    sink->AddLine(at(r, 0));
    const D2D1_ARC_SEGMENT outerArc =
        D2D1::ArcSegment(at(0, r), D2D1::SizeF(r, r), 0.0f, outward, D2D1_ARC_SIZE_SMALL);
    sink->AddArc(&outerArc);  // 外侧的拐角
    sink->AddLine(at(0, y));
    sink->AddLine(at(w, y));
    sink->AddLine(at(w, r));
    if (r > w) {  // 里侧的拐角：跟外侧同一个圆心
        const D2D1_ARC_SEGMENT innerArc =
            D2D1::ArcSegment(at(r, w), D2D1::SizeF(r - w, r - w), 0.0f, inward, D2D1_ARC_SIZE_SMALL);
        sink->AddArc(&innerArc);
    }
    sink->AddLine(at(x, w));
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    const HRESULT result = sink->Close();
    sink->Release();
    if (FAILED(result)) {
        geometry->Release();
        return;
    }
    target_->FillGeometry(geometry, brushFor(color, 255));
    geometry->Release();
}

void Canvas::finish() {
    if (!active_) return;
    endDrawing();
    drawQueuedText();
    clipDepth_ = 0;
    active_ = false;
    target_ = nullptr;  // 之后不能再画
    dc_ = g.dc;         // 之后可以用 GDI 往上贴
}

}  // namespace theme
