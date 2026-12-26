#include "dialogs.h"

#include <commctrl.h>
#include <objbase.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

#include "i18n.h"
#include "util.h"

namespace dialogs {
namespace {

constexpr wchar_t kTitle[] = L"XRec";

// 结尾已经是一句话了：后面不用再补句号
bool endsSentence(const wchar_t* text) {
    for (;;) {
        const wchar_t c = text[0];
        if (c == 0) return false;
        if (text[1] == 0) {
            return c == L'。' || c == L'！' || c == L'？' || c == L'.' || c == L'!' || c == L'?' || c == L'\n';
        }
        ++text;
    }
}

}  // namespace

Message describe(Kind kind) {
    Message message = {};
    message.icon = TD_WARNING_ICON;
    switch (kind) {
        case Kind::QuitWhileRecording:
            message.instruction = i18n::tr(i18n::Id::DlgQuitRecordingInst);
            message.content = i18n::tr(i18n::Id::DlgQuitRecordingContent);
            message.options[0] = {IDYES, i18n::tr(i18n::Id::DlgBtnDiscardExit)};
            message.options[1] = {IDNO, i18n::tr(i18n::Id::DlgBtnContinueRecord)};
            break;
        case Kind::QuitBeforeGenerated:
            message.instruction = i18n::tr(i18n::Id::DlgQuitGifInst);
            message.content = i18n::tr(i18n::Id::DlgQuitGifContent);
            message.options[0] = {IDYES, i18n::tr(i18n::Id::DlgBtnDiscardExit)};
            message.options[1] = {IDNO, i18n::tr(i18n::Id::DlgBtnStay)};
            break;
        case Kind::QuitWhileVideoPending:
            // 视频挪文件失败、临时文件还留着的那段时间（界面上是「换个位置重试…」）
            message.instruction = i18n::tr(i18n::Id::DlgQuitVideoInst);
            message.content = i18n::tr(i18n::Id::DlgQuitVideoContent);
            message.options[0] = {IDYES, i18n::tr(i18n::Id::DlgBtnDiscardExit)};
            message.options[1] = {IDNO, i18n::tr(i18n::Id::DlgBtnStay)};
            break;
        case Kind::QuitWhileEncoding:
            message.icon = TD_INFORMATION_ICON;
            message.instruction = i18n::tr(i18n::Id::DlgQuitEncodingInst);
            message.content = i18n::tr(i18n::Id::DlgQuitEncodingContent);
            message.options[0] = {IDOK, i18n::tr(i18n::Id::DlgBtnOk)};
            break;
        case Kind::QuitWhileSaving:
            // 视频正在冲刷、挪文件（Encoding 状态）：和上面那个只有文字不同
            message.icon = TD_INFORMATION_ICON;
            message.instruction = i18n::tr(i18n::Id::DlgQuitSavingInst);
            message.content = i18n::tr(i18n::Id::DlgQuitSavingContent);
            message.options[0] = {IDOK, i18n::tr(i18n::Id::DlgBtnOk)};
            break;
        case Kind::RetryAfterFailure:
            // 说明要带上出错的原因，由调用方用 failureContent 拼好放进 content
            message.icon = TD_ERROR_ICON;
            message.instruction = i18n::tr(i18n::Id::DlgRetryFailureInst);
            message.options[0] = {IDYES, i18n::tr(i18n::Id::DlgBtnDiscardRecord)};
            message.options[1] = {IDNO, i18n::tr(i18n::Id::DlgBtnRetryLocation)};
            break;
        case Kind::SaveDialogClosed:
        case Kind::SaveDialogClosedRetry:
            // 标题要短：任务对话框留给第一行的宽度有限，19 个字就折行了。「被别的程序」写在说明里
            message.instruction = i18n::tr(i18n::Id::DlgSaveClosedInst);
            message.content = i18n::tr(i18n::Id::DlgSaveClosedContent);
            // 重试的时候「不重新打开」是回到失败状态（录制条还在），不是放弃
            message.options[0] = {IDYES, i18n::tr(kind == Kind::SaveDialogClosedRetry ? i18n::Id::DlgBtnBackToBar
                                                                                      : i18n::Id::DlgBtnDiscardRecord)};
            message.options[1] = {IDNO, i18n::tr(i18n::Id::DlgBtnReopenSaveAs)};
            break;
        case Kind::BoardSaveDialogClosed:
            // 白板的「存成 PNG」：没有录制内容可放弃、也不用重试，说明情况、只有「好」
            message.instruction = i18n::tr(i18n::Id::DlgSaveClosedInst);
            message.content = i18n::tr(i18n::Id::DlgBoardSaveClosedContent);
            message.options[0] = {IDOK, i18n::tr(i18n::Id::DlgBtnOk)};
            break;
        case Kind::NoEncoder:
            // 一个 H.264 编码器都打不开（设计文档 3.2 第 4 条）：Windows N 版缺媒体功能包是最常见的原因
            message.icon = TD_ERROR_ICON;
            message.instruction = i18n::tr(i18n::Id::DlgNoEncoderInst);
            message.content = i18n::tr(i18n::Id::DlgNoEncoderContent);
            message.options[0] = {IDOK, i18n::tr(i18n::Id::DlgBtnOk)};
            break;
        case Kind::Error:
            // 第一行和说明由调用方给
            message.icon = TD_ERROR_ICON;
            message.options[0] = {IDOK, i18n::tr(i18n::Id::DlgBtnOk)};
            break;
    }
    message.optionCount =
        kind == Kind::QuitWhileEncoding || kind == Kind::QuitWhileSaving || kind == Kind::Error ||
                kind == Kind::NoEncoder || kind == Kind::BoardSaveDialogClosed
            ? 1
            : 2;
    // 默认按钮一律排在最右边：不破坏的那一个（只有一个按钮时就是它）
    message.defaultId = message.options[message.optionCount - 1].id;
    return message;
}

Kind quitPrompt(util::State state, util::Kind kind) {
    switch (util::exitRule(state)) {
        case util::ExitRule::Refused:
            // 都在 Encoding：GIF 是在生成，视频是在冲刷编码器、写文件尾（设计 4.4）。文字按是哪一种给
            return kind == util::Kind::Video ? Kind::QuitWhileSaving : Kind::QuitWhileEncoding;
        case util::ExitRule::ConfirmDiscard:
            if (state == util::State::Recording || state == util::State::Paused) return Kind::QuitWhileRecording;
            // 失败待重试：丢的是 GIF 的录制内容，还是视频的临时文件
            return kind == util::Kind::Video ? Kind::QuitWhileVideoPending : Kind::QuitBeforeGenerated;
        case util::ExitRule::Allowed:
            break;  // 直接退出，不弹框
    }
    return Kind::QuitBeforeGenerated;
}

void failureContent(const wchar_t* error, wchar_t* out, size_t outChars) {
    if (!out || outChars == 0) return;
    if (!error || !error[0]) error = i18n::tr(i18n::Id::DlgSeeLog);  // 没有错误文字
    const i18n::LangMeta& m = i18n::currentMeta();
    const wchar_t* tail = i18n::tr(i18n::Id::DlgFailureRetryTail);
    if (!endsSentence(error)) {
        // 编码器的错误多半不带标点：按当前语言补句末标点与句间衔接，读起来才是一句话
        _snwprintf_s(out, outChars, _TRUNCATE, L"%ls%ls%ls%ls", error, m.sentenceEnd, m.sentenceGap, tail);
        return;
    }
    _snwprintf_s(out, outChars, _TRUNCATE, L"%ls%ls%ls", error, m.sentenceGap, tail);
}

bool isDestructive(int answer) {
    // 只有明确点了那个破坏性的按钮才算。关掉（IDCANCEL）和其它编号都按「不破坏」处理
    return answer == IDYES;
}

int show(HWND owner, const Message& message) {
    TASKDIALOG_BUTTON buttons[2] = {};
    // 最多两个按钮（buttons 数组就这么大），再多的不认
    const int count = message.optionCount > 2 ? 2 : message.optionCount;
    for (int i = 0; i < count; ++i) {
        buttons[i].nButtonID = message.options[i].id;
        buttons[i].pszButtonText = message.options[i].text;
    }
    TASKDIALOGCONFIG config = {};
    config.cbSize = sizeof(config);
    config.hwndParent = owner;
    config.pszWindowTitle = kTitle;
    config.pszMainIcon = message.icon;
    config.pszMainInstruction = message.instruction;
    config.pszContent = message.content;
    config.cButtons = (UINT)count;
    config.pButtons = buttons;
    config.nDefaultButton = message.defaultId;
    // 不设 ALLOW_DIALOG_CANCELLATION 的话，任务对话框没有 X、Esc 也关不掉。关掉时返回的是 IDCANCEL
    config.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_POSITION_RELATIVE_TO_WINDOW;
    int answer = 0;
    const HRESULT result = TaskDialogIndirect(&config, &answer, nullptr, nullptr);
    if (FAILED(result)) {
        char line[128];
        snprintf(line, sizeof(line), "task dialog: cannot show it (hr=%08lX)", (unsigned long)result);
        util::logPrint(line);
        return IDCANCEL;  // 弹不出来：按「不破坏」处理
    }
    return answer;
}

bool pickFolder(HWND owner, const wchar_t* current, wchar_t* out, size_t outChars) {
    if (out && outChars > 0) out[0] = 0;
    if (!out || outChars == 0) return false;
    IFileDialog* dialog = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog))) ||
        !dialog) {
        return false;
    }
    DWORD options = 0;
    dialog->GetOptions(&options);
    dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    dialog->SetTitle(i18n::tr(i18n::Id::DlgPickFolderTitle));  // GIF 和视频（MP4）都存进这一个目录
    // 打开时定位在现在的保存目录。目录已经不在了就让对话框用它自己记住的上一次位置
    IShellItem* folder = nullptr;
    if (current && current[0] &&
        SUCCEEDED(SHCreateItemFromParsingName(current, nullptr, IID_PPV_ARGS(&folder))) && folder) {
        dialog->SetDefaultFolder(folder);
        dialog->SetFolder(folder);
        folder->Release();
    }
    // 用户取消时 Show 返回失败（ERROR_CANCELLED），不是出错
    bool picked = false;
    IShellItem* choice = nullptr;
    if (SUCCEEDED(dialog->Show(owner)) && SUCCEEDED(dialog->GetResult(&choice)) && choice) {
        PWSTR path = nullptr;
        if (SUCCEEDED(choice->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
            // 放不下就算没选：wcscpy_s 放不下时会直接结束进程，这里要的是能返回来的
            picked = wcsncpy_s(out, outChars, path, _TRUNCATE) == 0;
            CoTaskMemFree(path);
        }
        choice->Release();
    }
    dialog->Release();
    return picked;
}

static INT_PTR CALLBACK aboutProc(HWND window, UINT message, WPARAM key, LPARAM data) {
    if (message == WM_INITDIALOG) {
        SetWindowTextW(window, i18n::tr(i18n::Id::TrayMenuAbout));
        SetDlgItemTextW(window, 102, i18n::tr(i18n::Id::AboutDescription));
        SetDlgItemTextW(window, 103, i18n::tr(i18n::Id::TrayMenuLicenses));
        SetDlgItemTextW(window, IDOK, i18n::tr(i18n::Id::DlgBtnOk));
        // 沿用对话框字体和系统缩放比例，只放大产品名与版本。
        LOGFONTW font = {};
        if (GetObjectW((HFONT)SendMessageW(window, WM_GETFONT, 0, 0), sizeof(font), &font)) {
            font.lfHeight = MulDiv(font.lfHeight, 3, 2);
            font.lfWeight = FW_SEMIBOLD;
            HFONT* titleFont = reinterpret_cast<HFONT*>(data);
            *titleFont = CreateFontIndirectW(&font);
            if (*titleFont) SendDlgItemMessageW(window, 101, WM_SETFONT, (WPARAM)*titleFont, FALSE);
        }
        SetFocus(GetDlgItem(window, IDOK));
        return FALSE;
    }
    if (message == WM_COMMAND) {
        if (LOWORD(key) == 103) {
            showLicenses(window);
            return TRUE;
        }
        if (LOWORD(key) == IDOK || LOWORD(key) == IDCANCEL) {
            EndDialog(window, LOWORD(key));
            return TRUE;
        }
    }
    return FALSE;
}

void showAbout(HWND owner) {
    HFONT titleFont = nullptr;
    DialogBoxParamW(GetModuleHandleW(nullptr), L"ABOUT", owner, aboutProc, (LPARAM)&titleFont);
    if (titleFont) DeleteObject(titleFont);
}

static INT_PTR CALLBACK licenseProc(HWND window, UINT message, WPARAM key, LPARAM data) {
    if (message == WM_INITDIALOG) {
        SetWindowTextW(window, i18n::tr(i18n::Id::TrayMenuLicenses));
        SetDlgItemTextW(window, IDOK, i18n::tr(i18n::Id::DlgBtnOk));
        SetDlgItemTextW(window, 101, reinterpret_cast<const wchar_t*>(data));
        // 默认把焦点给只读正文，便于直接用键盘翻页，避免系统全选。
        const HWND edit = GetDlgItem(window, 101);
        SetFocus(edit);
        SendMessageW(edit, EM_SETSEL, 0, 0);
        return FALSE;
    }
    if (message == WM_COMMAND && (LOWORD(key) == IDOK || LOWORD(key) == IDCANCEL)) {
        EndDialog(window, LOWORD(key));
        return TRUE;
    }
    return FALSE;
}

void showLicenses(HWND owner) {
    const HINSTANCE instance = GetModuleHandleW(nullptr);
    const HRSRC resource = FindResourceW(instance, L"LICENSES", RT_RCDATA);
    if (!resource) return;
    const char* bytes = static_cast<const char*>(LockResource(LoadResource(instance, resource)));
    const int length = (int)SizeofResource(instance, resource);
    if (!bytes || length <= 0) return;
    // UTF-8 资源没有结尾零。每个字节至多产生一个 UTF-16 码元。
    wchar_t* text = static_cast<wchar_t*>(util::detail::allocObject((length + 1) * sizeof(wchar_t)));
    if (!text) return;
    const int chars = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes, length, text, length);
    if (chars > 0) {
        text[chars] = 0;
        DialogBoxParamW(instance, L"LICENSES", owner, licenseProc, (LPARAM)text);
    }
    util::detail::freeObject(text);
}

}  // namespace dialogs
