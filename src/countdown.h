// 倒计时的圆：点 ▶ 之后、录制开始之前，选区正中的一个强调色圆，白色的粗体数字 3、2、1。
// 这个模块只管显示，不知道录制的事：每个数停多久、数完之后做什么，时序都在 app.cpp。
// 点击穿透、不抢焦点、始终不排除出抓屏（WDA_NONE，仅在录制开始前出现）；Direct2D 用不了时圆和数字用 GDI 画（色键抠掉圆外）。
#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace countdown {

struct Countdown;  // 不透明

// 在选区正中显示倒计时的圆，上面写着 digit（3 / 2 / 1）。owner 是主窗口，窗口归它所有。
// 点得穿、不抢焦点、不排除出抓屏（始终 WDA_NONE）。窗口建不出来返回空。
// 窗口类名 xrec_Countdown；窗口的文字就是当前的数字（给测试读）
Countdown* show(HWND owner, RECT selection, int digit);

// 换一个数字，马上重画
void setDigit(Countdown* countdown, int digit);

// 关掉并释放。可以为空；窗口已经被（连同 owner 一起）销毁了也没关系
void destroy(Countdown* countdown);

// 窗口句柄（测试用），已经没了返回空
HWND window(const Countdown* countdown);

}  // namespace countdown
