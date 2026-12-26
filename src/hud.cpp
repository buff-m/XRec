// 录制条（设计文档 4.2）：一张白色的圆角卡片。左边是状态（红点加时间 / 进度 / 感叹号加一行字），右边是按钮。
// 它是逐像素 alpha 的分层窗口：四个拐角是透明的，点拐角会落到下面的窗口上。
#include "hud.h"

#include <stdio.h>
#include <string.h>
#include <windowsx.h>

#include "app.h"
#include "i18n.h"
#include "theme.h"
#include "util.h"

namespace hud {

enum class Mode { Recording, Paused, Encoding, Failed, Message };

struct Hud {
    HWND window = nullptr;
    HWND owner = nullptr;
    Mode mode = Mode::Recording;
    wchar_t text[160] = {};    // 显示的那一行（窗口文字就是它，测试直接读）；英文的长一点也放得下
    wchar_t elapsed[16] = {};  // 录制中 / 已暂停：进行到多久了（00:12），用 14 像素粗体单独画在状态后面
    int percent = 0;           // 生成中：百分之几
    bool canPause = false;     // 录制中：能不能暂停（GIF 和视频都能）
    bool layered = false;      // 分层窗口（Direct2D 能用）。用不了时是普通的不透明窗口，画法退回朴素的 GDI
    bool discardArmed = false;  // 「放弃」已经点过一次，正在等「确认放弃」
    bool defaultFailedText = false;  // 失败那一行是不是默认的「GIF 生成失败」（语言切换后要按新语言重算；
                                     // 调用方给的文字（视频保存失败）原样留着，不跟着换
    int pressedIndex = -1;      // 正被按着的按钮的下标；-1 表示没有
    int pressedCommand = 0;     // 按下那一刻这个按钮对应的命令：中途换了状态、按钮换了含义，也按按下的算
    RECT pressedRect = {};      // 按下那一刻它在客户区里的位置
    int hoverIndex = -1;        // 鼠标正停在哪个按钮上；-1 表示没有
    bool trackingMouse = false;  // 已经请系统在鼠标离开窗口时通知一声（TrackMouseEvent）
    RECT icon = {};     // 左边的红点 / 暂停的小图标 / 感叹号
    RECT textRect = {};
    RECT timeRect = {};
    RECT progress = {};  // 生成中的细进度条
    RECT buttons[3] = {};
    int commands[3] = {};  // 每个按钮对应的命令 ID；下标超出按钮个数时无意义
    bool hiddenForCapture = false;
};

namespace {

constexpr wchar_t kHudClass[] = L"xrec_Hud";
constexpr UINT_PTR kTimerDiscard = 1;  // 「确认放弃」等多久变回「放弃」
constexpr int kDiscardResetMs = 3000;

LRESULT CALLBACK hudProc(HWND, UINT, WPARAM, LPARAM);

int scaled(const Hud* hud, int value) {
    return MulDiv(value, (int)GetDpiForWindow(hud->window), 96);
}

int textWidth(const Hud* hud, const wchar_t* text, theme::Font font) {
    return theme::measure(text, -1, font, GetDpiForWindow(hud->window)).width;
}

// 当前状态下有哪些按钮（下标 0 在左）。返回按钮个数
int buttonsOf(const Hud* hud, int commands[3], const wchar_t* labels[3]) {
    const wchar_t* const discard =
        hud->discardArmed ? i18n::tr(i18n::Id::HudBtnConfirmDiscard) : i18n::tr(i18n::Id::HudBtnDiscard);
    if (hud->mode == Mode::Recording && hud->canPause) {
        commands[0] = app::CmdHudPause;
        labels[0] = i18n::tr(i18n::Id::HudBtnPause);
        commands[1] = app::CmdHudStop;
        labels[1] = i18n::tr(i18n::Id::HudBtnStop);
        commands[2] = app::CmdHudDiscard;
        labels[2] = discard;
        return 3;
    }
    if (hud->mode == Mode::Paused) {
        commands[0] = app::CmdHudPause;
        labels[0] = i18n::tr(i18n::Id::HudBtnResume);
        commands[1] = app::CmdHudStop;
        labels[1] = i18n::tr(i18n::Id::HudBtnStop);
        commands[2] = app::CmdHudDiscard;
        labels[2] = discard;
        return 3;
    }
    if (hud->mode == Mode::Recording) {
        commands[0] = app::CmdHudStop;
        labels[0] = i18n::tr(i18n::Id::HudBtnStop);
        commands[1] = app::CmdHudDiscard;
        labels[1] = discard;
        return 2;
    }
    if (hud->mode == Mode::Failed) {
        commands[0] = app::CmdHudRetry;
        labels[0] = i18n::tr(i18n::Id::HudBtnRetry);
        commands[1] = app::CmdHudDiscard;
        labels[1] = discard;
        return 2;
    }
    return 0;
}

// 按钮的样子：「暂停 / 继续」是次要按钮，「结束」「换个位置重试…」是主要按钮，「放弃」是幽灵按钮，
// 点过一次变成红色的「确认放弃」
theme::Kind kindOf(const Hud* hud, int command) {
    if (command == app::CmdHudDiscard) return hud->discardArmed ? theme::Kind::Danger : theme::Kind::Ghost;
    if (command == app::CmdHudPause) return theme::Kind::Secondary;
    return theme::Kind::Primary;
}

int buttonAt(const Hud* hud, POINT point) {
    int commands[3] = {};
    const wchar_t* labels[3] = {};
    const int count = buttonsOf(hud, commands, labels);
    for (int i = 0; i < count; ++i) {
        if (PtInRect(&hud->buttons[i], point)) return i;
    }
    return -1;
}

// 录制中 / 已暂停：文字是「状态 + 时间」，时间是 14 像素粗体、单独画在状态两个字后面。别的状态没有
const wchar_t* stateLabel(Mode mode) {
    if (mode == Mode::Recording) return i18n::tr(i18n::Id::HudStateRecording);
    if (mode == Mode::Paused) return i18n::tr(i18n::Id::HudStatePaused);
    return nullptr;
}

// 文字之前那一段的宽度（不含左内边距 14）：录制中和已暂停是 9 像素的小图标（红点 / 两条竖条），失败是
// 直径 16 的感叹号，生成中和提示是 6 像素的留白；后面都跟一个间隙
int leadingWidth(const Hud* hud) {
    const int icon = hud->mode == Mode::Failed ? 16 : stateLabel(hud->mode) ? 9 : 6;
    return scaled(hud, icon + 6);
}

// 文字那一块要留多宽。录制中 / 已暂停的时间是 14 像素粗体、单独画在状态后面；时间变长（00:09 → 00:10）时
// 整条不抖动：按「000:00」的宽度留位
int textRoom(const Hud* hud) {
    int room = textWidth(hud, hud->text, theme::Font::Body);
    const wchar_t* label = stateLabel(hud->mode);
    if (label) {
        const int pieces = textWidth(hud, label, theme::Font::Body) + scaled(hud, 6 + 2) +
                           textWidth(hud, L"000:00", theme::Font::LargeBold);
        if (pieces > room) room = pieces;
    }
    return room;
}

// 细进度条的底色（#E6EAEE，未列入色板）；高对比度下用 track
COLORREF progressBase(const theme::Palette& palette) {
    return theme::highContrast() ? palette.track : RGB(0xE6, 0xEA, 0xEE);
}

// 按当前状态定宽度、排各个元素。窗口的左边不动；右边超出屏幕时整体往左挪。
void layout(Hud* hud) {
    const int gap = scaled(hud, 6);
    const int height = scaled(hud, 44);
    const int leading = scaled(hud, 14) + leadingWidth(hud);
    int commands[3] = {};
    const wchar_t* labels[3] = {};
    const int count = buttonsOf(hud, commands, labels);
    int widths[3] = {};
    int buttonsWidth = 0;
    for (int i = 0; i < count; ++i) {
        widths[i] = textWidth(hud, labels[i], theme::Font::Body) + scaled(hud, 24);  // 文字左右各留 12
        buttonsWidth += widths[i] + (i ? gap : 0);
    }
    const int trailing = hud->mode == Mode::Encoding ? scaled(hud, 84) : buttonsWidth;  // 右边那一段：按钮，或者细进度条
    int width = leading + textRoom(hud) + (trailing ? gap + trailing : 0) + scaled(hud, 6);
    const int minimum = scaled(hud, 300);
    if (width < minimum) width = minimum;

    RECT window = {};
    GetWindowRect(hud->window, &window);
    MONITORINFO monitor = {};
    util::monitorFromRect(window, &monitor);
    if (window.left + width > monitor.rcWork.right) window.left = monitor.rcWork.right - width;
    if (window.left < monitor.rcWork.left) window.left = monitor.rcWork.left;
    SetWindowPos(hud->window, nullptr, window.left, window.top, width, height,
                 SWP_NOZORDER | SWP_NOACTIVATE);

    hud->icon = {};
    if (stateLabel(hud->mode) || hud->mode == Mode::Failed) {
        const int size = scaled(hud, hud->mode == Mode::Failed ? 16 : 9);
        hud->icon = RECT{scaled(hud, 14), (height - size) / 2, scaled(hud, 14) + size, (height + size) / 2};
    }
    hud->textRect = RECT{leading, 0, leading + textRoom(hud), height};
    hud->timeRect = {};
    const wchar_t* label = stateLabel(hud->mode);
    if (label) {
        const int left = leading + textWidth(hud, label, theme::Font::Body) + scaled(hud, 6 + 2);
        hud->timeRect = RECT{left, 0, hud->textRect.right, height};
    }
    hud->progress = {};
    if (hud->mode == Mode::Encoding) {
        const int bar = scaled(hud, 84);
        const int thick = scaled(hud, 4);
        hud->progress = RECT{width - scaled(hud, 6) - bar, (height - thick) / 2, width - scaled(hud, 6),
                             (height + thick) / 2};
    }
    const int buttonHeight = scaled(hud, 26);
    int x = width - scaled(hud, 6) - buttonsWidth;
    for (int i = 0; i < count; ++i) {
        hud->buttons[i] = RECT{x, (height - buttonHeight) / 2, x + widths[i], (height + buttonHeight) / 2};
        hud->commands[i] = commands[i];
        x += widths[i] + gap;
    }
    hud->hoverIndex = -1;  // 按钮换了位置：等下一次鼠标移动再重新看它停在哪
    InvalidateRect(hud->window, nullptr, FALSE);
}

// 把整张卡片画到画布上（坐标按整个客户区算）。Direct2D 用不了时走不到这里，见 paintPlain
void drawCard(Hud* hud, theme::Canvas& canvas) {
    const UINT dpi = GetDpiForWindow(hud->window);
    const theme::Palette& palette = theme::colors();
    const int unit = theme::scale(dpi, 1);
    RECT client = {};
    GetClientRect(hud->window, &client);
    canvas.fillRound(client, scaled(hud, 12), palette.card);
    canvas.strokeRound(client, scaled(hud, 12), unit, palette.floatLine);
    const wchar_t* label = stateLabel(hud->mode);
    if (hud->mode == Mode::Recording) {
        canvas.fillEllipse(hud->icon, palette.rec);
    } else if (hud->mode == Mode::Paused) {
        // 「暂停」的小图标：并排两条短竖条，占满 9 像素的方框（等宽、左右对称，位置由 util::pauseBars 算）
        RECT first = {};
        RECT second = {};
        util::pauseBars(hud->icon, &first, &second);
        canvas.fillRect(first, palette.accent);
        canvas.fillRect(second, palette.accent);
    } else if (hud->mode == Mode::Failed) {
        canvas.fillEllipse(hud->icon, palette.rec);
        canvas.text(L"!", -1, hud->icon, theme::Font::BodyBold, palette.onAccent, theme::Align::Center);
    }
    if (label) {
        canvas.text(label, -1, RECT{hud->textRect.left, 0, hud->timeRect.left, client.bottom},
                    theme::Font::Body, palette.ink);
        canvas.text(hud->elapsed, -1, hud->timeRect, theme::Font::LargeBold, palette.ink);
    } else {
        canvas.text(hud->text, -1, hud->textRect, theme::Font::Body, palette.ink);
    }
    if (hud->mode == Mode::Encoding) {
        canvas.fillRound(hud->progress, scaled(hud, 2), progressBase(palette));
        canvas.clipTo(hud->progress);  // 填的那一段两头是齐的，被轨道的圆角裁掉
        canvas.fillRect(RECT{hud->progress.left, hud->progress.top,
                             hud->progress.left + scaled(hud, 84) * hud->percent / 100, hud->progress.bottom},
                        palette.accent);
        canvas.unclip();
    }
    int commands[3] = {};
    const wchar_t* labels[3] = {};
    const int count = buttonsOf(hud, commands, labels);
    for (int i = 0; i < count; ++i) {
        theme::ButtonState state = {};
        state.pressed = hud->pressedIndex == i;
        state.enabled = true;
        state.hover = hud->hoverIndex == i;
        theme::drawStandardButton(canvas, hud->buttons[i], kindOf(hud, commands[i]), labels[i], -1, state, dpi);
    }
}

// Direct2D 用不了的时候（或者要画的 DC 是图元文件）：平涂的矩形加文字，没有圆角
void paintPlain(Hud* hud, HDC dc) {
    RECT client = {};
    GetClientRect(hud->window, &client);
    const theme::Palette& palette = theme::colors();
    const UINT dpi = GetDpiForWindow(hud->window);
    const int unit = theme::scale(dpi, 1);
    const UINT flags = DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS;
    const HFONT font = util::messageFont(dpi);
    const HFONT bold = util::messageFont(dpi, 14, true);  // 只有录制中 / 已暂停的时间用（状态是常规字）
    FillRect(dc, &client, theme::solidBrush(palette.card));
    FrameRect(dc, &client, theme::solidBrush(palette.floatLine));
    SetBkMode(dc, TRANSPARENT);
    HGDIOBJ oldFont = font ? SelectObject(dc, font) : nullptr;
    if (hud->mode == Mode::Recording || hud->mode == Mode::Failed) {
        HGDIOBJ oldBrush = SelectObject(dc, theme::solidBrush(palette.rec));
        // DC 默认的笔是黑色的：不换成空笔，圆会带一圈黑边
        HGDIOBJ oldPen = SelectObject(dc, GetStockObject(NULL_PEN));
        Ellipse(dc, hud->icon.left, hud->icon.top, hud->icon.right + unit, hud->icon.bottom + unit);
        SelectObject(dc, oldPen);
        SelectObject(dc, oldBrush);
    }
    if (hud->mode == Mode::Failed) {  // 红圆里白色的「!」
        SetTextColor(dc, palette.onAccent);
        RECT mark = hud->icon;
        DrawTextW(dc, L"!", -1, &mark, DT_CENTER | flags);
    }
    if (hud->mode == Mode::Paused) {  // 「暂停」的小图标：并排两条短竖条，和 Direct2D 的画法一样
        RECT first = {};
        RECT second = {};
        util::pauseBars(hud->icon, &first, &second);
        FillRect(dc, &first, theme::solidBrush(palette.accent));
        FillRect(dc, &second, theme::solidBrush(palette.accent));
    }
    SetTextColor(dc, palette.ink);
    const wchar_t* label = stateLabel(hud->mode);
    if (label) {
        RECT text = RECT{hud->textRect.left, 0, hud->timeRect.left, client.bottom};
        DrawTextW(dc, label, -1, &text, DT_LEFT | flags);
        if (bold) SelectObject(dc, bold);
        RECT time = hud->timeRect;
        DrawTextW(dc, hud->elapsed, -1, &time, DT_LEFT | flags);
        if (font) SelectObject(dc, font);
    } else {
        RECT text = hud->textRect;
        DrawTextW(dc, hud->text, -1, &text, DT_LEFT | flags);
    }
    if (hud->mode == Mode::Encoding) {
        RECT filled = hud->progress;
        filled.right = filled.left + scaled(hud, 84) * hud->percent / 100;
        FillRect(dc, &hud->progress, theme::solidBrush(progressBase(palette)));
        FillRect(dc, &filled, theme::solidBrush(palette.accent));
    }
    int commands[3] = {};
    const wchar_t* labels[3] = {};
    const int count = buttonsOf(hud, commands, labels);
    for (int i = 0; i < count; ++i) {
        const theme::Look look = theme::lookFor(palette, kindOf(hud, commands[i]), hud->hoverIndex == i,
                                                hud->pressedIndex == i, true, false);
        if (look.hasFill) FillRect(dc, &hud->buttons[i], theme::solidBrush(look.fill));
        SetTextColor(dc, look.text);
        RECT button = hud->buttons[i];  // 不能叫 label：上面有状态那一行字的 label
        DrawTextW(dc, labels[i], -1, &button, DT_CENTER | flags);
    }
    if (oldFont) SelectObject(dc, oldFont);
}

// 分层窗口：整张卡片先在内存里画好，再一次交给系统。返回 false：没画成
bool repaint(Hud* hud) {
    RECT client = {};
    GetClientRect(hud->window, &client);
    return theme::paintLayered(hud->window, client.right, client.bottom, GetDpiForWindow(hud->window),
                               [&](theme::Canvas& canvas) { drawCard(hud, canvas); });
}

void paintHud(Hud* hud, HDC dc) {
    if (hud->layered) {
        if (repaint(hud)) return;
        // 分层窗口画不出来了：去掉这个样式，当成普通窗口按朴素的画法画
        SetWindowLongPtrW(hud->window, GWL_EXSTYLE, GetWindowLongPtrW(hud->window, GWL_EXSTYLE) & ~WS_EX_LAYERED);
        hud->layered = false;
    }
    paintPlain(hud, dc);
}

// 调用方（测试）要把它画到自己给的 DC 上
void printClient(Hud* hud, HDC dc) {
    RECT client = {};
    GetClientRect(hud->window, &client);
    if (hud->layered && theme::paint(dc, client, GetDpiForWindow(hud->window),
                                     [&](theme::Canvas& canvas) { drawCard(hud, canvas); })) {
        return;
    }
    paintPlain(hud, dc);
}

// 按钮被点了一下。「放弃」要连点两次：第一次只是变成「确认放弃」，3 秒内再点才真的放弃。
// 命令异步转给主窗口：处理过程中录制条可能被销毁，不能在它的窗口过程里同步做。
void click(Hud* hud, int command) {
    if (command == app::CmdHudDiscard && !hud->discardArmed) {
        hud->discardArmed = true;
        SetTimer(hud->window, kTimerDiscard, kDiscardResetMs, nullptr);
        layout(hud);  // 「放弃」变宽成「确认放弃」
        return;
    }
    if (command == app::CmdHudDiscard) {
        hud->discardArmed = false;
        KillTimer(hud->window, kTimerDiscard);
    }
    PostMessageW(hud->owner, WM_COMMAND, MAKEWPARAM(command, BN_CLICKED), (LPARAM)hud->window);
}

LRESULT CALLBACK hudProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    Hud* hud = (Hud*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    switch (msg) {
        case WM_ERASEBKGND:
            return 1;  // 整张卡片在 WM_PAINT 里一次画完
        case WM_PAINT: {
            PAINTSTRUCT paint = {};
            HDC dc = BeginPaint(hwnd, &paint);
            if (hud) paintHud(hud, dc);
            EndPaint(hwnd, &paint);
            return 0;
        }
        case WM_PRINTCLIENT:
            if (hud) printClient(hud, (HDC)wParam);
            return 0;
        case WM_COMMAND:  // 自绘按钮的点击是从 WM_LBUTTONUP 里处理的；这里是测试或者转发来的
            if (hud && LOWORD(wParam) != 0) click(hud, LOWORD(wParam));
            return 0;
        case WM_TIMER:
            if (wParam == kTimerDiscard) {
                KillTimer(hwnd, kTimerDiscard);
                resetDiscard(hud);
                return 0;
            }
            break;
        case WM_NCHITTEST: {  // 按钮以外的地方当作标题栏：能拖着走，窗口又不会被激活
            POINT point = {GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            ScreenToClient(hwnd, &point);
            return hud && buttonAt(hud, point) >= 0 ? HTCLIENT : HTCAPTION;
        }
        case WM_MOUSEMOVE: {  // 鼠标停到按钮上 / 离开按钮：按钮换悬停时的样子
            const POINT point = {GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            const int index = hud ? buttonAt(hud, point) : -1;
            if (hud && index != hud->hoverIndex) {
                hud->hoverIndex = index;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            // 第一次进来时请系统在鼠标离开窗口时通知一声（WM_MOUSELEAVE 只触发一次，所以记着有没有在等）
            if (hud && !hud->trackingMouse) {
                TRACKMOUSEEVENT track = {};
                track.cbSize = sizeof(track);
                track.dwFlags = TME_LEAVE;
                track.hwndTrack = hwnd;
                hud->trackingMouse = TrackMouseEvent(&track) != FALSE;
            }
            return 0;
        }
        case WM_MOUSELEAVE:
            if (hud) {
                hud->trackingMouse = false;
                if (hud->hoverIndex >= 0) {
                    hud->hoverIndex = -1;
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
            }
            return 0;
        case WM_LBUTTONDOWN: {
            const POINT point = {GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            const int index = hud ? buttonAt(hud, point) : -1;
            if (index >= 0) {
                hud->pressedIndex = index;
                hud->pressedCommand = hud->commands[index];
                hud->pressedRect = hud->buttons[index];
                SetCapture(hwnd);
                InvalidateRect(hwnd, &hud->buttons[index], FALSE);
            }
            return 0;
        }
        case WM_LBUTTONUP: {
            if (!hud || hud->pressedIndex < 0) return 0;
            const RECT button = hud->pressedRect;
            const int command = hud->pressedCommand;
            const POINT point = {GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            hud->pressedIndex = -1;
            ReleaseCapture();
            InvalidateRect(hwnd, &button, FALSE);
            if (PtInRect(&button, point)) click(hud, command);
            return 0;
        }
        case WM_CAPTURECHANGED:  // 拖到按钮外面松手、或者焦点被抢走：取消按下状态
            if (hud && hud->pressedIndex >= 0) {
                hud->pressedIndex = -1;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;  // 点录制条不能把目标应用的菜单、提示顶掉
        case WM_EXITSIZEMOVE:  // 拖完了：让主窗口把新位置记进设置
            if (hud) PostMessageW(hud->owner, app::kMsgHudMoved, 0, 0);
            return 0;
        case WM_DPICHANGED:  // 挪到了缩放比例不同的显示器上：按新的 DPI 重排
            if (hud) layout(hud);
            return 0;
        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

// 放到最终位置：默认在 region 所在显示器顶部居中；记过的位置还在某块显示器上时用它
void place(Hud* hud, RECT region, bool useSavedPosition, int savedX, int savedY) {
    RECT window = {};
    GetWindowRect(hud->window, &window);
    const int width = window.right - window.left;
    const int height = window.bottom - window.top;
    MONITORINFO monitor = {};
    util::monitorFromRect(region, &monitor);
    int x = monitor.rcWork.left + (monitor.rcWork.right - monitor.rcWork.left - width) / 2;
    int y = monitor.rcWork.top + scaled(hud, 12);
    if (useSavedPosition) {
        const RECT saved = RECT{savedX, savedY, savedX + width, savedY + height};
        if (MonitorFromRect(&saved, MONITOR_DEFAULTTONULL)) {  // 那块显示器还在
            x = savedX;
            y = savedY;
        }
    }
    // 别跑到屏幕外面去（拖到一半显示器被拔了之类）
    MONITORINFO target = {};
    if (util::monitorFromRect(RECT{x, y, x + width, y + height}, &target)) {
        if (x + width > target.rcWork.right) x = target.rcWork.right - width;
        if (y + height > target.rcWork.bottom) y = target.rcWork.bottom - height;
        if (x < target.rcWork.left) x = target.rcWork.left;
        if (y < target.rcWork.top) y = target.rcWork.top;
    }
    SetWindowPos(hud->window, nullptr, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

void enter(Hud* hud, Mode mode, const wchar_t* text) {
    const bool changed = hud->mode != mode;
    hud->mode = mode;
    wcsncpy_s(hud->text, text, _TRUNCATE);
    SetWindowTextW(hud->window, hud->text);  // 窗口文字就是显示的那一行，测试直接读
    if (changed) {
        hud->discardArmed = false;
        KillTimer(hud->window, kTimerDiscard);
        layout(hud);
    }
    InvalidateRect(hud->window, nullptr, FALSE);
}

}  // namespace

Hud* create(HWND owner, RECT region, bool useSavedPosition, int savedX, int savedY) {
    WNDCLASSW cls = {};
    cls.lpfnWndProc = &hudProc;
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    cls.hbrBackground = nullptr;  // 自己画背景
    cls.lpszClassName = kHudClass;
    RegisterClassW(&cls);  // 已经注册过会返回 0，无所谓

    Hud* hud = util::construct<Hud>();
    if (!hud) return nullptr;
    hud->owner = owner;
    // Direct2D 能用：逐像素 alpha 的分层窗口，四个拐角是透明的（卡片由 repaint 画好交给系统）。
    // 用不了：普通的不透明窗口，朴素的画法
    hud->layered = theme::available();
    const DWORD layered = hud->layered ? WS_EX_LAYERED : 0;
    hud->window = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE | layered, kHudClass,
                                  nullptr, WS_POPUP, 0, 0, 0, 0, owner, nullptr, cls.hInstance, nullptr);
    if (!hud->window) {
        util::destroy(hud);
        return nullptr;
    }
    SetWindowLongPtrW(hud->window, GWLP_USERDATA, (LONG_PTR)hud);
    // 先放到 region 所在的显示器上，之后才知道该用多大的 DPI
    MONITORINFO monitor = {};
    util::monitorFromRect(region, &monitor);
    SetWindowPos(hud->window, nullptr, monitor.rcWork.left, monitor.rcWork.top, 0, 0,
                 SWP_NOZORDER | SWP_NOACTIVATE);
    layout(hud);
    place(hud, region, useSavedPosition, savedX, savedY);
    ShowWindow(hud->window, SW_SHOWNOACTIVATE);
    // 分层窗口刚显示出来的时候系统不发 WM_PAINT（它的内容不是系统画的）：这里先画一次，否则一直是透明的
    if (hud->layered) repaint(hud);
    return hud;
}

void setCaptureExcluded(Hud* hud, bool excluded) {
    if (!hud || !hud->window || !IsWindow(hud->window)) return;
    if (excluded) {
        if (!util::setCaptureExcluded(hud->window, true)) {
            util::logPrint("hud: cannot exclude the recording bar from capture; hiding during recording");
            ShowWindow(hud->window, SW_HIDE);
            hud->hiddenForCapture = true;
        }
    } else {
        util::setCaptureExcluded(hud->window, false);
        if (hud->hiddenForCapture) {
            hud->hiddenForCapture = false;
            ShowWindow(hud->window, SW_SHOWNOACTIVATE);
            if (hud->layered) repaint(hud);
        }
    }
}

void destroy(Hud* hud) {
    if (!hud) return;
    if (hud->window && IsWindow(hud->window)) DestroyWindow(hud->window);
    util::destroy(hud);
}

void setRecording(Hud* hud, const wchar_t* elapsed, bool canPause) {
    if (!hud) return;
    // 一直在录制中、只是换了能不能暂停（同一条录制条先按 GIF、再按视频设置，或者反过来——只有用例这么做；
    // 程序里每一段录制都新建录制条）：mode 没换，enter 不会重排，按钮的个数却变了，这里记下来补一次
    const bool relayout = hud->mode == Mode::Recording && hud->canPause != canPause;
    hud->canPause = canPause;
    wchar_t text[160] = {};
    i18n::format(text, 160, i18n::Id::HudTextRecording, elapsed);
    // refreshLanguage 会把 hud->elapsed 自己传进来：同一块缓冲不允许自己拷给自己
    if (elapsed != hud->elapsed) wcsncpy_s(hud->elapsed, elapsed, _TRUNCATE);
    enter(hud, Mode::Recording, text);
    if (relayout) layout(hud);
}

void setPaused(Hud* hud, const wchar_t* elapsed) {
    if (!hud) return;
    wchar_t text[160] = {};
    i18n::format(text, 160, i18n::Id::HudTextPaused, elapsed);
    // 同 setRecording：refreshLanguage 传进来的是 hud->elapsed 自己
    if (elapsed != hud->elapsed) wcsncpy_s(hud->elapsed, elapsed, _TRUNCATE);
    enter(hud, Mode::Paused, text);
}

void setEncoding(Hud* hud, int percent) {
    if (!hud) return;
    percent = percent < 0 ? 0 : percent > 100 ? 100 : percent;  // 文字和进度条用同一个数
    wchar_t text[160] = {};
    i18n::format(text, 160, i18n::Id::HudTextEncoding, percent);
    hud->percent = percent;
    enter(hud, Mode::Encoding, text);
}

void setFailed(Hud* hud, const wchar_t* text) {
    if (!hud) return;
    hud->defaultFailedText = false;  // 调用方给的文字：语言切换时不覆盖
    enter(hud, Mode::Failed, text);
}

void setFailed(Hud* hud) {
    if (!hud) return;
    hud->defaultFailedText = true;  // 默认文案：语言切换时按新语言重算
    enter(hud, Mode::Failed, i18n::tr(i18n::Id::HudGifEncodeFailed));
}

void setMessage(Hud* hud, const wchar_t* text) {
    if (hud) enter(hud, Mode::Message, text);
}

void resetDiscard(Hud* hud) {
    if (!hud || !hud->discardArmed) return;
    hud->discardArmed = false;
    KillTimer(hud->window, kTimerDiscard);
    layout(hud);
}

void refreshLanguage(Hud* hud) {
    if (!hud || !hud->window) return;
    if (hud->mode == Mode::Recording) {
        setRecording(hud, hud->elapsed, hud->canPause);
    } else if (hud->mode == Mode::Paused) {
        setPaused(hud, hud->elapsed);
    } else if (hud->mode == Mode::Encoding) {
        setEncoding(hud, hud->percent);
    } else if (hud->mode == Mode::Failed && hud->defaultFailedText) {
        setFailed(hud);  // 默认文案：按新语言重算
    } else {
        // 其余模式（自定义失败文案或 Message）：文案原样留着，至少重排重画按钮（按钮的文字随语言变）
        layout(hud);
        repaint(hud);
    }
}

POINT position(const Hud* hud) {
    RECT window = {};
    if (hud) GetWindowRect(hud->window, &window);
    return POINT{window.left, window.top};
}

}  // namespace hud
