#include "preview.h"

#include <stdio.h>
#include <string.h>
#include <wchar.h>

#include <commctrl.h>  // 工具提示控件

#include "app.h"
#include "gifdec.h"
#include "i18n.h"
#include "player.h"
#include "theme.h"
#include "util.h"

namespace preview {

struct Preview {
    // 视频的：video 非空、window 是空的。窗口归 player.cpp 管，这个对象只是主窗口手里的那一个把手
    // （见 show 和 g_videoHandle）
    player::Player* video = nullptr;
    HWND window = nullptr;
    HWND owner = nullptr;
    // 信息行：平时是「宽 × 高 · 帧率 · 时长 · 文件大小」；有要说的（解不开的原因、复制失败的原因）就写它，红字
    HWND meta = nullptr;
    HWND pathLabel = nullptr;  // 文件路径（过长时控件自己在中间加 …，文件名留到最后）
    HWND copyButton = nullptr;
    HWND reRecordButton = nullptr;
    HWND folderButton = nullptr;
    detail::ToolIcon icons[3] = {};  // 工具条上三个图标按钮的画法要的：哪个按钮、复制的结果
    HWND tips = nullptr;             // 悬停提示控件（归窗口所有）
    CopyState copy = CopyState::Normal;  // 复制的结果：定「复制」按钮画成什么
    int toolsTop = 0;                    // 工具条那一行的上沿（layoutButtons 用）
    wchar_t path[MAX_PATH] = {};    // 预览的文件（开窗、热刷新换标题都用它）
    int fps = 0;                    // 录制时的帧率（只用来显示；热刷新按当前语言重排元信息要用）
    gifdec::Status decodeStatus = gifdec::Status::Ok;  // 解码的结果（解不开的原因随语言变，要留着状态重算）
    wchar_t metaText[160] = {};     // 元信息
    wchar_t decodeNote[300] = {};   // 文件解不开的原因（「…，无法预览。」）；空串：解开了
    wchar_t note[300] = {};         // 现在写在信息行上的说明；空串：没有，信息行写元信息
    bool noteIsError = false;       // 那条说明是红字
    gifdec::Image* image = nullptr;   // 空：解不开，画面处显示「无法预览」
    unsigned char* canvas = nullptr;  // 当前画面（BGRX），解码尺寸：gifdec 往这里画
    HDC memoryDc = nullptr;           // 选着 canvas
    HBITMAP bitmap = nullptr;
    HGDIOBJ oldBitmap = nullptr;
    // 窗口上贴的就是 showDc 里的位图：1:1 时就是 canvas 本身，要缩放时是一张按显示尺寸缩放好的位图。
    // 缩放好的画面要先备在内存里，WM_PAINT 里才能只用一次 BitBlt 把它贴上去（见 paintPreview）
    HDC showDc = nullptr;
    HBITMAP showBitmap = nullptr;
    HGDIOBJ oldShowBitmap = nullptr;
    int bufferWidth = 0;    // 那张缩放好的位图现在的尺寸（showBitmap 是空的话是 0）
    int bufferHeight = 0;
    RECT region = {};     // 这次录制的区域：决定窗口在哪块显示器上
    RECT imageRect = {};  // 画面在客户区里的位置
    int imageWidth = 0;   // 解码出来的尺寸
    int imageHeight = 0;
    int showWidth = 0;    // 画面显示出来的大小（刚打开、放得下时等于解码尺寸；窗口拉开、最大化之后跟着画面区变）
    int showHeight = 0;
    int frame = 0;                // 画布上现在是第几帧
    ULONGLONG nextFrameTick = 0;  // 什么时候翻到下一帧
    unsigned long long fileBytes = 0;
};

Preview* g_preview = nullptr;  // 同一时刻最多只有一个预览窗（视频的播放器也算）
// 视频的「预览窗」把手：不开堆内存。播放器收掉之后 video 清成空（见 detail::videoClosed），
// 主窗口手里要是还留着它，再拿来做什么也是无事
Preview g_videoHandle;

namespace detail {

int scaled(HWND window, int value96) {
    return MulDiv(value96, (int)GetDpiForWindow(window), 96);
}

void videoClosed(player::Player* player) {
    if (g_videoHandle.video != player) return;
    g_videoHandle.video = nullptr;
    if (g_preview == &g_videoHandle) g_preview = nullptr;
}

// 是不是视频文件：扩展名是 .mp4，不分大小写。是的话 show 开的是播放器
bool isVideoPath(const wchar_t* path) {
    const size_t length = wcslen(path);
    return length >= 4 && _wcsicmp(path + length - 4, L".mp4") == 0;
}

HWND addChild(HWND parent, const wchar_t* className, const wchar_t* text, DWORD style, int id, HFONT font) {
    HWND control = CreateWindowExW(0, className, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0,
                                   parent, (HMENU)(INT_PTR)id, GetModuleHandleW(nullptr), nullptr);
    if (control && font) SendMessageW(control, WM_SETFONT, (WPARAM)font, FALSE);
    return control;
}

void fillAround(HDC dc, const RECT& outer, const RECT& inner, HBRUSH brush) {
    const RECT top{outer.left, outer.top, outer.right, inner.top};
    const RECT left{outer.left, inner.top, inner.left, inner.bottom};
    const RECT right{inner.right, inner.top, outer.right, inner.bottom};
    const RECT bottom{outer.left, inner.bottom, outer.right, outer.bottom};
    FillRect(dc, &top, brush);
    FillRect(dc, &left, brush);
    FillRect(dc, &right, brush);
    FillRect(dc, &bottom, brush);
}

// 同上，画在画布上
void fillAround(theme::Canvas& canvas, const RECT& outer, const RECT& inner, COLORREF color) {
    canvas.fillRect(RECT{outer.left, outer.top, outer.right, inner.top}, color);
    canvas.fillRect(RECT{outer.left, inner.top, inner.left, inner.bottom}, color);
    canvas.fillRect(RECT{inner.right, inner.top, outer.right, inner.bottom}, color);
    canvas.fillRect(RECT{outer.left, inner.bottom, outer.right, outer.bottom}, color);
}

void drawPlaceholder(HDC dc, const RECT& update, const RECT& stage, const RECT& imageRect, UINT dpi,
                     const wchar_t* text, COLORREF background) {
    // 高对比度下跟着系统走：底是窗口色、字是窗口文字色（解不开时没有画面，不需要黑底）
    const theme::Palette& palette = theme::colors();
    const bool contrast = theme::highContrast();
    const COLORREF bottom = contrast ? palette.window : kStageColor;
    const COLORREF ink = contrast ? palette.ink : kStageText;
    // 画面区以外（画面下面那些）铺窗口色，画面区以内铺黑的：两块不重叠，不存在「先刷一层再盖一层」
    int saved = SaveDC(dc);
    ExcludeClipRect(dc, stage.left, stage.top, stage.right, stage.bottom);
    FillRect(dc, &update, theme::solidBrush(background));
    if (saved) RestoreDC(dc, saved);
    saved = SaveDC(dc);
    IntersectClipRect(dc, stage.left, stage.top, stage.right, stage.bottom);
    FillRect(dc, &update, theme::solidBrush(bottom));
    // imageRect 的正中一行浅灰字：窗口拉开之后 imageRect 还在画面区的正中。
    // 字用灰度抗锯齿的：黑底上 ClearType 的彩色描边发脏
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, ink);
    const HFONT font = util::messageFont(dpi, 14, false, true);
    const HGDIOBJ oldFont = font ? SelectObject(dc, font) : nullptr;
    RECT label = imageRect;
    DrawTextW(dc, text, -1, &label, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    if (oldFont) SelectObject(dc, oldFont);
    if (saved) RestoreDC(dc, saved);
}

void copyText(CopyState copy, const wchar_t** label, const wchar_t** note) {
    // 按钮的窗口文字：平常「复制」，自动复制成功之后「已复制」；失败时按钮不变。
    // note 是写进信息行的说明：只有失败的时候有
    *label = i18n::tr(copy == CopyState::Copied ? i18n::Id::PreviewCopied : i18n::Id::PreviewCopy);
    *note = copy == CopyState::Failed ? i18n::tr(i18n::Id::PreviewCopyFailedNote) : L"";
}

int belowHeight(HWND window, bool video) {
    // 画面下面从上到下：播放条 30（只有视频有，紧贴画面区）；间隔 4；工具条 30；间隔 6、信息 18；
    // 间隔 2、路径 18；底边距 12
    int total = 0;
    if (video) total += scaled(window, kRowHeight96);
    total += scaled(window, 4) + scaled(window, kRowHeight96) + scaled(window, 6) + scaled(window, kLineHeight96) +
             scaled(window, 2) + scaled(window, kLineHeight96) + scaled(window, kMargin96);
    return total;
}

void minimumTrackSize(HWND window, bool video, POINT* size) {
    const UINT dpi = GetDpiForWindow(window);
    // 客户区：宽 kMinimumWidth96，高是画面区最少的 120 和画面下面那些（里面的最后一项就是下边距）——
    // 和 layout 定窗口大小时是同一个算法（画面区顶着客户区的顶边，没有上边距）
    RECT frame = {0, 0, scaled(window, kMinimumWidth96),
                  scaled(window, kMinimumPictureHeight96) + belowHeight(window, video)};
    AdjustWindowRectExForDpi(&frame, kWindowStyle, FALSE, kWindowExStyle, dpi);
    size->x = frame.right - frame.left;
    size->y = frame.bottom - frame.top;
}

void layoutButtonRow(HWND window, HWND (&buttons)[3], int left, int top) {
    const int rowHeight = scaled(window, kRowHeight96);
    const int height = scaled(window, kButtonHeight96);
    const int width = scaled(window, kIconButtonWidth96);
    const int gap = scaled(window, 4);
    for (int i = 0; i < 3; ++i) {
        MoveWindow(buttons[i], left + (width + gap) * i, top + (rowHeight - height) / 2, width, height, TRUE);
    }
}

void paintToolButton(theme::Canvas& canvas, const RECT& client, const theme::ButtonState& state, void* context) {
    const ToolIcon* icon = (const ToolIcon*)context;
    const theme::Palette& palette = theme::colors();
    const UINT dpi = canvas.dpi();
    const bool done = icon->copy && *icon->copy == CopyState::Copied;
    const theme::Kind kind = done ? theme::Kind::Done : theme::Kind::Ghost;
    const theme::Look look = theme::lookFor(palette, kind, state.hover, state.pressed, state.enabled, false);
    const int radius = theme::scale(dpi, 8);
    // 平常自己没有底：先把窗口的底铺回去（同 theme 里幽灵按钮的那一步），不然上一次画的悬停色一直留着
    canvas.fillRound(client, radius, palette.window);
    canvas.face(client, look, radius);
    // 图形画在 16 × 16 的框里（96 DPI 下的像素），框在按钮里居中；描边 1.5、圆头圆角
    const float k = dpi / 96.0f;
    const float side = 16.0f * k;
    const float left = client.left + ((client.right - client.left) - side) * 0.5f;
    const float top = client.top + ((client.bottom - client.top) - side) * 0.5f;
    const auto at = [&](float x, float y) { return theme::PointF{left + x * k, top + y * k}; };
    const COLORREF ink = state.enabled ? palette.ink2 : palette.ink3;
    const float stroke = 1.5f * k;
    if (done) {
        // 对勾：线宽 2，样子同复选框里那一笔（坐标是原型里的，略往左、往上一点）
        const theme::PointF tick[3] = {at(3.5f, 8.5f), at(6.5f, 11.5f), at(12.5f, 5.0f)};
        canvas.strokePathF(tick, 3, false, 2.0f * k, look.text);
    } else if (icon->command == app::CmdPreviewCopy) {
        // 两张纸：后面那张只露出上边和左边，前面那张是空心的圆角方形
        const theme::PointF back[5] = {at(11.0f, 3.75f), at(11.0f, 3.0f), at(3.0f, 3.0f), at(3.0f, 11.0f),
                                       at(3.75f, 11.0f)};
        canvas.strokePathF(back, 5, false, stroke, ink);
        canvas.strokeRoundF(at(5.75f, 5.75f), at(13.25f, 13.25f), 1.25f * k, stroke, ink);
    } else if (icon->command == app::CmdPreviewReRecord) {
        // 录点 + 环形箭头：环从 3 点钟偏下一点顺时针画到右上，缺的那一段在右边偏上；
        // 箭头的尖在环上再往前一点（338 度），两个岔在 305 度那条放射线上、一里一外
        canvas.strokeArcF(at(8.0f, 8.0f), 5.5f * k, 15.0f, 290.0f, stroke, ink);
        canvas.fillTriangleF(at(14.1f, 5.56f), at(9.66f, 5.62f), at(12.64f, 1.36f), ink);
        canvas.fillCircleF(at(8.0f, 8.0f), 1.9f * k, ink);
    } else {
        // 文件夹：左边一个标签页，斜下来接到上边
        const theme::PointF folder[6] = {at(2.0f, 4.0f), at(5.84f, 4.0f), at(7.44f, 5.5f),
                                         at(14.0f, 5.5f), at(14.0f, 13.0f), at(2.0f, 13.0f)};
        canvas.strokePathF(folder, 6, true, stroke, ink);
    }
    if (state.focused) theme::drawFocusRing(canvas, client);
}

HWND createToolTips(HWND window, const HWND* buttons, int count) {
    INITCOMMONCONTROLSEX classes = {};
    classes.dwSize = sizeof(classes);
    classes.dwICC = ICC_WIN95_CLASSES;  // 工具提示控件在这里面
    InitCommonControlsEx(&classes);
    // 归 window 所有：窗口销毁时它跟着销毁
    const HWND tips = CreateWindowExW(WS_EX_TOPMOST | WS_EX_NOACTIVATE, TOOLTIPS_CLASSW, nullptr,
                                      WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX, 0, 0, 0, 0, window, nullptr,
                                      GetModuleHandleW(nullptr), nullptr);
    if (!tips) return nullptr;
    for (int i = 0; i < count; ++i) updateToolTip(tips, buttons[i]);
    return tips;
}

void updateToolTip(HWND tips, HWND control) {
    if (!tips || !control) return;
    wchar_t text[64] = {};
    GetWindowTextW(control, text, 64);
    TTTOOLINFOW info = {};
    info.cbSize = sizeof(info);
    // 登记的是控件自己的句柄；TTF_SUBCLASS 让提示控件自己接管这个控件的鼠标消息，不用调用方转发
    info.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
    info.hwnd = GetParent(control);
    info.uId = (UINT_PTR)control;
    info.hinst = GetModuleHandleW(nullptr);
    info.lpszText = text;
    TTTOOLINFOW known = info;
    known.lpszText = nullptr;
    if (SendMessageW(tips, TTM_GETTOOLINFOW, 0, (LPARAM)&known)) {
        SendMessageW(tips, TTM_UPDATETIPTEXTW, 0, (LPARAM)&info);  // 登记过了（文字变了）：只换文字
    } else {
        SendMessageW(tips, TTM_ADDTOOLW, 0, (LPARAM)&info);
    }
}

void placeWindow(HWND window, RECT region, int clientWidth, int clientHeight, bool center) {
    RECT frame = {0, 0, clientWidth, clientHeight};
    AdjustWindowRectExForDpi(&frame, kWindowStyle, FALSE, kWindowExStyle, GetDpiForWindow(window));
    const int width = frame.right - frame.left;
    const int height = frame.bottom - frame.top;
    RECT bounds = {};
    GetWindowRect(window, &bounds);
    MONITORINFO monitor = {};
    util::monitorFromRect(center ? region : bounds, &monitor);
    const int workWidth = monitor.rcWork.right - monitor.rcWork.left;
    const int workHeight = monitor.rcWork.bottom - monitor.rcWork.top;
    int x = bounds.left;
    int top = bounds.top;
    if (center) {  // 在工作区居中；窗口比工作区还高时顶对齐
        x = monitor.rcWork.left + (workWidth - width) / 2;
        top = monitor.rcWork.top + (workHeight - height > 0 ? (workHeight - height) / 2 : 0);
    } else {  // 按新 DPI 变大之后别伸到屏幕外面
        if (x + width > monitor.rcWork.right) x = monitor.rcWork.right - width;
        if (top + height > monitor.rcWork.bottom) top = monitor.rcWork.bottom - height;
        if (x < monitor.rcWork.left) x = monitor.rcWork.left;
        if (top < monitor.rcWork.top) top = monitor.rcWork.top;
    }
    SetWindowPos(window, nullptr, x, top, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
}

void setProgramIcon(WNDCLASSEXW* cls) {
    cls->hIcon = LoadIconW(cls->hInstance, MAKEINTRESOURCEW(1));
    cls->hIconSm = static_cast<HICON>(LoadImageW(cls->hInstance, MAKEINTRESOURCEW(1), IMAGE_ICON,
                                                 GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_SHARED));
}

}  // namespace detail

namespace {

constexpr wchar_t kPreviewClass[] = L"xrec_Preview";
constexpr UINT_PTR kTimerPlay = 1;       // 播放计时
constexpr UINT_PTR kTimerAutoClose = 2;  // 复制成功后自动关窗
constexpr int kAutoCloseMs = 600;
constexpr int kPlayTimerMs = 10;

LRESULT CALLBACK previewProc(HWND, UINT, WPARAM, LPARAM);
void layout(Preview* p, bool center);
void arrange(Preview* p);
void layoutButtons(Preview* p);
void refreshInfo(Preview* p);

// 按当前语言把「预览 – 文件名」排进 title（开窗时和热刷新都用）
void formatTitle(const wchar_t* path, wchar_t* title, size_t titleChars) {
    const wchar_t* name = wcsrchr(path, L'\\');
    i18n::format(title, titleChars, i18n::Id::PreviewTitlePrefix, name ? name + 1 : path);
}

// 按当前语言重排文件解不开的原因（decodeStatus 留着状态，decodeNote 存结果）。
// gifdec::statusMessage 走 i18n 的窄词表，先转宽字符再套上「…，无法预览。」
void formatDecodeNote(Preview* p) {
    wchar_t reason[128] = {};
    util::utf8ToWide(gifdec::statusMessage(p->decodeStatus), reason, 128);
    i18n::format(p->decodeNote, 300, i18n::Id::PreviewCannotPreviewReason, reason);
}

// 按当前语言重排元信息那一行（有图：尺寸 · 帧率 · 时长 · 大小；无图：文件大小）
void formatMeta(Preview* p) {
    wchar_t sizeText[32] = {};
    util::formatSize(p->fileBytes, sizeText, 32);
    if (p->image) {
        wchar_t dims[32] = {};
        _snwprintf_s(dims, 32, _TRUNCATE, L"%d × %d", p->imageWidth, p->imageHeight);
        wchar_t duration[16] = {};
        util::formatDuration(gifdec::totalDurationMs(p->image), duration, 16);
        i18n::format(p->metaText, 160, i18n::Id::PreviewMeta, dims, p->fps, duration, sizeText);
    } else {
        i18n::format(p->metaText, 160, i18n::Id::PreviewFileSize, sizeText);
    }
}

int scaled(const Preview* p, int value) {
    return detail::scaled(p->window, value);
}

void releaseShowBuffer(Preview* p) {
    if (p->oldShowBitmap && p->showDc) SelectObject(p->showDc, p->oldShowBitmap);
    if (p->showBitmap) DeleteObject(p->showBitmap);
    if (p->showDc && p->showDc != p->memoryDc) DeleteDC(p->showDc);  // 1:1 时它就是 memoryDc，归 releaseCanvas 管
    p->oldShowBitmap = nullptr;
    p->showBitmap = nullptr;
    p->showDc = nullptr;
    p->bufferWidth = 0;
    p->bufferHeight = 0;
}

void releaseCanvas(Preview* p) {
    releaseShowBuffer(p);
    if (p->oldBitmap && p->memoryDc) SelectObject(p->memoryDc, p->oldBitmap);
    if (p->bitmap) DeleteObject(p->bitmap);
    if (p->memoryDc) DeleteDC(p->memoryDc);
    p->oldBitmap = nullptr;
    p->bitmap = nullptr;
    p->memoryDc = nullptr;
    p->canvas = nullptr;
}

// 让窗口上要贴的位图跟上 canvas（解码出来的当前画面）。缩放在这里做：WM_PAINT 里只剩一次 BitBlt
void present(Preview* p) {
    if (!p->showBitmap || !p->showDc) return;  // 1:1 时窗口直接贴 canvas，不用管
    SetStretchBltMode(p->showDc, HALFTONE);
    SetBrushOrgEx(p->showDc, 0, 0, nullptr);
    StretchBlt(p->showDc, 0, 0, p->showWidth, p->showHeight, p->memoryDc, 0, 0, p->imageWidth, p->imageHeight,
               SRCCOPY);
}

// 按显示尺寸准备窗口上要贴的那张位图（排版算出显示尺寸之后调用）。显示尺寸没变就什么都不做：
// 拖着边框拉伸时每一次 WM_SIZE 都会排一遍，位图不能跟着一遍遍地重分
void prepareShowBuffer(Preview* p) {
    if (!p->image || !p->bitmap) return;
    if (p->showWidth == p->imageWidth && p->showHeight == p->imageHeight) {
        if (p->showDc != p->memoryDc) releaseShowBuffer(p);  // 从缩小 / 放大回到 1:1：窗口直接贴 canvas
        p->showDc = p->memoryDc;
        return;
    }
    if (p->showBitmap && p->bufferWidth == p->showWidth && p->bufferHeight == p->showHeight) return;
    releaseShowBuffer(p);
    BITMAPINFO info = {};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = p->showWidth;
    info.bmiHeader.biHeight = -p->showHeight;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    void* bits = nullptr;
    p->showDc = CreateCompatibleDC(p->memoryDc);
    p->showBitmap = p->showDc ? CreateDIBSection(p->showDc, &info, DIB_RGB_COLORS, &bits, nullptr, 0) : nullptr;
    if (!p->showBitmap || !bits) {  // 建不出来：窗口上就只剩底色（复制、打开文件夹不受影响）
        releaseShowBuffer(p);
        return;
    }
    p->oldShowBitmap = SelectObject(p->showDc, p->showBitmap);
    p->bufferWidth = p->showWidth;
    p->bufferHeight = p->showHeight;
    present(p);
}

// 画面区：客户区最上面的一整条（通到窗口两边），到画面下面那些的上面为止。底是黑的，画面在里面居中
RECT stageRect(const Preview* p, const RECT& client) {
    return RECT{client.left, client.top, client.right, client.bottom - detail::belowHeight(p->window, false)};
}

// 把客户区的 update 这一块（客户区坐标）画到 dc 上
void paintPreview(Preview* p, HDC dc, const RECT& update) {
    RECT client = {};
    GetClientRect(p->window, &client);
    const UINT dpi = GetDpiForWindow(p->window);
    const theme::Palette& palette = theme::colors();
    const RECT stage = stageRect(p, client);
    if (p->image && p->showDc) {
        // 翻帧时要重画的只有画面：直接贴上去
        if (update.left >= p->imageRect.left && update.right <= p->imageRect.right &&
            update.top >= p->imageRect.top && update.bottom <= p->imageRect.bottom) {
            BitBlt(dc, p->imageRect.left, p->imageRect.top, p->showWidth, p->showHeight, p->showDc, 0, 0, SRCCOPY);
            return;
        }
        // 画面区里画面以外是黑的、画面区下面（画面下面那些）是窗口色、画面：先在内存里画成一张图，再一次性贴回窗口。
        // 铺黑只铺画面以外（fillAround 的四条边）：不能先把整个客户区刷一遍再贴图，那两步之间画面是空的，
        // 系统会把这一瞬间合成到屏幕上，画面每变一次就闪一下（单元测试 preview_paints_the_picture_in_one_step… 盯着这一点）
        const RECT below{client.left, stage.bottom, client.right, client.bottom};
        const bool painted = theme::paint(
            dc, update, dpi,
            [&](theme::Canvas& canvas) {
                canvas.setOrigin(update.left, update.top);
                detail::fillAround(canvas, stage, p->imageRect, detail::kStageColor);
                canvas.fillRect(below, palette.window);
            },
            [&](HDC memory) {
                BitBlt(memory, p->imageRect.left - update.left, p->imageRect.top - update.top, p->showWidth,
                       p->showHeight, p->showDc, 0, 0, SRCCOPY);
            });
        if (painted) return;
        // Direct2D 用不了：直接画在窗口上（同样不碰画面那一块）
        detail::fillAround(dc, stage, p->imageRect, theme::solidBrush(detail::kStageColor));
        FillRect(dc, &below, theme::solidBrush(palette.window));
        BitBlt(dc, p->imageRect.left, p->imageRect.top, p->showWidth, p->showHeight, p->showDc, 0, 0, SRCCOPY);
        return;
    }
    // 解不开：画面区是黑的，正中写「无法预览」
    detail::drawPlaceholder(dc, update, stage, p->imageRect, dpi, i18n::tr(i18n::Id::PreviewCannotPreview),
                            palette.window);
}

// 翻帧。按累计时间推进：每一帧的起点是「上一帧起点 + 上一帧时长」，定时器抖动不会让它越播越慢。
void advance(Preview* p) {
    if (!p->image || !p->canvas) return;
    const int count = gifdec::frameCount(p->image);
    const ULONGLONG now = GetTickCount64();
    int steps = 0;
    // 窗口被卡住太久时把落下的帧追完（每一帧都得真的解一遍，后面的帧是叠在前一帧上的），最多追一遍
    while (now >= p->nextFrameTick && steps < count) {
        p->nextFrameTick += gifdec::frameDelayMs(p->image, p->frame);  // 当前这一帧停多久
        p->frame = (p->frame + 1) % count;
        if (!gifdec::renderFrame(p->image, p->frame, p->canvas)) break;  // 数据有错：停在当前帧
        ++steps;
    }
    if (now >= p->nextFrameTick) {  // 还追不上：重新对齐
        p->nextFrameTick = now + gifdec::frameDelayMs(p->image, p->frame);
    }
    // 先把要显示的位图备好，再让窗口重画：重画的时候只做一次 BitBlt
    if (steps) {
        present(p);
        InvalidateRect(p->window, &p->imageRect, FALSE);
    }
}

// 信息行：有要说的就写它（出错是红字），没有就写元信息。复制失败的原因在前，其次才是解不开的原因
void refreshInfo(Preview* p) {
    const wchar_t* label = nullptr;
    const wchar_t* copyNote = nullptr;
    detail::copyText(p->copy, &label, &copyNote);
    p->noteIsError = false;
    if (copyNote[0]) {
        wcsncpy_s(p->note, copyNote, _TRUNCATE);
        p->noteIsError = p->copy == CopyState::Failed;
    } else if (p->decodeNote[0]) {
        wcsncpy_s(p->note, p->decodeNote, _TRUNCATE);
        p->noteIsError = true;  // 解不开的原因是红字（自动复制成功了也一样）
    } else {
        p->note[0] = 0;
    }
    SetWindowTextW(p->meta, p->note[0] ? p->note : p->metaText);
    InvalidateRect(p->meta, nullptr, TRUE);  // 字色跟着变
}

void setCopyState(Preview* p, CopyState copy) {
    p->copy = copy;
    const wchar_t* label = nullptr;
    const wchar_t* note = nullptr;
    detail::copyText(copy, &label, &note);
    // 平常是墨色的图标；复制成功后是淡底的对勾（Done）；失败按钮不变，原因写在信息行
    theme::setButtonKind(p->copyButton, copy == CopyState::Copied ? theme::Kind::Done : theme::Kind::Ghost);
    SetWindowTextW(p->copyButton, label);  // 画法按复制的结果定画对勾还是图标
    InvalidateRect(p->copyButton, nullptr, FALSE);
    detail::updateToolTip(p->tips, p->copyButton);
    refreshInfo(p);
}

// 语言切换后按当前语言刷新文字：窗口标题、解不开的原因、元信息、三个按钮的文字和悬停提示，
// 再整窗重画（解不开时黑底正中那行「无法预览」也换成新语言的字）。控件都建好了才调
void updateTexts(Preview* p) {
    if (!p || !p->window || !IsWindow(p->window)) return;
    wchar_t title[MAX_PATH + 32] = {};
    formatTitle(p->path, title, MAX_PATH + 32);
    SetWindowTextW(p->window, title);
    if (p->decodeStatus != gifdec::Status::Ok) formatDecodeNote(p);  // 解不开的原因按当前语言重排
    formatMeta(p);
    SetWindowTextW(p->reRecordButton, i18n::tr(i18n::Id::PreviewReRecord));
    SetWindowTextW(p->folderButton, i18n::tr(i18n::Id::PreviewOpenFolder));
    setCopyState(p, p->copy);  // 「复制」的文字、样子、悬停提示和信息行（文字随复制结果与语言变）
    detail::updateToolTip(p->tips, p->reRecordButton);
    detail::updateToolTip(p->tips, p->folderButton);
    InvalidateRect(p->window, nullptr, TRUE);
}

// 关掉预览并通知主窗口（主窗口据此回到空闲）。
// 通知必须是同步的：主窗口靠它清掉手里的预览窗指针。投递的话，消息被处理之前那边拿着的是一个
// 已经销毁的对象，这期间来的热键会用上它
void close(Preview* p) {
    const HWND owner = p->owner;
    destroy(p);
    SendMessageW(owner, app::kMsgPreviewClosed, 0, 0);
}

LRESULT CALLBACK previewProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    Preview* p = (Preview*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    switch (msg) {
        case WM_ERASEBKGND:
            return 1;  // 整个窗口在 WM_PAINT 里一次画完，翻帧时不闪
        case WM_PAINT: {
            PAINTSTRUCT paint = {};
            HDC dc = BeginPaint(hwnd, &paint);
            if (p) paintPreview(p, dc, paint.rcPaint);
            EndPaint(hwnd, &paint);
            return 0;
        }
        case WM_PRINTCLIENT: {  // 调用方给了 DC（PrintWindow、图元文件都行）：把客户区画到它上面
            RECT client = {};
            GetClientRect(hwnd, &client);
            if (p) paintPreview(p, (HDC)wParam, client);
            return 0;
        }
        case WM_CTLCOLORSTATIC: {  // 信息、路径两个静态文字控件的字色和底色：信息是 ink2（写着出错的原因时是 recText），
                                  // 路径是 ink3。都压在窗口色的底上
            const HWND control = (HWND)lParam;
            const theme::Palette& palette = theme::colors();
            COLORREF color = palette.ink2;
            if (p && control == p->pathLabel) color = palette.ink3;
            if (p && control == p->meta && p->noteIsError) color = palette.recText;
            SetBkMode((HDC)wParam, TRANSPARENT);
            SetTextColor((HDC)wParam, color);
            return (LRESULT)theme::solidBrush(palette.window);
        }
        case WM_COMMAND:  // 按钮被点：复制、重录、打开文件夹都在主窗口那边处理
            if (p) PostMessageW(p->owner, WM_COMMAND, MAKEWPARAM(LOWORD(wParam), BN_CLICKED), (LPARAM)hwnd);
            return 0;
        case WM_SIZE:  // 拉伸、最大化、还原：按现在的客户区重排（最小化时客户区是 0 × 0，不用管）
            if (p && wParam != SIZE_MINIMIZED) arrange(p);
            return 0;
        case WM_GETMINMAXINFO: {  // 拉伸的下限。最大化时的大小、位置先让系统按窗口所在的显示器算好
            const LRESULT result = DefWindowProcW(hwnd, msg, wParam, lParam);
            detail::minimumTrackSize(hwnd, false, &((MINMAXINFO*)lParam)->ptMinTrackSize);
            return result;
        }
        case WM_TIMER:
            if (wParam == kTimerAutoClose) {
                KillTimer(hwnd, kTimerAutoClose);
                if (p) close(p);  // 复制成功之后自动关窗
                return 0;
            }
            if (wParam == kTimerPlay && p) advance(p);
            return 0;
        case WM_KEYDOWN:
            if (wParam == VK_ESCAPE && p) close(p);  // Esc 关预览，文件保留
            return 0;
        case WM_CLOSE:
            if (p) close(p);
            return 0;
        case WM_DPICHANGED:  // 挪到了缩放比例不同的显示器上：按新的 DPI 重排，位置不动
            if (p) {
                if (IsZoomed(hwnd)) {  // 最大化着的：大小由系统按新的显示器定（它给了新的矩形），只重排
                    const RECT* suggested = (const RECT*)lParam;
                    SetWindowPos(hwnd, nullptr, suggested->left, suggested->top, suggested->right - suggested->left,
                                 suggested->bottom - suggested->top, SWP_NOZORDER | SWP_NOACTIVATE);
                    arrange(p);
                } else {
                    layout(p, false);
                }
            }
            return 0;
        default:
            return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
}

// 刚打开、换了显示器时定窗口大小：画面放得下就 1:1，放不下等比缩到显示器工作区的 80%（高的那份扣掉画面下面那些）；
// 窗口 = 画面 + 下面那些，不到最窄就取最窄（画面居中，左右是黑的）。之后窗口被拉开、最大化时不再走这里，由 arrange
// 按客户区重算。center 为真（刚打开）时在 region 所在显示器的工作区居中；为假（换了一块缩放比例不同的显示器）时
// 左上角保持不动（见 preview::detail::placeWindow）
void layout(Preview* p, bool center) {
    if (!center && IsZoomed(p->window)) {  // 最大化着的换了显示器：大小不归我们定，只重排
        arrange(p);
        return;
    }
    RECT window = {};
    GetWindowRect(p->window, &window);
    MONITORINFO monitor = {};
    util::monitorFromRect(center ? p->region : window, &monitor);
    const int workWidth = monitor.rcWork.right - monitor.rcWork.left;
    const int workHeight = monitor.rcWork.bottom - monitor.rcWork.top;
    // 放不下就等比缩到显示器工作区的 80%（高的那份扣掉画面下面那些）
    const int maxWidth = workWidth * 4 / 5;
    const int maxHeight = workHeight * 4 / 5 - detail::belowHeight(p->window, false);
    const int sourceWidth = p->image ? p->imageWidth : scaled(p, detail::kPlaceholderWidth96);
    const int sourceHeight = p->image ? p->imageHeight : scaled(p, detail::kPlaceholderHeight96);
    util::fitInside(sourceWidth, sourceHeight, maxWidth, maxHeight, &p->showWidth, &p->showHeight);
    const int minimum = scaled(p, detail::kMinimumWidth96);
    const int clientWidth = p->showWidth > minimum ? p->showWidth : minimum;  // 宽：就是画面的宽，不到最窄取最窄（画面居中，左右是黑的）
    // 高：画面、画面下面那些（里面的最后一项就是下边距）。arrange 里画面区的高度也是这么算的，
    // 两边一致，刚打开时画面才正好 1:1、画面区正好是画面那么大
    const int clientHeight = p->showHeight + detail::belowHeight(p->window, false);
    detail::placeWindow(p->window, p->region, clientWidth, clientHeight, center);
    arrange(p);
}

// 按现在的客户区排（刚打开、每一次 WM_SIZE 都走这里）：画面区是客户区最上面的一整条——顶边到画面下面那些的上面（画面下面那些里
// 已经含了底边距，别再扣一次），左右通到窗口两边，底是黑的；画面等比缩放到刚好放进去（比原来小就缩小，大就放大），
// 在画面区里居中；解不开时的占位块只缩小、不放大。下面几行从底边往上排，底边距一定是 12：路径、信息、工具条
void arrange(Preview* p) {
    RECT client = {};
    GetClientRect(p->window, &client);
    const int margin = scaled(p, detail::kMargin96);
    const int lineHeight = scaled(p, detail::kLineHeight96);
    const int innerWidth = client.right - client.left;  // 画面区通到窗口两边
    const int areaHeight = client.bottom - detail::belowHeight(p->window, false);
    const int sourceWidth = p->image ? p->imageWidth : scaled(p, detail::kPlaceholderWidth96);
    const int sourceHeight = p->image ? p->imageHeight : scaled(p, detail::kPlaceholderHeight96);
    if (p->image) {
        util::fitArea(sourceWidth, sourceHeight, innerWidth, areaHeight, &p->showWidth, &p->showHeight);
    } else {
        util::fitInside(sourceWidth, sourceHeight, innerWidth, areaHeight, &p->showWidth, &p->showHeight);
    }
    const int imageLeft = client.left + (innerWidth - p->showWidth) / 2;
    const int imageTop = client.top + (areaHeight - p->showHeight) / 2;
    p->imageRect = RECT{imageLeft, imageTop, imageLeft + p->showWidth, imageTop + p->showHeight};

    int y = client.bottom - margin;
    y -= lineHeight;
    MoveWindow(p->pathLabel, margin, y, innerWidth - margin * 2, lineHeight, TRUE);
    y -= lineHeight + scaled(p, 2);
    MoveWindow(p->meta, margin, y, innerWidth - margin * 2, lineHeight, TRUE);
    y -= scaled(p, detail::kRowHeight96) + scaled(p, 6);
    p->toolsTop = y;
    layoutButtons(p);
    prepareShowBuffer(p);  // 显示尺寸可能变了：按它准备窗口上要贴的位图
    InvalidateRect(p->window, nullptr, FALSE);  // 画面挪了地方、变了大小：旧位置上的那一块要重画
}

void layoutButtons(Preview* p) {
    HWND buttons[3] = {p->copyButton, p->reRecordButton, p->folderButton};
    detail::layoutButtonRow(p->window, buttons, scaled(p, detail::kMargin96), p->toolsTop);
}

}  // namespace

Preview* show(HWND owner, const wchar_t* path, RECT region, int fps, CopyState copy, const wchar_t* note) {
    destroy(g_preview);  // 同一时刻只开一个预览（视频的播放器也算）
    if (!path || !path[0]) return nullptr;
    if (detail::isVideoPath(path)) {  // 视频：开播放器。给主窗口的是上面那个固定的把手
        g_videoHandle.video = player::show(owner, path, region, copy, note);
        if (!g_videoHandle.video) return nullptr;
        g_preview = &g_videoHandle;
        return &g_videoHandle;
    }
    Preview* p = util::construct<Preview>();
    if (!p) return nullptr;
    p->owner = owner;
    p->region = region;
    wcsncpy_s(p->path, path, _TRUNCATE);  // 热刷新换标题要用文件名
    p->fps = fps;
    WNDCLASSEXW cls = {};
    cls.cbSize = sizeof(cls);
    cls.lpfnWndProc = &previewProc;
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    cls.hbrBackground = nullptr;  // 自己画
    cls.lpszClassName = kPreviewClass;
    detail::setProgramIcon(&cls);  // 以前没设，标题栏左上角、任务栏上都没有程序的图标
    RegisterClassExW(&cls);  // 已经注册过会失败，无所谓

    wchar_t title[MAX_PATH + 32] = {};
    formatTitle(path, title, MAX_PATH + 32);
    MONITORINFO monitor = {};
    if (!util::monitorFromRect(region, &monitor)) {
        util::destroy(p);
        return nullptr;
    }
    // 先在这块显示器上建一个空窗口：之后才知道该按多大的 DPI 排版
    p->window = CreateWindowExW(detail::kWindowExStyle, kPreviewClass, title, detail::kWindowStyle,
                                monitor.rcWork.left, monitor.rcWork.top, 0, 0, owner, nullptr, cls.hInstance, nullptr);
    if (!p->window) {
        util::destroy(p);
        return nullptr;
    }
    SetWindowLongPtrW(p->window, GWLP_USERDATA, (LONG_PTR)p);
    g_preview = p;

    // 解码。解不开（文件被改动、太大）时窗口照样打开：复制和打开文件夹还能用
    const gifdec::Status status = gifdec::open(path, &p->image);
    p->decodeStatus = status;  // 状态留着：热刷新时按当前语言重排解不开的原因
    if (status != gifdec::Status::Ok) {
        char log[256] = {};
        snprintf(log, sizeof(log), "preview: cannot decode the file (%s)", gifdec::statusMessage(status));
        util::logPrint(log);
        formatDecodeNote(p);  // 写在信息行上，红字
    } else {
        p->imageWidth = gifdec::width(p->image);
        p->imageHeight = gifdec::height(p->image);
        HDC screenDc = GetDC(nullptr);
        p->memoryDc = CreateCompatibleDC(screenDc);
        BITMAPINFO info = {};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = p->imageWidth;
        info.bmiHeader.biHeight = -p->imageHeight;  // 负数表示自上而下
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        void* bits = nullptr;
        p->bitmap = p->memoryDc
                        ? CreateDIBSection(p->memoryDc, &info, DIB_RGB_COLORS, &bits, nullptr, 0)
                        : nullptr;
        ReleaseDC(nullptr, screenDc);
        if (p->bitmap && bits) {
            p->oldBitmap = SelectObject(p->memoryDc, p->bitmap);
            p->canvas = (unsigned char*)bits;
            gifdec::renderFrame(p->image, 0, p->canvas);
        } else {  // 画布建不出来：也当作无法预览
            releaseCanvas(p);
            gifdec::close(p->image);
            p->image = nullptr;
        }
    }
    WIN32_FILE_ATTRIBUTE_DATA attributes = {};
    p->fileBytes = GetFileAttributesExW(path, GetFileExInfoStandard, &attributes)
                       ? (((unsigned long long)attributes.nFileSizeHigh << 32) | attributes.nFileSizeLow)
                       : 0;
    formatMeta(p);  // 元信息那一行按当前语言排

    HFONT font = util::messageFont(GetDpiForWindow(p->window));
    p->meta = detail::addChild(p->window, L"STATIC", p->metaText, SS_LEFT | SS_NOPREFIX, InfoMeta, font);
    // 完整的路径交给控件，过长时由它自己在中间加省略号（SS_PATHELLIPSIS）：永远只有一行，文件名留到最后。
    // 别按字符数先省略一次：省略之后还是比一行宽的话，STATIC 会折到第二行、被控件的高度裁掉
    p->pathLabel =
        detail::addChild(p->window, L"STATIC", path, SS_LEFT | SS_NOPREFIX | SS_PATHELLIPSIS, InfoPath, font);
    p->copyButton = detail::addChild(p->window, L"BUTTON", i18n::tr(i18n::Id::PreviewCopy),
                                     WS_TABSTOP | BS_PUSHBUTTON, app::CmdPreviewCopy, font);
    p->reRecordButton = detail::addChild(p->window, L"BUTTON", i18n::tr(i18n::Id::PreviewReRecord),
                                         WS_TABSTOP | BS_PUSHBUTTON, app::CmdPreviewReRecord, font);
    p->folderButton = detail::addChild(p->window, L"BUTTON", i18n::tr(i18n::Id::PreviewOpenFolder),
                                       WS_TABSTOP | BS_PUSHBUTTON, app::CmdPreviewOpenFolder, font);
    if (!p->meta || !p->pathLabel || !p->copyButton || !p->reRecordButton || !p->folderButton) {
        destroy(p);
        return nullptr;
    }
    // 清新风格的按钮：工具条上三个是图标按钮（「复制」在复制成功之后是对勾，见 setCopyState）。Direct2D 用不了时
    // styleButton 返回 false，按钮保持系统自己的样子（窗口文字留着就是给它的）
    const HWND tools[3] = {p->copyButton, p->reRecordButton, p->folderButton};
    if (theme::available()) {
        p->icons[0] = detail::ToolIcon{app::CmdPreviewCopy, &p->copy};
        p->icons[1] = detail::ToolIcon{app::CmdPreviewReRecord, nullptr};
        p->icons[2] = detail::ToolIcon{app::CmdPreviewOpenFolder, nullptr};
        for (int i = 0; i < 3; ++i) {
            theme::styleButton(tools[i], theme::Kind::Ghost, &detail::paintToolButton, &p->icons[i]);
        }
    }
    // 鼠标停上去的小提示：「复制」「重录」「打开文件夹」
    p->tips = detail::createToolTips(p->window, tools, 3);
    layout(p, true);
    setCopyState(p, copy);  // 「复制」的文字和样子（自动复制模式下已经不是「复制」）。它也写信息行
    ShowWindow(p->window, SW_SHOW);
    SetTimer(p->window, kTimerPlay, kPlayTimerMs, nullptr);
    p->nextFrameTick = GetTickCount64() + (p->image ? gifdec::frameDelayMs(p->image, 0) : 0);
    // 尽量放到前台；系统不让的话闪烁标题提醒
    if (!SetForegroundWindow(p->window)) FlashWindow(p->window, TRUE);
    return p;
}

void destroy(Preview* p) {
    if (!p) return;
    if (g_preview == p) g_preview = nullptr;
    if (p->video) {  // 视频：收掉播放器。它不会通知 owner（同 GIF 预览窗的 destroy）
        player::destroy(p->video);
        return;
    }
    if (!p->window) return;  // 视频的那个把手，播放器已经收掉了
    if (IsWindow(p->window)) DestroyWindow(p->window);
    releaseCanvas(p);
    gifdec::close(p->image);
    util::destroy(p);
}

void setCopied(Preview* p, bool byUser) {
    if (!p) return;
    if (p->video) {  // 视频：转给播放器
        player::setCopied(p->video, byUser);
        return;
    }
    if (!p->window) return;  // 视频的那个把手，播放器已经收掉了
    setCopyState(p, CopyState::Copied);
    // 用户自己点的「复制」：成功就关窗，省一步操作。自动复制模式不算，窗口照常留着
    if (byUser) SetTimer(p->window, kTimerAutoClose, kAutoCloseMs, nullptr);
}

void setCopyFailed(Preview* p) {
    if (!p) return;
    if (p->video) {
        player::setCopyFailed(p->video);
        return;
    }
    if (!p->window) return;
    setCopyState(p, CopyState::Failed);
}

void refreshLanguage(Preview* p, const wchar_t* note) {
    if (!p) return;
    if (p->video) {  // 视频：转给播放器（先看 video 再看 window：视频的把手 window 是空的）
        player::refreshLanguage(p->video, note);
        return;
    }
    if (!p->window || !IsWindow(p->window)) return;  // 视频的那个把手，播放器已经收掉了
    updateTexts(p);
}

void waitForPlayer(DWORD timeoutMs) {
    player::waitForDecoder(timeoutMs);
}

}  // namespace preview
