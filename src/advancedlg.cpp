// 「视频高级设置」小窗（设计文档 5.1）：目标码率、码率上限、关键帧间隔、编码器四个值。
// 按「保存」且四个值都合法才生效；哪条不对就在留出来的那一行里写红字，小窗不关。
// 取消、Esc、关窗什么都不改。主窗口的「高级…」按钮是后面的任务接的，这里只管小窗自己。
#include "advancedlg.h"

#include <commctrl.h>

#include "i18n.h"
#include "theme.h"
#include "util.h"

namespace advancedlg {

// 小窗的全部状态。窗口过程按它工作；窗口销毁的时候（WM_NCDESTROY）释放
struct Dialog {
    HWND window = nullptr;
    HWND introLabel = nullptr;  // 顶上的说明（两行）。换 DPI 重排时它也要跟着走
    HWND edits[3] = {};    // 三个数字编辑框
    HWND spins[3] = {};    // 三个编辑框右边的上下按钮
    HWND errorLabel = nullptr;
    HFONT font = nullptr;  // 由 util::messageFont 统一保管，不需要销毁
    Values current = {};   // 打开时的四个值；取消或者没保存就关了，照原样留在 outcome 里
    Outcome* outcome = nullptr;
};

namespace {

// 小窗内部的控件 ID：说明、三行的标签和单位、三个上下按钮。
// 头文件里的枚举是测试要认的那些（编辑框、单选、出错行、两个按钮），这些只在小窗内部用
constexpr int kIdIntro = 110;
constexpr int kIdLabel0 = 111;  // 四行的标签：111、112、113、114（第四行是「编码器」）
constexpr int kIdUnit0 = 115;   // 三行的单位：115、116、117
constexpr int kIdSpin0 = 118;   // 三个上下按钮：118、119、120

// 上下按钮一步多少：两个码率是 500（0.5 Mbit/s 一档，kbit/s），间隔是 1（秒）。
// 参数是 UINT_PTR：WM_NOTIFY 给的 idFrom 就是这个类型
int spinStep(UINT_PTR controlId) { return controlId == (UINT_PTR)(kIdSpin0 + 2) ? 1 : 500; }

Dialog* dialogOf(HWND window) { return (Dialog*)GetWindowLongPtrW(window, GWLP_USERDATA); }

// 这一行字（系统界面字体，12 像素）在该 DPI 下有多高
int lineHeight(UINT dpi) { return theme::measure(L" ", 1, theme::Font::Body, dpi).height; }

// 计算给定宽度下折行文字的实际像素高度（至少 minLines 行，避免长英文/德文或高 DPI 裁切）
int wrappedHeight(UINT dpi, const wchar_t* text, int width, int minLines) {
    const int minHeight = lineHeight(dpi) * minLines;
    if (!text || !text[0] || width <= 0) return minHeight;
    HDC dc = CreateCompatibleDC(nullptr);
    if (!dc) return minHeight;
    HFONT font = util::messageFont(dpi);
    HGDIOBJ old = font ? SelectObject(dc, font) : nullptr;
    RECT rc = {0, 0, width, 0};
    DrawTextW(dc, text, -1, &rc, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX);
    if (old) SelectObject(dc, old);
    DeleteDC(dc);
    const int h = rc.bottom - rc.top;
    return h > minHeight ? h : minHeight;
}

// 客户区的高度：说明至少两行、四行控件（每行 32，行与行隔 8）、出错两行、右下角的按钮。
// 顶部说明和出错区跟着字体和折行高度走，其余的距离是固定的
int clientHeight(UINT dpi) {
    const int left = theme::scale(dpi, 20);
    const int textWidth = theme::scale(dpi, kClientWidth) - left * 2;
    const int introH = wrappedHeight(dpi, i18n::tr(i18n::Id::AdvDlgIntro), textWidth, 2);
    const int errorH = lineHeight(dpi) * 2;
    const int rowHeight = theme::scale(dpi, 32);
    const int gap = theme::scale(dpi, 8);
    return theme::scale(dpi, 18) + introH + theme::scale(dpi, 12) + rowHeight * 4 + gap * 3 + gap + errorH +
           theme::scale(dpi, 16) + theme::scale(dpi, 30) + theme::scale(dpi, 16);
}

// 一个按钮的宽度：文字加上左右各 14 的内边距
int buttonWidth(HWND window, const wchar_t* text) {
    const UINT dpi = GetDpiForWindow(window);
    return theme::measure(text, -1, theme::Font::Body, dpi).width + theme::scale(dpi, 28);
}

void layout(Dialog* dialog) {
    const HWND window = dialog->window;
    RECT client = {};
    GetClientRect(window, &client);
    const UINT dpi = GetDpiForWindow(window);
    const int line = lineHeight(dpi);
    const int s = theme::scale(dpi, 1);
    const int left = theme::scale(dpi, 20);
    const int labelWidth = theme::scale(dpi, kLabelWidth96);
    const int editWidth = theme::scale(dpi, 110);
    const int rowHeight = theme::scale(dpi, 32);
    const int gap = theme::scale(dpi, 8);
    const int textWidth = client.right - left * 2;
    const int introH = wrappedHeight(dpi, i18n::tr(i18n::Id::AdvDlgIntro), textWidth, 2);
    const int errorH = line * 2;
    // 编辑框和单选按钮是一行字加上边框，在 32 高的行里上下居中
    const int controlHeight = line + s * 4;
    // 说明至少两行：宽度跟着窗口走
    MoveWindow(dialog->introLabel, left, theme::scale(dpi, 18), textWidth, introH, TRUE);
    int top = theme::scale(dpi, 18) + introH + theme::scale(dpi, 12);
    for (int i = 0; i < 3; ++i) {
        MoveWindow(GetDlgItem(window, kIdLabel0 + i), left, top, labelWidth, rowHeight, TRUE);
        const int editLeft = left + labelWidth + gap;
        // 编辑框连着右边的上下按钮一共 editWidth 宽，高度和单选按钮一样是一行字加边框，在行里上下居中
        MoveWindow(dialog->edits[i], editLeft, top + (rowHeight - controlHeight) / 2, editWidth, controlHeight,
                   TRUE);
        // 上下按钮（UDS_ALIGNRIGHT）只在 UDM_SETBUDDY 那一刻贴到编辑框的右边：把编辑框挤窄、自己定成系统的宽度。
        // 之后编辑框挪了、换 DPI 重排了，它都不跟着动，高度也永远是建出来时的 0（都实测过）——所以每次重排都先给它
        // 高度、再挂一次。不要自己去挪它盖在编辑框上：那样数字一个都看不见
        MoveWindow(dialog->spins[i], 0, 0, GetSystemMetrics(SM_CXVSCROLL), controlHeight, FALSE);
        SendMessageW(dialog->spins[i], UDM_SETBUDDY, (WPARAM)dialog->edits[i], 0);
        const int unitLeft = editLeft + editWidth + gap;
        MoveWindow(GetDlgItem(window, kIdUnit0 + i), unitLeft, top, client.right - unitLeft - left, rowHeight, TRUE);
        top += rowHeight + gap;
    }
    // 第四行：标签和两个单选按钮（按当前语言动态测宽，避免英文/德文裁切）
    MoveWindow(GetDlgItem(window, kIdLabel0 + 3), left, top, labelWidth, rowHeight, TRUE);
    const int radioTop = top + (rowHeight - controlHeight) / 2;
    const auto radioWidth = [&](const wchar_t* text) {
        return theme::measure(text, -1, theme::Font::Body, dpi).width + theme::scale(dpi, 32);
    };
    const int autoWidth = radioWidth(i18n::tr(i18n::Id::AdvDlgEncoderAuto));
    const int softwareWidth = radioWidth(i18n::tr(i18n::Id::AdvDlgEncoderSoft));
    MoveWindow(GetDlgItem(window, IdEncoderAuto), left + labelWidth + gap, radioTop, autoWidth, controlHeight, TRUE);
    MoveWindow(GetDlgItem(window, IdEncoderSoftware), left + labelWidth + gap + autoWidth + gap, radioTop,
               softwareWidth, controlHeight, TRUE);
    top += rowHeight;
    // 留给出错的两行（平时是空的，所以窗口不会跳动，预留两行防英文/德文长报错裁切）
    MoveWindow(dialog->errorLabel, left, top + gap, textWidth, errorH, TRUE);
    // 右下角两个按钮：「取消」「保存」
    const int bottom = client.bottom - theme::scale(dpi, 16) - theme::scale(dpi, 30);
    const int saveWidth = buttonWidth(window, i18n::tr(i18n::Id::BtnSave));
    const int cancelWidth = buttonWidth(window, i18n::tr(i18n::Id::BtnCancel));
    const int height = theme::scale(dpi, 30);
    HWND save = GetDlgItem(window, IdSave);
    HWND cancel = GetDlgItem(window, IdCancel);
    MoveWindow(save, client.right - left - saveWidth, bottom, saveWidth, height, TRUE);
    MoveWindow(cancel, client.right - left - saveWidth - theme::scale(dpi, 8) - cancelWidth, bottom, cancelWidth,
               height, TRUE);
}

void setError(Dialog* dialog, const wchar_t* text) { SetWindowTextW(dialog->errorLabel, text); }

// 关窗
void close(Dialog* dialog) { DestroyWindow(dialog->window); }

// 按了「保存」：四个值都合法才写进 outcome 并关窗；按顺序校验，哪条不对就写哪句红字，小窗留着
void trySave(Dialog* dialog) {
    const HWND window = dialog->window;
    Values values = {};
    BOOL read = FALSE;
    values.bitrateKbps = (int)GetDlgItemInt(window, IdBitrate, &read, FALSE);
    if (!read) values.bitrateKbps = -1;  // 不是数字：当越界处理
    if (values.bitrateKbps < kMinBitrateKbps || values.bitrateKbps > kMaxBitrateKbps) {
        setError(dialog, i18n::tr(i18n::Id::AdvDlgErrBitrate));
        return;
    }
    read = FALSE;
    values.maxBitrateKbps = (int)GetDlgItemInt(window, IdMaxBitrate, &read, FALSE);
    if (!read) values.maxBitrateKbps = -1;
    if (values.maxBitrateKbps < values.bitrateKbps || values.maxBitrateKbps > kMaxMaxBitrateKbps) {
        setError(dialog, i18n::tr(i18n::Id::AdvDlgErrMaxBitrate));
        return;
    }
    read = FALSE;
    values.gopSeconds = (int)GetDlgItemInt(window, IdGop, &read, FALSE);
    if (!read) values.gopSeconds = -1;
    if (values.gopSeconds < kMinGopSeconds || values.gopSeconds > kMaxGopSeconds) {
        setError(dialog, i18n::tr(i18n::Id::AdvDlgErrGop));
        return;
    }
    values.softwareEncoder = IsDlgButtonChecked(window, IdEncoderSoftware) == BST_CHECKED;
    dialog->outcome->applied = true;
    dialog->outcome->values = values;
    close(dialog);
}

void paint(Dialog* dialog) {
    PAINTSTRUCT ps = {};
    HDC dc = BeginPaint(dialog->window, &ps);
    const UINT dpi = GetDpiForWindow(dialog->window);
    const theme::Palette& palette = theme::colors();
    RECT client = {};
    GetClientRect(dialog->window, &client);
    const bool painted = theme::paint(dc, ps.rcPaint, dpi, [&](theme::Canvas& canvas) {
        canvas.setOrigin(ps.rcPaint.left, ps.rcPaint.top);
        canvas.fillRect(client, palette.window);
    });
    if (!painted) {
        // Direct2D 用不了：平涂的底色（控件和按钮是系统自己的样子）
        FillRect(dc, &ps.rcPaint, theme::solidBrush(palette.window));
    }
    EndPaint(dialog->window, &ps);
}

HWND addControl(Dialog* dialog, const wchar_t* className, const wchar_t* text, DWORD style, int id) {
    HWND control = CreateWindowExW(0, className, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0, dialog->window,
                                   (HMENU)(INT_PTR)id, GetModuleHandleW(nullptr), nullptr);
    if (control) SendMessageW(control, WM_SETFONT, (WPARAM)dialog->font, FALSE);
    return control;
}

LRESULT CALLBACK dialogProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    Dialog* dialog = dialogOf(hwnd);
    switch (message) {
        case WM_NCCREATE: {
            dialog = (Dialog*)((CREATESTRUCTW*)lParam)->lpCreateParams;
            dialog->window = hwnd;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)dialog);
            return DefWindowProcW(hwnd, message, wParam, lParam);
        }
        case WM_CREATE: {
            const UINT dpi = GetDpiForWindow(hwnd);
            dialog->font = util::messageFont(dpi);
            // 说明至少两行。位置由 layout 定
            dialog->introLabel =
                addControl(dialog, L"STATIC", i18n::tr(i18n::Id::AdvDlgIntro), SS_LEFT | SS_NOPREFIX, kIdIntro);
            // 三行数字：标签、编辑框（ES_NUMBER 只收数字）、单位，编辑框右边挂上下按钮
            const wchar_t* const rowLabels[3] = {
                i18n::tr(i18n::Id::AdvDlgBitrate),
                i18n::tr(i18n::Id::AdvDlgMaxBitrate),
                i18n::tr(i18n::Id::AdvDlgGop),
            };
            const wchar_t* const rowUnits[3] = {L"kbit/s", L"kbit/s", i18n::tr(i18n::Id::AdvDlgUnitSec)};
            for (int i = 0; i < 3; ++i) {
                addControl(dialog, L"STATIC", rowLabels[i], SS_LEFT | SS_NOPREFIX, kIdLabel0 + i);
                dialog->edits[i] = addControl(dialog, L"EDIT", nullptr, WS_TABSTOP | ES_NUMBER, IdBitrate + i);
                addControl(dialog, L"STATIC", rowUnits[i], SS_LEFT | SS_NOPREFIX, kIdUnit0 + i);
                dialog->spins[i] = addControl(dialog, UPDOWN_CLASSW, nullptr,
                                              UDS_SETBUDDYINT | UDS_ARROWKEYS | UDS_ALIGNRIGHT | UDS_NOTHOUSANDS,
                                              kIdSpin0 + i);
                SendMessageW(dialog->spins[i], UDM_SETBUDDY, (WPARAM)dialog->edits[i], 0);
            }
            // 上下按钮的范围：「不小于目标码率」这条在保存时才校验，所以上限那一行也从 500 起步
            SendMessageW(dialog->spins[0], UDM_SETRANGE32, kMinBitrateKbps, kMaxBitrateKbps);
            SendMessageW(dialog->spins[1], UDM_SETRANGE32, kMinBitrateKbps, kMaxMaxBitrateKbps);
            SendMessageW(dialog->spins[2], UDM_SETRANGE32, kMinGopSeconds, kMaxGopSeconds);
            // 一打开就填着现在的值（编辑框的文字跟着上下按钮的位置走）
            SendMessageW(dialog->spins[0], UDM_SETPOS32, 0, dialog->current.bitrateKbps);
            SendMessageW(dialog->spins[1], UDM_SETPOS32, 0, dialog->current.maxBitrateKbps);
            SendMessageW(dialog->spins[2], UDM_SETPOS32, 0, dialog->current.gopSeconds);
            dialog->errorLabel = addControl(dialog, L"STATIC", nullptr, SS_LEFT | SS_NOPREFIX, IdError);
            addControl(dialog, L"STATIC", i18n::tr(i18n::Id::AdvDlgEncoder), SS_LEFT | SS_NOPREFIX, kIdLabel0 + 3);
            addControl(dialog, L"BUTTON", i18n::tr(i18n::Id::AdvDlgEncoderAuto),
                       WS_TABSTOP | WS_GROUP | BS_AUTORADIOBUTTON, IdEncoderAuto);
            addControl(dialog, L"BUTTON", i18n::tr(i18n::Id::AdvDlgEncoderSoft), WS_TABSTOP | BS_AUTORADIOBUTTON,
                       IdEncoderSoftware);
            CheckRadioButton(hwnd, IdEncoderAuto, IdEncoderSoftware,
                             dialog->current.softwareEncoder ? IdEncoderSoftware : IdEncoderAuto);
            HWND cancel = addControl(dialog, L"BUTTON", i18n::tr(i18n::Id::BtnCancel),
                                     WS_TABSTOP | WS_GROUP | BS_PUSHBUTTON, IdCancel);
            HWND save = addControl(dialog, L"BUTTON", i18n::tr(i18n::Id::BtnSave),
                                   WS_TABSTOP | BS_PUSHBUTTON | BS_DEFPUSHBUTTON, IdSave);
            if (theme::available()) {
                theme::styleButton(cancel, theme::Kind::Secondary);
                theme::styleButton(save, theme::Kind::Primary);
            }
            layout(dialog);
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;  // 底色在 WM_PAINT 里一起画，免得先闪一下
        case WM_PAINT:
            paint(dialog);
            return 0;
        case WM_CTLCOLOREDIT: {
            // 编辑框里的字：ink 压在白底上
            const HDC dc = (HDC)wParam;
            const theme::Palette& palette = theme::colors();
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, palette.ink);
            return (LRESULT)theme::solidBrush(palette.card);
        }
        case WM_CTLCOLORBTN: {
            // 单选按钮的字：ink 压在窗口的底色上
            const HDC dc = (HDC)wParam;
            const theme::Palette& palette = theme::colors();
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, palette.ink);
            return (LRESULT)theme::solidBrush(palette.window);
        }
        case WM_CTLCOLORSTATIC: {
            // 系统控件里的字：说明是 ink2、出错是 recText、单位是 ink3，标签是 ink，都压在窗口的底色上
            const HWND control = (HWND)lParam;
            const HDC dc = (HDC)wParam;
            const theme::Palette& palette = theme::colors();
            const int id = GetDlgCtrlID(control);
            SetBkMode(dc, TRANSPARENT);
            if (id == IdError) {
                SetTextColor(dc, palette.recText);
            } else if (id == kIdIntro) {
                SetTextColor(dc, palette.ink2);
            } else if (id >= kIdUnit0 && id < kIdUnit0 + 3) {
                SetTextColor(dc, palette.ink3);
            } else {
                SetTextColor(dc, palette.ink);
            }
            return (LRESULT)theme::solidBrush(palette.window);
        }
        case WM_NOTIFY: {
            const LPNMUPDOWN notify = (LPNMUPDOWN)lParam;
            if (notify->hdr.code == UDN_DELTAPOS) {
                // 上下按钮自己只会一步 ±1：按这一行的步长换算出新位置设回去，
                // 返回非零拦掉控件默认的那一步（UDM_SETPOS32 会把编辑框的文字一起改了）
                const int step = spinStep(notify->hdr.idFrom);
                SendMessageW(notify->hdr.hwndFrom, UDM_SETPOS32, 0, notify->iPos + notify->iDelta * step);
                return TRUE;
            }
            break;
        }
        case WM_COMMAND:
            if (LOWORD(wParam) == IdSave) {
                trySave(dialog);
            } else if (LOWORD(wParam) == IdCancel) {
                close(dialog);
            }
            return 0;
        case WM_CLOSE:  // 标题栏的关闭按钮，还有小窗里的 Esc（IsDialogMessageW 转成 IdCancel 的命令）
            close(dialog);
            return 0;
        case WM_SHOWWINDOW:
            // 打开的时候焦点在目标码率的编辑框上
            if (wParam) SetFocus(dialog->edits[0]);
            return 0;
        case WM_DPICHANGED: {  // 挪到了缩放比例不同的显示器上：按新 DPI 重算客户区尺寸，内容按新 DPI 重排
            const RECT* suggested = (const RECT*)lParam;
            const UINT newDpi = HIWORD(wParam) ? HIWORD(wParam) : GetDpiForWindow(hwnd);
            RECT frame = {0, 0, theme::scale(newDpi, kClientWidth), clientHeight(newDpi)};
            AdjustWindowRectExForDpi(&frame, (DWORD)GetWindowLongPtrW(hwnd, GWL_STYLE), FALSE,
                                     (DWORD)GetWindowLongPtrW(hwnd, GWL_EXSTYLE), newDpi);
            SetWindowPos(hwnd, nullptr, suggested->left, suggested->top, frame.right - frame.left,
                         frame.bottom - frame.top, SWP_NOZORDER | SWP_NOACTIVATE);
            dialog->font = util::messageFont(GetDpiForWindow(hwnd));
            for (HWND control = GetWindow(hwnd, GW_CHILD); control; control = GetWindow(control, GW_HWNDNEXT)) {
                SendMessageW(control, WM_SETFONT, (WPARAM)dialog->font, TRUE);
            }
            layout(dialog);
            // 最后整块重画，连全部子窗口（同主窗口的 WM_DPICHANGED）：各控件挪位置时只重画自己新旧位置盖着的那两块，
            // 旧位置的边角上留下的几个像素没有人重画——编辑框缺一段左边框、旧位置上留着上下箭头的碎片
            RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW);
            return 0;
        }
        case WM_NCDESTROY:
            util::destroy(dialog);
            return 0;
        default:
            break;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

bool registerClass() {
    WNDCLASSW cls = {};
    cls.lpfnWndProc = &dialogProc;
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    cls.hIcon = LoadIconW(cls.hInstance, MAKEINTRESOURCEW(1));  // 程序图标（资源 ID 1）
    cls.hbrBackground = nullptr;  // 不让系统擦背景：底色在 WM_PAINT 里画
    cls.lpszClassName = kWindowClass;
    if (RegisterClassW(&cls)) return true;
    return GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
}

}  // namespace

const wchar_t* title() { return i18n::tr(i18n::Id::AdvDlgTitle); }

bool valid(const Values& values) {
    if (values.bitrateKbps < kMinBitrateKbps || values.bitrateKbps > kMaxBitrateKbps) return false;
    if (values.maxBitrateKbps < values.bitrateKbps || values.maxBitrateKbps > kMaxMaxBitrateKbps) return false;
    if (values.gopSeconds < kMinGopSeconds || values.gopSeconds > kMaxGopSeconds) return false;
    return true;
}

Values prefill(const util::VideoRate& rate) {
    const auto between = [](int value, int low, int high) { return value < low ? low : (value > high ? high : value); };
    Values values;
    values.bitrateKbps = between(rate.bitrate / 1000, kMinBitrateKbps, kMaxBitrateKbps);
    values.maxBitrateKbps = between(rate.maxBitrate / 1000, values.bitrateKbps, kMaxMaxBitrateKbps);
    values.gopSeconds = between(rate.gopSeconds, kMinGopSeconds, kMaxGopSeconds);
    return values;
}

Dialog* open(HWND owner, const Values& current, Outcome* outcome) {
    outcome->applied = false;
    outcome->values = current;
    // 上下按钮这一类公共控件，测试进程未必初始化过
    INITCOMMONCONTROLSEX init = {sizeof(init), ICC_UPDOWN_CLASS};
    InitCommonControlsEx(&init);
    Dialog* dialog = util::construct<Dialog>();
    if (!dialog) return nullptr;
    dialog->current = current;
    dialog->outcome = outcome;
    const UINT rawDpi = owner ? GetDpiForWindow(owner) : GetDpiForSystem();
    const UINT dpi = rawDpi ? rawDpi : 96;
    RECT frame = {0, 0, theme::scale(dpi, kClientWidth), clientHeight(dpi)};
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU;  // 有标题栏和关闭按钮，不能拉伸
    AdjustWindowRectExForDpi(&frame, style, FALSE, 0, dpi);
    // 摆在 owner 的正中
    RECT ownerRect = {};
    const int width = frame.right - frame.left;
    const int height = frame.bottom - frame.top;
    int x = CW_USEDEFAULT;
    int y = CW_USEDEFAULT;
    if (owner && GetWindowRect(owner, &ownerRect)) {
        x = ownerRect.left + (ownerRect.right - ownerRect.left - width) / 2;
        y = ownerRect.top + (ownerRect.bottom - ownerRect.top - height) / 2;
    }
    if (!registerClass() ||
        !CreateWindowExW(0, kWindowClass, title(), style, x, y, width, height, owner, nullptr,
                         GetModuleHandleW(nullptr), dialog)) {
        util::destroy(dialog);
        return nullptr;
    }
    return dialog;
}

bool run(HWND owner, const Values& current, Outcome* outcome) {
    Dialog* dialog = open(owner, current, outcome);
    if (!dialog) return false;
    const HWND window = dialog->window;  // 小窗关掉时 dialog 就没了，句柄先记下来
    ShowWindow(window, SW_SHOW);
    MSG message = {};
    while (IsWindow(window)) {
        const BOOL got = GetMessageW(&message, nullptr, 0, 0);
        if (got <= 0) {
            if (got == 0) {  // WM_QUIT：先关掉小窗，退出留给主循环去处理
                DestroyWindow(window);
                PostQuitMessage((int)message.wParam);
            }
            break;
        }
        // 小窗是个对话框：Tab 在控件之间移动、回车按默认按钮（保存）、Esc 取消
        if (!IsDialogMessageW(window, &message)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }
    return true;
}

HWND window(const Dialog* dialog) { return dialog->window; }

}  // namespace advancedlg
