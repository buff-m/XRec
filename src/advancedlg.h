// 「高级…」小窗（设计文档 5.1）：视频画质的四个值。按「保存」且都合法才生效。
#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include "util.h"

namespace advancedlg {

constexpr wchar_t kWindowClass[] = L"xrec_AdvancedDialog";
constexpr int kClientWidth = 420;   // 客户区宽度（96 DPI 下的像素）
constexpr int kLabelWidth96 = 116;  // 每行左边标签列的宽（96 DPI 下的像素）

// 小窗标题（随当前界面语言变化）
const wchar_t* title();

// 小窗里改的四个值。码率的单位是 kbit/s
struct Values {
    int bitrateKbps = 0;           // 目标码率，500–50000
    int maxBitrateKbps = 0;        // 码率上限，不小于目标码率，不超过 100000
    int gopSeconds = 2;            // 关键帧间隔，1–10 秒
    bool softwareEncoder = false;  // 「强制软件编码」
};

// 范围（校验和上下按钮的范围都用它）
constexpr int kMinBitrateKbps = 500;
constexpr int kMaxBitrateKbps = 50000;
constexpr int kMaxMaxBitrateKbps = 100000;
constexpr int kMinGopSeconds = 1;
constexpr int kMaxGopSeconds = 10;

// 小窗里控件的 ID。只在小窗内部用，不经过主窗口
enum ControlId {
    IdBitrate = 101,          // 目标码率的编辑框（右边带上下按钮）
    IdMaxBitrate = 102,       // 码率上限的编辑框
    IdGop = 103,              // 关键帧间隔的编辑框
    IdEncoderAuto = 104,      // 单选：「自动」
    IdEncoderSoftware = 105,  // 单选：「强制软件」
    IdError = 106,            // 出错时的红字（平时是空的）
    IdCancel = IDCANCEL,
    IdSave = IDOK,
};

// 四个值是不是都合法（纯函数，测试用；也是「保存」时的校验规则）
bool valid(const Values& values);

// 打开小窗时三个框里先填的数（纯函数）：rate 是现在生效的码率（预设换算出来的，或者「自定义」存的那三个数，
// 单位 bit/s），换成 kbit/s 并夹进上面的范围。填出来的一定合法：不改就保存等于什么都没改。
// 预设的下限是 400 kbit/s，比这里的最小值小，小画面会被抬到 500
Values prefill(const util::VideoRate& rate);

// 小窗关掉后的结果
struct Outcome {
    bool applied = false;  // 用户按了「保存」，值都合法
    Values values;         // applied 时是新的值；不然是打开时的值
};

struct Dialog;

// 打开小窗并等它关掉（自己转消息循环，和「更改热键」小窗一样）。返回 false：窗口建不出来。返回时 outcome 已经填好
bool run(HWND owner, const Values& current, Outcome* outcome);

// 打开小窗，不跑消息循环（单元测试、ui_smoke 用：自己给它发消息）。outcome 要一直活到小窗关掉：结果在关的时候才写进去。
// 窗口建不出来返回 nullptr
Dialog* open(HWND owner, const Values& current, Outcome* outcome);

// 小窗的窗口句柄
HWND window(const Dialog* dialog);

}  // namespace advancedlg
