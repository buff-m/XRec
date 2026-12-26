// 对话框：消息框换成任务对话框（系统画的，按钮上写明动作），选文件夹换成系统的文件对话框。
// 两样都是 Windows 自带的，程序里不用自己画。标题都是「XRec」。
// 「关于」和「软件许可」使用应用内嵌的对话框资源。
#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <stddef.h>

#include "util.h"

namespace dialogs {

// 有哪几种对话框
enum class Kind {
    QuitWhileRecording,      // 录制中选了「退出」
    QuitBeforeGenerated,     // GIF 生成失败、还没重试时选了「退出」
    QuitWhileVideoPending,   // 视频存盘失败、还没重试时选了「退出」（临时文件还留着）
    QuitWhileEncoding,       // GIF 生成中选了「退出」
    QuitWhileSaving,         // 视频正在冲刷、挪文件时选了「退出」（和生成中的那一个只是文字不同）
    RetryAfterFailure,       // 没有录制条的系统上生成失败（说明要带上出错的原因，见 failureContent）
    SaveDialogClosed,        // 「另存为」刚打开就被关掉了
    SaveDialogClosedRetry,   // 同上，重试的时候
    BoardSaveDialogClosed,   // 白板「存成 PNG」的「另存为」刚打开就被关掉了（不存，说明情况）
    NoEncoder,               // 录视频时一个 H.264 编码器都打不开（设计文档 3.2 第 4 条）
    Error,                   // 其它错误（第一行和说明由调用方给）
};

// 一张任务对话框的内容：第一行、说明、按钮。ui_smoke 按按钮上的文字找到按钮再点
struct Message {
    const wchar_t* icon;         // TD_WARNING_ICON / TD_ERROR_ICON / TD_INFORMATION_ICON
    const wchar_t* instruction;  // 第一行
    const wchar_t* content;      // 说明。空指针时调用方自己填（要用到对话框关掉为止）
    struct Option {
        int id;
        const wchar_t* text;
    };
    Option options[2];  // 从左到右。两个按钮时第一个是破坏性的（IDYES），第二个是不破坏的（IDNO）；
                        // 只有一个时是 IDOK。默认按钮（defaultId）永远排在最右边
    int optionCount;
    int defaultId;
};

// 某一种对话框的内容。纯函数，方便测试。RetryAfterFailure 和 Error 的说明留给调用方（content 是空指针）
Message describe(Kind kind);

// 选「退出」时该弹哪一种确认，按状态和这一次录的是哪一种来（纯函数）。只在 util::exitRule 不是 Allowed
// 时有意义：Allowed 的状态直接退出，不弹框（Saving——「另存为」开着——调用方自己不弹）
Kind quitPrompt(util::State state, util::Kind kind);

// RetryAfterFailure 的说明：「编码器给的那句错误」加上「可以换个位置再试一次，录下的画面还在。」。
// 没有错误文字（空指针或空串）时开头写「详见日志。」。错误文字自己没带句号的话补一个
void failureContent(const wchar_t* error, wchar_t* out, size_t outChars);

// 对话框返回的编号是不是那个破坏性的按钮。关掉（X、Esc）、不破坏的那个按钮、意料之外的编号，都算「不破坏」。
// 只看编号，不看是哪一种对话框：SaveDialogClosedRetry 的 IDYES 是「回到录制条」，并不破坏。
// 同一个编号在不同种对话框里意思不同的时候，调用方按 Kind 自己分流（app.cpp 的 askAndEncode 就是这么做的）
bool isDestructive(int answer);

// 弹出任务对话框，返回被点的那个按钮的编号（关掉时是 IDCANCEL）。
// owner 是主窗口：对话框摆在它上面。弹不出来时记一条日志，按「不破坏」处理（返回 IDCANCEL）
int show(HWND owner, const Message& message);

// 托盘的「关于」，可以从窗口内打开许可，关闭后回到「关于」。
void showAbout(HWND owner);

// 在只读窗口中查看随程序提供的许可和第三方声明。
void showLicenses(HWND owner);

// 选文件夹（系统的文件对话框，只选文件夹），打开时定位在 current。选了返回 true，路径写进 out；
// 取消、弹不出来，或者选中的路径放不进 out（这个对话框能返回很长的路径）时返回 false。调用前已经初始化过 COM
bool pickFolder(HWND owner, const wchar_t* current, wchar_t* out, size_t outChars);

}  // namespace dialogs
