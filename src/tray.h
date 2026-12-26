// 托盘图标：运行时画的取景框，和程序图标（res/app.ico）是同一套坐标；空闲时括号石板黑、点深灰，
// 录制中整个变红。不嵌入图标资源。
// 菜单不在这里：菜单项取决于程序状态，由 app.cpp 弹，选中后转成主窗口的 WM_COMMAND。
#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace tray {

struct Icon;

// 创建并显示托盘图标。鼠标事件以 message 发给 window（lParam 是鼠标消息，例如 WM_LBUTTONUP）。
// 失败返回 nullptr（例如资源管理器的托盘不可用）。
Icon* create(HWND window, UINT message);
void destroy(Icon* icon);  // 传空指针什么也不做

// 资源管理器重启（主窗口收到 TaskbarCreated 消息）之后把图标加回来
bool readd(Icon* icon);

void setRecording(Icon* icon, bool recording);
void setTooltip(Icon* icon, const wchar_t* text);  // 最多 127 个字符
void showBalloon(Icon* icon, const wchar_t* title, const wchar_t* text);

// 画一张托盘图标（透明底，边缘抗锯齿），create() 用的就是它。size 是像素边长，一般是系统的
// 「小图标」尺寸；recording 为真时是录制中的样子。返回的图标归调用方，用完要 DestroyIcon。
HICON makeIcon(int size, bool recording);

}  // namespace tray
