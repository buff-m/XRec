// 「更改热键」小窗（设计文档 4.5、7.1 第 2 条）。
// 热键只在这里按「保存」时才改。新组合不合法、或者被别的程序占用时小窗不关：在留出来的那一行里写红字，
// 原来的热键原样注册回去、继续有效。取消、Esc、关窗什么都不改。
#include "hotkeydlg.h"

#include <commctrl.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

#include "i18n.h"
#include "theme.h"
#include "util.h"

namespace hotkeydlg {

// 小窗的全部状态。窗口过程按它工作；窗口销毁的时候（WM_NCDESTROY）释放
struct Dialog {
    HWND window = nullptr;
    HWND introLabel = nullptr;  // 顶上的说明（两行）。换 DPI 重排时它也要跟着走
    HWND hotkeyControl = nullptr;
    HWND errorLabel = nullptr;
    HFONT font = nullptr;  // 由 util::messageFont 统一保管，不需要销毁
    hotkey::Combo current = {};
    Other others[5] = {};  // 另外五个热键，只用前 otherCount 个（剩下的槽不读：Combo 默认构造出来的 vk 是 'G'，不是空项）
    int otherCount = 0;
    Host host = {};
    Outcome* outcome = nullptr;
};

namespace {

// 小窗转给自己的消息。不在热键输入框的消息处理里直接关窗：那时输入框的窗口过程还在栈上
constexpr UINT kMsgSave = WM_APP + 20;    // 输入框里按了回车
constexpr UINT kMsgCancel = WM_APP + 21;  // 输入框里按了 Esc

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

// 客户区的高度。各段之间的距离是固定的，顶部说明与两行出错区跟着字体和折行高度走
int clientHeight(UINT dpi) {
    const int left = theme::scale(dpi, 20);
    const int textWidth = theme::scale(dpi, kClientWidth) - left * 2;
    const int introH = wrappedHeight(dpi, i18n::tr(i18n::Id::HotkeyDlgIntro), textWidth, 2);
    const int errorH = lineHeight(dpi) * 2;
    return theme::scale(dpi, 18) + introH + theme::scale(dpi, 12) + theme::scale(dpi, 30) + theme::scale(dpi, 8) +
           errorH + theme::scale(dpi, 16) + theme::scale(dpi, 30) + theme::scale(dpi, 16);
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
    const int left = theme::scale(dpi, 20);
    const int textWidth = client.right - left * 2;
    const int introH = wrappedHeight(dpi, i18n::tr(i18n::Id::HotkeyDlgIntro), textWidth, 2);
    const int errorH = line * 2;
    const int fieldTop = theme::scale(dpi, 18) + introH + theme::scale(dpi, 12);
    const int fieldHeight = theme::scale(dpi, 30);
    const int fieldBottom = fieldTop + fieldHeight;
    // 热键输入框是系统的控件，样子由系统定（它自己带边框）。高度按一行字算（上下各留 2 给边框），
    // 在这一行里上下居中
    const int s = theme::scale(dpi, 1);
    const int controlHeight = line + s * 4;
    // 说明至少两行：左右各留 20，宽度跟着窗口走
    MoveWindow(dialog->introLabel, left, theme::scale(dpi, 18), textWidth, introH, TRUE);
    MoveWindow(dialog->hotkeyControl, left, fieldTop + (fieldHeight - controlHeight) / 2, textWidth, controlHeight,
               TRUE);
    // 留给出错的两行（预留两行避免英文/德文长报错截断）
    MoveWindow(dialog->errorLabel, left, fieldBottom + theme::scale(dpi, 8), textWidth, errorH, TRUE);
    // 右下角两个按钮：「取消」「保存」
    const int top = client.bottom - theme::scale(dpi, 16) - theme::scale(dpi, 30);
    const int saveWidth = buttonWidth(window, i18n::tr(i18n::Id::BtnSave));
    const int cancelWidth = buttonWidth(window, i18n::tr(i18n::Id::BtnCancel));
    const int height = theme::scale(dpi, 30);
    HWND save = GetDlgItem(window, IdSave);
    HWND cancel = GetDlgItem(window, IdCancel);
    MoveWindow(save, client.right - left - saveWidth, top, saveWidth, height, TRUE);
    MoveWindow(cancel, client.right - left - saveWidth - theme::scale(dpi, 8) - cancelWidth, top, cancelWidth, height,
               TRUE);
}

void setError(Dialog* dialog, const wchar_t* text) { SetWindowTextW(dialog->errorLabel, text); }

// 关窗。没保存的话，原来的热键在窗口销毁的时候注册回去（见 WM_NCDESTROY）
void close(Dialog* dialog) { DestroyWindow(dialog->window); }

// 按了「保存」：能用就换上，不能用就留在小窗里说明原因
void trySave(Dialog* dialog) {
    const hotkey::Combo wanted = hotkey::fromControl(dialog->hotkeyControl);
    if (!hotkey::valid(wanted)) {
        setError(dialog, i18n::tr(i18n::Id::HotkeyDlgNeedModifier));
        return;
    }
    if (wanted.mods == dialog->current.mods && wanted.vk == dialog->current.vk) {
        close(dialog);  // 和现在一样：什么都不用做
        return;
    }
    for (int i = 0; i < dialog->otherCount; ++i) {
        const Other& other = dialog->others[i];
        if (!other.combo.vk || wanted.mods != other.combo.mods || wanted.vk != other.combo.vk) continue;
        // 和另一个热键撞上了（几个热键不能相同）：小窗留着，说明撞上的是哪一个，原来的都不动。
        // 中文/日文与英文缩写（GIF）之间按 cjkSpacing 留空格，其余语言走通用句式
        wchar_t text[256] = {};
        const bool useAscii = i18n::currentMeta().cjkSpacing && other.name && other.name[0] && other.name[0] < 0x80;
        i18n::format(text, 256, useAscii ? i18n::Id::HotkeyDlgConflictAscii : i18n::Id::HotkeyDlgConflict,
                     other.name);
        setError(dialog, text);
        return;
    }
    if (dialog->host.registerCombo(dialog->host.context, wanted)) {
        dialog->outcome->applied = true;
        dialog->outcome->hotkey = wanted;
        close(dialog);
        return;
    }
    wchar_t wantedText[64] = {};
    wchar_t text[256] = {};
    hotkey::formatText(wanted, wantedText, 64);
    i18n::format(text, 256, i18n::Id::HotkeyDlgOccupied, wantedText);
    setError(dialog, text);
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

// 热键输入框里的空格、回车和 Esc。系统的热键控件有一条保留键的规矩：空格、Tab、回车、Esc、退格、Delete
// 作主键时，按着什么修饰键都不收，收到被拒的保留键还会把已存的组合清掉——Ctrl、Alt 按着显示出来了，
// Space 的按下却一直存不进去。带修饰键的空格由子类在这里替控件收下：修饰键从
// GetKeyState 读（和控件同源，左右变体都算；修饰键自己的按下不算主键），MOD_* 到控件标志（HOTKEYF_*）
// 的换算用 hotkey::toControl 现成的那份，设完不再把消息传下去。带 Alt 的按下系统发的是 WM_SYSKEYDOWN，
// 两种都要接。裸空格不补设，照旧交给控件（保存时本来就要报「至少要带一个修饰键」）。只放开空格：
// 回车、Esc 是小窗自己的「保存 / 取消」，Tab 是焦点导航，退格、Delete 没有诉求
LRESULT CALLBACK hotkeyProc(HWND control, UINT message, WPARAM wParam, LPARAM lParam, UINT_PTR, DWORD_PTR) {
    if ((message == WM_KEYDOWN || message == WM_SYSKEYDOWN) && wParam == VK_SPACE) {
        UINT mods = 0;
        if (GetKeyState(VK_CONTROL) & 0x8000) mods |= MOD_CONTROL;
        if (GetKeyState(VK_MENU) & 0x8000) mods |= MOD_ALT;
        if (GetKeyState(VK_SHIFT) & 0x8000) mods |= MOD_SHIFT;
        if ((GetKeyState(VK_LWIN) | GetKeyState(VK_RWIN)) & 0x8000) mods |= MOD_WIN;
        if (mods) {
            hotkey::toControl(control, {mods, VK_SPACE});
            return 0;
        }
    }
    switch (message) {
        case WM_KEYDOWN:
            if (wParam == VK_RETURN) {
                PostMessageW(GetParent(control), kMsgSave, 0, 0);
                return 0;
            }
            if (wParam == VK_ESCAPE) {
                PostMessageW(GetParent(control), kMsgCancel, 0, 0);
                return 0;
            }
            break;
        case WM_NCDESTROY:
            RemoveWindowSubclass(control, &hotkeyProc, 1);
            break;
        default:
            break;
    }
    return DefSubclassProc(control, message, wParam, lParam);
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
            // 说明至少两行，出错的两行留在输入框下面（平时是空的，所以窗口不会跳动）。位置由 layout 定
            dialog->introLabel =
                addControl(dialog, L"STATIC", i18n::tr(i18n::Id::HotkeyDlgIntro), SS_LEFT | SS_NOPREFIX, 0);
            // 系统的热键输入框：样子由系统定
            dialog->hotkeyControl = addControl(dialog, HOTKEY_CLASSW, nullptr, WS_TABSTOP, IdHotkey);
            hotkey::toControl(dialog->hotkeyControl, dialog->current);
            dialog->errorLabel = addControl(dialog, L"STATIC", nullptr, SS_LEFT | SS_NOPREFIX, IdError);
            HWND cancel = addControl(dialog, L"BUTTON", i18n::tr(i18n::Id::BtnCancel),
                                     WS_TABSTOP | WS_GROUP | BS_PUSHBUTTON, IdCancel);
            HWND save = addControl(dialog, L"BUTTON", i18n::tr(i18n::Id::BtnSave),
                                   WS_TABSTOP | BS_PUSHBUTTON | BS_DEFPUSHBUTTON, IdSave);
            // 回车、Esc 输入框自己收着：转成小窗的命令
            SetWindowSubclass(dialog->hotkeyControl, &hotkeyProc, 1, 0);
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
        case WM_CTLCOLOREDIT:
        case WM_CTLCOLORSTATIC: {
            // 系统控件里的字：输入框里是 ink 压在白底上；说明是 ink2、出错是 recText，都压在窗口的底色上
            const HWND control = (HWND)lParam;
            const HDC dc = (HDC)wParam;
            const theme::Palette& palette = theme::colors();
            SetBkMode(dc, TRANSPARENT);
            if (control == dialog->hotkeyControl) {
                SetTextColor(dc, palette.ink);
                return (LRESULT)theme::solidBrush(palette.card);
            }
            SetTextColor(dc, control == dialog->errorLabel ? palette.recText : palette.ink2);
            return (LRESULT)theme::solidBrush(palette.window);
        }
        case WM_COMMAND:
            if (LOWORD(wParam) == IdSave) {
                trySave(dialog);
            } else if (LOWORD(wParam) == IdCancel) {
                close(dialog);
            }
            return 0;
        case kMsgSave:
            trySave(dialog);
            return 0;
        case kMsgCancel:
        case WM_CLOSE:  // 标题栏的关闭按钮
            close(dialog);
            return 0;
        case WM_SHOWWINDOW:
            // 打开的时候焦点在输入框上，一按就是新的组合
            if (wParam) SetFocus(dialog->hotkeyControl);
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
            // 没保存（取消、关窗、连同主窗口一起被销毁）：原来的热键注册回去，继续有效
            if (!dialog->outcome->applied) dialog->host.restore(dialog->host.context);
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

// 「更改热键」小窗消息循环的一步：交给对话框管理器，返回假才翻译、派发。声明见 hotkeydlg.h
bool detail::pump(HWND dialog, HWND hotkeyControl, MSG* message) {
    // 正在录热键的输入框里，Alt+字符（不带 Ctrl）会生成 WM_SYSCHAR；对话框管理器（IsDialogMessageW）
    // 把它转成 WM_SYSCOMMAND(SC_KEYMENU, 字符) 发给小窗、把系统菜单叫出来（实测：
    // WM_SYSCHAR 从不经过控件的子类，只能在循环这里丢；Ctrl+Alt+字符 翻不出字符，队列里本来就没有这条）。
    // 只丢目标是热键输入框的：焦点在按钮上时 Alt+Space 开系统菜单是 Windows 的标准行为，保住它
    if (message->message == WM_SYSCHAR && message->hwnd == hotkeyControl) return false;
    if (!IsDialogMessageW(dialog, message)) {
        TranslateMessage(message);
        DispatchMessageW(message);
    }
    return true;
}

Dialog* open(HWND owner, hotkey::Combo current, const Host& host, Outcome* outcome, const wchar_t* title,
             const Other* others, int otherCount) {
    outcome->applied = false;
    outcome->hotkey = current;
    Dialog* dialog = util::construct<Dialog>();
    if (!dialog) return nullptr;
    dialog->current = current;
    dialog->otherCount = others ? (otherCount < 0 ? 0 : otherCount < 5 ? otherCount : 5) : 0;  // 最多五个
    for (int i = 0; i < dialog->otherCount; ++i) dialog->others[i] = others[i];
    dialog->host = host;
    dialog->outcome = outcome;
    // 小窗打开期间主窗口不响应热键。这样用户在小窗里按下现在的那个组合，也不会把选区器叫出来
    host.release(host.context);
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
        !CreateWindowExW(0, kWindowClass, title, style, x, y, width, height, owner, nullptr,
                         GetModuleHandleW(nullptr), dialog)) {
        // 没开成：原来的热键立刻注册回去
        host.restore(host.context);
        util::destroy(dialog);
        return nullptr;
    }
    return dialog;
}

bool run(HWND owner, hotkey::Combo current, const Host& host, Outcome* outcome, const wchar_t* title,
         const Other* others, int otherCount) {
    Dialog* dialog = open(owner, current, host, outcome, title, others, otherCount);
    if (!dialog) return false;
    const HWND window = dialog->window;  // 小窗关掉时 dialog 就没了，句柄先记下来
    const HWND hotkeyControl = dialog->hotkeyControl;  // 同上：pump 要拿它认消息的目标
    ShowWindow(window, SW_SHOW);
    MSG message = {};
    while (IsWindow(window)) {
        const BOOL got = GetMessageW(&message, nullptr, 0, 0);
        if (got <= 0) {
            if (got == 0) {  // WM_QUIT：先关掉小窗（里面的热键会注册回去），退出留给主循环去处理
                DestroyWindow(window);
                PostQuitMessage((int)message.wParam);
            }
            break;
        }
        // 小窗是个对话框：Tab 在控件之间移动、回车按默认按钮、Esc 取消。pump 返回假 = 这条消息跳过
        if (!detail::pump(window, hotkeyControl, &message)) continue;
    }
    return true;
}

HWND window(const Dialog* dialog) { return dialog->window; }

}  // namespace hotkeydlg
