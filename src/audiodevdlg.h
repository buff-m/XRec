// 「声音设备」小窗（「录视频的声音」设计文档 5.2）：录视频用哪个麦克风、录哪一台输出设备放出来的声音。
// 按「保存」才生效；取消、Esc、关窗什么都不改。主窗口的「设备…」按钮打开它（app.cpp 的 changeAudioDevices），
// 这里只管小窗自己（样式同「视频高级设置」小窗，advancedlg）。
#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include "audiocap.h"

namespace audiodevdlg {

constexpr wchar_t kWindowClass[] = L"xrec_AudioDevicesDialog";
constexpr int kClientWidth = 420;   // 客户区宽度（96 DPI 下的像素），同「高级…」小窗
constexpr int kLabelWidth96 = 116;  // 每行左边标签列的宽（96 DPI 下的像素）
constexpr int kMaxDevices = 8;     // 最多列出几个设备（装不下的不列）

// 小窗标题（随当前界面语言变化）
const wchar_t* title();

// 小窗里控件的 ID。只在小窗内部用，不经过主窗口
enum ControlId {
    IdMicrophone = 101,      // 麦克风的下拉框（第 0 项是「默认」）
    IdOutput = 102,          // 输出设备的下拉框（第 0 项是「默认」）
    IdMicrophoneNote = 103,  // 麦克风下面那行灰字（上次选的设备不在了的时候才有字）
    IdOutputNote = 104,      // 输出设备下面那行灰字
    IdCancel = IDCANCEL,
    IdSave = IDOK,
};

// 现在的下拉框该选第几项（纯函数，测试用）：saved 是设置里存的设备编号，空指针或空串是「默认设备」，就是第 0 项；
// 存的编号不在现在的设备里也是第 0 项
int selection(const wchar_t* saved, const audiocap::Device* devices, int count);

// 上次选的设备现在是不是不在了（纯函数）：存过编号，又不在列表里
bool missing(const wchar_t* saved, const audiocap::Device* devices, int count);

// 小窗关掉后的结果
struct Outcome {
    bool applied = false;            // 用户按了「保存」
    wchar_t microphoneId[200] = {};  // 选中的麦克风；空 = 默认设备
    wchar_t outputId[200] = {};      // 选中的输出设备；空 = 默认设备
};

struct Dialog;

// 打开小窗并等它关掉（自己转消息循环，和「高级…」小窗一样）。microphoneId / outputId 是现在设置里的两个编号
// （可以为空）。返回 false：窗口建不出来。返回时 outcome 已经填好
bool run(HWND owner, const wchar_t* microphoneId, const wchar_t* outputId, Outcome* outcome);

// 打开小窗，不跑消息循环（单元测试、ui_smoke 用：自己给它发消息）。outcome 要一直活到小窗关掉：结果在关的时候才写进去。
// 窗口建不出来返回 nullptr
Dialog* open(HWND owner, const wchar_t* microphoneId, const wchar_t* outputId, Outcome* outcome);

// 小窗的窗口句柄
HWND window(const Dialog* dialog);

}  // namespace audiodevdlg
