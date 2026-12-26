// 选区器：盖住整个虚拟桌面的分层窗口。
// 一开始全透明（屏幕不变暗）但接得到鼠标；鼠标动过之后选区外变暗，光标下的窗口 / 显示器成为预选区。
// 单击窗口或拖出矩形后确认：四个角上出现取景框，右下角写着「宽 × 高」，选区正中是圆形 ▶，点它才开始录制。
// 确认之后可以拖着四条边和四个角调整大小。
// 取消只有两种方式：Esc，或再按一次全局热键（由主窗口调用 cancel()）。右键在任何状态都不做任何事。
#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace selector {

// 选区结束时发给主窗口的消息：
//   wParam = 1：用户点了 ▶，lParam 指向 RECT（虚拟屏幕坐标，仅在处理这条消息期间有效）
//   wParam = 0：取消了
constexpr UINT kMsgRegionSelected = WM_APP + 1;

// 打开选区器。owner 是主窗口，调用前它应当已经隐藏；结束时它会同步收到 kMsgRegionSelected。
// 创建失败时同样立即通知 owner（wParam = 0）。
// selection 非空时直接以它为确认后的选区（预览窗的「重录」）：先夹回虚拟桌面，夹完宽或高不到 16 像素就按
// 普通的流程打开。空指针（默认）是普通的流程
void begin(HWND owner, const RECT* selection = nullptr);

// 取消（对应「再按一次热键」）。没有打开的选区器时什么也不做。
void cancel();

}  // namespace selector
