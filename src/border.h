// 录制框：录制时沿选区四周的框——强调色的细线（4 个细长的顶层窗口）加上四个角的取景框角标
//（逐像素透明的分层窗口；和选区确认后一个样子，只是没有遮罩）。点击穿透、不抢焦点，按需排除出抓屏。
#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace border {

struct Border;

// 沿 region 四周显示录制框：细线画在选区外侧，宽度 2 像素、按 DPI 缩放；角标盖在四个角上。
// 选区有一条边短于臂长的 3 倍、或者 Direct2D 用不了时没有角标，只有细线。
// 细线的窗口建不出来时全部销毁并返回 nullptr（录制照常，只是没有框）；
// 角标的窗口建不出来、或者 Direct2D 用不了，只是没有角标。
Border* show(RECT region);

// 切换录制框是否排除出抓屏：仅在真正录制（Recording）时设为 true；
// 系统不支持排除时设为 true 会临时隐藏录制框，设为 false 时恢复显示。传空指针无事。
void setCaptureExcluded(Border* border, bool excluded);

// 立即销毁。传空指针什么也不做。
void destroy(Border* border);

}  // namespace border
