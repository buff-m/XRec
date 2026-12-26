// 「声音设备」小窗（设计文档 5.2）：样式和消息循环都照「视频高级设置」小窗（advancedlg）。
// 两个下拉框：麦克风、输出设备，第 0 项都是「默认」。设备在打开的时候列一次（界面线程上，COM 没初始化过时
// audiocap::listDevices 自己临时初始化一下）。上次选的设备现在不在了：下拉框回到「默认」，下面写一行灰字说明。
#include "audiodevdlg.h"

#include <string.h>
#include <wchar.h>

#include "i18n.h"
#include "theme.h"
#include "util.h"

namespace audiodevdlg {

// 小窗的全部状态。窗口销毁的时候（WM_NCDESTROY）释放
struct Dialog {
    HWND window = nullptr;
    HWND introLabel = nullptr;  // 顶上的说明（一行）。换 DPI 重排时它也要跟着走
    HWND combos[2] = {};        // 两个下拉框：0 麦克风、1 输出设备
    HWND notes[2] = {};         // 每个下拉框下面的一行灰字（平时是空的，位置照留）
    HFONT font = nullptr;  // 由 util::messageFont 统一保管，不需要销毁
    audiocap::Device microphones[kMaxDevices] = {};  // 打开时列出来的设备
    audiocap::Device outputs[kMaxDevices] = {};
    int counts[2] = {};          // 列了几个设备（不含「默认」那一项）
    wchar_t saved[2][200] = {};  // 打开时设置里的两个编号；空串 = 默认设备
    Outcome* outcome = nullptr;
};

namespace {

// 小窗内部的控件 ID：说明、两行的标签
constexpr int kIdIntro = 110;
constexpr int kIdLabel0 = 111;  // 两行的标签：111、112

Dialog* dialogOf(HWND window) { return (Dialog*)GetWindowLongPtrW(window, GWLP_USERDATA); }

// 这一行字（系统界面字体，12 像素）在该 DPI 下有多高
int lineHeight(UINT dpi) { return theme::measure(L" ", 1, theme::Font::Body, dpi).height; }

// 计算给定宽度下折行文字的实际像素高度（至少 minLines 行，避免英文/德文折成两行时裁切）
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

// 客户区的高度：顶部说明、两行控件（每行 32，行下面 2 是设备缺失提示，再隔 8）、右下角的按钮。
// 顶部说明和两段缺失提示按当前语言实际折行算高（至少 1 行），其余距离和 layout 一段一段对得上
int clientHeight(UINT dpi) {
    const int left = theme::scale(dpi, 20);
    const int textWidth = theme::scale(dpi, kClientWidth) - left * 2;
    const int s = theme::scale(dpi, 1);
    const int rowHeight = theme::scale(dpi, 32);
    const int gap = theme::scale(dpi, 8);
    const int introH = wrappedHeight(dpi, i18n::tr(i18n::Id::AudioDlgIntro), textWidth, 1);
    const int noteH0 = wrappedHeight(dpi, i18n::tr(i18n::Id::AudioDlgMissingMic), textWidth, 1);
    const int noteH1 = wrappedHeight(dpi, i18n::tr(i18n::Id::AudioDlgMissingOutput), textWidth, 1);
    return theme::scale(dpi, 18) + introH + theme::scale(dpi, 12) + rowHeight + s * 2 + noteH0 + gap + rowHeight +
           s * 2 + noteH1 + gap + theme::scale(dpi, 30) + theme::scale(dpi, 16);
}

// 一个按钮的宽度：文字加上左右各 14 的内边距
int buttonWidth(HWND window, const wchar_t* text) {
    const UINT dpi = GetDpiForWindow(window);
    return theme::measure(text, -1, theme::Font::Body, dpi).width + theme::scale(dpi, 28);
}

const audiocap::Device* devicesOf(const Dialog* dialog, int row) {
    return row == 0 ? dialog->microphones : dialog->outputs;
}

// 下拉框里填上设备：第 0 项是「默认」，之后是列表；选中设置里存的那个（不在了就是「默认」）
void fillCombo(HWND combo, const wchar_t* saved, const audiocap::Device* devices, int count) {
    SendMessageW(combo, CB_RESETCONTENT, 0, 0);
    SendMessageW(combo, CB_ADDSTRING, 0, (LPARAM)i18n::tr(i18n::Id::AudioDlgDefault));
    for (int i = 0; i < count; ++i) SendMessageW(combo, CB_ADDSTRING, 0, (LPARAM)devices[i].name);
    SendMessageW(combo, CB_SETCURSEL, selection(saved, devices, count), 0);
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
    const int rowHeight = theme::scale(dpi, 32);
    const int gap = theme::scale(dpi, 8);
    const int textWidth = client.right - left * 2;
    const int introH = wrappedHeight(dpi, i18n::tr(i18n::Id::AudioDlgIntro), textWidth, 1);
    const int noteH[2] = {
        wrappedHeight(dpi, i18n::tr(i18n::Id::AudioDlgMissingMic), textWidth, 1),
        wrappedHeight(dpi, i18n::tr(i18n::Id::AudioDlgMissingOutput), textWidth, 1),
    };
    // 下拉框关着时的高是一行字加上下各 4（系统按字体定的，不归我们）。给窗口的高是拉开之后列表的高，
    // 列表从窗口的顶上往下画，关着的那一块画在最上面——所以要在 32 高的行里上下居中，得自己把它往下挪
    const int comboHeight = line + s * 8;
    const int comboWidth = client.right - (left + labelWidth + gap) - left;
    const int listHeight = rowHeight + line * (kMaxDevices + 1);  // 拉开之后放得下九项
    // 说明：宽度跟着窗口走，高度按实际折行算
    MoveWindow(dialog->introLabel, left, theme::scale(dpi, 18), textWidth, introH, TRUE);
    int top = theme::scale(dpi, 18) + introH + theme::scale(dpi, 12);
    for (int i = 0; i < 2; ++i) {
        MoveWindow(GetDlgItem(window, kIdLabel0 + i), left, top, labelWidth, rowHeight, TRUE);
        MoveWindow(dialog->combos[i], left + labelWidth + gap, top + (rowHeight - comboHeight) / 2, comboWidth,
                   listHeight, TRUE);
        top += rowHeight + s * 2;
        MoveWindow(dialog->notes[i], left, top, textWidth, noteH[i], TRUE);
        top += noteH[i] + gap;
    }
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

// 关窗
void close(Dialog* dialog) { DestroyWindow(dialog->window); }

// 按了「保存」：把两个下拉框选中的写进 outcome（「默认」就是空的编号）并关窗
void trySave(Dialog* dialog) {
    dialog->outcome->applied = true;
    dialog->outcome->microphoneId[0] = 0;
    dialog->outcome->outputId[0] = 0;
    for (int row = 0; row < 2; ++row) {
        const int selected = (int)SendMessageW(dialog->combos[row], CB_GETCURSEL, 0, 0);
        // 第 0 项是「默认」；选中的设备不在列表的范围里（不该发生）也按「默认」
        if (selected >= 1 && selected <= dialog->counts[row]) {
            wcscpy(row == 0 ? dialog->outcome->microphoneId : dialog->outcome->outputId,
                   devicesOf(dialog, row)[selected - 1].id);
        }
    }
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

bool isNote(int id) { return id == IdMicrophoneNote || id == IdOutputNote; }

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
            // 现在接着的设备（界面线程上）。列不出来、一个都没有，下拉框里就只有「默认」
            dialog->counts[0] = audiocap::listDevices(true, dialog->microphones, kMaxDevices);
            dialog->counts[1] = audiocap::listDevices(false, dialog->outputs, kMaxDevices);
            dialog->introLabel =
                addControl(dialog, L"STATIC", i18n::tr(i18n::Id::AudioDlgIntro), SS_LEFT | SS_NOPREFIX, kIdIntro);
            const int ids[2] = {IdMicrophone, IdOutput};
            const wchar_t* const rowLabels[2] = {
                i18n::tr(i18n::Id::AudioDlgMic),
                i18n::tr(i18n::Id::AudioDlgSystem),
            };
            const wchar_t* const missingNotes[2] = {
                i18n::tr(i18n::Id::AudioDlgMissingMic),
                i18n::tr(i18n::Id::AudioDlgMissingOutput),
            };
            for (int i = 0; i < 2; ++i) {
                addControl(dialog, L"STATIC", rowLabels[i], SS_LEFT | SS_NOPREFIX, kIdLabel0 + i);
                // CBS_DROPDOWNLIST：只能从列表里选。窗口的高在 layout 里给（是拉开之后列表的高）
                dialog->combos[i] = addControl(dialog, L"COMBOBOX", nullptr,
                                               WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST, ids[i]);
                const audiocap::Device* devices = devicesOf(dialog, i);
                fillCombo(dialog->combos[i], dialog->saved[i], devices, dialog->counts[i]);
                dialog->notes[i] = addControl(dialog, L"STATIC",
                                              missing(dialog->saved[i], devices, dialog->counts[i]) ? missingNotes[i]
                                                                                                    : nullptr,
                                              SS_LEFT | SS_NOPREFIX, IdMicrophoneNote + i);
            }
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
        case WM_CTLCOLORBTN: {
            // 按钮的字：ink 压在窗口的底色上
            const HDC dc = (HDC)wParam;
            const theme::Palette& palette = theme::colors();
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, palette.ink);
            return (LRESULT)theme::solidBrush(palette.window);
        }
        case WM_CTLCOLORSTATIC: {
            // 自己建的静态控件里的字：说明是 ink2、设备不在了的灰字是 ink3、标签是 ink，都压在窗口的底色上。
            // 下拉框关着的那一块也发这条消息（lParam 是下拉框）：不接管，让它保持系统自己的样子
            const HWND control = (HWND)lParam;
            const int id = GetDlgCtrlID(control);
            if (id != kIdIntro && id != kIdLabel0 && id != kIdLabel0 + 1 && !isNote(id)) break;
            const HDC dc = (HDC)wParam;
            const theme::Palette& palette = theme::colors();
            SetBkMode(dc, TRANSPARENT);
            if (id == kIdIntro) {
                SetTextColor(dc, palette.ink2);
            } else if (isNote(id)) {
                SetTextColor(dc, palette.ink3);
            } else {
                SetTextColor(dc, palette.ink);
            }
            return (LRESULT)theme::solidBrush(palette.window);
        }
        case WM_COMMAND:
            // 下拉框换了选项也发 WM_COMMAND（CBN_SELCHANGE）：不用管，保存时读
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
            // 打开的时候焦点在麦克风的下拉框上
            if (wParam) SetFocus(dialog->combos[0]);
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
            // 旧位置的边角上留下的几个像素没有人重画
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

const wchar_t* title() { return i18n::tr(i18n::Id::AudioDlgTitle); }

int selection(const wchar_t* saved, const audiocap::Device* devices, int count) {
    if (saved && saved[0]) {
        for (int i = 0; devices && i < count; ++i) {
            if (wcscmp(saved, devices[i].id) == 0) return i + 1;  // 第 0 项是「默认」
        }
    }
    return 0;
}

bool missing(const wchar_t* saved, const audiocap::Device* devices, int count) {
    return saved && saved[0] && selection(saved, devices, count) == 0;
}

Dialog* open(HWND owner, const wchar_t* microphoneId, const wchar_t* outputId, Outcome* outcome) {
    outcome->applied = false;
    outcome->microphoneId[0] = 0;
    outcome->outputId[0] = 0;
    Dialog* dialog = util::construct<Dialog>();
    if (!dialog) return nullptr;
    if (microphoneId) wcsncpy_s(dialog->saved[0], microphoneId, _TRUNCATE);
    if (outputId) wcsncpy_s(dialog->saved[1], outputId, _TRUNCATE);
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

bool run(HWND owner, const wchar_t* microphoneId, const wchar_t* outputId, Outcome* outcome) {
    Dialog* dialog = open(owner, microphoneId, outputId, outcome);
    if (!dialog) return false;
    const HWND parent = dialog->window;  // 小窗关掉时 dialog 就没了，句柄先记下来
    ShowWindow(parent, SW_SHOW);
    MSG message = {};
    while (IsWindow(parent)) {
        const BOOL got = GetMessageW(&message, nullptr, 0, 0);
        if (got <= 0) {
            if (got == 0) {  // WM_QUIT：先关掉小窗，退出留给主循环去处理
                DestroyWindow(parent);
                PostQuitMessage((int)message.wParam);
            }
            break;
        }
        // 小窗是个对话框：Tab 在控件之间移动、回车按默认按钮（保存）、Esc 取消
        if (!IsDialogMessageW(parent, &message)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }
    return true;
}

HWND window(const Dialog* dialog) { return dialog->window; }

}  // namespace audiodevdlg
