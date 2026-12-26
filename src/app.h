// 程序的入口、命令 ID，以及窗口之间传递的消息。
// ui_smoke 和单元测试都包含这个文件，保证和 app.cpp 用的是同一组编号。
#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace app {

// 主窗口的窗口类名。第二个实例靠它找到已经在运行的那个。
constexpr wchar_t kWindowClass[] = L"xrec_Main";

// RegisterHotKey 用的热键 ID：1 是 GIF 的，2 是视频的，3 是白板的，4 是截图的，5 是贴图的，6 是暂停的
//（暂停热键只在录制中按下是暂停、暂停中按下是继续，录制辅助设计文档 5.1）
constexpr int kHotkeyId = 1;
constexpr int kVideoHotkeyId = 2;
constexpr int kBoardHotkeyId = 3;
constexpr int kShotHotkeyId = 4;
constexpr int kPinHotkeyId = 5;
constexpr int kPauseHotkeyId = 6;

// 主窗口客户区的宽（96 DPI 下的像素）。高跟着显示的是哪一页变（util::pageClientHeight），
// ui_smoke 用这两个数核对跨屏后的缩放。为容纳多语言文字，窗口宽度从 440 放宽到 560：标签列 88、
// 英文（日文、德文等后续语言）的界面文字从容放得下
constexpr int kClientWidth = 560;

// 主窗口里和文字宽度有关的数（96 DPI 下的像素）。单元测试的宽度守卫和 app.cpp 用同一份，别处不要再抄一遍
constexpr int kMargin96 = 24;      // 客户区左右边距
constexpr int kLabelWidth96 = 88;  // 每行左边标签列的宽（超了会被裁）
constexpr int kContentWidth96 = kClientWidth - kMargin96 * 2 - kLabelWidth96 - 8;  // 416：每行标签右边的内容区
constexpr int kHeroVideoWidth96 = 165;   // 左边的大按钮；中间的宽 1，右边的占剩下的一整段，也是 165
constexpr int kHeroTextRoom96 = kHeroVideoWidth96 - 16;  // 149：大按钮里的字左右各留 8
constexpr int kTabPad96 = 2;  // 标签条两端各留 2
constexpr int kTabGap96 = 2;  // 标签之间留 2
constexpr int kTabWidth96 = (kClientWidth - kMargin96 * 2 - kTabPad96 * 2 - kTabGap96 * 2) / 3;  // 168：标签条三项等分。
// computeLayout 用同一组常量、同一个式子算，这里只是给宽度守卫一个 96 DPI 下的数

// 命令 ID。101–171 是主窗口控件的 ID（其中 102、104、105、108 留空）；其余不是控件，只是命令编号。
// 托盘菜单、录制条、预览窗的按钮一律转发成主窗口的 WM_COMMAND（LOWORD(wParam) 是下面的值）。
enum CommandId {
    CmdSelectAndRecord = 101,  // 「选择区域并录制」（102 原是「开始录制」，已经去掉，编号留空）
    CmdStop = 103,             // 「结束录制」
    // 104、105、108 原来是帧率、缩放的下拉框和热键控件，已经去掉，编号留空
    CmdOutputDir = 106,        // 「保存到」只读编辑框
    CmdBrowseDir = 107,        // 保存到那一行的「更改…」
    CmdAutoCopy = 109,         // 「生成后复制到剪贴板」
    CmdAskSavePath = 110,      // 「每次询问保存位置」
    CmdOpenFolder = 111,       // 上次文件那一行的「打开文件夹」
    CmdPreviewLast = 112,      // 上次文件那一行的「预览上一次」
    InfoLastFile = 113,        // 上次文件那一行：文件名和大小（静态文字，不是命令）
    CmdFps10 = 130,            // 帧率的分段按钮，从左到右：10、5、15、20
    CmdFps5 = 131,
    CmdFps15 = 132,
    CmdFps20 = 133,
    CmdScale100 = 134,         // 缩放的分段按钮：100%、75%、50%
    CmdScale75 = 135,
    CmdScale50 = 136,
    CmdChangeHotkey = 137,     // 热键那一行的「更改…」
    CmdVideoFps15 = 138,       // 视频帧率的分段按钮，从左到右：15、20、25、30
    CmdVideoFps20 = 139,
    CmdVideoFps25 = 140,
    CmdVideoFps30 = 141,
    CmdVideoScale100 = 142,    // 视频缩放的分段按钮：100%、75%、50%
    CmdVideoScale75 = 143,
    CmdVideoScale50 = 144,
    CmdQualitySmall = 145,     // 画质的分段按钮：体积小、平衡、画质高、极高（都不选 = 自定义）
    CmdQualityBalanced = 146,
    CmdQualityHigh = 147,
    CmdQualityUltra = 148,
    CmdVideoAdvanced = 149,    // 画质那一行的「高级…」小窗
    CmdChangeVideoHotkey = 150, // 视频热键那一行的「更改…」
    CmdRecordVideo = 151,      // 「录制视频」大按钮
    CmdTabVideo = 152,         // 标签条：视频、GIF、通用三个标签（从左到右）
    CmdTabGif = 153,
    CmdTabCommon = 154,
    CmdAudioSystem = 155,      // 「声音」那一行的「系统声音」复选框
    CmdAudioMicrophone = 156,  // 「麦克风」复选框
    CmdAudioDevices = 157,     // 同一行右边的「设备…」（开「声音设备」小窗）
    CmdBoardHotkey = 158,        // 通用页「白板热键」那一行的「更改…」（开「更改热键」小窗）
    CmdBoardModifierCtrl = 159,  // 「画图按键」的分段按钮，从左到右：Ctrl、Shift、Alt
    CmdBoardModifierShift = 160,
    CmdBoardModifierAlt = 161,
    CmdShot = 162,               // 顶部「截图」大按钮
    CmdShotHotkey = 163,         // 通用页「截图热键」那一行的「更改…」（开「更改热键」小窗）
    CmdAutostart = 164,          // 通用页「启动」那一行的「开机自动启动（静默到托盘）」复选框
    CmdRecordPointer = 165,      // 通用页「鼠标」那一行的「录制鼠标指针」复选框
    CmdClickHighlight = 166,     // 通用页「鼠标」那一行的「点击高亮」复选框
    CmdPinHotkey = 167,          // 通用页「贴图热键」那一行的「更改…」（开「更改热键」小窗）
    CmdPauseHotkey = 168,        // 通用页「暂停」那一行的「更改…」（开「更改热键」小窗）
    CmdPointerHalo = 169,        // 通用页「鼠标」那一行的「高亮圈」复选框
    CmdPointerScale = 170,       // 通用页「鼠标」那一行的「指针放大」复选框
    CmdKeyDisplay = 171,         // 通用页「按键」那一行的「显示按下的键」复选框
    CmdShotLens = 172,           // 通用页「截图」那一行的「选区时显示放大镜」复选框（默认关）
    CmdLanguage = 173,           // 通用页「语言」那一行的下拉框（选完立刻生效并保存）
    CmdTrayOpen = 1201,
    CmdTrayRecord = 1202,      // 托盘菜单「录制 GIF」
    CmdTrayRecordVideo = 1206, // 托盘菜单「录制视频」
    CmdTrayShot = 1207,        // 托盘菜单「截图」
    CmdTrayPin = 1208,         // 托盘菜单「贴图」
    CmdTrayOpenFolder = 1203,
    CmdTrayCopy = 1204,
    CmdTrayExit = 1205,
    CmdTrayLicenses = 1209,
    CmdTrayAbout = 1210,
    CmdHudStop = 1221,         // 录制条「结束」
    CmdHudDiscard = 1222,      // 录制条「放弃 / 确认放弃」
    CmdHudRetry = 1223,        // 录制条「换个位置重试…」
    CmdHudPause = 1224,        // 录制条「暂停 / 继续」（GIF 和视频都有）
    CmdPreviewCopy = 1241,
    CmdPreviewReRecord = 1242,
    CmdPreviewOpenFolder = 1243,
    // 播放器（player.cpp）的播放控件：只关播放器窗口自己，在 player.cpp 里处理，不到主窗口。
    // 倍速的三个编号留着，按钮暂时不建
    CmdPlayerBack = 1245,     // 「-5 秒」
    CmdPlayerToggle = 1246,   // 「播放 / 暂停」
    CmdPlayerForward = 1247,  // 「+5 秒」
    CmdPlayerSpeed1 = 1248,   // 倍速：三段
    CmdPlayerSpeed2 = 1249,
    CmdPlayerSpeed4 = 1250,
    CmdPlayerMute = 1251,     // 「静音」（文件带声音时才有）
    CmdBoardToggle = 1261,   // 白板：开关（热键、托盘菜单「白板 / 收起白板」、工具条「关闭」）
    CmdBoardCopy = 1262,     // 白板工具条「复制」
    CmdBoardSave = 1263,     // 白板工具条「保存」
};

// 主窗口收到的消息（WM_APP 段；WM_APP + 1 到 +3 已经被选区器和后台线程用了）
constexpr UINT kMsgActivate = WM_APP + 10;       // 第二个实例请求把主窗口显示到前台
constexpr UINT kMsgPreviewClosed = WM_APP + 11;  // 预览窗自己关掉了（关闭按钮、Esc、复制后自动关）
constexpr UINT kMsgTray = WM_APP + 12;           // 托盘图标的鼠标事件
constexpr UINT kMsgHudMoved = WM_APP + 13;       // 录制条被拖动过
constexpr UINT kMsgBoardPreference = WM_APP + 14;  // 白板工具 / 颜色 / 粗细变了（粗细的四个值打包在 lParam）
constexpr UINT kMsgBoardMoved = WM_APP + 15;       // 白板工具条被拖动过

int run(HINSTANCE instance, bool startMinimized = false, bool customSettings = false);

// args 是 --selftest 之后的参数：<秒数> <输出文件> [--fps N] [--percent N] [--region x,y,w,h] [--audio system|mic|both]
// 输出文件的扩展名是 .mp4 就写成视频，别的（.gif）写成 GIF；--audio 只对视频有用（用默认设备录声音）。
// 返回进程退出码：0 成功，其余为失败。
int runSelfTest(const wchar_t* const* args, int count);

}  // namespace app
