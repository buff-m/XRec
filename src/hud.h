// 录制条：录制 / 编码 / 失败时顶部的一条细浮条，是录制期间唯一的控制界面。
// 它不处理业务：按钮都转成主窗口的 WM_COMMAND（命令 ID 见 app.h）。
// 顶层、不激活、不进 Alt-Tab，可以拖着走，按需排除出抓屏。
#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace hud {

struct Hud;

// 创建录制条并显示。默认放在 region 所在显示器顶部居中；useSavedPosition 为真、并且
// (savedX, savedY) 那个位置还在某块显示器上时用它。窗口建不出来返回 nullptr。
Hud* create(HWND owner, RECT region, bool useSavedPosition, int savedX, int savedY);

// 切换录制条是否排除出抓屏：仅在真正录制（Recording）时设为 true；
// 系统不支持排除时设为 true 会临时隐藏录制条，设为 false 时恢复显示。传空指针无事。
void setCaptureExcluded(Hud* hud, bool excluded);

// 销毁。传空指针什么也不做。
void destroy(Hud* hud);

// elapsed 形如 00:12；按钮是「结束」「放弃」，canPause 为真时前面多一个「暂停」（GIF 和视频都传真）
void setRecording(Hud* hud, const wchar_t* elapsed, bool canPause = false);
void setPaused(Hud* hud, const wchar_t* elapsed);      // 「已暂停 00:12」；按钮是「继续」「结束」「放弃」
void setEncoding(Hud* hud, int percent);               // 「正在生成 GIF… N%」，没有按钮
void setFailed(Hud* hud);                              // 「GIF 生成失败（详见日志）」；按钮是「换个位置重试…」「放弃」
void setFailed(Hud* hud, const wchar_t* text);         // 同上，文字自己给（视频保存失败时用）
void setMessage(Hud* hud, const wchar_t* text);        // 一行提示，没有按钮
void resetDiscard(Hud* hud);                           // 「确认放弃」变回「放弃」
// 语言切换后按当前语言重算录制条上的文案与按钮，重排重画。传空指针无事；
// 调用方给过自定义失败文字（setFailed(hud, text)）时只重排重画按钮，不覆盖那段文字
void refreshLanguage(Hud* hud);

// 左上角在屏幕上的位置
POINT position(const Hud* hud);

}  // namespace hud
