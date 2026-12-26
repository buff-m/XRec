// 「更改热键」小窗：在系统的热键输入框里按一个新的组合，按「保存」才生效。
// 小窗不认识主窗口：注销、注册热键都通过调用方给的回调（Host）去做。
// 带修饰键的空格组合由子类处理，系统热键控件默认不接受空格。
#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include "hotkey.h"

namespace hotkeydlg {

constexpr wchar_t kWindowClass[] = L"xrec_HotkeyDialog";  // 小窗的窗口类名
constexpr int kClientWidth = 420;                           // 客户区宽度（96 DPI 下的像素）

// 小窗里控件的 ID。只在小窗内部用，不经过主窗口
enum ControlId {
    IdHotkey = 101,   // 系统的热键输入框（msctls_hotkey32）
    IdError = 102,    // 出错时的红字（平时是空的）
    IdCancel = IDCANCEL,
    IdSave = IDOK,
};

// 小窗要动主窗口注册的热键，但不知道主窗口的窗口句柄和热键编号：由调用方通过这组回调来做
struct Host {
    void* context;
    void (*release)(void* context);  // 注销现在的热键。小窗打开期间主窗口不响应热键，
                                      // 用户也才能在小窗里按下现在的那个组合
    bool (*registerCombo)(void* context, const hotkey::Combo& wanted);  // 注册 wanted，成功返回 true
    void (*restore)(void* context);  // 把原来的热键注册回去（小窗没保存就关了的时候）
};

// 小窗关掉后的结果
struct Outcome {
    bool applied = false;       // 用户按了「保存」，新的组合已经注册上
    hotkey::Combo hotkey = {};  // applied 时是新的组合
};

// 另一个热键和它的名字（「GIF」「视频」「白板」「截图」「贴图」「暂停」）。vk 为 0（那个热键没注册上）时不拦
struct Other {
    hotkey::Combo combo = {};
    const wchar_t* name = L"";
};

struct Dialog;

namespace detail {

// 「更改热键」小窗消息循环的一步。返回假 = 这条消息跳过（不交给对话框管理器，也不翻译、不派发）。
// 目标是热键输入框的 WM_SYSCHAR 丢掉：录热键时 Alt+字符 会生成它，对话框管理器会把它转成
// WM_SYSCOMMAND(SC_KEYMENU) 发给小窗、把系统菜单叫出来（它不经过控件的子类，只能在这里丢）；
// 焦点在按钮上时照旧——Alt+Space 开系统菜单是 Windows 的标准行为
bool pump(HWND dialog, HWND hotkeyControl, MSG* message);

}  // namespace detail

// 打开小窗，不跑消息循环（单元测试、ui_smoke 用：自己给它发消息）。current 是现在的热键；
// title 是小窗的标题（「更改 GIF 热键」「更改视频热键」「更改白板热键」「更改截图热键」「更改贴图热键」「更改暂停热键」，小窗要知道自己改的是哪一个）；
// others 是另外的热键（最多五个）：新组合和其中任何一个相同时不能保存，小窗留着并说明撞上的是哪一个。
// outcome 要一直活到小窗关掉：结果在关的时候才写进去。窗口建不出来返回 nullptr（原来的热键已经注册回去）
Dialog* open(HWND owner, hotkey::Combo current, const Host& host, Outcome* outcome, const wchar_t* title,
             const Other* others, int otherCount);

// 打开小窗并等它关掉。返回 false：窗口建不出来。返回时 outcome 已经填好
bool run(HWND owner, hotkey::Combo current, const Host& host, Outcome* outcome, const wchar_t* title,
         const Other* others, int otherCount);

// 小窗的窗口句柄
HWND window(const Dialog* dialog);

}  // namespace hotkeydlg
